/*
 * The PMIC of the Galaxy A40 (Exynos 7904, S2MPU08) through ACPM, Samsung's power-management firmware on
 * the SoC's APM core.
 *
 * The firmware owns the PMIC's bus (SPEEDY): it changes the CPU and GPU rails' voltages on it all the
 * time, so the application processor never drives it. Linux does not either: s2mpu08_read_reg() is
 * exynos_acpm_read_reg(), a message on ACPM's channel 2 (drivers/soc/samsung/acpm/acpm_ipc.c and
 * acpm_mfd.c of Samsung's A40 kernel). This is that message, polled:
 *
 *   APM SRAM 0x02052000 (0x1B000): "initdata" at +0x4B80 -- word 2 the channel table's offset, word 6 how
 *   many channels the AP has; each entry 18 words: id, field, owner, type, then channel_info (rx_rear,
 *   rx_front, rx_base, rx_indr_buf, rx_indr_buf_base, rx_indr_buf_size, tx_rear, tx_front, tx_base,
 *   q_len, q_elem_size, credit, mbox_addr), ap_poll. The AP puts a command into the channel's rx queue,
 *   rings the APM (AP2APM mailbox 0x11C40000, INTGR0 = (1 << id) << 16) and takes the reply with the
 *   same sequence number out of its tx queue (clearing INTCR1 when that queue is empty).
 *
 *   An MFD command: word 0 = block << 8 | register | sequence << 16; word 1 = function (0 read, 1 write)
 *   | value << 8. The reply: the value in word 1 bits 15:8, the firmware's return code in bits 31:24.
 *
 * Checked on the A40 on 2026-11-29 (tools/a40/acpmprobe3.py, sdpower.py): channel 2, 5 entries of 16
 * bytes; TOP's revision 4; LDO35 and LDO2 switched on and read back.
 *
 * The channel table is checked before the first command; a table that does not look right sends
 * nothing. One command at a time, under a lock; every wait has a limit.
 */

#include <kern/clock.h>
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <sys/errno.h>
#include <sys/systm.h>
#include <sys/exynos_acpm.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);

#define APM_SRAM_PA             0x02052000UL
#define APM_SRAM_SIZE           0x1B000
#define APM_INITDATA            0x4B80
#define AP2APM_MBOX_PA          0x11C40000UL
#define MBOX_INTGR0             0x0008
#define MBOX_INTCR1             0x0020
#define ACPM_CH_WORDS           18
#define ACPM_MFD_CHANNEL        2
#define ACPM_FUNC_READ          0
#define ACPM_FUNC_WRITE         1
#define ACPM_REPLY_MS           100

static LCK_GRP_DECLARE(acpm_lck_grp, "exynos-acpm");
static LCK_MTX_DECLARE(acpm_lock, &acpm_lck_grp);

static vm_offset_t acpm_sram, acpm_mbox;
static int acpm_state;                  /* 0 not looked, 1 ready, -1 not usable */
static uint32_t acpm_seq;
static struct {
	uint32_t id, len, esize;
	uint32_t s_rear, s_front, s_base;       /* commands go into the channel's rx queue */
	uint32_t r_rear, r_front, r_base;       /* replies come out of its tx queue */
} q;

static uint32_t sram_rd(uint32_t off) { return *(volatile uint32_t *)(acpm_sram + off); }
static void sram_wr(uint32_t off, uint32_t v) { *(volatile uint32_t *)(acpm_sram + off) = v; }

static int
acpm_setup(void)
{
	uint32_t chans, apmax, i;

	if (acpm_state != 0) {
		return acpm_state > 0 ? 0 : ENXIO;
	}
	acpm_state = -1;
	acpm_sram = ml_io_map(APM_SRAM_PA, APM_SRAM_SIZE);
	acpm_mbox = ml_io_map(AP2APM_MBOX_PA, PAGE_SIZE);
	chans = sram_rd(APM_INITDATA + 8);
	apmax = sram_rd(APM_INITDATA + 24);
	if (apmax == 0 || apmax > 16 || chans == 0 || chans + apmax * ACPM_CH_WORDS * 4 > APM_SRAM_SIZE) {
		printf("acpm: no channel table (offset %#x, %u channels): the PMIC is out of reach\n", chans, apmax);
		return ENXIO;
	}
	for (i = 0; i < apmax; i++) {
		uint32_t b = chans + i * ACPM_CH_WORDS * 4;

		if (sram_rd(b) != ACPM_MFD_CHANNEL) {
			continue;
		}
		q.id = ACPM_MFD_CHANNEL;
		q.s_rear = sram_rd(b + 16);
		q.s_front = sram_rd(b + 20);
		q.s_base = sram_rd(b + 24);
		q.r_rear = sram_rd(b + 40);
		q.r_front = sram_rd(b + 44);
		q.r_base = sram_rd(b + 48);
		q.len = sram_rd(b + 52);
		q.esize = sram_rd(b + 56);
		if (q.len < 2 || q.len > 64 || q.esize < 8 || q.esize > 64 || (q.esize & 3) ||
		    q.s_base + q.len * q.esize > APM_SRAM_SIZE || q.r_base + q.len * q.esize > APM_SRAM_SIZE ||
		    q.s_front >= APM_SRAM_SIZE || q.s_rear >= APM_SRAM_SIZE ||
		    q.r_front >= APM_SRAM_SIZE || q.r_rear >= APM_SRAM_SIZE) {
			printf("acpm: channel %u does not look right (%u x %u)\n", q.id, q.len, q.esize);
			return ENXIO;
		}
		acpm_state = 1;
		acpm_seq = 0x20;
		return 0;
	}
	printf("acpm: no channel %u among %u\n", ACPM_MFD_CHANNEL, apmax);
	return ENXIO;
}

/* one MFD command; called with acpm_lock held */
static int
acpm_mfd(uint8_t block, uint8_t reg, uint32_t func, uint8_t wval, uint8_t *val)
{
	uint32_t front, rear, next, rfront0, seq, i, w;
	uint64_t end, t;

	front = sram_rd(q.s_front);
	rear = sram_rd(q.s_rear);
	if (front >= q.len || rear >= q.len) {
		return EIO;
	}
	next = (front + 1) % q.len;
	nanoseconds_to_absolutetime(ACPM_REPLY_MS * NSEC_PER_MSEC, &t);
	end = mach_absolute_time() + t;
	while (next == sram_rd(q.s_rear)) {     /* the firmware has not taken the last ones yet */
		if (mach_absolute_time() > end) {
			return EBUSY;
		}
	}
	seq = (++acpm_seq & 0x3f) ? (acpm_seq & 0x3f) : (++acpm_seq & 0x3f);
	rfront0 = sram_rd(q.r_front);
	for (w = 0; w < q.esize / 4; w++) {
		uint32_t v = 0;

		if (w == 0) {
			v = ((uint32_t)(block & 0xf) << 8) | reg | (seq << 16);
		} else if (w == 1) {
			v = (func & 0xff) | ((uint32_t)wval << 8);
		}
		sram_wr(q.s_base + q.esize * front + 4 * w, v);
	}
	__builtin_arm_dsb(0xf);
	sram_wr(q.s_front, next);
	__builtin_arm_dsb(0xf);
	*(volatile uint32_t *)(acpm_mbox + MBOX_INTGR0) = (1u << q.id) << 16;

	end = mach_absolute_time() + t;
	for (;;) {
		uint32_t rf = sram_rd(q.r_front), rr = sram_rd(q.r_rear);

		for (i = rfront0; rf < q.len && i != rf; i = (i + 1) % q.len) {
			uint32_t c1;

			if (((sram_rd(q.r_base + q.esize * i) >> 16) & 0x3f) != seq) {
				continue;
			}
			c1 = sram_rd(q.r_base + q.esize * i + 4);
			if (val) {
				*val = (uint8_t)(c1 >> 8);
			}
			/* dequeue it, as acpm_ipc.c's check_response() does */
			if (i != rr && rr < q.len) {
				for (w = 0; w < q.esize / 4; w++) {
					sram_wr(q.r_base + q.esize * i + 4 * w, sram_rd(q.r_base + q.esize * rr + 4 * w));
				}
			}
			rr = (rr + 1) % q.len;
			sram_wr(q.r_rear, rr);
			if (rr == sram_rd(q.r_front)) {
				*(volatile uint32_t *)(acpm_mbox + MBOX_INTCR1) = 1u << q.id;
			}
			return (c1 >> 24) & 0xff ? EIO : 0;
		}
		if (mach_absolute_time() > end) {
			return ETIMEDOUT;
		}
	}
}

int
exynos_acpm_pmic_read(uint8_t block, uint8_t reg, uint8_t *val)
{
	int err;

	lck_mtx_lock(&acpm_lock);
	err = acpm_setup();
	if (err == 0) {
		err = acpm_mfd(block, reg, ACPM_FUNC_READ, 0, val);
	}
	lck_mtx_unlock(&acpm_lock);
	return err;
}

int
exynos_acpm_pmic_write(uint8_t block, uint8_t reg, uint8_t val)
{
	int err;

	lck_mtx_lock(&acpm_lock);
	err = acpm_setup();
	if (err == 0) {
		err = acpm_mfd(block, reg, ACPM_FUNC_WRITE, val, NULL);
	}
	lck_mtx_unlock(&acpm_lock);
	return err;
}

#!/usr/bin/env python3
"""Throwaway (tree only, never exported): ask the A40's ACPM firmware, the way Linux does
(drivers/soc/samsung/acpm/acpm_ipc.c + acpm_mfd.c), for four PMIC registers: FUNC_READ only, on the
PMIC's channel (2). Nothing is sent unless the firmware's channel table looks sane."""
import sys
p = sys.argv[1]
s = open(p).read()
if 'a40_acpm_probe' in s:
    print('already in'); sys.exit(0)

probe = r'''
/* ---- THROWAWAY: read-only ACPM probe of the A40's PMIC (S2MPU08), test builds only ---- */
#define APM_SRAM_PA     0x02052000UL
#define APM_SRAM_SIZE   0x1B000
#define APM_INITDATA    0x4B80
#define AP2APM_MBOX_PA  0x11C40000UL
#define MBOX_INTGR0     0x0008
#define MBOX_INTCR1     0x0020
#define MBOX_INTSR1     0x0028
#define ACPM_CH_WORDS   18              /* struct ipc_channel: id, field, owner, type, channel_info[13], ap_poll */
#define PMIC_TYPE       0x01            /* I2C_ADDR_PMIC */

static vm_offset_t apm_sram, apm_mbox;
static uint32_t apm_rd(uint32_t off) { return *(volatile uint32_t *)(apm_sram + off); }
static void apm_wr(uint32_t off, uint32_t v) { *(volatile uint32_t *)(apm_sram + off) = v; }

struct acpm_q {
	uint32_t id, poll, len, esize;
	uint32_t s_rear, s_front, s_base;       /* we send into these: the channel's rx_* */
	uint32_t r_rear, r_front, r_base;       /* replies come in these: the channel's tx_* */
};

static int
acpm_read(const struct acpm_q *q, uint32_t seq, uint8_t type, uint8_t reg, uint8_t *val, uint8_t *ret)
{
	uint32_t front = apm_rd(q->s_front), rear = apm_rd(q->s_rear), next = (front + 1) % q->len;
	uint32_t rfront0 = apm_rd(q->r_front), i, w;
	uint64_t end, t;

	if (front >= q->len || rear >= q->len || next == rear) {
		printf("ACPM send queue not usable (front %u rear %u len %u)\n", front, rear, q->len);
		return -1;
	}
	for (w = 0; w < q->esize / 4; w++) {
		uint32_t v = 0;
		if (w == 0) {
			v = ((uint32_t)(type & 0xf) << 8) | reg | ((seq & 0x3f) << 16);
		}                                       /* word 1: FUNC_READ = 0 */
		apm_wr(q->s_base + q->esize * front + 4 * w, v);
	}
	__builtin_arm_dsb(0xf);
	apm_wr(q->s_front, next);
	__builtin_arm_dsb(0xf);
	*(volatile uint32_t *)(apm_mbox + MBOX_INTGR0) = (1u << q->id) << 16;

	nanoseconds_to_absolutetime(100 * NSEC_PER_MSEC, &t);
	end = mach_absolute_time() + t;
	for (;;) {
		uint32_t rf = apm_rd(q->r_front), rr = apm_rd(q->r_rear);
		for (i = rfront0; i != rf && rf < q->len; i = (i + 1) % q->len) {
			uint32_t c0 = apm_rd(q->r_base + q->esize * i);
			if (((c0 >> 16) & 0x3f) == (seq & 0x3f)) {
				uint32_t c1 = apm_rd(q->r_base + q->esize * i + 4);
				*val = (uint8_t)(c1 >> 8);
				*ret = (uint8_t)(c1 >> 24);
				/* dequeue it as acpm_ipc.c's check_response() does */
				if (i != rr) {
					for (w = 0; w < q->esize / 4; w++) {
						apm_wr(q->r_base + q->esize * i + 4 * w, apm_rd(q->r_base + q->esize * rr + 4 * w));
					}
				}
				rr = (rr + 1) % q->len;
				apm_wr(q->r_rear, rr);
				if (rr == apm_rd(q->r_front)) {
					*(volatile uint32_t *)(apm_mbox + MBOX_INTCR1) = 1u << q->id;
				}
				return 0;
			}
		}
		if (mach_absolute_time() > end) {
			printf("ACPM no reply to seq %u in 100 ms (reply queue front %u rear %u, intsr1 %08x)\n",
			    seq, rf, rr, *(volatile uint32_t *)(apm_mbox + MBOX_INTSR1));
			return -1;
		}
	}
}

static void
a40_acpm_probe(void)
{
	static const uint8_t types[] = { 0x00, 0x01, 0x01, 0x01, 0x01, 0x01 };
	static const uint8_t regs[] = { 0x00, 0x4f, 0x2d, 0x50, 0x75, 0xff };
	static const char *const what[] = { "TOP 00 rev", "LDO35 vmmc", "LDO2 vqmmc", "LDO36", "PMIC 75", "PMIC ff" };
	struct acpm_q q = { 0 };
	uint32_t chans, nch, apmax, i;
	int found = 0;

	apm_sram = ml_io_map(APM_SRAM_PA, APM_SRAM_SIZE);
	apm_mbox = ml_io_map(AP2APM_MBOX_PA, PAGE_SIZE);
	chans = apm_rd(APM_INITDATA + 8);
	nch = apm_rd(APM_INITDATA + 12);
	apmax = apm_rd(APM_INITDATA + 24);
	printf("ACPM initdata: plugins %x/%u, ipc_channels %x, num %u, ap_max %u, total %x, fw %x\n",
	    apm_rd(APM_INITDATA), apm_rd(APM_INITDATA + 4), chans, nch, apmax,
	    apm_rd(APM_INITDATA + 4 * 18), apm_rd(APM_INITDATA + 4 * 19));
	if (apmax == 0 || apmax > 16 || nch > 32 || chans == 0 || chans + apmax * ACPM_CH_WORDS * 4 > APM_SRAM_SIZE) {
		printf("ACPM the table does not look right: nothing sent\n");
		return;
	}
	for (i = 0; i < apmax; i++) {
		uint32_t b = chans + i * ACPM_CH_WORDS * 4;
		uint32_t id = apm_rd(b), type = apm_rd(b + 12), poll = apm_rd(b + 68);
		uint32_t len = apm_rd(b + 16 + 36), esize = apm_rd(b + 16 + 40);
		printf("ACPM ch[%u] id %u type %u poll %u len %u elem %u\n", i, id, type, poll, len, esize);
		if (id == 2) {
			q.id = id; q.poll = poll; q.len = len; q.esize = esize;
			q.s_rear = apm_rd(b + 16 + 0); q.s_front = apm_rd(b + 16 + 4); q.s_base = apm_rd(b + 16 + 8);
			q.r_rear = apm_rd(b + 16 + 24); q.r_front = apm_rd(b + 16 + 28); q.r_base = apm_rd(b + 16 + 32);
			found = 1;
		}
	}
	if (!found || q.len < 2 || q.len > 64 || q.esize < 8 || q.esize > 64 || (q.esize & 3) ||
	    q.s_base + q.len * q.esize > APM_SRAM_SIZE || q.r_base + q.len * q.esize > APM_SRAM_SIZE ||
	    q.s_front >= APM_SRAM_SIZE || q.r_front >= APM_SRAM_SIZE) {
		printf("ACPM no sane channel 2: nothing sent\n");
		kprintf("ACPM: no sane channel 2\n");
		return;
	}
	printf("ACPM ch2: send q %x/%x/%x, reply q %x/%x/%x\n", q.s_rear, q.s_front, q.s_base, q.r_rear, q.r_front, q.r_base);
	uint8_t vals[6] = { 0 }, rets[6] = { 0xee, 0xee, 0xee, 0xee, 0xee, 0xee };
	for (i = 0; i < sizeof(regs); i++) {
		if (acpm_read(&q, 40 + i, types[i], regs[i], &vals[i], &rets[i]) == 0) {
			printf("ACPM %s: t%u r%02x = %02x (ret %u)\n", what[i], types[i], regs[i], vals[i], rets[i]);
		} else {
			break;
		}
	}
	printf("ACPM done: only reads were sent\n");
	(void)ml_set_interrupts_enabled(FALSE);
	for (;;) {
		__builtin_arm_wfe();
	}
}
'''
anchor = '\nstatic void\nexynos_wdt_init(void)\n{'
assert s.count(anchor) == 1
s = s.replace(anchor, probe + anchor, 1)
call_anchor = '''	PE_parse_boot_argn("wdt_secs", &exynos_wdt_secs, sizeof(exynos_wdt_secs));'''
s = s.replace(call_anchor, '\ta40_acpm_probe();\n' + call_anchor, 1)
open(p, 'w').write(s)
print('acpm probe added to', p)

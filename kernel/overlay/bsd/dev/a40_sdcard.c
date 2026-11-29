/*
 * The Galaxy A40's microSD card as a block device, read only: /dev/sdcard0 and /dev/rsdcard0.
 *
 * The slot (Samsung's A40 kernel: exynos7885.dts dwmmc_2, exynos7904-a40_common.dtsi &dwmmc_2) is a
 * Synopsys DesignWare MSHC at 0x13550000, the eMMC's IP (VERID 0x270a, a 64-bit FIFO at +0x200). After
 * S-Boot its clocks are on and its pins set (gpf4, function 2), but the card's two supplies are off:
 * S2MPU08 LDO35 (vmmc) and LDO2 (vqmmc), which only ACPM can switch (bsd/dev/exynos_acpm.c). So this
 * switches both on at 3.0 V (0xF0: enable bits 7:6, 1.8 V + 48 x 25 mV), reading each back, and brings
 * the card up from the controller's reset state:
 *
 *   CMD0, CMD8 (0x1AA: a 2.0 card with power), ACMD41 until ready (SDHC/SDXC: block addresses), CMD2,
 *   CMD3 (its address), CMD9 (capacity), CMD7, ACMD6 (4-bit bus); then the fastest clock divider at
 *   which sector 0 and the first partition's first sector read back as they did at the slowest.
 *
 * Reads are CMD17/CMD18 with the controller's automatic CMD12, the FIFO drained by polling (no DMA, no
 * interrupt): simple, and enough for a disk APFS reads through its own cache. The card is never written:
 * no write command exists here, and a write request fails with EROFS.
 *
 * All checked on the phone on 2026-11-29 in a test kernel (tools/a40/sdpower.py: CMD8 0x1AA, SDHC,
 * "SD128", sector 0 as Linux reads it). Only on the A40 (/chosen/darwin-board); boot-arg sdcard=0 leaves
 * the card and the PMIC alone. sdcard_test=1: at start, the partition table, the first partition's
 * first sector and a timed 32 MB read.
 */

#include <kern/clock.h>
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <pexpert/device_tree.h>
#include <sys/buf.h>
#include <sys/conf.h>
#include <sys/disk.h>
#include <sys/errno.h>
#include <sys/systm.h>
#include <sys/a40_sdcard.h>
#include <sys/exynos_acpm.h>
#include <vm/vm_kern.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);

#define SD_PA                   0x13550000UL
#define SD_SECTOR               512
#define SD_MAX_XFER             (128 * SD_SECTOR)       /* one CMD18 */

#define PMIC_L2CTRL1            0x2d    /* LDO2, vqmmc */
#define PMIC_L35CTRL            0x4f    /* LDO35, vmmc */
#define LDO_ON_3V0              0xf0

/* DesignWare MSHC (drivers/mmc/host/dw_mmc.h; CLKSEL is Exynos', dw_mmc-exynos.h) */
#define R_CTRL          0x000
#define R_PWREN         0x004
#define R_CLKDIV        0x008
#define R_CLKSRC        0x00c
#define R_CLKENA        0x010
#define R_TMOUT         0x014
#define R_CTYPE         0x018
#define R_BLKSIZ        0x01c
#define R_BYTCNT        0x020
#define R_INTMASK       0x024
#define R_CMDARG        0x028
#define R_CMD           0x02c
#define R_RESP0         0x030
#define R_RESP1         0x034
#define R_RESP2         0x038
#define R_RESP3         0x03c
#define R_RINTSTS       0x044
#define R_STATUS        0x048
#define R_FIFOTH        0x04c
#define R_VERID         0x06c
#define R_HCON          0x070
#define R_CLKSEL        0x0a8
#define R_FIFO          0x200

#define C_START         (1u << 31)
#define C_HOLD          (1u << 29)
#define C_UPD_CLK       (1u << 21)
#define C_INIT          (1u << 15)
#define C_PRV_WAIT      (1u << 13)
#define C_AUTO_STOP     (1u << 12)
#define C_DAT_EXP       (1u << 9)
#define C_RESP_CRC      (1u << 8)
#define C_RESP_LONG     (1u << 7)
#define C_RESP_EXP      (1u << 6)
#define R1              (C_RESP_EXP | C_RESP_CRC | C_PRV_WAIT)

#define I_CD            (1u << 2)
#define I_DTO           (1u << 3)
#define I_RXDR          (1u << 5)
#define I_RTO           (1u << 8)
#define I_ACD           (1u << 14)
#define I_ERR           ((1u << 1) | (1u << 6) | (1u << 7) | (1u << 8) | (1u << 9) | (1u << 10) | \
	                 (1u << 11) | (1u << 12) | (1u << 13) | (1u << 15))
#define ST_BUSY         (1u << 9)

static LCK_GRP_DECLARE(sd_lck_grp, "a40-sdcard");
static LCK_MTX_DECLARE(sd_lock, &sd_lck_grp);

static vm_offset_t sd;
static bool sd_ready, sd_hc;
static uint32_t sd_rca, sd_div;
static uint64_t sd_sectors;
static int sd_bmajor = -1, sd_cmajor = -1;
static uint64_t sd_reads, sd_errors;

static uint32_t rd(uint32_t o) { return *(volatile uint32_t *)(sd + o); }
static void wr(uint32_t o, uint32_t v) { *(volatile uint32_t *)(sd + o) = v; }

static uint64_t
deadline(uint32_t ms)
{
	uint64_t t;

	nanoseconds_to_absolutetime((uint64_t)ms * NSEC_PER_MSEC, &t);
	return mach_absolute_time() + t;
}

static int
wait_reg(uint32_t reg, uint32_t mask, uint32_t want, uint32_t ms)
{
	uint64_t end = deadline(ms);

	while ((rd(reg) & mask) != want) {
		if (mach_absolute_time() > end) {
			return ETIMEDOUT;
		}
	}
	return 0;
}

static int
clock_update(void)
{
	wr(R_CMDARG, 0);
	wr(R_CMD, C_START | C_UPD_CLK | C_PRV_WAIT | C_HOLD);
	return wait_reg(R_CMD, C_START, 0, 100);
}

static int
set_clock(uint32_t div)
{
	wr(R_CLKENA, 0);
	if (clock_update()) {
		return ETIMEDOUT;
	}
	wr(R_CLKDIV, div);
	wr(R_CLKSRC, 0);
	if (clock_update()) {
		return ETIMEDOUT;
	}
	wr(R_CLKENA, 1);
	return clock_update();
}

/* a command without data; 0 when it was answered (or needs no answer) without an error */
static int
cmd(uint32_t idx, uint32_t arg, uint32_t flags, uint32_t *rint_out)
{
	uint64_t end = deadline(500);
	uint32_t r;

	wr(R_RINTSTS, 0xffffffffu);
	wr(R_CMDARG, arg);
	wr(R_CMD, C_START | C_HOLD | flags | (idx & 0x3f));
	if (wait_reg(R_CMD, C_START, 0, 100)) {
		return ETIMEDOUT;
	}
	for (;;) {
		r = rd(R_RINTSTS);
		if (r & (I_CD | I_RTO)) {
			break;
		}
		if (mach_absolute_time() > end) {
			return ETIMEDOUT;
		}
	}
	if (rint_out) {
		*rint_out = r;
	}
	if (r & I_RTO) {
		return ETIMEDOUT;
	}
	if (r & I_ERR) {
		return EIO;
	}
	return 0;
}

static int
acmd(uint32_t idx, uint32_t arg, uint32_t flags)
{
	int err = cmd(55, sd_rca << 16, R1, NULL);

	return err ? err : cmd(idx, arg, flags, NULL);
}

static void
fifo_reset(void)
{
	wr(R_CTRL, rd(R_CTRL) | 2);
	(void)wait_reg(R_CTRL, 2, 0, 50);
}

/* count sectors from lba into buf (8-byte aligned), one CMD17 or CMD18; lock held */
static int
read_blocks(uint64_t lba, uint8_t *buf, uint32_t count)
{
	uint32_t words = count * (SD_SECTOR / 8), got = 0, r = 0;
	uint64_t end;
	int err = 0;

	if (wait_reg(R_STATUS, ST_BUSY, 0, 500)) {
		return EBUSY;
	}
	fifo_reset();
	wr(R_BLKSIZ, SD_SECTOR);
	wr(R_BYTCNT, count * SD_SECTOR);
	wr(R_RINTSTS, 0xffffffffu);
	wr(R_CMDARG, (uint32_t)(sd_hc ? lba : lba * SD_SECTOR));
	wr(R_CMD, C_START | C_HOLD | C_PRV_WAIT | C_DAT_EXP | C_RESP_CRC | C_RESP_EXP |
	    (count > 1 ? (C_AUTO_STOP | 18) : 17));
	end = deadline(1000 + count * 10);
	for (;;) {
		uint32_t n;

		r = rd(R_RINTSTS);
		if (r & I_ERR) {
			err = EIO;
			break;
		}
		n = (rd(R_STATUS) >> 17) & 0x1fff;
		while (n-- && got < words) {
			/* FORCE_32BIT_SFR_RW: a 64-bit FIFO unit as two 32-bit reads */
			((uint32_t *)(void *)buf)[2 * got] = rd(R_FIFO);
			((uint32_t *)(void *)buf)[2 * got + 1] = rd(R_FIFO + 4);
			got++;
		}
		if (r & I_RXDR) {
			wr(R_RINTSTS, I_RXDR);
		}
		if (got == words && (r & I_DTO) && (count == 1 || (r & I_ACD) || !(rd(R_STATUS) & ST_BUSY))) {
			break;
		}
		if (mach_absolute_time() > end) {
			err = ETIMEDOUT;
			break;
		}
	}
	wr(R_RINTSTS, 0xffffffffu);
	if (err) {
		fifo_reset();
		if (count > 1) {
			(void)cmd(12, 0, R1, NULL);     /* a multi-block read left open */
		}
	}
	return err;
}

static int
sd_read(uint64_t lba, uint8_t *buf, uint32_t count)
{
	int err;

	lck_mtx_lock(&sd_lock);
	err = read_blocks(lba, buf, count);
	if (err) {
		sd_errors++;
		err = read_blocks(lba, buf, count);     /* once more */
	}
	if (!err) {
		sd_reads++;
	}
	lck_mtx_unlock(&sd_lock);
	return err;
}

/* ---- the block device ---- */

bool
a40_sdcard_dev(dev_t dev)
{
	return sd_ready && (major(dev) == sd_bmajor || major(dev) == sd_cmajor);
}

static int
sd_dev_open(dev_t dev, int flags, __unused int devtype, __unused proc_t p)
{
	if (!sd_ready || minor(dev) != 0) {
		return ENXIO;
	}
	return (flags & FWRITE) ? EROFS : 0;
}

static int
sd_dev_close(__unused dev_t dev, __unused int flags, __unused int devtype, __unused proc_t p)
{
	return 0;
}

static void
sd_dev_strategy(buf_t bp)
{
	uint64_t lba;
	size_t len, done = 0;
	uint8_t *dst;
	int error = 0;

	if (!(buf_flags(bp) & B_READ)) {
		buf_seterror(bp, EROFS);
		buf_biodone(bp);
		return;
	}
	lba = (uint64_t)buf_blkno(bp);
	len = buf_count(bp);
	if (lba >= sd_sectors || (len % SD_SECTOR) != 0) {
		buf_seterror(bp, lba == sd_sectors ? 0 : EINVAL);
		buf_setresid(bp, buf_count(bp));
		buf_biodone(bp);
		return;
	}
	if (lba + len / SD_SECTOR > sd_sectors) {
		len = (size_t)((sd_sectors - lba) * SD_SECTOR);
	}
	dst = (uint8_t *)buf_dataptr(bp);
	while (done < len && error == 0) {
		size_t chunk = len - done > SD_MAX_XFER ? SD_MAX_XFER : len - done;

		error = sd_read(lba + done / SD_SECTOR, dst + done, (uint32_t)(chunk / SD_SECTOR));
		if (!error) {
			done += chunk;
		}
	}
	buf_setresid(bp, (uint32_t)(buf_count(bp) - done));
	if (error) {
		buf_seterror(bp, error);
	}
	buf_biodone(bp);
}

static int
sd_dev_ioctl(__unused dev_t dev, u_long c, caddr_t data, __unused int fflag, __unused proc_t p)
{
	switch (c) {
	case DKIOCGETBLOCKSIZE:
		*(uint32_t *)data = SD_SECTOR;
		return 0;
	case DKIOCSETBLOCKSIZE:
		return *(uint32_t *)data == SD_SECTOR ? 0 : EINVAL;
	case DKIOCGETBLOCKCOUNT:
		*(uint64_t *)data = sd_sectors;
		return 0;
	case DKIOCISWRITABLE:
		*(uint32_t *)data = 0;
		return 0;
	case DKIOCGETMAXBLOCKCOUNTREAD:
		*(uint64_t *)data = SD_MAX_XFER / SD_SECTOR;
		return 0;
	default:
		return ENOTTY;
	}
}

static int
sd_dev_size(__unused dev_t dev)
{
	return sd_ready ? SD_SECTOR : -1;
}

static int
sd_dev_read(dev_t dev, struct uio *uio, __unused int ioflag)
{
	return physio(sd_dev_strategy, NULL, dev, B_READ, (u_int (*)(buf_t))sd_dev_size, uio, SD_SECTOR);
}

static const struct bdevsw sd_bdevsw = {
	.d_open     = sd_dev_open,
	.d_close    = sd_dev_close,
	.d_strategy = sd_dev_strategy,
	.d_ioctl    = sd_dev_ioctl,
	.d_dump     = eno_dump,
	.d_psize    = sd_dev_size,
	.d_type     = D_DISK,
};

static const struct cdevsw sd_cdevsw = {
	.d_open       = sd_dev_open,
	.d_close      = sd_dev_close,
	.d_read       = sd_dev_read,
	.d_write      = eno_rdwrt,
	.d_ioctl      = sd_dev_ioctl,
	.d_stop       = eno_stop,
	.d_reset      = eno_reset,
	.d_ttys       = NULL,
	.d_select     = eno_select,
	.d_mmap       = eno_mmap,
	.d_strategy   = eno_strat,
	.d_reserved_1 = eno_getc,
	.d_reserved_2 = eno_putc,
	.d_type       = D_DISK,
};

/* ---- bringing the card up ---- */

static bool
board_is_a40(void)
{
	DTEntry chosen;
	const void *value;
	unsigned int size;

	return SecureDTLookupEntry(NULL, "/chosen", &chosen) == kSuccess &&
	       SecureDTGetProperty(chosen, "darwin-board", &value, &size) == kSuccess &&
	       size == sizeof("a40") && memcmp(value, "a40", sizeof("a40")) == 0;
}

static int
ldo_on(uint8_t reg, const char *what)
{
	uint8_t before = 0, after = 0;
	int err = exynos_acpm_pmic_read(ACPM_PMIC_PMIC, reg, &before);

	if (!err && before != LDO_ON_3V0) {
		err = exynos_acpm_pmic_write(ACPM_PMIC_PMIC, reg, LDO_ON_3V0);
	}
	if (!err) {
		err = exynos_acpm_pmic_read(ACPM_PMIC_PMIC, reg, &after);
	}
	if (err || after != LDO_ON_3V0) {
		printf("sdcard: %s (PMIC %#x): %#x -> %#x, error %d: card left off\n", what, reg, before, after, err);
		return err ? err : EIO;
	}
	return 0;
}

static int
card_up(char *name, size_t namelen)
{
	uint32_t rint = 0, ocr = 0, cid[4], csd[4], csize;
	uint64_t end;
	int i;

	wr(R_PWREN, 1);
	delay(50000);
	wr(R_CTRL, 7);                          /* controller, FIFO and DMA reset */
	if (wait_reg(R_CTRL, 7, 0, 100)) {
		return ETIMEDOUT;
	}
	wr(R_INTMASK, 0);
	wr(R_RINTSTS, 0xffffffffu);
	wr(R_TMOUT, 0xffffff40u);
	wr(R_CTYPE, 0);
	wr(R_FIFOTH, 0x201f0020u);              /* fifo-depth 0x40 */
	wr(R_CLKSEL, 0x03020000u);              /* dw-mshc-sdr-timing <3 0 2 0> */
	sd_div = 0xff;
	if (set_clock(sd_div)) {
		return ETIMEDOUT;
	}
	delay(10000);
	(void)cmd(0, 0, C_INIT, NULL);
	if (cmd(8, 0x1aa, R1, &rint) || (rd(R_RESP0) & 0xfff) != 0x1aa) {
		printf("sdcard: no answer to CMD8 (rint %#x): no card, or not powered\n", rint);
		return ENXIO;
	}
	sd_rca = 0;
	end = deadline(1500);
	for (i = 0; mach_absolute_time() < end; i++) {
		if (acmd(41, 0x40ff8000u, C_RESP_EXP | C_PRV_WAIT)) {
			return ETIMEDOUT;
		}
		ocr = rd(R_RESP0);
		if (ocr & 0x80000000u) {
			break;
		}
		delay(10000);
	}
	if (!(ocr & 0x80000000u)) {
		printf("sdcard: the card did not come ready (OCR %#x)\n", ocr);
		return ETIMEDOUT;
	}
	sd_hc = (ocr & 0x40000000u) != 0;
	if (cmd(2, 0, C_RESP_EXP | C_RESP_LONG | C_RESP_CRC | C_PRV_WAIT, NULL)) {
		return EIO;
	}
	cid[0] = rd(R_RESP3); cid[1] = rd(R_RESP2); cid[2] = rd(R_RESP1); cid[3] = rd(R_RESP0);
	snprintf(name, namelen, "maker %02x %c%c%c%c%c", cid[0] >> 24, (char)(cid[0] & 0xff), (char)(cid[1] >> 24),
	    (char)(cid[1] >> 16), (char)(cid[1] >> 8), (char)cid[1]);
	if (cmd(3, 0, R1, NULL)) {
		return EIO;
	}
	sd_rca = rd(R_RESP0) >> 16;
	if (cmd(9, sd_rca << 16, C_RESP_EXP | C_RESP_LONG | C_PRV_WAIT, NULL)) {
		return EIO;
	}
	csd[0] = rd(R_RESP3); csd[1] = rd(R_RESP2); csd[2] = rd(R_RESP1); csd[3] = rd(R_RESP0);
	if ((csd[0] >> 30) != 1) {
		printf("sdcard: CSD version %u: only SDHC/SDXC (CSD 2.0) is read here\n", (csd[0] >> 30) + 1);
		return ENOTSUP;
	}
	csize = ((csd[1] & 0x3f) << 16) | (csd[2] >> 16);
	sd_sectors = ((uint64_t)csize + 1) * 1024;
	if (cmd(7, sd_rca << 16, R1, NULL)) {
		return EIO;
	}
	(void)wait_reg(R_STATUS, ST_BUSY, 0, 500);
	if (acmd(6, 2, R1) == 0) {               /* 4-bit bus */
		wr(R_CTYPE, 1);
	} else {
		printf("sdcard: ACMD6 refused: staying on a 1-bit bus\n");
	}
	return 0;
}

/* the fastest divider at which sector 0 and the first partition's first sector read as at the slowest */
static void
pick_clock(void)
{
	static const uint32_t divs[] = { 8, 4, 2 };
	uint8_t *ref, *got;
	uint32_t part, d;
	vm_offset_t mem;

	if (kmem_alloc(kernel_map, &mem, 4 * SD_SECTOR, KMA_KOBJECT | KMA_ZERO | KMA_DATA,
	    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		return;
	}
	ref = (uint8_t *)mem;
	got = ref + 2 * SD_SECTOR;
	if (read_blocks(0, ref, 1)) {
		goto out;
	}
	part = ref[454] | ref[455] << 8 | ref[456] << 16 | (uint32_t)ref[457] << 24;
	if (part == 0 || part >= sd_sectors || read_blocks(part, ref + SD_SECTOR, 1)) {
		part = 0;
		memcpy(ref + SD_SECTOR, ref, SD_SECTOR);
	}
	for (d = 0; d < sizeof(divs) / sizeof(divs[0]); d++) {
		if (set_clock(divs[d]) || read_blocks(0, got, 1) || read_blocks(part, got + SD_SECTOR, 1) ||
		    memcmp(ref, got, 2 * SD_SECTOR) != 0) {
			printf("sdcard: divider %u does not read right: keeping %u\n", divs[d], sd_div);
			(void)set_clock(sd_div);
			break;
		}
		sd_div = divs[d];
	}
out:
	kmem_free(kernel_map, mem, 4 * SD_SECTOR);
}

static void
self_test(void)
{
	uint8_t *b;
	vm_offset_t mem;
	uint32_t part, i, n = (32u << 20) / SD_MAX_XFER;
	uint64_t t0, t1, ns;

	if (kmem_alloc(kernel_map, &mem, SD_MAX_XFER, KMA_KOBJECT | KMA_ZERO | KMA_DATA,
	    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		return;
	}
	b = (uint8_t *)mem;
	if (sd_read(0, b, 1) == 0) {
		part = b[454] | b[455] << 8 | b[456] << 16 | (uint32_t)b[457] << 24;
		printf("sdcard test: sector 0 %02x%02x, partition 1 type %02x from %u, %u MB\n", b[510], b[511], b[450],
		    part, (b[458] | b[459] << 8 | b[460] << 16 | (uint32_t)b[461] << 24) / 2048);
		if (part && sd_read(part, b, 1) == 0) {
			printf("sdcard test: its first sector: OEM \"%.8s\", type \"%.8s\", %02x%02x\n", (const char *)b + 3,
			    (const char *)b + 82, b[510], b[511]);
		}
	}
	t0 = mach_absolute_time();
	for (i = 0; i < n; i++) {
		if (sd_read(65536 + (uint64_t)i * (SD_MAX_XFER / SD_SECTOR), b, SD_MAX_XFER / SD_SECTOR)) {
			printf("sdcard test: read %u of %u failed\n", i, n);
			break;
		}
	}
	t1 = mach_absolute_time();
	absolutetime_to_nanoseconds(t1 - t0, &ns);
	printf("sdcard test: %u x %u KB in %llu ms: %llu KB/s; %llu reads, %llu retried\n", i, SD_MAX_XFER / 1024,
	    ns / 1000000, ns ? (uint64_t)i * (SD_MAX_XFER / 1024) * 1000000000ULL / ns : 0, sd_reads, sd_errors);
	kmem_free(kernel_map, mem, SD_MAX_XFER);
}

void
a40_sdcard_init(void)
{
	uint32_t on = 1, test = 0;
	char name[32] = "";
	int err;

	if (!board_is_a40()) {
		return;
	}
	PE_parse_boot_argn("sdcard", &on, sizeof(on));
	PE_parse_boot_argn("sdcard_test", &test, sizeof(test));
	if (!on) {
		printf("sdcard: off (boot-arg sdcard=0)\n");
		return;
	}
	if (ldo_on(PMIC_L2CTRL1, "LDO2 vqmmc") || ldo_on(PMIC_L35CTRL, "LDO35 vmmc")) {
		return;
	}
	delay(50000);
	sd = ml_io_map(SD_PA, PAGE_SIZE);
	if ((rd(R_VERID) & 0xffff) != 0x270a || ((rd(R_HCON) >> 7) & 7) != 2) {
		printf("sdcard: not the host this driver knows (VERID %#x, HCON %#x)\n", rd(R_VERID), rd(R_HCON));
		return;
	}
	lck_mtx_lock(&sd_lock);
	err = card_up(name, sizeof(name));
	if (!err) {
		pick_clock();
	}
	lck_mtx_unlock(&sd_lock);
	if (err) {
		printf("sdcard: no card (error %d)\n", err);
		return;
	}
	sd_bmajor = bdevsw_add(-1, &sd_bdevsw);
	sd_cmajor = sd_bmajor < 0 ? -1 : cdevsw_add_with_bdev(-1, &sd_cdevsw, sd_bmajor);
	if (sd_cmajor < 0 ||
	    devfs_make_node(makedev(sd_bmajor, 0), DEVFS_BLOCK, UID_ROOT, GID_OPERATOR, 0600, "sdcard0") == NULL ||
	    devfs_make_node(makedev(sd_cmajor, 0), DEVFS_CHAR, UID_ROOT, GID_OPERATOR, 0600, "rsdcard0") == NULL) {
		printf("sdcard: device nodes failed\n");
		return;
	}
	sd_ready = true;
	printf("sdcard: /dev/sdcard0, %s, %llu MB, %s, %d-bit, clock divider %u; read only\n", name,
	    sd_sectors / 2048, sd_hc ? "SDHC/SDXC" : "SDSC", rd(R_CTYPE) & 1 ? 4 : 1, sd_div);
	if (test) {
		self_test();
	}
}

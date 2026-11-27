#!/usr/bin/env python3
"""Throwaway (tree only, never exported): bring up the A40's microSD slot (dwmmc2) from its reset state and
read sector 0. Only commands that do not write to the card: CMD0, CMD8, CMD55/ACMD41, CMD2, CMD3, CMD9,
CMD7, CMD17. 1-bit bus, the slowest clock. Every wait has a time limit; each step says how it went."""
import sys
p = sys.argv[1]
s = open(p).read()
if 'a40_sd_probe' in s:
    print('already in'); sys.exit(0)

probe = r'''
/* ---- THROWAWAY: SD bring-up and a read of sector 0 on the A40's microSD slot (dwmmc2), test builds only ---- */
#define SD_CTRL 0x000
#define SD_PWREN 0x004
#define SD_CLKDIV 0x008
#define SD_CLKSRC 0x00c
#define SD_CLKENA 0x010
#define SD_TMOUT 0x014
#define SD_CTYPE 0x018
#define SD_BLKSIZ 0x01c
#define SD_BYTCNT 0x020
#define SD_INTMASK 0x024
#define SD_CMDARG 0x028
#define SD_CMD 0x02c
#define SD_RESP0 0x030
#define SD_RESP1 0x034
#define SD_RESP2 0x038
#define SD_RESP3 0x03c
#define SD_RINTSTS 0x044
#define SD_STATUS 0x048
#define SD_FIFOTH 0x04c
#define SD_CLKSEL 0x0a8
#define SD_FIFO 0x200
#define C_START (1u << 31)
#define C_HOLD (1u << 29)
#define C_UPD_CLK (1u << 21)
#define C_INIT (1u << 15)
#define C_PRV_WAIT (1u << 13)
#define C_DAT_EXP (1u << 9)
#define C_RESP_CRC (1u << 8)
#define C_RESP_LONG (1u << 7)
#define C_RESP_EXP (1u << 6)
#define I_RTO (1u << 8)
#define I_CD (1u << 2)
#define I_DTO (1u << 3)
#define I_RXDR (1u << 5)
#define I_ERR ((1u << 1) | (1u << 6) | (1u << 7) | (1u << 8) | (1u << 9) | (1u << 10) | (1u << 11) | (1u << 12) | (1u << 13) | (1u << 15))

static vm_offset_t sdb;
static uint32_t sd_rd(uint32_t o) { return *(volatile uint32_t *)(sdb + o); }
static void sd_wr(uint32_t o, uint32_t v) { *(volatile uint32_t *)(sdb + o) = v; }

static uint64_t
sd_deadline(uint32_t ms)
{
	uint64_t t;
	nanoseconds_to_absolutetime((uint64_t)ms * NSEC_PER_MSEC, &t);
	return mach_absolute_time() + t;
}

/* wait for (reg & mask) == want; 0 if it came */
static int
sd_wait(uint32_t reg, uint32_t mask, uint32_t want, uint32_t ms)
{
	uint64_t end = sd_deadline(ms);
	while ((sd_rd(reg) & mask) != want) {
		if (mach_absolute_time() > end) {
			return -1;
		}
	}
	return 0;
}

static int
sd_clock_update(void)
{
	sd_wr(SD_CMDARG, 0);
	sd_wr(SD_CMD, C_START | C_UPD_CLK | C_PRV_WAIT | C_HOLD);
	return sd_wait(SD_CMD, C_START, 0, 100);
}

/* one command; flags: C_RESP_EXP etc. Returns RINTSTS (0 on a time-out of the host) */
static uint32_t
sd_cmd(uint32_t idx, uint32_t arg, uint32_t flags)
{
	uint64_t end = sd_deadline(500);
	uint32_t r;

	sd_wr(SD_RINTSTS, 0xffffffffu);
	sd_wr(SD_CMDARG, arg);
	sd_wr(SD_CMD, C_START | C_HOLD | flags | (idx & 0x3f));
	if (sd_wait(SD_CMD, C_START, 0, 100)) {
		printf("SD2 CMD%u: the host did not take it\n", idx);
		return 0;
	}
	for (;;) {
		r = sd_rd(SD_RINTSTS);
		if (r & (I_CD | I_RTO)) {
			return r;
		}
		if (mach_absolute_time() > end) {
			printf("SD2 CMD%u: no command-done in 500 ms (rint %08x)\n", idx, r);
			return r;
		}
	}
}

static void
a40_sd_probe(void)
{
	uint32_t r, ocr = 0, rca, cid[4], csd[4];
	uint8_t blk[512] __attribute__((aligned(8)));
	uint64_t end;
	int i, got = 0;

	sdb = ml_io_map(0x13550000, PAGE_SIZE);
	printf("SD2 verid %08x hcon %08x status %08x\n", sd_rd(0x6c), sd_rd(0x70), sd_rd(SD_STATUS));
	sd_wr(SD_PWREN, 1);
	delay(20000);
	sd_wr(SD_CTRL, 7);                      /* controller, FIFO and DMA reset */
	if (sd_wait(SD_CTRL, 7, 0, 100)) {
		printf("SD2 reset does not finish (ctrl %08x)\n", sd_rd(SD_CTRL));
		return;
	}
	sd_wr(SD_INTMASK, 0);
	sd_wr(SD_RINTSTS, 0xffffffffu);
	sd_wr(SD_TMOUT, 0xffffff40u);
	sd_wr(SD_CTYPE, 0);                     /* 1-bit */
	sd_wr(SD_FIFOTH, 0x201f0020u);          /* the A40's fifo-depth 0x40: rx 31, tx 32, burst 8 */
	sd_wr(SD_CLKSEL, 0x03020000u);          /* dw-mshc-sdr-timing <3 0 2 0>: divider 3, drive 2, sample 0 */
	sd_wr(SD_CLKENA, 0);
	if (sd_clock_update()) {
		printf("SD2 clock update 1 not taken\n");
		return;
	}
	sd_wr(SD_CLKDIV, 0xff);                 /* the slowest: well below 400 kHz whatever the source */
	sd_wr(SD_CLKSRC, 0);
	if (sd_clock_update()) {
		printf("SD2 clock update 2 not taken\n");
		return;
	}
	sd_wr(SD_CLKENA, 1);
	if (sd_clock_update()) {
		printf("SD2 clock update 3 not taken\n");
		return;
	}
	delay(10000);
	printf("SD2 host ready: pwren %08x clkena %08x clksel %08x\n", sd_rd(SD_PWREN), sd_rd(SD_CLKENA), sd_rd(SD_CLKSEL));

	r = sd_cmd(0, 0, C_INIT);
	printf("SD2 CMD0 rint %08x\n", r);
	r = sd_cmd(8, 0x1aa, C_RESP_EXP | C_RESP_CRC | C_PRV_WAIT);
	printf("SD2 CMD8 rint %08x resp %08x  (01aa: the card has power)\n", r, sd_rd(SD_RESP0));
	end = sd_deadline(1500);
	for (i = 0; mach_absolute_time() < end; i++) {
		r = sd_cmd(55, 0, C_RESP_EXP | C_RESP_CRC | C_PRV_WAIT);
		if (r & I_RTO) {
			break;
		}
		r = sd_cmd(41, 0x40ff8000u, C_RESP_EXP | C_PRV_WAIT);
		ocr = sd_rd(SD_RESP0);
		if ((r & I_RTO) || (ocr & 0x80000000u)) {
			break;
		}
		delay(10000);
	}
	printf("SD2 ACMD41 x%d rint %08x ocr %08x (bit 31 ready, 30 SDHC)\n", i, r, ocr);
	if (!(ocr & 0x80000000u)) {
		printf("SD2 the card did not come ready: stopping\n");
		return;
	}
	r = sd_cmd(2, 0, C_RESP_EXP | C_RESP_LONG | C_RESP_CRC | C_PRV_WAIT);
	cid[0] = sd_rd(SD_RESP3); cid[1] = sd_rd(SD_RESP2); cid[2] = sd_rd(SD_RESP1); cid[3] = sd_rd(SD_RESP0);
	printf("SD2 CMD2 CID %08x %08x %08x %08x  maker %02x name %c%c%c%c%c\n", cid[0], cid[1], cid[2], cid[3],
	    cid[0] >> 24, (char)(cid[0] & 0xff), (char)(cid[1] >> 24), (char)(cid[1] >> 16), (char)(cid[1] >> 8), (char)cid[1]);
	r = sd_cmd(3, 0, C_RESP_EXP | C_RESP_CRC | C_PRV_WAIT);
	rca = sd_rd(SD_RESP0) >> 16;
	printf("SD2 CMD3 rint %08x rca %04x\n", r, rca);
	r = sd_cmd(9, rca << 16, C_RESP_EXP | C_RESP_LONG | C_PRV_WAIT);
	csd[0] = sd_rd(SD_RESP3); csd[1] = sd_rd(SD_RESP2); csd[2] = sd_rd(SD_RESP1); csd[3] = sd_rd(SD_RESP0);
	/* CSD v2: C_SIZE = bits 69..48; capacity = (C_SIZE + 1) * 512 KB */
	uint32_t csize = ((csd[1] & 0x3f) << 16) | (csd[2] >> 16);
	printf("SD2 CMD9 CSD v%u, %u MB\n", (csd[0] >> 30) + 1, (csize + 1) / 2);
	r = sd_cmd(7, rca << 16, C_RESP_EXP | C_RESP_CRC | C_PRV_WAIT);
	sd_wait(SD_STATUS, 1u << 9, 0, 200);
	printf("SD2 CMD7 rint %08x status %08x\n", r, sd_rd(SD_STATUS));

	/* CMD17: sector 0, polled, 64-bit FIFO read as two 32-bit words (hcon width 2) */
	sd_wr(SD_CTRL, sd_rd(SD_CTRL) | 2);
	sd_wait(SD_CTRL, 2, 0, 50);
	sd_wr(SD_BLKSIZ, 512);
	sd_wr(SD_BYTCNT, 512);
	sd_wr(SD_RINTSTS, 0xffffffffu);
	sd_wr(SD_CMDARG, 0);
	sd_wr(SD_CMD, C_START | C_HOLD | C_PRV_WAIT | C_DAT_EXP | C_RESP_CRC | C_RESP_EXP | 17);
	end = sd_deadline(1000);
	for (;;) {
		r = sd_rd(SD_RINTSTS);
		if (r & I_ERR) {
			printf("SD2 CMD17 error rint %08x status %08x\n", r, sd_rd(SD_STATUS));
			return;
		}
		uint32_t count = (sd_rd(SD_STATUS) >> 17) & 0x1fff;
		while (count-- && got < 64) {
			((uint32_t *)blk)[2 * got] = sd_rd(SD_FIFO);
			((uint32_t *)blk)[2 * got + 1] = sd_rd(SD_FIFO + 4);
			got++;
		}
		if (r & I_RXDR) {
			sd_wr(SD_RINTSTS, I_RXDR);
		}
		if (got == 64 && (r & I_DTO)) {
			break;
		}
		if (mach_absolute_time() > end) {
			printf("SD2 CMD17 no data (%d of 64, rint %08x)\n", got, r);
			return;
		}
	}
	printf("SD2 sector 0: signature %02x%02x\n", blk[510], blk[511]);
	for (i = 0; i < 4; i++) {
		const uint8_t *e = blk + 446 + 16 * i;
		uint32_t start = e[8] | e[9] << 8 | e[10] << 16 | (uint32_t)e[11] << 24;
		uint32_t len = e[12] | e[13] << 8 | e[14] << 16 | (uint32_t)e[15] << 24;
		if (e[4]) {
			printf("SD2 partition %d: type %02x, from sector %u, %u MB\n", i + 1, e[4], start, len / 2048);
		}
	}
	printf("SD2 done: nothing was written to the card\n");
}
'''
anchor = '\nstatic void\nexynos_wdt_init(void)\n{'
assert s.count(anchor) == 1
s = s.replace(anchor, probe + anchor, 1)
call_anchor = '''	PE_parse_boot_argn("wdt_secs", &exynos_wdt_secs, sizeof(exynos_wdt_secs));'''
s = s.replace(call_anchor, '\ta40_sd_probe();\n' + call_anchor, 1)
open(p, 'w').write(s)
print('probe 2 added to', p)

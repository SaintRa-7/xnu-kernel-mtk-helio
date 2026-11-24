/*
 * The eMMC behind a Synopsys DesignWare MSHC (Samsung's dw_mmc-exynos), read the way S-Boot left it:
 * its clocks, pads, bus width and timing stay as they are; this only sends CMD17 (READ_SINGLE_BLOCK)
 * and drains the FIFO by polling. It never sends a command that writes, never resets the card, and
 * puts back the control and interrupt-mask registers it changes. Every wait has a time limit.
 *
 * Register map and FIFO rules from the A40's own kernel (drivers/mmc/host/dw_mmc.h, dw_mmc-exynos.h:
 * CONFIG_MMC_DW_64BIT_DESC and CONFIG_MMC_DW_FORCE_32BIT_SFR_RW are set in exynos7885-a40_defconfig)
 * and from the a5xelte port's read-only probe (kingdotlol/hackios-xnu-kernel 0104), which follows the
 * same downstream driver on an Exynos 7580.
 *
 * sboot.c includes this after its cntpct()/TICKS_PER_MS: needs those, and nothing else.
 */
#ifndef SBOOT_DWMMC_H
#define SBOOT_DWMMC_H

#include <stdint.h>

#define MMC_CTRL            0x000
#define MMC_PWREN           0x004
#define MMC_CLKENA          0x010
#define MMC_TMOUT           0x014
#define MMC_BLKSIZ          0x01c
#define MMC_BYTCNT          0x020
#define MMC_INTMASK         0x024
#define MMC_CMDARG          0x028
#define MMC_CMD             0x02c
#define MMC_RINTSTS         0x044
#define MMC_STATUS          0x048
#define MMC_VERID           0x06c
#define MMC_HCON            0x070
#define MMC_CLKSEL          0x0a8       /* Exynos, with the 64-bit IDMAC registers before it */

#define CTRL_FIFO_RESET     (1u << 1)
#define CTRL_INT_ENABLE     (1u << 4)
#define CTRL_DMA_ENABLE     (1u << 5)
#define CTRL_USE_IDMAC      (1u << 25)
#define CMD_START           (1u << 31)
#define CMD_USE_HOLD_REG    (1u << 29)
#define CMD_PRV_DAT_WAIT    (1u << 13)
#define CMD_DAT_EXP         (1u << 9)
#define CMD_RESP_CRC        (1u << 8)
#define CMD_RESP_EXP        (1u << 6)
#define INT_CMD_DONE        (1u << 2)
#define INT_DATA_OVER       (1u << 3)
#define INT_RXDR            (1u << 5)
/* response error, response CRC, data CRC, response timeout, data read timeout, host timeout, FIFO
 * under/overrun, hardware locked, start bit error, end bit error */
#define INT_ERRORS          ((1u << 1) | (1u << 6) | (1u << 7) | (1u << 8) | (1u << 9) | (1u << 10) | \
                             (1u << 11) | (1u << 12) | (1u << 13) | (1u << 15))
#define STATUS_DATA_BUSY    (1u << 9)

struct mmc {
	uint64_t base;
	uint32_t ver, hcon, clksel;
	uint32_t fifo;                      /* the data register's offset */
	uint32_t unit;                      /* the FIFO's width in bytes: 2, 4 or 8 */
	const char *what;                   /* why the last call failed */
	uint32_t rint, status;              /* ... and what the host said then */
	uint32_t reads;
};

static inline uint32_t mmc_rd(const struct mmc *m, uint32_t off) { return *(volatile uint32_t *)(m->base + off); }
static inline void mmc_wr(const struct mmc *m, uint32_t off, uint32_t v) { *(volatile uint32_t *)(m->base + off) = v; }

/* Is there a host, powered and clocked, that we can read? 0 if so. (unused in the QEMU build, which reads a RAM disk) */
static __attribute__((unused)) int mmc_open(struct mmc *m, uint64_t base)
{
	m->base = base;
	m->reads = 0;
	m->ver = mmc_rd(m, MMC_VERID) & 0xffffu;
	m->hcon = mmc_rd(m, MMC_HCON);
	m->clksel = mmc_rd(m, MMC_CLKSEL);
	uint32_t width = (m->hcon >> 7) & 7u;
	if (m->ver == 0 || m->ver == 0xffff) {
		m->what = "no DesignWare host there (VERID)";
		return -1;
	}
	if (width > 2) {
		m->what = "a FIFO width it does not say";
		return -1;
	}
	if (!(mmc_rd(m, MMC_PWREN) & 1u) || !(mmc_rd(m, MMC_CLKENA) & 1u)) {
		m->what = "the card is not powered or not clocked";
		return -1;
	}
	m->unit = 2u << width;
	m->fifo = m->ver < 0x240a ? 0x100 : 0x200;
	m->what = "ok";
	return 0;
}

static int mmc_wait(const struct mmc *m, uint32_t off, uint32_t mask, uint32_t want, uint64_t ms)
{
	uint64_t end = cntpct() + ms * TICKS_PER_MS;
	while ((mmc_rd(m, off) & mask) != want) {
		if (cntpct() > end) {
			return -1;
		}
	}
	return 0;
}

/* One 512-byte block into buf (8-byte aligned). 0 on success; else m->what says why. */
static __attribute__((unused)) int mmc_read_block(void *ctx, uint64_t lba, uint8_t *buf)
{
	struct mmc *m = ctx;
	uint32_t ctrl = mmc_rd(m, MMC_CTRL), mask = mmc_rd(m, MMC_INTMASK);
	uint32_t words = 512 / m->unit, got = 0;
	int err = 0;

	if (lba > 0xffffffffu) {
		m->what = "a block beyond 2 TB";
		return -1;
	}
	if (mmc_wait(m, MMC_STATUS, STATUS_DATA_BUSY, 0, 100)) {
		m->what = "the card stays busy";
		return -1;
	}
	/* polled PIO: no interrupts, no DMA, an empty FIFO */
	mmc_wr(m, MMC_INTMASK, 0);
	mmc_wr(m, MMC_CTRL, (ctrl & ~(CTRL_INT_ENABLE | CTRL_DMA_ENABLE | CTRL_USE_IDMAC)) | CTRL_FIFO_RESET);
	if (mmc_wait(m, MMC_CTRL, CTRL_FIFO_RESET, 0, 50)) {
		m->what = "the FIFO reset does not finish";
		err = -1;
		goto out;
	}
	mmc_wr(m, MMC_TMOUT, 0xffffff40u);  /* the longest data timeout, a response timeout of 0x40 */
	mmc_wr(m, MMC_BLKSIZ, 512);
	mmc_wr(m, MMC_BYTCNT, 512);
	mmc_wr(m, MMC_RINTSTS, 0xffffffffu);
	mmc_wr(m, MMC_CMDARG, (uint32_t)lba);   /* a high-capacity card: the block's number */
	uint32_t cmd = CMD_START | CMD_PRV_DAT_WAIT | CMD_DAT_EXP | CMD_RESP_CRC | CMD_RESP_EXP | 17u;
	if ((m->clksel >> 16) & 7u) {       /* dw_mmc-exynos: a drive phase set means the hold register */
		cmd |= CMD_USE_HOLD_REG;
	}
	mmc_wr(m, MMC_CMD, cmd);

	uint64_t end = cntpct() + 200 * TICKS_PER_MS;
	for (;;) {
		uint32_t pending = mmc_rd(m, MMC_RINTSTS);
		if (pending & INT_ERRORS) {
			m->what = "the host reports an error";
			m->rint = pending;
			m->status = mmc_rd(m, MMC_STATUS);
			err = -1;
			goto out;
		}
		uint32_t count = (mmc_rd(m, MMC_STATUS) >> 17) & 0x1fffu;
		while (count-- && got < words) {
			if (m->unit == 8) {         /* FORCE_32BIT_SFR_RW: a 64-bit unit as two 32-bit reads */
				uint32_t lo = mmc_rd(m, m->fifo), hi = mmc_rd(m, m->fifo + 4);
				((uint32_t *)buf)[2 * got] = lo;
				((uint32_t *)buf)[2 * got + 1] = hi;
			} else if (m->unit == 4) {
				((uint32_t *)buf)[got] = mmc_rd(m, m->fifo);
			} else {
				((uint16_t *)buf)[got] = *(volatile uint16_t *)(m->base + m->fifo);
			}
			got++;
		}
		if (pending & INT_RXDR) {
			mmc_wr(m, MMC_RINTSTS, INT_RXDR);
		}
		if (got == words && (pending & INT_DATA_OVER) && (pending & INT_CMD_DONE)) {
			break;
		}
		if (cntpct() > end) {
			m->what = "no data in 200 ms";
			m->rint = pending;
			m->status = mmc_rd(m, MMC_STATUS);
			err = -1;
			goto out;
		}
	}
	m->reads++;
out:
	mmc_wr(m, MMC_RINTSTS, 0xffffffffu);
	if (err) {                          /* nothing of a failed transfer left in the FIFO */
		mmc_wr(m, MMC_CTRL, mmc_rd(m, MMC_CTRL) | CTRL_FIFO_RESET);
		(void)mmc_wait(m, MMC_CTRL, CTRL_FIFO_RESET, 0, 50);
	}
	mmc_wr(m, MMC_CTRL, ctrl & ~CTRL_FIFO_RESET);
	mmc_wr(m, MMC_INTMASK, mask);
	return err;
}

#endif

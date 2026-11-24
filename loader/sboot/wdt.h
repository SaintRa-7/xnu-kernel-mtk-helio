/*
 * The SoC's watchdog, so that an XNU that hangs (or never gets as far as the screen) resets the phone,
 * and S-Boot starts sboot again, which starts Android by default. Without it a hang needs the keys
 * (Volume Down + Power, about 7 s).
 *
 * The A40's, from its kernel (exynos7885.dts: watchdog@10060000, "samsung,exynos8-wdt", OSCCLK
 * 26 MHz, syscon = the PMU at 0x11c80000; drivers/watchdog/s3c2410_wdt.c, drv_data_exynos8):
 *   WTCON +0x0: RSTEN bit 0, INTEN bit 2, the divider bits 3-4 (3 = 128), ENABLE bit 5, the prescaler
 *               bits 8-15 (divides by n + 1)
 *   WTDAT +0x4: the reload value, WTCNT +0x8: the count (16 bits)
 *   the PMU: RST_STAT +0x404, DISABLE_WDT +0x408, MASK_WDT_RESET +0x40c; bit 24 of each is the A53
 *   cluster's watchdog. The reset happens only with bit 24 clear in both of the last two (Linux's
 *   s3c2410wdt_automatic_disable_wdt and s3c2410wdt_mask_wdt_reset, called with false); RST_STAT's
 *   bit 24 says the last reset was this watchdog's.
 *
 * Nothing in XNU feeds it yet, so it resets the phone WDT_XNU_SECONDS after the jump even when XNU runs
 * well: for the first boots that's what we want (the screen is the log, and the phone comes back).
 * 0 leaves it off. The A40's longest is 0xffff * 256 * 128 / 26 MHz = 82 s.
 */
#ifndef SBOOT_WDT_H
#define SBOOT_WDT_H

#if !defined(WDT_BASE) || !defined(PMU_BASE) || !defined(WDT_CLK_HZ)
#error "build.sh gives the watchdog's address, the PMU's and the watchdog's clock"
#endif

#ifndef WDT_XNU_SECONDS
#define WDT_XNU_SECONDS     60u
#endif

#define WTCON               0x0u
#define WTDAT               0x4u
#define WTCNT               0x8u
#define WTCON_RSTEN         (1u << 0)
#define WTCON_INTEN         (1u << 2)
#define WTCON_DIV128        (3u << 3)
#define WTCON_ENABLE        (1u << 5)
#define WTCON_PRESCALE(n)   ((uint32_t)(n) << 8)
#define PMU_RST_STAT        0x404u
#define PMU_WDT_DISABLE     0x408u
#define PMU_WDT_MASK_RESET  0x40cu
#define PMU_WDT_BIT         (1u << 24)

static inline void wr32(uint64_t a, uint32_t v) { *(volatile uint32_t *)a = v; }

/* What S-Boot left, and why the phone last reset: read only, every boot. Returns 1 when the last reset
 * was the watchdog's: then sboot starts Android whatever the key reads, so that a hung XNU can't start
 * XNU again (on the A40 the key read held after the reset test, 2026-11-24, and it looped). */
static int wdt_report(struct con *k)
{
	uint32_t con = rd32(WDT_BASE + WTCON), stat = rd32(PMU_BASE + PMU_RST_STAT);

	puts_(k, "watchdog: WTCON ");
	hex(k, con);
	puts_(k, (con & WTCON_ENABLE) ? " (running)" : " (off)");
	puts_(k, "\nPMU: RST_STAT ");               /* (lines of at most 45 characters: the A40's screen) */
	hex(k, stat);
	puts_(k, "\n  WDT DISABLE ");
	hex(k, rd32(PMU_BASE + PMU_WDT_DISABLE));
	puts_(k, " MASK ");
	hex(k, rd32(PMU_BASE + PMU_WDT_MASK_RESET));
	putc_(k, '\n');
	if (stat & PMU_WDT_BIT) {
		line(k, YELLOW, "The last reset was the watchdog's\n");
		return 1;
	}
	return 0;
}

/* Divider and count for SECONDS, as s3c2410wdt_set_heartbeat works them out: the clock / 128, then a
 * prescaler of up to 256 so that the count fits 16 bits. 0 if it can't be done. */
static uint32_t wdt_wtcon_for(uint32_t seconds, uint32_t *count)
{
	uint64_t freq = (WDT_CLK_HZ + 127) / 128;
	uint64_t n = seconds * freq, divisor = 1;

	if (n >= 0x10000) {
		divisor = (n + 0xfffe) / 0xffff;
		if (divisor > 0x100) {
			return 0;
		}
	}
	*count = (uint32_t)((n + divisor - 1) / divisor);
	return WTCON_ENABLE | WTCON_DIV128 | WTCON_RSTEN | WTCON_PRESCALE(divisor - 1);
}

/* Armed just before the jump: stopped, the count, the PMU's reset let through, then started. */
static void wdt_arm(struct con *k, uint32_t seconds)
{
	uint32_t count = 0, con = wdt_wtcon_for(seconds, &count);

	if (seconds == 0) {
		puts_(k, "watchdog: left off\n");
		return;
	}
	if (con == 0) {
		line(k, RED, "watchdog: that time is too long; left off\n");
		return;
	}
	wr32(WDT_BASE + WTCON, rd32(WDT_BASE + WTCON) & ~(WTCON_ENABLE | WTCON_RSTEN | WTCON_INTEN));
	wr32(WDT_BASE + WTDAT, count);
	wr32(WDT_BASE + WTCNT, count);
	wr32(PMU_BASE + PMU_WDT_DISABLE, rd32(PMU_BASE + PMU_WDT_DISABLE) & ~PMU_WDT_BIT);
	wr32(PMU_BASE + PMU_WDT_MASK_RESET, rd32(PMU_BASE + PMU_WDT_MASK_RESET) & ~PMU_WDT_BIT);
	wr32(WDT_BASE + WTCON, con);

	puts_(k, "watchdog: resets in ");
	dec(k, seconds);
	puts_(k, " s\n  WTCON ");
	hex(k, rd32(WDT_BASE + WTCON));
	puts_(k, ", count ");
	hex(k, count);
	putc_(k, '\n');
}

#ifdef WDT_HANG_TEST
/* The phone test of the reset, built only on purpose (SBOOT_WDT_HANG_S=20 build.sh a40 ...): with Volume
 * Down held, arm the watchdog and hang. It should reset the phone, and the next boot's report should
 * say the last reset was the watchdog's. Never returns. */
static void wdt_hang_test(struct con *k)
{
	line(k, YELLOW, "WATCHDOG TEST: hanging on purpose\n");
	wdt_arm(k, WDT_HANG_TEST);
	uint64_t start = now_ms();
	for (uint32_t next = 0;;) {             /* a line a second: the count going down shows it runs */
		uint32_t s = (uint32_t)((now_ms() - start) / 1000);
		if (s >= next) {
			next = s + 1;
			puts_(k, "  ");
			dec(k, s);
			puts_(k, " s, WTCNT ");
			hex(k, rd32(WDT_BASE + WTCNT));
			putc_(k, '\n');
			prevlog_save(k);            /* what the next boot should find, if the RAM keeps it */
		}
	}
}
#endif

#endif

/*
 * The log of the boot before, kept in RAM across a reset (if the RAM keeps it): the A40 has no other
 * log that survives one (no ramoops, no last_kmsg). Before sboot jumps to XNU (and while the reset
 * test hangs) it copies its own log into the last 512 KB of XNU's memory: the second half of the 1 MB
 * that XNU is told isn't its own (xnu.h XNU_KEPT; the first half is XNU's panic log, "pram"). At the
 * next boot, if the header and the sum are right, sboot shows that log's last lines and clears it.
 *
 * The A40's RAM keeps it across the watchdog's reset (2026-11-24: 2188 bytes, the sum right, the last
 * line the one written just before the reset). Android uses this memory too, so a log is only there
 * right after a reset that came before Android started.
 *
 *   +0x00  "SBOOTPRV"
 *   +0x08  u32 length of the text, u32 its sum (h = h * 31 + byte, from 0)
 *   +0x10  the text
 */
#ifndef SBOOT_PREVLOG_H
#define SBOOT_PREVLOG_H

#define PREVLOG_BASE    (XNU_BASE + XNU_SIZE - 0x80000ULL)
#define PREVLOG_MAGIC   0x565250544f4f4253ULL     /* the bytes "SBOOTPRV", little-endian */
#define PREVLOG_LINES   8                         /* how many of its last lines are shown */

static uint32_t prevlog_sum(uint64_t text, uint32_t n)
{
	uint32_t h = 0;

	for (uint32_t i = 0; i < n; i++) {
		h = h * 31u + rd8(text + i);
	}
	return h;
}

/* Copied now: the header's magic last, so that a reset part-way leaves none. */
static void prevlog_save(const struct con *k)
{
	uint32_t n = k->log_used;
	volatile uint8_t *to = (volatile uint8_t *)(PREVLOG_BASE + 16);

	*(volatile uint64_t *)PREVLOG_BASE = 0;
	for (uint32_t i = 0; i < n; i++) {
		to[i] = (uint8_t)k->log[i];
	}
	*(volatile uint32_t *)(PREVLOG_BASE + 8) = n;
	*(volatile uint32_t *)(PREVLOG_BASE + 12) = prevlog_sum(PREVLOG_BASE + 16, n);
	*(volatile uint64_t *)PREVLOG_BASE = PREVLOG_MAGIC;
}

/* At boot: the boot before's last lines, if its log is there and whole; then it's cleared. */
static void prevlog_show(struct con *k)
{
	if (*(volatile uint64_t *)PREVLOG_BASE != PREVLOG_MAGIC) {
		puts_(k, "no log kept from the boot before\n");
		return;
	}
	uint32_t n = *(volatile uint32_t *)(PREVLOG_BASE + 8);
	uint64_t text = PREVLOG_BASE + 16;
	*(volatile uint64_t *)PREVLOG_BASE = 0;
	if (n > SBOOT_LOG_SIZE || prevlog_sum(text, n) != *(volatile uint32_t *)(PREVLOG_BASE + 12)) {
		line(k, RED, "a log from the boot before, but damaged\n");
		return;
	}
	/* where its last PREVLOG_LINES lines start (a last line without a newline counts too) */
	uint32_t from = n, lines = 0;
	if (from > 0 && rd8(text + from - 1) == '\n') {
		from--;
	}
	while (from > 0) {
		if (rd8(text + from - 1) == '\n' && ++lines == PREVLOG_LINES) {
			break;
		}
		from--;
	}
	k->colour = YELLOW;                       /* (at most 45 characters: the A40's screen) */
	puts_(k, "kept from the boot before: ");
	dec(k, n);
	puts_(k, " bytes\n");
	k->colour = GREY;
	for (uint32_t i = from; i < n; i++) {
		putc_(k, (char)rd8(text + i));
	}
	if (n > 0 && rd8(text + n - 1) != '\n') {
		putc_(k, '\n');
	}
	k->colour = WHITE;
}

#endif

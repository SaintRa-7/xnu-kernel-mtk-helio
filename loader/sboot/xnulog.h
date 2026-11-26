/*
 * XNU's own log, brought back after the watchdog's reset: the A40's RAM keeps its contents across that
 * reset (prevlog.h, 2026-11-24), and the kernel keeps its console in loader_log (osfmk/arm64/
 * loader_return.c: a 256 KB head, then a 1 MB ring; serial=3 is what sends the console there).
 *
 * Just before the jump, the kernel's symbol table (LC_SYMTAB, in the staged payload) gives where
 * loader_log and its three counters are; they're saved in the kept RAM (the half of the kept 1 MB that
 * isn't XNU's, after prevlog's text) as "SBOOTSYM" and four addresses. After the reset, sboot reads the
 * log there without reading the payload again, and shows its last lines.
 *
 * XNU runs with its caches on and the reset doesn't write them back, so what is in RAM is what had left
 * the caches: the counters, written with every character, are the likeliest to be old. So unless the
 * ring has wrapped, the end of the text is found by looking for it (the log's memory was zeroed by
 * sboot before the jump), and the last lines may be missing a little.
 */
#ifndef SBOOT_XNULOG_H
#define SBOOT_XNULOG_H

#define XNULOG_REC          (PREVLOG_BASE + 0x40000ULL)
#define XNULOG_MAGIC        0x4d5953544f4f4253ULL      /* the bytes "SBOOTSYM" */
#define LOADER_LOG_HEAD     (256ULL * 1024)
#define LOADER_LOG_RING     (1024ULL * 1024)
#define XNULOG_LINES        12                         /* how many of its last lines are shown */
#define XNUPANIC_LINES      14                         /* and of its panic's text, from the start */
#define EMBEDDED_PANIC_MAGIC 0x46554e4bu               /* "FUNK": osfmk/kern/debug.h */

enum { SYM_LOG, SYM_LEN, SYM_RING_AT, SYM_WRAPPED, SYM_COUNT };

static int sym_is(uint64_t a, uint64_t end, const char *s)
{
	for (;; a++, s++) {
		if (a >= end) {
			return 0;
		}
		char c = (char)rd8(a);
		if (c != *s) {
			return 0;
		}
		if (c == 0) {
			return 1;
		}
	}
}

/* loader_log and its counters, from the kernel's LC_SYMTAB; -1 if it has none that makes sense */
static int xnu_log_syms(const struct payload *p, uint64_t v[SYM_COUNT])
{
	uint64_t mh = p->kernel, lc = mh + 32, end = lc + mem32(mh + 20);
	uint64_t symoff = 0, nsyms = 0, stroff = 0, strsize = 0;
	uint32_t ncmds = mem32(mh + 16);

	for (uint32_t i = 0; i < ncmds && lc + 8 <= end; i++) {
		uint32_t cmd = mem32(lc), size = mem32(lc + 4);
		if (size < 8 || lc + size > end) {
			return -1;
		}
		if (cmd == 0x2 && size >= 24) {                /* LC_SYMTAB */
			symoff = mem32(lc + 8);
			nsyms = mem32(lc + 12);
			stroff = mem32(lc + 16);
			strsize = mem32(lc + 20);
		}
		lc += size;
	}
	/* (nlist_64 is 16 bytes, its value at +8: aligned, as the MMU-off rule wants) */
	if (nsyms == 0 || (symoff & 7) || symoff + nsyms * 16 > p->kernel_size || stroff + strsize > p->kernel_size) {
		return -1;
	}
	for (int i = 0; i < SYM_COUNT; i++) {
		v[i] = 0;
	}
	uint64_t strs = mh + stroff, send = strs + strsize;
	for (uint64_t i = 0; i < nsyms; i++) {
		uint64_t e = mh + symoff + i * 16;
		uint32_t strx = mem32(e);
		uint64_t n = strs + strx;
		if (strx >= strsize || rd8(n) != '_' || rd8(n + 1) != 'l' || rd8(n + 7) != '_') {
			continue;                               /* all four are "_loader_log..." */
		}
		if (sym_is(n, send, "_loader_log")) {
			v[SYM_LOG] = mem64(e + 8);
		} else if (sym_is(n, send, "_loader_log_len")) {
			v[SYM_LEN] = mem64(e + 8);
		} else if (sym_is(n, send, "_loader_log_ring_at")) {
			v[SYM_RING_AT] = mem64(e + 8);
		} else if (sym_is(n, send, "_loader_log_wrapped")) {
			v[SYM_WRAPPED] = mem64(e + 8);
		}
	}
	return 0;
}

/* Before the jump: where the log will be, kept for the boot after a reset. */
static void xnulog_save(struct con *k, const struct payload *p)
{
	volatile uint64_t *rec = (volatile uint64_t *)XNULOG_REC;
	uint64_t v[SYM_COUNT];

	rec[0] = 0;
	int rc = xnu_log_syms(p, v);
	if (rc != 0 || !v[SYM_LOG] || !v[SYM_LEN] || !v[SYM_RING_AT] || !v[SYM_WRAPPED]) {
		line(k, YELLOW, "no loader_log in XNU's symbols:\n  its log can't be brought back\n");
		puts_(k, rc ? "  (no symbol table)\n" : "  found:");
		for (int i = 0; i < SYM_COUNT && rc == 0; i++) {
			putc_(k, ' ');
			putc_(k, v[i] ? '+' : '-');
		}
		if (rc == 0) {
			putc_(k, '\n');
		}
		return;
	}
	for (int i = 0; i < SYM_COUNT; i++) {
		rec[1 + i] = v[i];
	}
	rec[0] = XNULOG_MAGIC;
	puts_(k, "XNU's log at ");
	hex(k, v[SYM_LOG] + XNU_SLIDE);
	putc_(k, '\n');
}

/* a kernel address of the log's as a physical one, if all n bytes are in XNU's memory; else 0 */
static uint64_t xnu_pa(uint64_t va, uint64_t n)
{
	uint64_t pa = va + XNU_SLIDE;
	if (va < KERNEL_VIRT_BASE || pa < XNU_BASE || pa + n > XNU_BASE + XNU_SIZE - XNU_KEPT) {
		return 0;
	}
	return pa;
}

/* the log's i-th character in order: the head, then the ring from where it goes on */
static uint64_t xnulog_at(uint64_t log, int wrapped, uint64_t ring_at, uint64_t i)
{
	if (!wrapped || i < LOADER_LOG_HEAD) {
		return log + i;
	}
	return log + LOADER_LOG_HEAD + (ring_at + (i - LOADER_LOG_HEAD)) % LOADER_LOG_RING;
}

/*
 * Whether the line [from, to) is text: a panic ends the log with its stackshot, compressed binary
 * (QEMU, 2026-11-26: "** Stackshot Succeeded **" after some KB of it), which on the screen is noise.
 */
static int xnulog_is_text(uint64_t log, int wrapped, uint64_t ring_at, uint64_t from, uint64_t to)
{
	for (uint64_t i = from; i < to; i++) {
		uint8_t c = rd8(xnulog_at(log, wrapped, ring_at, i));
		if ((c < 0x20 || c > 0x7e) && c != '\t' && c != 0) {
			return 0;
		}
	}
	return 1;
}

/*
 * XNU's panic text: in "pram" (xnu.h XNU_PRAM: gPanicBase, an embedded_panic_header and the log after
 * it), which XNU maps write-combining, not cached -- so it is in RAM as written. On the A40 the first
 * panic said only "MACH Reboot" in the kernel's log (2026-11-25): its text was here. Shown from its
 * "panic(" on; sboot zeroed pram before the jump, so anything here is that boot's.
 */
static void xnupanic_show(struct con *k)
{
	uint64_t at = 0, end = XNU_PRAM + XNU_PRAM_SIZE;
	int header = rd32(XNU_PRAM) == EMBEDDED_PANIC_MAGIC;

	for (uint64_t p = XNU_PRAM; p + 6 <= end; p++) {
		if (rd8(p) == 'p' && rd8(p + 1) == 'a' && rd8(p + 2) == 'n' && rd8(p + 3) == 'i' && rd8(p + 4) == 'c' &&
		    rd8(p + 5) == '(') {
			at = p;
			break;
		}
	}
	if (!at) {
		puts_(k, header ? "XNU's panic header, but no panic( text\n" : "no XNU panic text in pram\n");
		return;
	}
	line(k, YELLOW, header ? "XNU's panic (pram):\n" : "XNU's panic (pram, no header):\n");
	k->colour = GREY;
	unsigned lines = 0;
	for (uint64_t p = at; p < end && p < at + 2048 && lines < XNUPANIC_LINES; p++) {
		char c = (char)rd8(p);
		if (c == 0) {
			break;
		}
		putc_(k, c);
		if (c == '\n') {
			lines++;
		}
	}
	if (lines < XNUPANIC_LINES) {
		putc_(k, '\n');
	}
	k->colour = WHITE;
}

/*
 * A panic in the log itself: one before XNU's panic buffer exists (debug_log_init(); the A40's
 * "Unclassified kernel abort", 2026-11-26) has its text only there, and on the A40's screen the tail
 * that follows it (the message buffer, twice) pushed it off the top. The last "panic(" is shown first,
 * XNUPANIC_LINES lines of text from it. 0 if there is none.
 */
static uint64_t xnulog_find_panic(uint64_t log, int wrapped, uint64_t ring_at, uint64_t total)
{
	static const char want[] = "panic(";
	uint64_t found = 0;
	unsigned matched = 0;

	for (uint64_t i = 0; i < total; i++) {
		char c = (char)rd8(xnulog_at(log, wrapped, ring_at, i));
		if (c == want[matched]) {
			if (++matched == sizeof(want) - 1) {
				found = i + 2 - sizeof(want) + 1;   /* where its 'p' is, plus one: 0 means none */
				matched = 0;
			}
		} else {
			matched = c == want[0] ? 1 : 0;
		}
	}
	return found;
}

static void xnulog_show_panic(struct con *k, uint64_t log, int wrapped, uint64_t ring_at, uint64_t total,
                              uint64_t at)
{
	unsigned shown = 0;
	line(k, YELLOW, "XNU's panic, from its log:\n");
	k->colour = GREY;
	while (at < total && shown < XNUPANIC_LINES) {
		uint64_t end = at;
		while (end < total && end - at < 4096 && rd8(xnulog_at(log, wrapped, ring_at, end)) != '\n') {
			end++;
		}
		if (end > at && xnulog_is_text(log, wrapped, ring_at, at, end)) {
			for (uint64_t i = at; i < end; i++) {
				char c = (char)rd8(xnulog_at(log, wrapped, ring_at, i));
				if (c != 0) {
					putc_(k, c);
				}
			}
			putc_(k, '\n');
			shown++;
		}
		at = end + 1;
	}
	k->colour = WHITE;
}

/* After the watchdog's reset: the last lines of what XNU wrote, and its panic's text, then it's
 * forgotten (shown once). */
static void xnulog_show(struct con *k)
{
	volatile uint64_t *rec = (volatile uint64_t *)XNULOG_REC;

	if (rec[0] != XNULOG_MAGIC) {
		return;                                     /* no XNU was started before this reset */
	}
	xnupanic_show(k);
	rec[0] = 0;
	uint64_t log = xnu_pa(rec[1 + SYM_LOG], LOADER_LOG_HEAD + LOADER_LOG_RING);
	uint64_t lenp = xnu_pa(rec[1 + SYM_LEN], 4), atp = xnu_pa(rec[1 + SYM_RING_AT], 4);
	uint64_t wrp = xnu_pa(rec[1 + SYM_WRAPPED], 1);
	if (!log || !lenp || !atp || !wrp) {
		line(k, RED, "XNU's log: its addresses are outside its memory\n");
		return;
	}
	uint64_t len = rd32(lenp), ring_at = rd32(atp), total;
	int wrapped = rd8(wrp) != 0;
	if (ring_at >= LOADER_LOG_RING) {
		ring_at = 0;
	}
	if (wrapped) {
		total = LOADER_LOG_HEAD + LOADER_LOG_RING;
	} else {
		/* the end as found: the last character that isn't NUL (the counter may be old) */
		total = LOADER_LOG_HEAD + LOADER_LOG_RING;
		while (total > 0 && rd8(log + total - 1) == 0) {
			total--;
		}
	}
	k->colour = YELLOW;
	puts_(k, "XNU's log, from RAM: ");
	dec(k, total);
	puts_(k, " bytes");
	if (!wrapped && len != total) {
		puts_(k, " (len ");
		dec(k, len);
		putc_(k, ')');
	}
	puts_(k, wrapped ? ", wrapped\n" : "\n");
	if (total == 0) {
		line(k, YELLOW, "  empty: XNU wrote nothing that reached RAM\n");
		return;
	}
	uint64_t panic_at = xnulog_find_panic(log, wrapped, ring_at, total);
	if (panic_at) {
		xnulog_show_panic(k, log, wrapped, ring_at, total, panic_at - 1);
		line(k, YELLOW, "XNU's log, its last lines:\n");
	}
	/*
	 * Its last XNULOG_LINES lines of text, binary ones left out (the stackshot): back from the end,
	 * line by line, over 256 KB at most; then shown in their order.
	 */
	uint64_t starts[XNULOG_LINES], ends[XNULOG_LINES];
	unsigned found = 0, skipped = 0;
	uint64_t end = total;
	while (end > 0 && found < XNULOG_LINES && total - end < 256 * 1024) {
		uint64_t start = end;
		if (rd8(xnulog_at(log, wrapped, ring_at, start - 1)) == '\n') {
			start--;                                /* the line's own newline */
		}
		uint64_t stop = start;                      /* the line without its newline */
		while (start > 0 && stop - start < 4096 && rd8(xnulog_at(log, wrapped, ring_at, start - 1)) != '\n') {
			start--;
		}
		if (stop > start) {
			if (xnulog_is_text(log, wrapped, ring_at, start, stop)) {
				starts[found] = start;
				ends[found] = stop;
				found++;
			} else {
				skipped++;
			}
		}
		end = start;
	}
	k->colour = GREY;
	while (found > 0) {
		found--;
		for (uint64_t i = starts[found]; i < ends[found]; i++) {
			char c = (char)rd8(xnulog_at(log, wrapped, ring_at, i));
			if (c != 0) {
				putc_(k, c);
			}
		}
		putc_(k, '\n');
	}
	if (skipped) {
		k->colour = YELLOW;
		puts_(k, "  (");
		dec(k, skipped);
		puts_(k, " lines not text left out: a stackshot)\n");
	}
	k->colour = WHITE;
}

#endif

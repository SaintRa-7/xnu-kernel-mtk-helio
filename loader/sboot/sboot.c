/*
 * sboot: the loader for phones whose boot loader is Samsung's S-Boot (Exynos). The first is the
 * Galaxy A40 (devices/a40, soc/exynos7904). entry.S is how S-Boot gets here and how Android goes on.
 *
 * What it does:
 *   - a text console on the panel S-Boot leaves on: the A40 keeps no log across a reset (no ramoops,
 *     no last_kmsg), so the screen is the log -- and every line also goes to a log in RAM (the room
 *     after Android's Image, "SBOOTLOG") that the emulator tests read
 *   - what S-Boot hands over: the exception level, the core, its device tree (x0): the memory it
 *     filled in, the reserved regions, the command line
 *   - the disk: the eMMC read only as S-Boot left it (dwmmc.h), its GPT (gpt.h); a RAM disk in QEMU
 *   - the choice: Volume Down held during the countdown asks for XNU (Volume Up would be S-Boot's
 *     recovery): the payload from a partition's tail, XNU's Mach-O, its device tree, boot_args and
 *     the jump (xnu.h). Anything wrong on the way is said, and Android starts instead.
 *   - the watchdog (wdt.h): why the phone last reset, every boot; armed just before the jump to XNU,
 *     so that a hang resets the phone and Android comes back. After the watchdog's reset there is no
 *     question: Android, whatever the keys say
 *   - the log of the boot before (prevlog.h): sboot's own, kept in RAM before the jump; its last lines
 *     at the next boot, if the RAM kept it across the reset. And XNU's (xnulog.h): its loader_log, found
 *     through the kernel's symbols, read from RAM after the reset
 *
 * The board's values come from build.sh (from devices/NAME/board.toml where it has them). MMU and
 * caches are off: all memory is device memory, every access aligned, no SIMD (-mgeneral-regs-only
 * -mstrict-align). No globals: position independent, everything on the stack.
 */
#include <stdint.h>
#include "sboot_layout.h"
#include "font8x16.h"

#ifndef FB_BASE
#error "build.sh gives the board's values: the panel, the key, the counter, the eMMC, XNU's memory, the payload, the SoC"
#endif
#ifndef SBOOT_BOARD
#define SBOOT_BOARD     "?"
#endif
#ifndef SBOOT_VERSION
#define SBOOT_VERSION   "?"
#endif

#define SCALE           3               /* 24 x 48 pixels a character: readable on a 6.4" panel */
#define CW              (8 * SCALE)
#define CH              (16 * SCALE)
#define COLUMNS         (FB_WIDTH / CW)
#define ROWS            (FB_HEIGHT / CH)
#ifndef COUNTDOWN_MS
#define COUNTDOWN_MS    3000            /* build.sh: SBOOT_COUNTDOWN_MS=15000 for a screen to photograph */
#endif

#define BLACK           0xFF000000u
#define WHITE           0xFFFFFFFFu
#define GREY            0xFFA0A0A0u
#define CYAN            0xFF40E0FFu
#define GREEN           0xFF40FF40u
#define YELLOW          0xFFFFE040u
#define RED             0xFFFF5050u

struct con {
	unsigned row, col;
	uint32_t colour;
	char *log;                          /* the RAM log: "SBOOTLOG", then the text */
	uint32_t log_used;
};

/* what the compiler may call for a structure's initialisation even when freestanding (byte by byte:
 * device memory, and volatile so that it does not turn back into a call to itself) */
void *memset(void *d, int c, unsigned long n)
{
	volatile unsigned char *p = d;
	while (n--) {
		*p++ = (unsigned char)c;
	}
	return d;
}

void *memcpy(void *d, const void *s, unsigned long n)
{
	volatile unsigned char *p = d;
	const volatile unsigned char *q = s;
	while (n--) {
		*p++ = *q++;
	}
	return d;
}

static inline uint32_t rd32(uint64_t a) { return *(volatile uint32_t *)a; }
static inline uint8_t rd8(uint64_t a) { return *(volatile uint8_t *)a; }

static inline uint64_t cntpct(void)
{
	uint64_t v;
	__asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(v));
	return v;
}

static uint64_t now_ms(void)
{
	return cntpct() / TICKS_PER_MS;
}

static void wait_ms(uint64_t ms)
{
	uint64_t end = cntpct() + ms * TICKS_PER_MS;
	while (cntpct() < end) {
	}
}

/* the eMMC as S-Boot left it, read only; its partition table */
#include "dwmmc.h"
#include "gpt.h"

/* ---- the panel ---- */

static void fill(unsigned y0, unsigned lines, uint32_t colour)
{
	uint64_t pair = ((uint64_t)colour << 32) | colour;

	for (unsigned y = y0; y < y0 + lines && y < FB_HEIGHT; y++) {
		volatile uint64_t *p = (volatile uint64_t *)(FB_BASE + (uint64_t)y * FB_PITCH);
		for (unsigned x = 0; x < FB_WIDTH / 2; x++) {
			p[x] = pair;
		}
	}
}

static void glyph(unsigned row, unsigned col, char c, uint32_t colour)
{
	const unsigned char *g = font8x16[(c >= 0x20 && c < 0x7f ? c : '?') - 0x20];
	uint64_t top = FB_BASE + (uint64_t)row * CH * FB_PITCH + (uint64_t)col * CW * 4;

	for (unsigned gy = 0; gy < 16; gy++) {
		for (unsigned sy = 0; sy < SCALE; sy++) {
			volatile uint32_t *p = (volatile uint32_t *)(top + (uint64_t)(gy * SCALE + sy) * FB_PITCH);
			for (unsigned gx = 0; gx < 8; gx++) {
				uint32_t px = g[gy] & (0x80 >> gx) ? colour : BLACK;
				for (unsigned sx = 0; sx < SCALE; sx++) {
					p[gx * SCALE + sx] = px;
				}
			}
		}
	}
}

static void putc_(struct con *k, char c)
{
	if (k->log != 0 && k->log_used < SBOOT_LOG_SIZE - 1) {
		k->log[k->log_used++] = c;
		k->log[k->log_used] = 0;
	}
	if (c == '\n' || k->col >= COLUMNS) {
		k->col = 0;
		k->row++;
		if (k->row >= ROWS) {           /* a full screen: start again at the top */
			k->row = 0;
		}
		fill(k->row * CH, CH, BLACK);
		if (c == '\n') {
			return;
		}
	}
	glyph(k->row, k->col++, c, k->colour);
}

static void puts_(struct con *k, const char *s)
{
	while (*s) {
		putc_(k, *s++);
	}
}

static void hex(struct con *k, uint64_t v)
{
	int started = 0;

	puts_(k, "0x");
	for (int shift = 60; shift >= 0; shift -= 4) {
		unsigned d = (unsigned)(v >> shift) & 0xf;
		if (d || started || shift == 0) {
			putc_(k, (char)(d < 10 ? '0' + d : 'a' + d - 10));
			started = 1;
		}
	}
}

static void dec(struct con *k, uint64_t v)
{
	char b[21];
	int i = 20;

	b[i] = 0;
	do {
		b[--i] = (char)('0' + v % 10);
		v /= 10;
	} while (v);
	puts_(k, b + i);
}

static void line(struct con *k, uint32_t colour, const char *s)
{
	k->colour = colour;
	puts_(k, s);
	k->colour = WHITE;
}

/* ---- S-Boot's device tree ---- */

#define FDT_MAGIC       0xd00dfeedu
#define FDT_BEGIN       1u
#define FDT_END_NODE    2u
#define FDT_PROP        3u
#define FDT_NOP         4u
#define FDT_END         9u
#define FDT_MAX         0x200000u       /* a tree larger than 2 MB is not one */

static uint32_t be32(uint64_t a)
{
	uint32_t v = rd32(a);
	return __builtin_bswap32(v);
}

static int str_eq(uint64_t a, const char *s)
{
	while (*s) {
		if (rd8(a++) != (uint8_t)*s++) {
			return 0;
		}
	}
	return rd8(a) == 0;
}

static int str_starts(uint64_t a, const char *s)
{
	while (*s) {
		if (rd8(a++) != (uint8_t)*s++) {
			return 0;
		}
	}
	return 1;
}

static uint64_t cells(uint64_t p, unsigned n)
{
	uint64_t v = 0;
	for (unsigned i = 0; i < n; i++) {
		v = (v << 32) | be32(p + 4 * i);
	}
	return v;
}

/*
 * Walk the tree once: the root's cell sizes, each /memory@ node's reg, the reserved regions with a
 * reg, and /chosen's bootargs. Says what it finds; a tree it does not trust is said so and left.
 */
static void show_tree(struct con *k, uint64_t dtb)
{
	if (dtb == 0 || (dtb & 7) != 0) {
		line(k, RED, "device tree: none in x0\n");
		return;
	}
	if (be32(dtb) != FDT_MAGIC) {
		line(k, RED, "device tree: no magic at x0\n");
		return;
	}
	uint32_t total = be32(dtb + 4), off_struct = be32(dtb + 8), off_strings = be32(dtb + 12);
	if (total > FDT_MAX || off_struct >= total || off_strings >= total) {
		line(k, RED, "device tree: its header makes no sense\n");
		return;
	}
	puts_(k, "device tree ");
	hex(k, dtb);
	puts_(k, ", ");
	dec(k, total);
	puts_(k, " bytes\n");

	unsigned depth = 0, acells = 2, scells = 2, banks = 0, reserved = 0;
	int in_memory = 0, in_chosen = 0, in_reserved = 0;
	uint64_t ram = 0;
	uint64_t at = dtb + off_struct, end = dtb + total;

	while (at + 4 <= end) {
		uint32_t tag = be32(at);
		at += 4;
		if (tag == FDT_BEGIN) {
			uint64_t name = at;
			while (at < end && rd8(at)) {
				at++;
			}
			at = (at + 4) & ~3ULL;
			depth++;
			in_memory = depth == 2 && str_starts(name, "memory");
			in_chosen = depth == 2 && str_eq(name, "chosen");
			if (depth == 2 && str_eq(name, "reserved-memory")) {
				in_reserved = 1;
			}
		} else if (tag == FDT_END_NODE) {
			if (depth == 2) {
				in_reserved = 0;
			}
			if (depth == 0) {
				break;
			}
			depth--;
			in_memory = in_chosen = 0;
		} else if (tag == FDT_PROP) {
			uint32_t len = be32(at), name_off = be32(at + 4);
			uint64_t value = at + 8, name = dtb + off_strings + name_off;
			at = (value + len + 3) & ~3ULL;
			if (depth == 1 && len == 4 && str_eq(name, "#address-cells")) {
				acells = be32(value);
			} else if (depth == 1 && len == 4 && str_eq(name, "#size-cells")) {
				scells = be32(value);
			} else if ((in_memory || (in_reserved && depth == 3)) && str_eq(name, "reg") &&
			    acells >= 1 && acells <= 2 && scells >= 1 && scells <= 2) {
				unsigned step = 4 * (acells + scells);
				for (uint64_t r = value; r + step <= value + len; r += step) {
					uint64_t base = cells(r, acells), size = cells(r + 4 * acells, scells);
					if (in_memory) {
						if (size == 0) {
							continue;
						}
						puts_(k, "  RAM ");
						hex(k, base);
						puts_(k, " + ");
						hex(k, size);
						putc_(k, '\n');
						ram += size;
						banks++;
					} else {
						reserved++;
					}
				}
			} else if (in_chosen && str_eq(name, "bootargs")) {
				puts_(k, "  bootargs: ");
				dec(k, len);
				puts_(k, " bytes\n");
			}
		} else if (tag == FDT_NOP) {
			continue;
		} else {
			break;              /* FDT_END, or something we do not know */
		}
	}
	puts_(k, "  ");
	dec(k, banks);
	puts_(k, " RAM banks, ");
	dec(k, ram >> 20);
	puts_(k, " MB; ");
	dec(k, reserved);
	puts_(k, " reserved regions\n");
}

/* ---- the eMMC ---- */

/* a partition's size in at most 5 characters: "4096K", "4920M", "51G"; its length */
static unsigned size_str(char *out, uint64_t blocks)
{
	uint64_t v = blocks / 2;            /* KB */
	char unit = 'K';
	if (v >= 10000) {
		v >>= 10;
		unit = 'M';
	}
	if (v >= 10000) {
		v >>= 10;
		unit = 'G';
	}
	char digits[8];
	unsigned n = 0, len = 0;
	do {
		digits[n++] = (char)('0' + v % 10);
		v /= 10;
	} while (v && n < 5);
	while (n) {
		out[len++] = digits[--n];
	}
	out[len++] = unit;
	out[len] = 0;
	return len;
}

/* A disk: one 512-byte block at a time. The eMMC on a phone; in the QEMU build, a disk image in RAM. */
struct blk {
	gpt_read_fn read;
	void *ctx;
};

#ifdef SBOOT_RAMDISK_BASE
/* QEMU: SBOOT_RAMDISK_BLOCKS blocks at SBOOT_RAMDISK_BASE, put there by the test (emutest.sh) */
static int ramdisk_read(void *ctx, uint64_t lba, uint8_t *buf)
{
	(void)ctx;
	if (lba >= SBOOT_RAMDISK_BLOCKS) {
		return -1;
	}
	for (unsigned i = 0; i < 512; i += 8) {
		*(uint64_t *)(buf + i) = *(volatile const uint64_t *)(SBOOT_RAMDISK_BASE + lba * 512 + i);
	}
	return 0;
}
#endif

/*
 * Can sboot read the eMMC with what S-Boot left set up? The partition table, checked by its CRCs,
 * and the first block of "boot", which holds the image this very program came from ("ANDROID!").
 * Reads only. 1 if the table was read (the disk and the table are then the caller's to use).
 */
static int storage_open(struct con *k, struct mmc *m, struct blk *disk, struct gpt_info *g)
{
	uint8_t buf[512] __attribute__((aligned(8)));

#ifdef SBOOT_RAMDISK_BASE
	(void)m;
	puts_(k, "disk: a RAM disk at ");
	hex(k, SBOOT_RAMDISK_BASE);
	putc_(k, '\n');
	disk->read = ramdisk_read;
	disk->ctx = 0;
#else
	puts_(k, "eMMC ");
	hex(k, MMC_BASE);
	puts_(k, ": ");
	if (mmc_open(m, MMC_BASE) != 0) {
		line(k, YELLOW, m->what);
		putc_(k, '\n');
		return 0;
	}
	puts_(k, "DW-MSHC ");
	hex(k, m->ver);
	puts_(k, ", FIFO ");
	dec(k, m->unit * 8);
	puts_(k, "-bit at +");
	hex(k, m->fifo);
	putc_(k, '\n');
	disk->read = mmc_read_block;
	disk->ctx = m;
#endif

	int e = gpt_read(disk->read, disk->ctx, g, buf);
	if (e != GPT_OK) {
		k->colour = RED;
		puts_(k, "GPT: ");
		puts_(k, gpt_error_text(e));
#ifndef SBOOT_RAMDISK_BASE
		if (m->what && m->what[0] != 'o') {
			puts_(k, " (");
			puts_(k, m->what);
			puts_(k, ", RINTSTS ");
			hex(k, m->rint);
			puts_(k, ")");
		}
#endif
		putc_(k, '\n');
		k->colour = WHITE;
		return 0;
	}
	puts_(k, "GPT: ");
	dec(k, g->count);
	puts_(k, " partitions, CRCs right\n");
	/* three a line, each exactly 15 characters: the name in 8, the size right-aligned in 6 (at most 5
	 * of them used: a space always before it), a space (the A40's panel has 45 columns; the first
	 * layout ran its columns together there: "cache 400Momr") */
	for (uint32_t i = 0; i < g->count; i++) {
		const char *n = g->part[i].name;
		char size[8];
		unsigned used = 0, len = size_str(size, g->part[i].last - g->part[i].first + 1);
		while (n[used] && used < 8) {
			putc_(k, n[used++]);
		}
		while (used++ < 8) {
			putc_(k, ' ');
		}
		for (unsigned pad = len; pad < 6; pad++) {
			putc_(k, ' ');
		}
		k->colour = GREY;
		puts_(k, size);
		k->colour = WHITE;
		putc_(k, i % 3 == 2 || i + 1 == g->count ? '\n' : ' ');
	}
	const struct gpt_part *boot = gpt_find(g, "boot");
	if (!boot) {
		line(k, YELLOW, "no partition named boot\n");
		return 1;
	}
	if (disk->read(disk->ctx, boot->first, buf) != 0) {
		line(k, RED, "boot's first block cannot be read\n");
		return 1;
	}
	int android = buf[0] == 'A' && buf[1] == 'N' && buf[2] == 'D' && buf[3] == 'R' &&
	    buf[4] == 'O' && buf[5] == 'I' && buf[6] == 'D' && buf[7] == '!';
	puts_(k, "boot @");
	hex(k, boot->first);
	puts_(k, ": ");
	line(k, android ? GREEN : RED, android ? "ANDROID! (read right)\n" : "not a boot image?\n");
#ifndef SBOOT_RAMDISK_BASE
	puts_(k, "  ");
	dec(k, m->reads);
	puts_(k, " blocks read\n");
#endif
	return 1;
}

/* ---- the SoC's cores, from soc/SOC.toml (build.sh) ---- */

static uint32_t core_mpidr_at(int core)
{
	const uint32_t mpidr[] = SOC_MPIDR_LIST;
	return core >= 0 && core < (int)(sizeof(mpidr) / sizeof(mpidr[0])) ? mpidr[core] : 0;
}

static int core_order_at(int i)
{
	const int order[] = SOC_CORE_ORDER;
	return i >= 0 && i < (int)(sizeof(order) / sizeof(order[0])) ? order[i] : 0;
}

#ifndef XNU_CORES
#define XNU_CORES       1               /* the boot core alone, until the others are brought up */
#endif
#ifndef XNU_SERIAL
#define XNU_SERIAL      "HAKIOS0000000000"
#endif

#include "prevlog.h"
#include "wdt.h"
#include "xnu.h"

/* ---- the choice ---- */

static int key_held(void)
{
	uint32_t bit = (rd32(KEY_DAT) >> KEY_BIT) & 1u;
	return KEY_ACTIVE_LOW ? bit == 0 : bit == 1;
}

/* COUNTDOWN_MS to hold the key; the key's state shown as it changes. 1: held at the end. */
static int ask(struct con *k)
{
	uint64_t start = now_ms(), shown = ~0ULL;
	int held = 0, was = -1;
	unsigned row = k->row;

	line(k, CYAN, "Hold VOLUME DOWN to start XNU\n");
	while (now_ms() - start < COUNTDOWN_MS) {
		uint64_t left = (COUNTDOWN_MS - (now_ms() - start) + 999) / 1000;
		held = key_held();
		if (held != was || left != shown) {
			k->row = row + 1;
			k->col = 0;
			fill(k->row * CH, CH, BLACK);
			puts_(k, "  ");
			dec(k, left);
			puts_(k, " s  Volume Down: ");
			line(k, held ? GREEN : GREY, held ? "HELD" : "up");
			puts_(k, "  (DAT ");
			hex(k, rd32(KEY_DAT) & 0xff);
			putc_(k, ')');
			was = held;
			shown = left;
		}
	}
	k->row = row + 1;
	k->col = 0;
	putc_(k, '\n');
	return held;
}

/* ---- from entry.S ---- */

/*
 * An exception in sboot (entry.S's vectors): what and where, in red at the bottom of the screen and at
 * the end of the RAM log (kept for the next boot, prevlog.h), then the watchdog resets the phone in 20 s
 * and, that being the watchdog's reset, Android starts. Before these vectors S-Boot's caught it and
 * reset the phone without a word (2026-11-25, a misaligned store).
 */
void sboot_fault(uint64_t esr, uint64_t far, uint64_t elr, uint64_t which, uint64_t self, uint64_t room)
{
	struct con k = { .row = ROWS - 7, .col = 0, .colour = RED, .log = 0, .log_used = 0 };
	char *log = (char *)(room + SBOOT_ROOM_LOG);

	/* append to the RAM log, if it's there */
	if (log[0] == 'S' && log[1] == 'B' && log[7] == 'G') {
		k.log = log + 8;
		while (k.log_used < SBOOT_LOG_SIZE - 9 && k.log[k.log_used] != 0) {
			k.log_used++;
		}
	}
	fill(k.row * CH, FB_HEIGHT - k.row * CH, BLACK);
	k.colour = RED;
	puts_(&k, "\nSBOOT FAULT (vector ");
	dec(&k, which);
	puts_(&k, ")\n ESR ");
	hex(&k, esr);
	puts_(&k, " FAR ");
	hex(&k, far);
	puts_(&k, "\n ELR ");
	hex(&k, elr);
	puts_(&k, " = sboot+");
	hex(&k, elr - self);
	putc_(&k, '\n');
	k.colour = WHITE;
	prevlog_save(&k);
	wdt_arm(&k, 20);
	for (;;) {
	}
}

void sboot_main(uint64_t dtb, uint64_t self, uint64_t android, uint64_t android_len, uint64_t room)
{
	struct con k = { .row = 0, .col = 0, .colour = WHITE, .log = (char *)(room + SBOOT_ROOM_LOG), .log_used = 0 };
	uint64_t el, mpidr, freq;

	/* the RAM log's header, then the text after it */
	const char tag[8] = { 'S', 'B', 'O', 'O', 'T', 'L', 'O', 'G' };
	for (int i = 0; i < 8; i++) {
		k.log[i] = tag[i];
	}
	k.log += 8;
	k.log[0] = 0;

	fill(0, FB_HEIGHT, BLACK);
	line(&k, CYAN, "HakiOS sboot " SBOOT_VERSION " (" SBOOT_BOARD ")\n");

	__asm__ volatile("mrs %0, CurrentEL" : "=r"(el));
	__asm__ volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
	__asm__ volatile("mrs %0, cntfrq_el0" : "=r"(freq));
	puts_(&k, "EL");
	dec(&k, (el >> 2) & 3);
	puts_(&k, ", MPIDR ");
	hex(&k, mpidr & 0xffffff);
	puts_(&k, ", CNTFRQ ");
	dec(&k, freq);
	putc_(&k, '\n');
	puts_(&k, "loaded at ");
	hex(&k, self);
	puts_(&k, "\nAndroid's Image ");
	hex(&k, android);
	puts_(&k, " + ");
	hex(&k, android_len);
	putc_(&k, '\n');
	show_tree(&k, dtb);
	puts_(&k, "keys: GPA1 CON ");
	hex(&k, rd32(KEY_CON));
	puts_(&k, " DAT ");
	hex(&k, rd32(KEY_DAT) & 0xff);
	putc_(&k, '\n');
	int after_watchdog = wdt_report(&k);
	prevlog_show(&k);
	xnulog_show(&k);                    /* XNU's own last lines, if one was started before this reset */
	struct mmc m;
	struct blk disk;
	struct gpt_info g;
	/* after the watchdog's reset there is no question and no payload: the disk isn't needed, and its
	 * lines (the partitions: 13 of them) would push XNU's panic off the top of the A40's screen */
	int have_disk = after_watchdog ? 0 : storage_open(&k, &m, &disk, &g);
	putc_(&k, '\n');

	if (after_watchdog) {
		/* a hang (XNU's, or the reset test's): no question, so that it can't happen again */
		line(&k, YELLOW, "so Android, whatever the keys say\n");
		wait_ms(3000);
	} else if (ask(&k)) {
#ifdef WDT_HANG_TEST
		wdt_hang_test(&k);                  /* a test build: the watchdog's reset (wdt.h) */
#endif
		if (have_disk) {
			run_xnu(&k, &disk, &g);     /* returns only if XNU cannot be started */
		} else {
			line(&k, YELLOW, "XNU asked for, but there is no disk to read\nits payload from.\n");
		}
		wait_ms(3000);
	}
	line(&k, GREEN, "Starting Android\n");
	wait_ms(1000);
}

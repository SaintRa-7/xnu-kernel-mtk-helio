/*
 * sboot's way to XNU (milestone 2): the payload from the tail of a partition, XNU's Mach-O in place,
 * the device tree in Apple's format, boot_args, the jump. What mtkloader.c does after LK, under
 * sboot's rules: no globals, no tables of pointers, every access aligned, every read checked.
 *
 * The payload is what tools/mkpayload.sh makes and tools/payload-flash.sh writes:
 *   the last SBOOT_PAYLOAD_TAIL bytes of SBOOT_PAYLOAD_PART: a 512-byte header ("HKPL", version 1, the
 *   payload's size, a Fletcher-64 of its 32-bit words), then the payload: "XNUP", its size, entries
 *   { char name[16]; u32 size; u32 reserved; data padded to 16 } ending with an empty name.
 * It is read into the top of XNU's memory (STAGE), checked, and copied out of there.
 *
 * XNU's memory is [XNU_BASE, XNU_BASE + XNU_SIZE): on the A40 the 2 GB bank at 0x880000000, which no
 * reserved region of S-Boot's device tree touches. Its last 1 MB is kept from XNU for the panic log
 * ("pram"). The kernel goes where its addresses say (virtual 0xfffffff004000000 = XNU_BASE), then the
 * small root (md0), the device tree, boot_args.
 *
 * sboot.c includes this after its console, its storage and its keys: it uses all three.
 */
#ifndef SBOOT_XNU_H
#define SBOOT_XNU_H

#include "identity_sboot.h"     /* build.sh: loader/identity.h with the names inline (no pointers) */

#define KERNEL_VIRT_BASE    0xfffffff004000000ULL
#define XNU_SLIDE           (XNU_BASE - KERNEL_VIRT_BASE)
#define XNU_PAGE            0x4000ULL
#define XNU_PRAM_SIZE       0x80000ULL                      /* the panic log */
#define XNU_KEPT            0x100000ULL                     /* the last 1 MB: pram, not XNU's */
#define XNU_STAGE           (XNU_BASE + XNU_SIZE - XNU_KEPT - 0x10000000ULL)   /* 256 MB for the payload */
#define XNU_PRAM            (XNU_BASE + XNU_SIZE - XNU_KEPT)

#define HKPL_MAGIC          0x4c504b48u     /* "HKPL" */
#define XNUP_MAGIC          0x50554e58u     /* "XNUP" */
#define MH_MAGIC_64         0xfeedfacfu
#define LC_SEGMENT_64       0x19u
#define LC_UNIXTHREAD       0x5u

#ifndef XNU_BOOT_ARGS
/* serial=3: the console also goes the serial way, which is what fills the kernel's loader_log (the log
 * sboot rescues after the watchdog's reset); with no UART driver attached, nothing leaves the chip */
#define XNU_BOOT_ARGS       "debug=0x8 serial=3 rd=md0 -v cpus=1"
#endif
#define BOOT_LINE_LENGTH    608

struct boot_video {
	uint64_t v_baseAddr, v_display, v_rowBytes, v_width, v_height, v_depth;
};

/* pexpert/pexpert/arm64/boot.h, revision 2: as mtkloader.c has it (and checks with the same asserts) */
struct boot_args {
	uint16_t revision;
	uint16_t version;
	uint64_t virtBase;
	uint64_t physBase;
	uint64_t memSize;
	uint64_t topOfKernelData;
	struct boot_video video;
	uint32_t machineType;
	uint64_t deviceTreeP;
	uint32_t deviceTreeLength;
	char commandLine[BOOT_LINE_LENGTH];
	uint64_t bootFlags;
	uint64_t memSizeActual;
};
_Static_assert(__builtin_offsetof(struct boot_args, virtBase) == 8, "boot_args");
_Static_assert(__builtin_offsetof(struct boot_args, physBase) == 16, "boot_args");
_Static_assert(__builtin_offsetof(struct boot_args, video) == 40, "boot_args");
_Static_assert(__builtin_offsetof(struct boot_args, deviceTreeP) == 96, "boot_args");
_Static_assert(__builtin_offsetof(struct boot_args, commandLine) == 108, "boot_args");
_Static_assert(__builtin_offsetof(struct boot_args, bootFlags) == 720, "boot_args");

/* entry.S: interrupts masked, caches and MMU (already) off, I-cache invalidated, then XNU */
extern void jump_to_kernel(uint64_t entry_pa, uint64_t boot_args_pa) __attribute__((noreturn));

/* ---- memory, MMU off: aligned words where both ends allow, bytes otherwise ---- */

static void copy_mem(uint64_t dst, uint64_t src, uint64_t n)
{
	if (((dst | src | n) & 7) == 0) {
		for (uint64_t i = 0; i < n; i += 8) {
			*(volatile uint64_t *)(dst + i) = *(volatile const uint64_t *)(src + i);
		}
	} else {
		for (uint64_t i = 0; i < n; i++) {
			*(volatile uint8_t *)(dst + i) = *(volatile const uint8_t *)(src + i);
		}
	}
}

static void zero_mem(uint64_t dst, uint64_t n)
{
	uint64_t i = 0;
	for (; (dst + i) & 7 && i < n; i++) {
		*(volatile uint8_t *)(dst + i) = 0;
	}
	for (; i + 8 <= n; i += 8) {
		*(volatile uint64_t *)(dst + i) = 0;
	}
	for (; i < n; i++) {
		*(volatile uint8_t *)(dst + i) = 0;
	}
}

static uint32_t mem32(uint64_t a) { return *(volatile const uint32_t *)a; }
static uint64_t mem64(uint64_t a) { return *(volatile const uint64_t *)a; }

static int name_is(uint64_t a, const char *s)          /* a NUL-ended name in memory, within 16 bytes */
{
	unsigned i = 0;
	for (; s[i]; i++) {
		if (i >= 16 || *(volatile const uint8_t *)(a + i) != (uint8_t)s[i]) {
			return 0;
		}
	}
	return i < 16 && *(volatile const uint8_t *)(a + i) == 0;
}

static uint64_t fletcher64(uint64_t at, uint64_t words)
{
	uint64_t a = 0, b = 0;
	for (uint64_t i = 0; i < words; i++) {
		a = (a + mem32(at + 4 * i)) % 0xffffffffu;
		b = (b + a) % 0xffffffffu;
	}
	return (b << 32) | a;
}

/* ---- the payload ---- */

struct payload {
	uint64_t kernel, kernel_size;           /* in STAGE */
	uint64_t ramdisk, ramdisk_size;         /* md0, the root */
	uint64_t ramdisk1, ramdisk1_size;       /* md1: a second image for user space to mount (none: 0) */
	uint64_t cmdline, cmdline_size;         /* boot-args of the payload's own, instead of XNU_BOOT_ARGS (none: 0) */
};

/* Read it from the partition's tail into STAGE, check it, find its entries. 0 on success. */
static int payload_read(struct con *k, struct blk *disk, const struct gpt_info *g, struct payload *p)
{
	uint8_t head[512] __attribute__((aligned(8)));
	const struct gpt_part *part = gpt_find(g, SBOOT_PAYLOAD_PART);
	const uint64_t tail_blocks = SBOOT_PAYLOAD_TAIL / 512;

	p->kernel = p->ramdisk = p->ramdisk1 = p->cmdline = 0;
	p->kernel_size = p->ramdisk_size = p->ramdisk1_size = p->cmdline_size = 0;
	puts_(k, "payload: ");
	if (!part) {
		line(k, RED, "no partition " SBOOT_PAYLOAD_PART "\n");
		return -1;
	}
	if (part->last - part->first + 1 < 2 * tail_blocks) {
		line(k, RED, SBOOT_PAYLOAD_PART " is too small for a payload tail\n");
		return -1;
	}
	uint64_t at = part->last + 1 - tail_blocks;
	if (disk->read(disk->ctx, at, head) != 0) {
		line(k, RED, "its header cannot be read\n");
		return -1;
	}
	uint64_t size = mem64((uint64_t)head + 8), sum = mem64((uint64_t)head + 16);
	if (mem32((uint64_t)head) != HKPL_MAGIC || mem32((uint64_t)head + 4) != 1 || size < 16 ||
	    size > SBOOT_PAYLOAD_TAIL - 512 || (size & 3) || size > 0x10000000ULL) {
		line(k, YELLOW, "none in the tail of " SBOOT_PAYLOAD_PART "\n");
		return -1;
	}
	dec(k, size >> 10);
	puts_(k, " KB from " SBOOT_PAYLOAD_PART ": ");
	uint64_t t0 = now_ms(), blocks = (size + 511) / 512;
	for (uint64_t i = 0; i < blocks; i++) {
		if (disk->read(disk->ctx, at + 1 + i, (uint8_t *)(XNU_STAGE + 512 * i)) != 0) {
			line(k, RED, "a read failed\n");
			return -1;
		}
	}
	dec(k, now_ms() - t0);
	puts_(k, " ms, ");
	if (fletcher64(XNU_STAGE, size / 4) != sum) {
		line(k, RED, "ITS SUM IS NOT ITS HEADER'S\n");
		return -1;
	}
	line(k, GREEN, "sum right\n");

	if (mem32(XNU_STAGE) != XNUP_MAGIC || mem32(XNU_STAGE + 4) + 8 > size) {
		line(k, RED, "not an XNUP payload\n");
		return -1;
	}
	uint64_t e = XNU_STAGE + 8, end = XNU_STAGE + 8 + mem32(XNU_STAGE + 4);
	while (e + 24 <= end && *(volatile const uint8_t *)e != 0) {
		uint64_t n = mem32(e + 16), data = e + 24;
		if (data + n > end) {
			break;
		}
		if (name_is(e, "kernel")) {
			p->kernel = data;
			p->kernel_size = n;
		} else if (name_is(e, "ramdisk")) {
			p->ramdisk = data;
			p->ramdisk_size = n;
		} else if (name_is(e, "ramdisk1")) {
			p->ramdisk1 = data;
			p->ramdisk1_size = n;
		} else if (name_is(e, "cmdline")) {
			/* mkpayload.py --cmdline: NUL-ended; one that is not, or too long, is not taken */
			if (n >= 2 && n <= BOOT_LINE_LENGTH && *(volatile const uint8_t *)(data + n - 1) == 0) {
				p->cmdline = data;
				p->cmdline_size = n;
			}
		}
		e = data + ((n + 15) & ~15ULL);
	}
	if (!p->kernel || p->kernel_size < 32 || mem32(p->kernel) != MH_MAGIC_64) {
		line(k, RED, "no Mach-O kernel in it\n");
		return -1;
	}
	return 0;
}

/* ---- the Mach-O ---- */

/* Every segment into place; the entry's physical address and the end of the kernel. 0 on success. */
static int macho_load(struct con *k, const struct payload *p, uint64_t *entry_pa, uint64_t *end_pa)
{
	uint64_t mh = p->kernel, ncmds = mem32(mh + 16), sizeofcmds = mem32(mh + 20);
	uint64_t lc = mh + 32, lc_end = lc + sizeofcmds, entry_va = 0, hi = 0;

	if (32 + sizeofcmds > p->kernel_size) {
		line(k, RED, "Mach-O: its load commands run past it\n");
		return -1;
	}
	for (uint64_t i = 0; i < ncmds && lc + 8 <= lc_end; i++) {
		uint32_t cmd = mem32(lc), size = mem32(lc + 4);
		if (size < 8 || lc + size > lc_end) {
			line(k, RED, "Mach-O: a load command makes no sense\n");
			return -1;
		}
		if (cmd == LC_SEGMENT_64 && size >= 72) {
			uint64_t vmaddr = mem64(lc + 24), vmsize = mem64(lc + 32), fileoff = mem64(lc + 40), filesize = mem64(lc + 48);
			if (vmsize != 0) {
				uint64_t pa = vmaddr + XNU_SLIDE;
				/* inside XNU's memory, below the staged payload, and its bytes inside the file */
				if (vmaddr < KERNEL_VIRT_BASE || pa + vmsize > XNU_STAGE || filesize > vmsize ||
				    fileoff + filesize > p->kernel_size) {
					line(k, RED, "Mach-O: a segment outside XNU's memory or its file\n");
					return -1;
				}
				zero_mem(pa, vmsize);
				copy_mem(pa, p->kernel + fileoff, filesize);
				if (pa + vmsize > hi) {
					hi = pa + vmsize;
				}
			}
		} else if (cmd == LC_UNIXTHREAD && size >= 16 + 33 * 8) {
			entry_va = mem64(lc + 16 + 32 * 8);    /* arm_thread_state64: x0..x28, fp, lr, sp, pc */
		}
		lc += size;
	}
	if (!entry_va || !hi) {
		line(k, RED, "Mach-O: no entry point or no segment\n");
		return -1;
	}
	*entry_pa = entry_va + XNU_SLIDE;
	*end_pa = (hi + XNU_PAGE - 1) & ~(XNU_PAGE - 1);
	return 0;
}

/* ---- the device tree, in Apple's format ---- */

struct dt_writer {
	uint64_t base, cur;
	uint64_t counts[12];                    /* each open node's header: property count, child count */
	int depth;
};

static void dt_prop(struct dt_writer *w, const char *name, uint64_t data, uint32_t len)
{
	unsigned i = 0;
	for (; name[i] && i < 31; i++) {
		*(volatile uint8_t *)(w->cur + i) = (uint8_t)name[i];
	}
	for (; i < 32; i++) {
		*(volatile uint8_t *)(w->cur + i) = 0;
	}
	*(volatile uint32_t *)(w->cur + 32) = len;
	zero_mem(w->cur + 36, (len + 3) & ~3u);
	copy_mem(w->cur + 36, data, len);
	w->cur += 36 + ((len + 3) & ~3u);
	*(volatile uint32_t *)w->counts[w->depth - 1] += 1;
}

static void dt_prop_str(struct dt_writer *w, const char *name, const char *value)
{
	uint32_t n = 0;
	while (value[n]) {
		n++;
	}
	dt_prop(w, name, (uint64_t)value, n + 1);
}

static void dt_prop_u32(struct dt_writer *w, const char *name, uint32_t value)
{
	uint32_t v[2] = { value, 0 };           /* (8-byte aligned on the stack: copy_mem takes words) */
	dt_prop(w, name, (uint64_t)v, 4);
}

static void dt_prop_u64(struct dt_writer *w, const char *name, uint64_t value)
{
	dt_prop(w, name, (uint64_t)&value, 8);
}

/* a string in a fixed-size field, zero-padded (serial numbers and such) */
static void dt_prop_padded(struct dt_writer *w, const char *name, const char *value, uint32_t size)
{
	uint8_t field[64] __attribute__((aligned(8)));
	for (unsigned i = 0; i < sizeof(field); i++) {
		field[i] = 0;
	}
	for (unsigned i = 0; value[i] && i < size && i < sizeof(field); i++) {
		field[i] = (uint8_t)value[i];
	}
	dt_prop(w, name, (uint64_t)field, size);
}

static void dt_begin(struct dt_writer *w, const char *name)
{
	if (w->depth > 0) {
		*(volatile uint32_t *)(w->counts[w->depth - 1] + 4) += 1;
	}
	w->counts[w->depth++] = w->cur;
	/* two words: a node starts only 4-aligned (properties are padded to 4), and with the MMU off a
	 * misaligned 8-byte store faults -- on the A40 it did (2026-11-25), and S-Boot's handler reset it */
	*(volatile uint32_t *)w->cur = 0;
	*(volatile uint32_t *)(w->cur + 4) = 0;
	w->cur += 8;
	dt_prop_str(w, "name", name);
}

static void dt_end(struct dt_writer *w)
{
	w->depth--;
}

static int prop_name_is(const char *a, const char *s)       /* a device tree name: up to 31 characters */
{
	unsigned i = 0;
	for (; s[i] && i < 32; i++) {
		if (a[i] != s[i]) {
			return 0;
		}
	}
	return a[i] == 0;
}

static void dt_identity(struct dt_writer *w, const struct identity_prop_sboot *props, uint32_t count, const unsigned char *data)
{
	for (uint32_t i = 0; i < count; i++) {
		const char *n = props[i].name;
		/* the panel is sRGB, and the screen class is the reference phone's (as mtkloader.c says why) */
		if (prop_name_is(n, "artwork-display-gamut")) {
			dt_prop(w, n, (uint64_t)"sRGB", 5);
			continue;
		}
		if (prop_name_is(n, "artwork-device-subtype")) {
			dt_prop_u32(w, n, 2436);
			continue;
		}
		dt_prop(w, n, (uint64_t)(data + props[i].offset), props[i].length);
	}
}

/* an empty CHRP NVRAM image (iokit/Kernel/IONVRAMCHRPHandler.cpp): IOKit needs one */
#define NVRAM_BANK_SIZE 0x2000u

static void nvram_chrp_header(uint64_t h, uint8_t sig, uint32_t bytes, const char *name)
{
	uint16_t blocks = (uint16_t)(bytes / 16), sum;
	zero_mem(h, 16);
	*(volatile uint8_t *)h = sig;
	*(volatile uint8_t *)(h + 2) = (uint8_t)blocks;
	*(volatile uint8_t *)(h + 3) = (uint8_t)(blocks >> 8);
	for (unsigned i = 0; name[i] && i < 12; i++) {
		*(volatile uint8_t *)(h + 4 + i) = (uint8_t)name[i];
	}
	sum = sig;
	for (int i = 2; i < 16; i++) {
		sum += *(volatile uint8_t *)(h + i);
	}
	while (sum > 0xff) {
		sum = (sum & 0xff) + (sum >> 8);
	}
	*(volatile uint8_t *)(h + 1) = (uint8_t)sum;
}

static void nvram_image(uint64_t image)
{
	uint32_t lo = 1, hi = 0;
	zero_mem(image, NVRAM_BANK_SIZE);
	nvram_chrp_header(image, 0x5a, 0x20, "nvram");
	nvram_chrp_header(image + 0x20, 0x70, NVRAM_BANK_SIZE - 0x20, "common");
	*(volatile uint32_t *)(image + 20) = 1;         /* generation */
	for (uint32_t i = 20; i < NVRAM_BANK_SIZE; i++) {
		lo = (lo + *(volatile uint8_t *)(image + i)) % 65521;
		hi = (hi + lo) % 65521;
	}
	*(volatile uint32_t *)(image + 16) = (hi << 16) | lo;
}

static uint32_t dt_build(uint64_t dt_pa, uint64_t rd_pa, uint64_t rd_size, uint64_t rd1_pa, uint64_t rd1_size,
    uint64_t scratch)
{
	struct dt_writer w = { .base = dt_pa, .cur = dt_pa, .depth = 0 };
	uint64_t cntfrq = TICKS_PER_MS * 1000ULL;
	uint64_t seed[8];

	for (int i = 0; i < 8; i++) {
		seed[i] = cntpct() * 0x9e3779b97f4a7c15ULL + (uint64_t)i;
	}
	dt_begin(&w, "device-tree");
	dt_identity(&w, identity_root, IDENTITY_ROOT_COUNT, identity_root_data);
	dt_prop_str(&w, "platform-name", "t8015");
	dt_prop_padded(&w, "serial-number", XNU_SERIAL, 32);
	dt_prop_padded(&w, "mlb-serial-number", XNU_SERIAL "MLB", 32);
	dt_prop_padded(&w, "model-number", "MQAC2", 32);
	dt_prop_padded(&w, "region-info", "LL/A", 32);
	dt_prop_padded(&w, "regulatory-model-number", "A1865", 32);
	dt_prop_u32(&w, "#address-cells", 2);
	dt_prop_u32(&w, "#size-cells", 2);

	dt_begin(&w, "chosen");
	dt_prop_str(&w, "darwin-board", SBOOT_BOARD);
	dt_prop(&w, "random-seed", (uint64_t)seed, sizeof(seed));
	dt_prop_u64(&w, "dram-base", XNU_BASE);
	dt_prop_u64(&w, "dram-size", XNU_SIZE - XNU_KEPT);
	dt_prop_u32(&w, "debug-enabled", 1);
	dt_prop_u32(&w, "display-scale", 2);
	dt_prop_u32(&w, "display-rotation", 0);
	dt_prop_str(&w, "psci-method", "smc");
	{
		const uint8_t wifi[8] = { 0x02, 0x52, 0x44, 0x57, 0x00, 0x01, 0, 0 };
		const uint8_t bt[8] = { 0x02, 0x52, 0x44, 0x57, 0x00, 0x02, 0, 0 };
		uint8_t hash[48] __attribute__((aligned(8))) = { 0x72, 0x65, 0x64, 0x77, 0x6f, 0x6f, 0x64 };
		uint8_t none[16] __attribute__((aligned(8))) = { 0 };
		dt_prop_u64(&w, "unique-chip-id", 0x000052445730001ULL);
		dt_prop_u32(&w, "chip-id", 0x8015);
		dt_prop_u32(&w, "board-id", 0x06);
		dt_prop(&w, "mac-address-wifi0", (uint64_t)wifi, 6);
		dt_prop(&w, "mac-address-bluetooth0", (uint64_t)bt, 6);
		dt_prop(&w, "boot-manifest-hash", (uint64_t)hash, sizeof(hash));
		dt_prop(&w, "software-behavior", (uint64_t)none, sizeof(none));
	}
	dt_prop_str(&w, "firmware-version", "iBoot-8422.100.650");
	dt_prop_u32(&w, "certificate-production-status", 1);
	dt_prop_u32(&w, "certificate-security-mode", 1);
	dt_prop_u32(&w, "effective-production-status-ap", 1);
	dt_prop_u32(&w, "effective-security-mode-ap", 1);
	dt_prop_u32(&w, "secure-boot", 1);
	dt_prop_u32(&w, "production-cert", 1);
	dt_prop_u32(&w, "development-cert", 0);
	dt_prop_u32(&w, "embedded-panic-log-size", (uint32_t)XNU_PRAM_SIZE);
	nvram_image(scratch);
	dt_prop_u32(&w, "nvram-bank-size", NVRAM_BANK_SIZE);
	dt_prop_u32(&w, "nvram-bank-count", 1);
	dt_prop_u32(&w, "nvram-current-bank", 0);
	dt_prop(&w, "nvram-proxy-data", scratch, NVRAM_BANK_SIZE);
	dt_begin(&w, "memory-map");
	if (rd_size != 0) {
		uint64_t rd_reg[2] = { rd_pa, rd_size };
		dt_prop(&w, "RAMDisk", (uint64_t)rd_reg, sizeof(rd_reg));    /* md0: the root */
	}
	if (rd1_size != 0) {
		uint64_t rd1_reg[2] = { rd1_pa, rd1_size };
		dt_prop(&w, "RAMDisk1", (uint64_t)rd1_reg, sizeof(rd1_reg)); /* md1 (kernel/patches/0003-iokit) */
	}
	dt_end(&w);
	dt_end(&w);

	dt_begin(&w, "defaults");
	dt_prop_u32(&w, "kern.vm_compressor", 2);
	dt_end(&w);

	dt_begin(&w, "product");
	dt_identity(&w, identity_product, IDENTITY_PRODUCT_COUNT, identity_product_data);
	dt_begin(&w, "haptics");
	dt_identity(&w, identity_haptics, IDENTITY_HAPTICS_COUNT, identity_haptics_data);
	dt_end(&w);
	dt_end(&w);

	dt_begin(&w, "options");
	dt_end(&w);

	uint64_t pram_reg[2] = { XNU_PRAM, XNU_PRAM_SIZE };
	zero_mem(XNU_PRAM, XNU_PRAM_SIZE);
	dt_begin(&w, "pram");
	dt_prop(&w, "reg", (uint64_t)pram_reg, sizeof(pram_reg));
	dt_end(&w);

	/* the cores the kernel is offered: the boot core first (cpus=1 for now: the rest wait for PSCI) */
	dt_begin(&w, "cpus");
	for (int i = 0; i < XNU_CORES; i++) {
		char name[5] = { 'c', 'p', 'u', (char)('0' + i), 0 };
		int core = core_order_at(i);
		dt_begin(&w, name);
		dt_prop_str(&w, "device_type", "cpu");
		dt_prop_str(&w, "state", i == 0 ? "running" : "waiting");
		dt_prop_u32(&w, "reg", core_mpidr_at(core));
		dt_prop_u32(&w, "cpu-id", (uint32_t)i);
		dt_prop_u64(&w, "timebase-frequency", cntfrq);
		dt_prop_u64(&w, "fixed-frequency", cntfrq);
		dt_prop_u64(&w, "clock-frequency", 1600000000ULL);
		dt_prop_u64(&w, "bus-frequency", 100000000ULL);
		dt_prop_u64(&w, "memory-frequency", 100000000ULL);
		dt_prop_u64(&w, "peripheral-frequency", 24000000ULL);
		if (core < SOC_FIRST_BIG_CORE) {
			dt_prop_u32(&w, "small-core", 1);
		}
		dt_end(&w);
	}
	dt_end(&w);

	dt_begin(&w, "arm-io");
	dt_prop_str(&w, "device_type", SBOOT_BOARD);
	uint64_t ranges[3] = { 0, SOC_IO_BASE, SOC_IO_SIZE };
	dt_prop(&w, "ranges", (uint64_t)ranges, sizeof(ranges));
	dt_prop_u32(&w, "#address-cells", 2);
	dt_prop_u32(&w, "#size-cells", 2);
	dt_begin(&w, "gic");
	dt_prop_str(&w, "device_type", "interrupt-controller");
	/* a GIC-400: what the kernel's gic_v3_irq.c recognises; distributor and CPU interface */
	dt_prop_str(&w, "compatible", "arm,gic-400");
	uint64_t gic_reg[4] = { SOC_GIC_DIST - SOC_IO_BASE, 0x1000, SOC_GIC_CPU - SOC_IO_BASE, 0x2000 };
	dt_prop(&w, "reg", (uint64_t)gic_reg, sizeof(gic_reg));
	dt_end(&w);
	/* Not named "uart0": XNU's serial_init() takes any node of that name for a PL011 (VMAPPLE_UART)
	 * and would write PL011 settings into this Samsung UART, whatever the boot-args say. The kernel
	 * has no driver for a Samsung UART yet; the node only says where it is. */
	dt_begin(&w, "serial-exynos");
	dt_prop_str(&w, "device_type", "serial-exynos");
	dt_prop_str(&w, "compatible", "samsung,exynos-uart");
	uint64_t uart_reg[2] = { SOC_UART0 - SOC_IO_BASE, 0x100 };
	dt_prop(&w, "reg", (uint64_t)uart_reg, sizeof(uart_reg));
	dt_end(&w);
	dt_end(&w);
	dt_end(&w);
	return (uint32_t)(w.cur - w.base);
}

/* ---- the whole way ---- */

/* Returns only if XNU cannot be started; the caller then goes on to Android. */
#include "xnulog.h"

static void run_xnu(struct con *k, struct blk *disk, const struct gpt_info *g)
{
	struct payload p;
	uint64_t entry_pa, kernel_end;

	puts_(k, "XNU memory ");
	hex(k, XNU_BASE);
	puts_(k, " + ");
	hex(k, XNU_SIZE);
	putc_(k, '\n');
	if (payload_read(k, disk, g, &p) != 0 || macho_load(k, &p, &entry_pa, &kernel_end) != 0) {
		return;
	}
	/* where its log will be, for the boot after a reset (xnulog.h): now, while the kernel's file is
	 * still whole in STAGE (dt_build uses STAGE as its scratch) */
	xnulog_save(k, &p);
	/* md0 after the kernel, then the device tree, then boot_args */
	uint64_t rd_pa = kernel_end, rd_size = (p.ramdisk_size + XNU_PAGE - 1) & ~(XNU_PAGE - 1);
	if (rd_pa + rd_size > XNU_STAGE) {
		line(k, RED, "the root does not fit below the payload\n");
		return;
	}
	if (rd_size) {
		/* (the kernel's segments were copied out first; the root comes from higher up in STAGE) */
		zero_mem(rd_pa, rd_size);
		copy_mem(rd_pa, p.ramdisk, p.ramdisk_size);
	}
	/* md1, the payload's "ramdisk1", right after md0 (also from higher up in STAGE) */
	uint64_t rd1_pa = rd_pa + rd_size, rd1_size = (p.ramdisk1_size + XNU_PAGE - 1) & ~(XNU_PAGE - 1);
	if (rd1_pa + rd1_size > XNU_STAGE) {
		line(k, RED, "the second image does not fit below the payload\n");
		return;
	}
	if (rd1_size) {
		zero_mem(rd1_pa, rd1_size);
		copy_mem(rd1_pa, p.ramdisk1, p.ramdisk1_size);
	}
	uint64_t dt_pa = rd1_pa + rd1_size;
	uint32_t dt_len = dt_build(dt_pa, rd_pa, rd_size, rd1_pa, rd1_size, XNU_STAGE);
	uint64_t ba_pa = (dt_pa + dt_len + XNU_PAGE - 1) & ~(XNU_PAGE - 1);

	struct boot_args *ba = (struct boot_args *)ba_pa;
	zero_mem(ba_pa, sizeof(*ba));
	ba->revision = 2;
	ba->version = 2;
	ba->virtBase = KERNEL_VIRT_BASE;
	ba->physBase = XNU_BASE;
	ba->memSize = XNU_SIZE - XNU_KEPT;
	ba->memSizeActual = XNU_SIZE - XNU_KEPT;
	ba->topOfKernelData = ba_pa + XNU_PAGE;
	ba->deviceTreeP = dt_pa - XNU_SLIDE;
	ba->deviceTreeLength = dt_len;
	ba->video.v_baseAddr = FB_BASE;
	ba->video.v_display = 0;               /* XNU's own text console: on the A40 the screen is the log */
	ba->video.v_rowBytes = FB_PITCH;
	ba->video.v_width = FB_WIDTH;
	ba->video.v_height = FB_HEIGHT;
	ba->video.v_depth = 32;
	/* the payload's own boot-args when it has them (mkpayload.py --cmdline), so that they change with the
	 * payload in the partition's tail rather than with sboot in boot; else the ones built in */
	if (p.cmdline_size) {
		copy_mem((uint64_t)ba->commandLine, p.cmdline, p.cmdline_size);
	} else {
		copy_mem((uint64_t)ba->commandLine, (uint64_t)XNU_BOOT_ARGS, sizeof(XNU_BOOT_ARGS));
	}

	puts_(k, "kernel entry ");
	hex(k, entry_pa);
	puts_(k, ", md0 ");
	dec(k, p.ramdisk_size >> 10);
	if (p.ramdisk1_size) {
		puts_(k, " KB, md1 ");
		dec(k, p.ramdisk1_size >> 10);
	}
	puts_(k, " KB\ndevice tree ");
	dec(k, dt_len);
	puts_(k, " bytes, boot_args ");
	hex(k, ba_pa);
	puts_(k, p.cmdline_size ? "\nboot-args (the payload's): " : "\nboot-args: ");
	puts_(k, ba->commandLine);
	putc_(k, '\n');
	wdt_arm(k, WDT_XNU_SECONDS);           /* from here on a hang resets the phone (wdt.h) */
	line(k, GREEN, "Jumping to XNU\n");
	wait_ms(2000);
	prevlog_save(k);                       /* the screen, for the boot after a hang (prevlog.h) */
	jump_to_kernel(entry_pa, ba_pa);
}

#endif

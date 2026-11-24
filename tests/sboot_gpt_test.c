/*
 * loader/sboot/gpt.h on the host: a disk image in memory with a GUID partition table as a phone has one
 * (the A40's 32 partitions, names and sizes from its /dev/block/by-name), made here and checked by the
 * reader -- and broken one way at a time, each of which it has to refuse.
 *   cc -I loader/sboot tests/sboot_gpt_test.c && ./a.out            lists the scenarios
 *   ./a.out SCENARIO                                                runs one
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gpt.h"

#define BLOCKS 4096                     /* a small disk: 2 MB */
static uint8_t disk[BLOCKS * 512];
static int fail_at = -1;                /* a block that cannot be read */

static int read_block(void *ctx, uint64_t lba, uint8_t *buf)
{
	(void)ctx;
	if (lba >= BLOCKS || (int)lba == fail_at) {
		return -1;
	}
	memcpy(buf, disk + lba * 512, 512);
	return 0;
}

static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void put64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i)); }

static const char *const names[] = {
	"bota0", "bota1", "efs", "sec_efs", "cpefs", "bota2", "cm", "m9kefs1", "m9kefs2", "m9kefs3",
	"nad_refer", "param", "up_param", "misc", "boot", "recovery", "dtb", "dtbo", "radio", "persistent",
	"steady", "vbmeta", "bota3", "reserved2", "system", "vendor", "omr", "cache", "omr2", "omr3", "nad_fw",
	"userdata",
};
#define NPARTS ((int)(sizeof(names) / sizeof(names[0])))

/* the table: header in block 1, 128 entries of 128 bytes in blocks 2..33, then the partitions */
static void make_disk(void)
{
	uint8_t *h = disk + 512, *e = disk + 1024;
	uint64_t at = 64;

	memset(disk, 0, sizeof(disk));
	for (int i = 0; i < NPARTS; i++, e += 128) {
		memset(e, 0x11, 16);                    /* some type GUID */
		memset(e + 16, i + 1, 16);              /* some unique GUID */
		put64(e + 32, at);
		put64(e + 40, at + 63);
		at += 64;
		for (size_t c = 0; c < strlen(names[i]); c++) {
			e[56 + 2 * c] = (uint8_t)names[i][c];
		}
	}
	/* the boot partition's first block, as a boot image starts */
	const struct { const char *n; } boot = { "ANDROID!" };
	memcpy(disk + (64 + 14 * 64) * 512, boot.n, 8);

	memcpy(h, "EFI PART", 8);
	put32(h + 8, 0x00010000);
	put32(h + 12, 92);
	put64(h + 24, 1);
	put64(h + 32, BLOCKS - 1);
	put64(h + 40, 64);
	put64(h + 48, BLOCKS - 34);
	put64(h + 72, 2);
	put32(h + 80, 128);
	put32(h + 84, 128);
	put32(h + 88, gpt_crc32(~0u, disk + 1024, 128 * 128) ^ ~0u);
	put32(h + 16, 0);
	put32(h + 16, gpt_crc32(~0u, h, 92) ^ ~0u);
}

static uint8_t buf[512] __attribute__((aligned(8)));
static struct gpt_info g;

static int expect(int got, int want, const char *what)
{
	if (got != want) {
		printf("FAIL %s: %s (%d), wanted %s (%d)\n", what, gpt_error_text(got), got, gpt_error_text(want), want);
		return 1;
	}
	return 0;
}

static int read_back(void)
{
	/* the CRC itself, against the standard's check value (the disk below is made with the same function) */
	if ((gpt_crc32(~0u, (const uint8_t *)"123456789", 9) ^ ~0u) != 0xcbf43926u) {
		printf("FAIL crc32(\"123456789\") is not 0xcbf43926\n");
		return 1;
	}
	make_disk();
	if (expect(gpt_read(read_block, NULL, &g, buf), GPT_OK, "read")) {
		return 1;
	}
	if (g.count != NPARTS || g.entries != 128) {
		printf("FAIL %u partitions in %u entries, wanted %d in 128\n", g.count, g.entries, NPARTS);
		return 1;
	}
	for (int i = 0; i < NPARTS; i++) {
		if (strcmp(g.part[i].name, names[i]) || g.part[i].first != 64 + 64u * i || g.part[i].last != 127 + 64u * i) {
			printf("FAIL partition %d: %s %llu..%llu\n", i, g.part[i].name,
			    (unsigned long long)g.part[i].first, (unsigned long long)g.part[i].last);
			return 1;
		}
	}
	const struct gpt_part *boot = gpt_find(&g, "boot");
	if (!boot || boot->first != 64 + 14 * 64 || gpt_find(&g, "boo") || gpt_find(&g, "boot2")) {
		printf("FAIL gpt_find\n");
		return 1;
	}
	if (read_block(NULL, boot->first, buf) || memcmp(buf, "ANDROID!", 8)) {
		printf("FAIL boot's first block\n");
		return 1;
	}
	return 0;
}

static int broken(int what)
{
	make_disk();
	switch (what) {
	case 0: disk[512] = 'X'; return expect(gpt_read(read_block, NULL, &g, buf), GPT_NO_SIGNATURE, "signature");
	case 1: disk[512 + 40] ^= 1; return expect(gpt_read(read_block, NULL, &g, buf), GPT_HEADER_CRC, "header crc");
	case 2: disk[1024 + 128 * 3 + 60] ^= 1; return expect(gpt_read(read_block, NULL, &g, buf), GPT_ENTRIES_CRC, "entries crc");
	case 3: fail_at = 1; return expect(gpt_read(read_block, NULL, &g, buf), GPT_READ_HEADER, "header unreadable");
	case 4: fail_at = 5; return expect(gpt_read(read_block, NULL, &g, buf), GPT_READ_ENTRIES, "entries unreadable");
	case 5: put32(disk + 512 + 84, 256); return expect(gpt_read(read_block, NULL, &g, buf), GPT_BAD_HEADER, "entry size");
	default: return 1;
	}
}

int main(int argc, char **argv)
{
	static const char *const scenarios[] = { "read_back", "no_signature", "header_crc", "entries_crc",
		"header_unreadable", "entries_unreadable", "entry_size" };
	if (argc < 2) {
		for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
			puts(scenarios[i]);
		}
		return 0;
	}
	int failed;
	if (strcmp(argv[1], "read_back") == 0) {
		failed = read_back();
	} else {
		failed = 1;
		for (unsigned i = 1; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
			if (strcmp(argv[1], scenarios[i]) == 0) {
				failed = broken((int)i - 1);
			}
		}
	}
	printf("%-20s %s\n", argv[1], failed ? "FAIL" : "ok");
	return failed;
}

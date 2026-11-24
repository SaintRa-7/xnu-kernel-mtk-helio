/*
 * The GUID partition table, read through a function that reads one 512-byte block. Checked the way
 * the UEFI spec says: the header's signature, revision, size and CRC32, then the entries' CRC32. Reads
 * only. No hardware here and no globals: sboot.c includes it, and so does tests/sboot_gpt_test.c on the
 * host, with a disk image in memory.
 */
#ifndef SBOOT_GPT_H
#define SBOOT_GPT_H

#include <stdint.h>

#define GPT_MAX_PARTS   64              /* the A40 has 32 */
#define GPT_NAME_LEN    36              /* UTF-16 code units in an entry; kept as ASCII here */

struct gpt_part {
	char name[GPT_NAME_LEN + 1];        /* ASCII: other characters become '?' */
	uint64_t first, last;               /* blocks, inclusive */
};

struct gpt_info {
	uint64_t disk_last;                 /* the header's last usable block */
	uint32_t count;                     /* entries in use, at most GPT_MAX_PARTS */
	uint32_t entries;                   /* entries the table has room for */
	struct gpt_part part[GPT_MAX_PARTS];
};

/* 0 on success; the block into buf (512 bytes, 8-byte aligned) */
typedef int (*gpt_read_fn)(void *ctx, uint64_t lba, uint8_t *buf);

enum gpt_error {
	GPT_OK = 0,
	GPT_READ_HEADER,                    /* block 1 could not be read */
	GPT_NO_SIGNATURE,                   /* not "EFI PART" */
	GPT_BAD_HEADER,                     /* revision, size or the entries' layout are not what we read */
	GPT_HEADER_CRC,
	GPT_READ_ENTRIES,
	GPT_ENTRIES_CRC,
};

static const char *gpt_error_text(int e)
{
	switch (e) {
	case GPT_OK: return "ok";
	case GPT_READ_HEADER: return "block 1 could not be read";
	case GPT_NO_SIGNATURE: return "no EFI PART in block 1";
	case GPT_BAD_HEADER: return "a header we do not read";
	case GPT_HEADER_CRC: return "the header's CRC32 is wrong";
	case GPT_READ_ENTRIES: return "an entry block could not be read";
	case GPT_ENTRIES_CRC: return "the entries' CRC32 is wrong";
	default: return "?";
	}
}

static uint32_t gpt_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t gpt_le64(const uint8_t *p)
{
	return gpt_le32(p) | (uint64_t)gpt_le32(p + 4) << 32;
}

/* CRC-32 (IEEE 802.3, reflected), bit by bit: no table to keep */
static uint32_t gpt_crc32(uint32_t crc, const uint8_t *p, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) {
		crc ^= p[i];
		for (int b = 0; b < 8; b++) {
			crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
		}
	}
	return crc;
}

static int gpt_read(gpt_read_fn read, void *ctx, struct gpt_info *g, uint8_t *buf /* 512, aligned */)
{
	g->count = 0;
	g->entries = 0;
	g->disk_last = 0;
	if (read(ctx, 1, buf) != 0) {
		return GPT_READ_HEADER;
	}
	static const char sig[8] = { 'E', 'F', 'I', ' ', 'P', 'A', 'R', 'T' };
	for (int i = 0; i < 8; i++) {
		if (buf[i] != (uint8_t)sig[i]) {
			return GPT_NO_SIGNATURE;
		}
	}
	uint32_t revision = gpt_le32(buf + 8), size = gpt_le32(buf + 12), want = gpt_le32(buf + 16);
	uint64_t entry_lba = gpt_le64(buf + 72);
	uint32_t entries = gpt_le32(buf + 80), entry_size = gpt_le32(buf + 84), entries_crc = gpt_le32(buf + 88);
	if (revision != 0x00010000u || size < 92 || size > 512 || gpt_le64(buf + 24) != 1 ||
	    entry_size != 128 || entries == 0 || entries > 1024 || (entries % 4) != 0 || entry_lba < 2 || entry_lba > 64) {
		return GPT_BAD_HEADER;
	}
	/* the header's CRC32 is over its own size, with the CRC field read as zero */
	uint32_t crc = gpt_crc32(~0u, buf, 16);
	const uint8_t zero[4] = { 0, 0, 0, 0 };     /* (not static: it would land in .bss, which sboot has none of) */
	crc = gpt_crc32(crc, zero, 4);
	crc = gpt_crc32(crc, buf + 20, size - 20);
	if ((crc ^ ~0u) != want) {
		return GPT_HEADER_CRC;
	}
	g->disk_last = gpt_le64(buf + 48);
	g->entries = entries;

	crc = ~0u;
	for (uint32_t block = 0; block < entries / 4; block++) {
		if (read(ctx, entry_lba + block, buf) != 0) {
			return GPT_READ_ENTRIES;
		}
		crc = gpt_crc32(crc, buf, 512);
		for (int k = 0; k < 4; k++) {
			const uint8_t *e = buf + 128 * k;
			int used = 0;
			for (int i = 0; i < 16; i++) {     /* the type GUID: all zero for an unused entry */
				used |= e[i];
			}
			if (!used || g->count >= GPT_MAX_PARTS) {
				continue;
			}
			struct gpt_part *p = &g->part[g->count++];
			p->first = gpt_le64(e + 32);
			p->last = gpt_le64(e + 40);
			int i = 0;
			for (; i < GPT_NAME_LEN; i++) {
				uint16_t c = (uint16_t)(e[56 + 2 * i] | e[57 + 2 * i] << 8);
				if (c == 0) {
					break;
				}
				p->name[i] = (char)(c >= 0x20 && c < 0x7f ? c : '?');
			}
			p->name[i] = 0;
		}
	}
	if ((crc ^ ~0u) != entries_crc) {
		return GPT_ENTRIES_CRC;
	}
	return GPT_OK;
}

/* The partition with that name (exactly), or 0. */
static const struct gpt_part *gpt_find(const struct gpt_info *g, const char *name)
{
	for (uint32_t i = 0; i < g->count; i++) {
		const char *a = g->part[i].name, *b = name;
		while (*a && *a == *b) {
			a++;
			b++;
		}
		if (*a == 0 && *b == 0) {
			return &g->part[i];
		}
	}
	return 0;
}

#endif

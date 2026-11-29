#!/usr/bin/env python3
"""Throwaway (tree only, never exported), approved by the phone's owner on 2026-11-29: through ACPM (as
Linux's acpm_mfd.c), switch on the microSD card's two supplies -- S2MPU08 LDO2 (vqmmc, 0x2D) and LDO35 (vmmc,
0x4F), both to 0xF0 = on at 3.0 V -- reading each back; then bring the card up (sdprobe2's commands, none
that writes to the card) and read sector 0. Then stop: the watchdog resets the phone and sboot shows the
last lines. Nothing else is written to the PMIC; nothing is written to the card."""
import os, sys
p = sys.argv[1]
S = os.path.dirname(os.path.abspath(__file__))
s = open(p).read()
if 'a40_sd_power_probe' in s:
    print('already in'); sys.exit(0)

# the SD bring-up of sdprobe2.py, its function renamed and made to report back instead of being the entry point
sd = open(os.path.join(S, 'sdprobe2.py')).read()
sd = sd[sd.index("probe = r'''") + len("probe = r'''"):]
sd = sd[:sd.index("'''")]
sd = sd.replace('static void\na40_sd_probe(void)', 'static void\na40_sd_bringup(void)')
sd = sd.replace('\tsd_wr(SD_PWREN, 1);\n\tdelay(20000);', '\tsd_wr(SD_PWREN, 1);\n\tdelay(50000);')

acpm = r'''
/* ---- THROWAWAY: the card's supplies through ACPM (S2MPU08 LDO2, LDO35), then SD bring-up; test builds only ---- */
#define APM_SRAM_PA     0x02052000UL
#define APM_SRAM_SIZE   0x1B000
#define APM_INITDATA    0x4B80
#define AP2APM_MBOX_PA  0x11C40000UL
#define MBOX_INTGR0     0x0008
#define MBOX_INTCR1     0x0020
#define ACPM_CH_WORDS   18
#define FUNC_READ       0
#define FUNC_WRITE      1

static vm_offset_t apm_sram, apm_mbox;
static uint32_t apm_rd(uint32_t off) { return *(volatile uint32_t *)(apm_sram + off); }
static void apm_wr(uint32_t off, uint32_t v) { *(volatile uint32_t *)(apm_sram + off) = v; }
struct acpm_q { uint32_t id, len, esize, s_rear, s_front, s_base, r_rear, r_front, r_base; };
static struct acpm_q aq;
static uint32_t aseq = 40;

/* one MFD command on the PMIC's channel; 0 and *val/*ret on a reply */
static int
acpm_mfd(uint8_t type, uint8_t reg, uint32_t func, uint8_t wval, uint8_t *val, uint8_t *ret)
{
	const struct acpm_q *q = &aq;
	uint32_t front = apm_rd(q->s_front), rear = apm_rd(q->s_rear), next = (front + 1) % q->len;
	uint32_t rfront0 = apm_rd(q->r_front), i, w, seq = (++aseq & 0x3f) ? (aseq & 0x3f) : (++aseq & 0x3f);
	uint64_t end, t;

	if (front >= q->len || rear >= q->len || next == rear) {
		printf("ACPM send queue not usable\n");
		return -1;
	}
	for (w = 0; w < q->esize / 4; w++) {
		uint32_t v = 0;
		if (w == 0) {
			v = ((uint32_t)(type & 0xf) << 8) | reg | (seq << 16);
		} else if (w == 1) {
			v = (func & 0xff) | ((uint32_t)wval << 8);
		}
		apm_wr(q->s_base + q->esize * front + 4 * w, v);
	}
	__builtin_arm_dsb(0xf);
	apm_wr(q->s_front, next);
	__builtin_arm_dsb(0xf);
	*(volatile uint32_t *)(apm_mbox + MBOX_INTGR0) = (1u << q->id) << 16;
	nanoseconds_to_absolutetime(100 * NSEC_PER_MSEC, &t);
	end = mach_absolute_time() + t;
	for (;;) {
		uint32_t rf = apm_rd(q->r_front), rr = apm_rd(q->r_rear);
		for (i = rfront0; i != rf && rf < q->len; i = (i + 1) % q->len) {
			uint32_t c0 = apm_rd(q->r_base + q->esize * i);
			if (((c0 >> 16) & 0x3f) == seq) {
				uint32_t c1 = apm_rd(q->r_base + q->esize * i + 4);
				*val = (uint8_t)(c1 >> 8);
				*ret = (uint8_t)(c1 >> 24);
				if (i != rr) {
					for (w = 0; w < q->esize / 4; w++) {
						apm_wr(q->r_base + q->esize * i + 4 * w, apm_rd(q->r_base + q->esize * rr + 4 * w));
					}
				}
				rr = (rr + 1) % q->len;
				apm_wr(q->r_rear, rr);
				if (rr == apm_rd(q->r_front)) {
					*(volatile uint32_t *)(apm_mbox + MBOX_INTCR1) = 1u << q->id;
				}
				return 0;
			}
		}
		if (mach_absolute_time() > end) {
			printf("ACPM no reply (seq %u)\n", seq);
			return -1;
		}
	}
}

static int
acpm_setup(void)
{
	uint32_t chans, apmax, i;

	apm_sram = ml_io_map(APM_SRAM_PA, APM_SRAM_SIZE);
	apm_mbox = ml_io_map(AP2APM_MBOX_PA, PAGE_SIZE);
	chans = apm_rd(APM_INITDATA + 8);
	apmax = apm_rd(APM_INITDATA + 24);
	if (apmax == 0 || apmax > 16 || chans == 0 || chans + apmax * ACPM_CH_WORDS * 4 > APM_SRAM_SIZE) {
		return -1;
	}
	for (i = 0; i < apmax; i++) {
		uint32_t b = chans + i * ACPM_CH_WORDS * 4;
		if (apm_rd(b) == 2) {
			aq.id = 2; aq.len = apm_rd(b + 52); aq.esize = apm_rd(b + 56);
			aq.s_rear = apm_rd(b + 16); aq.s_front = apm_rd(b + 20); aq.s_base = apm_rd(b + 24);
			aq.r_rear = apm_rd(b + 40); aq.r_front = apm_rd(b + 44); aq.r_base = apm_rd(b + 48);
			return (aq.len >= 2 && aq.len <= 64 && aq.esize >= 8 && aq.esize <= 64 && !(aq.esize & 3) &&
			       aq.s_base + aq.len * aq.esize <= APM_SRAM_SIZE && aq.r_base + aq.len * aq.esize <= APM_SRAM_SIZE &&
			       aq.s_front < APM_SRAM_SIZE && aq.r_front < APM_SRAM_SIZE) ? 0 : -1;
		}
	}
	return -1;
}

/* write one PMIC register (type 1) and read it back; 0 when it reads back as written */
static int
pmic_set(uint8_t reg, uint8_t want, const char *what)
{
	uint8_t before = 0, after = 0, r1 = 0xee, r2 = 0xee, r3 = 0xee, dummy;

	if (acpm_mfd(1, reg, FUNC_READ, 0, &before, &r1) || acpm_mfd(1, reg, FUNC_WRITE, want, &dummy, &r2) ||
	    acpm_mfd(1, reg, FUNC_READ, 0, &after, &r3)) {
		printf("PWR %s: no reply\n", what);
		return -1;
	}
	printf("PWR %s %02x: %02x -> %02x (ret %u %u %u)\n", what, reg, before, after, r1, r2, r3);
	return (after == want && r1 == 0 && r2 == 0 && r3 == 0) ? 0 : -1;
}

static void
a40_sd_power_probe(void)
{
	if (acpm_setup() != 0) {
		printf("PWR ACPM channel 2 not sane: nothing written\n");
	} else if (pmic_set(0x2d, 0xf0, "LDO2 vqmmc") != 0) {
		printf("PWR LDO2 not as wanted: stopping, card not started\n");
	} else if (pmic_set(0x4f, 0xf0, "LDO35 vmmc") != 0) {
		printf("PWR LDO35 not as wanted: stopping, card not started\n");
	} else {
		delay(50000);                   /* the supplies settle (Linux: enable_time + card power-up) */
		a40_sd_bringup();
	}
	printf("PWR stopped: reset in <60 s\n");
	(void)ml_set_interrupts_enabled(FALSE);
	for (;;) {
		__builtin_arm_wfe();
	}
}
'''
anchor = '\nstatic void\nexynos_wdt_init(void)\n{'
assert s.count(anchor) == 1
s = s.replace(anchor, sd + acpm + anchor, 1)
call_anchor = '''	PE_parse_boot_argn("wdt_secs", &exynos_wdt_secs, sizeof(exynos_wdt_secs));'''
s = s.replace(call_anchor, '\ta40_sd_power_probe();\n' + call_anchor, 1)
open(p, 'w').write(s)
print('sd power probe added to', p)

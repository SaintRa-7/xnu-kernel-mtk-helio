/*
 * gicprobe: does the A40's GIC-400 give a kernel at EL1 its timer and its signals? Answered on the
 * screen, one band a question, before S-Boot's kernel goes on (entry.S).
 *
 * MMU and caches off: every access is to device memory, 4- or 8-byte aligned, nothing unaligned, no
 * SIMD (built -mgeneral-regs-only -mstrict-align). No globals: position independent, stack only.
 * Interrupts stay masked at the core (PSTATE.I): GICC_IAR is read by polling, which works whether or
 * not the core takes the IRQ.
 *
 * Each band is drawn grey ("running") before its step and then given its colour, so a hang shows as
 * a grey band: the step that hung. Bands 180 lines high, 20 lines apart, from the top.
 */
#include <stdint.h>

#ifndef GICD
#define GICD            0x12301000UL    /* soc/exynos7904.toml gic_dist */
#define GICC            0x12302000UL    /* ... gic_cpu */
#define FB              0xEC000000UL    /* devices/a40/board.toml: ARGB8888, confirmed by fbtest */
#define PITCH           4320u
#define WIDTH           1080u
#define TICKS_PER_MS    26000u          /* the 26 MHz counter of the A40's device tree */
#endif

#define GICD_CTLR       0x000
#define GICD_ISENABLER0 0x100
#define GICD_ICENABLER0 0x180
#define GICD_ISPENDR0   0x200
#define GICD_ICPENDR0   0x280
#define GICD_ICACTIVER0 0x380
#define GICD_IPRIORITYR 0x400
#define GICD_ITARGETSR0 0x800
#define GICD_SGIR       0xf00
#define GICD_CPENDSGIR0 0xf10
#define GICD_SPENDSGIR0 0xf20
#define GICC_CTLR       0x000
#define GICC_PMR        0x004
#define GICC_BPR        0x008
#define GICC_IAR        0x00c
#define GICC_EOIR       0x010
#define EOIMODENS       (1u << 9)
#define PPI_VTIMER      27
#define SGI_TEST        1

#define GREEN           0xFF00C000u
#define RED             0xFFFF0000u
#define YELLOW          0xFFFFD000u
#define BLUE            0xFF0040FFu
#define MAGENTA         0xFFFF00FFu
#define GREY            0xFF808080u     /* running */
#define DARK            0xFF303030u     /* not tried */
#define WHITE           0xFFFFFFFFu

static inline uint32_t rd(uint64_t a) { return *(volatile uint32_t *)a; }
static inline void wr(uint64_t a, uint32_t v) { *(volatile uint32_t *)a = v; }
static inline void wr8(uint64_t a, uint8_t v) { *(volatile uint8_t *)a = v; }
static inline void sync(void) { __asm__ volatile("dsb sy; isb" ::: "memory"); }

static inline uint64_t cntpct(void)
{
	uint64_t v;
	__asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(v));
	return v;
}

static inline uint64_t cntvct(void)
{
	uint64_t v;
	__asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(v));
	return v;
}

static void vtimer(uint64_t cval, uint64_t ctl)
{
	__asm__ volatile("msr cntv_cval_el0, %0; msr cntv_ctl_el0, %1; isb" : : "r"(cval), "r"(ctl));
}

static void wait_ms(uint64_t ms)
{
	uint64_t end = cntpct() + ms * TICKS_PER_MS;
	while (cntpct() < end) {
	}
}

static void band(unsigned index, uint32_t colour)
{
	uint64_t pair = ((uint64_t)colour << 32) | colour;
	uint64_t line = FB + (uint64_t)index * 200 * PITCH;

	for (unsigned y = 0; y < 180; y++, line += PITCH) {
		for (unsigned x = 0; x < WIDTH; x += 2) {
			*(volatile uint64_t *)(line + 4 * x) = pair;
		}
	}
	sync();
}

/* Poll GICC_IAR for up to ms milliseconds for that interrupt; any other one is ended and skipped.
 * Returns the IAR value (with an SGI's sender) or 0 if it never came. */
static uint32_t take(uint32_t intid, uint64_t ms)
{
	uint64_t end = cntpct() + ms * TICKS_PER_MS;

	while (cntpct() < end) {
		uint32_t iar = rd(GICC + GICC_IAR);
		uint32_t id = iar & 0x3ff;

		if (id == intid) {
			return iar | 0x80000000u;   /* (so that SGI 0 from CPU 0 is not 0) */
		}
		if (id < 1020) {
			wr(GICC + GICC_EOIR, iar);  /* someone else's: end it, go on */
		}
	}
	return 0;
}

void probe_main(void)
{
	uint64_t el;
	uint32_t ctlr0, pmr0, bpr0, dctlr0, enabled0, iar;
	uint8_t me;

	/* 1. the exception level S-Boot leaves us at */
	band(0, GREY);
	__asm__ volatile("mrs %0, CurrentEL" : "=r"(el));
	el = (el >> 2) & 3;
	band(0, el == 1 ? BLUE : el == 2 ? MAGENTA : RED);

	/* 2. this core's CPU-interface bit (banked GICD_ITARGETSR0): exactly one bit */
	band(1, GREY);
	me = (uint8_t)(rd(GICD + GICD_ITARGETSR0) & 0xff);
	band(1, me != 0 && (me & (me - 1)) == 0 ? GREEN : RED);

	/* 3. what the firmware left: EOImodeNS */
	ctlr0 = rd(GICC + GICC_CTLR);
	pmr0 = rd(GICC + GICC_PMR);
	bpr0 = rd(GICC + GICC_BPR);
	dctlr0 = rd(GICD + GICD_CTLR);
	enabled0 = rd(GICD + GICD_ISENABLER0);
	band(2, ctlr0 & EOIMODENS ? YELLOW : GREEN);

	/* as the kernel's GICv2 driver sets itself up (gic_v3_irq.c, gic_v2_cpu_init) */
	wr(GICC + GICC_PMR, 0xff);
	wr(GICC + GICC_BPR, 0);
	wr(GICC + GICC_CTLR, (ctlr0 | 1u) & ~EOIMODENS);
	wr(GICD + GICD_CTLR, dctlr0 | 1u);
	wr8(GICD + GICD_IPRIORITYR + PPI_VTIMER, 0xa0);
	wr(GICD + GICD_ICPENDR0, 1u << PPI_VTIMER);
	wr(GICD + GICD_ICACTIVER0, 1u << PPI_VTIMER);
	wr(GICD + GICD_ISENABLER0, 1u << PPI_VTIMER);
	sync();

	/* 4. the virtual timer, PPI 27: taken through GICC_IAR? */
	band(3, GREY);
	vtimer(cntvct() + 10 * TICKS_PER_MS, 1);
	iar = take(PPI_VTIMER, 300);
	if (iar) {
		vtimer(0, 2);                       /* masked: it stops asking */
		wr(GICC + GICC_EOIR, iar & 0x1fff);
		sync();
		band(3, GREEN);
	} else {
		/* pending in the distributor but not given to us (another group, the priority), or not at all */
		band(3, rd(GICD + GICD_ISPENDR0) & (1u << PPI_VTIMER) ? YELLOW : RED);
		vtimer(0, 0);
	}

	/* 5. a second one after that EOI: the first was ended (EOImode really off) */
	if (iar) {
		band(4, GREY);
		vtimer(cntvct() + 10 * TICKS_PER_MS, 1);
		iar = take(PPI_VTIMER, 300);
		vtimer(0, 0);
		if (iar) {
			wr(GICC + GICC_EOIR, iar & 0x1fff);
			sync();
		}
		band(4, iar ? GREEN : RED);
	} else {
		band(4, DARK);
	}

	/* 6. a signal to ourselves (SGI 1, target list filter 2: "this core") */
	band(5, GREY);
	wr(GICD + GICD_CPENDSGIR0, 0xffu << (8 * SGI_TEST));
	wr8(GICD + GICD_IPRIORITYR + SGI_TEST, 0xa0);
	wr(GICD + GICD_ISENABLER0, 1u << SGI_TEST);
	sync();
	wr(GICD + GICD_SGIR, (2u << 24) | SGI_TEST);
	sync();
	iar = take(SGI_TEST, 100);
	if (iar) {
		wr(GICC + GICC_EOIR, iar & 0x1fff);
		sync();
		band(5, GREEN);
	} else {
		band(5, rd(GICD + GICD_SPENDSGIR0) & (0xffu << (8 * SGI_TEST)) ? YELLOW : RED);
	}

	/* as it was, for the kernel's own GIC driver */
	vtimer(0, 0);
	wr(GICD + GICD_ICPENDR0, 1u << PPI_VTIMER);
	wr(GICD + GICD_CPENDSGIR0, 0xffu << (8 * SGI_TEST));
	wr(GICD + GICD_ICENABLER0, ((1u << PPI_VTIMER) | (1u << SGI_TEST)) & ~enabled0);
	wr(GICD + GICD_ICACTIVER0, (1u << PPI_VTIMER) | (1u << SGI_TEST));
	wr(GICC + GICC_PMR, pmr0);
	wr(GICC + GICC_BPR, bpr0);
	wr(GICC + GICC_CTLR, ctlr0);
	wr(GICD + GICD_CTLR, dctlr0);
	sync();

	/* 7. handing over to the kernel; a few seconds to look at it all */
	band(6, WHITE);
	wait_ms(5000);
}

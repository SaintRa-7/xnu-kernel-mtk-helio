/*
 * Minimal GICv3 support for generic (non-Apple) ARMv8 boards.
 *
 * Open-source XNU has no interrupt controller driver: on Apple hardware that
 * is a kext (AppleInterruptController), and the timer arrives as FIQ. Here
 * everything is a Group 1 IRQ, which is what an EL1 guest gets from a stock
 * hypervisor or from QEMU's virt machine:
 *
 *   - the CPU interface is driven through the ICC_*_EL1 system registers
 *   - the EL1 virtual timer PPI is routed to the kernel's rtclock
 *   - with more than one processor (psci_smp.c), two software-generated
 *     interrupts carry the kernel's signals between them: cpu_signal() and
 *     the order to stop when the system goes back to the boot loader
 *   - a shared peripheral interrupt (SPI, numbers 32 to 1019) is a driver's once it
 *     is attached (gic_v3_spi_attach()): configured, routed to the processor that
 *     attaches it, enabled, and its handler called in interrupt context for each
 *     one that arrives, before it is ended
 *   - any other interrupt that fires is masked and counted, until a real
 *     driver registers a handler for it
 *
 * Every processor has its own CPU interface, redistributor frame and timer,
 * and sets them up for itself (gic_v3_irq_cpu_init(), from PE_init_cpu()).
 *
 * Registers come from the device tree node /arm-io/gic:
 *   reg = <distributor offset, size, redistributor offset, size>
 *
 * The same file drives a GICv2 (GIC-400, as on the Exynos 7904 of the Galaxy A40)
 * when /arm-io/gic is compatible with "arm,gic-400" (the loader writes that for a
 * SoC file with gic = "v2"); the functions keep their gic_v3_ names, which is
 * what the rest of the kernel calls. The differences, decided once at boot:
 *   - reg = <distributor offset, size, CPU interface offset, size>
 *   - the CPU interface is memory (GICC_*), not ICC_*_EL1 system registers, and
 *     GICC_IAR carries the SGI's sender in bits 12..10 beside the INTID in 9..0
 *   - SGIs and PPIs are banked per processor in the distributor itself: there
 *     are no redistributors
 *   - an SGI is sent through GICD_SGIR to a CPU-interface bit, which is not the
 *     MPIDR: each processor reads its own from the banked GICD_ITARGETSR0 when it
 *     sets itself up (as Linux and the a5xelte port do)
 *   - an SPI is routed with GICD_ITARGETSR, a byte of interface bits
 *   - this kernel runs non-secure: the group registers belong to the firmware
 *     (reads as 0, writes ignored), so they are left alone
 */
#include <mach/mach_types.h>
#include <kern/debug.h>
#include <kern/simple_lock.h>
#include <os/atomic_private.h>
#include <arm/cpu_data_internal.h>
#include <arm/cpu_internal.h>
#include <arm/machine_cpu.h>
#include <arm/machine_routines.h>
#include <arm/rtclock.h>
#include <arm64/psci_smp.h>
#include <arm64/proc_reg.h>
#include <pexpert/pexpert.h>
#include <pexpert/device_tree.h>
#include <pexpert/arm64/board_config.h>
#include <string.h>                     /* strnlen, strncmp: the device tree's compatible */

#if defined(GENERIC_GIC_V3_IRQ)

#define GICD_CTLR               0x0000
#define GICD_CTLR_ENABLE_G1NS   (1u << 1)
#define GICD_CTLR_ARE_NS        (1u << 4)
#define GICD_CTLR_RWP           (1u << 31)
#define GICD_IGROUPR(n)         (0x0080 + 4 * (n))
#define GICD_ISENABLER(n)       (0x0100 + 4 * (n))
#define GICD_ICENABLER(n)       (0x0180 + 4 * (n))
#define GICD_ICPENDR(n)         (0x0280 + 4 * (n))
#define GICD_ICACTIVER(n)       (0x0380 + 4 * (n))
#define GICD_IPRIORITYR(n)      (0x0400 + (n))
#define GICD_ICFGR(n)           (0x0c00 + 4 * (n))
#define GICD_IGRPMODR(n)        (0x0d00 + 4 * (n))
#define GICD_IROUTER(n)         (0x6000 + 8 * (n))

#define GICR_FRAME_SIZE         0x20000     /* RD_base + SGI_base per CPU */
#define GICR_TYPER              0x0008
#define GICR_TYPER_LAST         (1u << 4)
#define GICR_WAKER              0x0014
#define GICR_WAKER_PROCSLEEP    (1u << 1)
#define GICR_WAKER_CHILDASLEEP  (1u << 2)
#define GICR_SGI_BASE           0x10000
#define GICR_IGROUPR0           (GICR_SGI_BASE + 0x0080)
#define GICR_ISENABLER0         (GICR_SGI_BASE + 0x0100)
#define GICR_ICENABLER0         (GICR_SGI_BASE + 0x0180)
#define GICR_ICPENDR0           (GICR_SGI_BASE + 0x0280)
#define GICR_ICACTIVER0         (GICR_SGI_BASE + 0x0380)
#define GICR_IPRIORITYR(n)      (GICR_SGI_BASE + 0x0400 + (n))
#define GICR_IGRPMODR0          (GICR_SGI_BASE + 0x0d00)

#define GIC_SGI_SIGNAL          0           /* cpu_signal(): another processor wants this one's attention */
#define GIC_SGI_STOP            1           /* psci_smp_stop_here(): the system is going back to the boot loader */
#define GIC_INTID_VTIMER        27          /* EL1 virtual timer PPI */
#define GIC_INTID_SPI_MIN       32
#define GIC_INTID_SPURIOUS_MIN  1020
#define GIC_SPI_MOST            48          /* attached at a time */
#define GIC_PRIORITY_DEFAULT    0xa0

/*
 * MediaTek MT6768 / Helio G85 GICv3 physical base addresses:
 * Distributor (GICD):     0x0C000000
 * Redistributor (GICR):   0x0C040000
 */
#define MT6768_GICD_BASE        0x0C000000ULL
#define MT6768_GICR_BASE        0x0C040000ULL
#define MT6768_GICD_SIZE        0x10000ULL
#define MT6768_GICR_SIZE        0x200000ULL     /* 2 MB covers up to 16 redistributors (128 KB each) */

static vm_offset_t gicd_base, gicr_base;
static vm_size_t   gicr_size;
static vm_offset_t gicr_cpu_base[MAX_CPUS]; /* each processor's redistributor frame */

/* GICv2 (GIC-400): the CPU interface in memory, and the distributor's extra registers */
#define GICD_CTLR_ENABLE_V2     (1u << 0)   /* non-secure view: group 1 forwarding */
#define GICD_ITARGETSR(n)       (0x0800 + (n))
#define GICD_SGIR               0x0f00
#define GICD_CPENDSGIR(n)       (0x0f10 + 4 * (n))
#define GICC_CTLR               0x0000
#define GICC_CTLR_ENABLE        (1u << 0)   /* non-secure view: group 1 signalling */
#define GICC_CTLR_EOIMODENS     (1u << 9)   /* set: EOIR only drops the priority (and nobody writes DIR) */
#define GICC_PMR                0x0004
#define GICC_BPR                0x0008
#define GICC_IAR                0x000c
#define GICC_EOIR               0x0010
#define GICC_APR0               0x00d0
#define GICC_IAR_INTID          0x3ffu

static bool        gic_v2;                  /* /arm-io/gic is a GIC-400 */
static vm_offset_t gicc_base;               /* its CPU interface (each processor sees its own there) */
/* Each processor's MPIDR (the device tree's reg, cpu_phys_id) and its CPU-interface bit; 0: not up yet */
static struct {
	uint32_t phys_id;
	uint8_t  target;
} gic_v2_cpu[MAX_CPUS];

/*
 * Acknowledged, not yet EOI'd; 0: none. The signal between processors is interrupt 0 and reads
 * as 0 from ICC_IAR1_EL1, hence the mark: without it a core switched off in the middle of that
 * signal (which is where every core but one is during a panic) kept it active, and with the
 * active priority still set in its CPU interface the next kernel on that core saw no interrupt
 * at all.
 */
#define GIC_IAR_TAKEN           (1ULL << 63)
static uint64_t gic_active_iar[MAX_CPUS];
uint64_t        gic_unhandled_count;
uint32_t        gic_last_unhandled;

/*
 * The attached SPIs. A slot is filled before its interrupt is enabled and emptied after it has
 * been disabled and no handler of it runs any more (busy), so the handler path reads the table
 * without a lock.
 */
struct gic_spi {
	uint32_t intid;                     /* 0: a free slot */
	void   (*handler)(void *context, uint32_t intid);
	void    *context;
	uint32_t busy;                      /* handlers of it running now */
	uint64_t count;
};
static struct gic_spi gic_spi[GIC_SPI_MOST];
static decl_simple_lock_data(, gic_spi_lock);

void gic_v3_irq_cpu_init(void);
void gic_v3_irq_quiesce(void);
kern_return_t gic_v3_spi_attach(uint32_t intid, bool edge, void (*handler)(void *context, uint32_t intid), void *context);
void gic_v3_spi_mask(uint32_t intid);
void gic_v3_spi_unmask(uint32_t intid);
void gic_v3_spi_detach(uint32_t intid);
uint64_t gic_v3_spi_count(uint32_t intid);
void gic_v3_irq_cpu_shutdown(void);
void gic_v3_irq_signal(uint32_t phys_id);
void gic_v3_irq_signal_stop(uint32_t phys_id);

static inline uint32_t
gic_read32(vm_offset_t addr)
{
	return *(volatile uint32_t *)addr;
}

static inline void
gic_write32(vm_offset_t addr, uint32_t value)
{
	*(volatile uint32_t *)addr = value;
}

static void
gic_mask(uint32_t intid)
{
	if (intid < 32 && gic_v2) {
		gic_write32(gicd_base + GICD_ICENABLER(0), 1u << intid);   /* (banked: this processor's) */
	} else if (intid < 32) {
		gic_write32(gicr_cpu_base[cpu_number()] + GICR_ICENABLER0, 1u << intid);
	} else {
		gic_write32(gicd_base + GICD_ICENABLER(intid / 32), 1u << (intid % 32));
	}
}

/*
 * A software-generated interrupt for the processor with that MPIDR (its two
 * low affinity fields, as in the device tree's "reg").
 * ICC_SGI1R_EL1: Aff1 in [23:16], the interrupt in [27:24], and in [15:0] a
 * bit for every Aff0 addressed -- which is why Aff0 has to be below 16.
 */
static void
gic_send_sgi(uint32_t phys_id, uint32_t sgi)
{
	uint64_t aff0 = phys_id & 0xff, aff1 = (phys_id >> 8) & 0xff;

	if (gic_v2) {
		uint8_t target = 0;

		/*
		 * GICv2: by CPU-interface bit, which that processor found for itself when it came up.
		 * One that is not up has none, and nothing can reach it: say so rather than drop it.
		 */
		for (unsigned i = 0; i < MAX_CPUS; i++) {
			/* (acquire: pairs with the release in gic_v2_cpu_init(), which wrote phys_id first) */
			uint8_t bit = os_atomic_load(&gic_v2_cpu[i].target, acquire);

			if (bit != 0 && gic_v2_cpu[i].phys_id == phys_id) {
				target = bit;
				break;
			}
		}
		if (target == 0) {
			panic("gic: v2: no CPU interface known for MPIDR 0x%x (not up yet?)", phys_id);
		}
		__builtin_arm_dsb(DSB_ISHST);       /* what the signal is about, visible before it */
		/* GICD_SGIR: filter 0 (the list), the list in [23:16], the SGI in [3:0] */
		gic_write32(gicd_base + GICD_SGIR, ((uint32_t)target << 16) | (sgi & 0xf));
		return;
	}
	__builtin_arm_wsr64("ICC_SGI1R_EL1", ((uint64_t)sgi << 24) | (aff1 << 16) | (1ULL << (aff0 & 15)));
	__builtin_arm_isb(ISB_SY);
}

/* The platform's half of cpu_signal(): interrupt that processor (GenericARMCPU::signalCPU()). */
void
gic_v3_irq_signal(uint32_t phys_id)
{
	gic_send_sgi(phys_id, GIC_SGI_SIGNAL);
}

void
gic_v3_irq_signal_stop(uint32_t phys_id)
{
	gic_send_sgi(phys_id, GIC_SGI_STOP);
}

/* An SPI that a driver has attached: its handler called. false: nobody has it. */
static bool
gic_spi_handle(uint32_t intid)
{
	for (unsigned i = 0; i < GIC_SPI_MOST; i++) {
		struct gic_spi *spi = &gic_spi[i];

		if (os_atomic_load(&spi->intid, acquire) == intid) {
			os_atomic_inc(&spi->busy, acquire);
			if (os_atomic_load(&spi->intid, relaxed) == intid) {
				spi->count++;
				spi->handler(spi->context, intid);
			}
			os_atomic_dec(&spi->busy, release);
			return true;
		}
	}
	return false;
}

static void
gic_distributor_settle(void)
{
	if (gic_v2) {
		return;         /* a GICv2 takes a write at once: it has no RWP (bit 31 is reserved) */
	}
	while (gic_read32(gicd_base + GICD_CTLR) & GICD_CTLR_RWP) {
		/* wait for the change to take effect */
	}
}

void
gic_v3_spi_mask(uint32_t intid)
{
	if (gicd_base != 0 && intid >= GIC_INTID_SPI_MIN && intid < GIC_INTID_SPURIOUS_MIN) {
		gic_write32(gicd_base + GICD_ICENABLER(intid / 32), 1u << (intid % 32));
		gic_distributor_settle();
	}
}

void
gic_v3_spi_unmask(uint32_t intid)
{
	if (gicd_base != 0 && intid >= GIC_INTID_SPI_MIN && intid < GIC_INTID_SPURIOUS_MIN) {
		gic_write32(gicd_base + GICD_ISENABLER(intid / 32), 1u << (intid % 32));
	}
}

/*
 * A driver takes an SPI: edge- or level-triggered, Group 1, the default priority, routed to the
 * processor this runs on, and enabled. The handler runs in interrupt context, with interrupts off,
 * before the interrupt is ended; for a level-triggered one it has to quiet the source or mask the
 * interrupt (gic_v3_spi_mask()). Thread context.
 */
kern_return_t
gic_v3_spi_attach(uint32_t intid, bool edge, void (*handler)(void *context, uint32_t intid), void *context)
{
	uint64_t mpidr = __builtin_arm_rsr64("MPIDR_EL1");
	struct gic_spi *slot = NULL;
	uint32_t config;

	if (gicd_base == 0 || intid < GIC_INTID_SPI_MIN || intid >= GIC_INTID_SPURIOUS_MIN || handler == NULL) {
		return KERN_INVALID_ARGUMENT;
	}
	simple_lock(&gic_spi_lock, LCK_GRP_NULL);
	for (unsigned i = 0; i < GIC_SPI_MOST; i++) {
		if (gic_spi[i].intid == intid) {
			simple_unlock(&gic_spi_lock);
			return KERN_NAME_EXISTS;
		}
		if (slot == NULL && gic_spi[i].intid == 0 && gic_spi[i].busy == 0) {
			slot = &gic_spi[i];
		}
	}
	if (slot == NULL) {
		simple_unlock(&gic_spi_lock);
		return KERN_RESOURCE_SHORTAGE;
	}
	slot->handler = handler;
	slot->context = context;
	slot->count = 0;
	os_atomic_store(&slot->intid, intid, release);
	simple_unlock(&gic_spi_lock);

	gic_v3_spi_mask(intid);
	gic_write32(gicd_base + GICD_ICPENDR(intid / 32), 1u << (intid % 32));
	gic_write32(gicd_base + GICD_ICACTIVER(intid / 32), 1u << (intid % 32));
	if (!gic_v2) {
		/* (GICv2, non-secure: the group is the firmware's, and there is no IGRPMODR) */
		gic_write32(gicd_base + GICD_IGROUPR(intid / 32), gic_read32(gicd_base + GICD_IGROUPR(intid / 32)) | 1u << (intid % 32));
		gic_write32(gicd_base + GICD_IGRPMODR(intid / 32), gic_read32(gicd_base + GICD_IGRPMODR(intid / 32)) & ~(1u << (intid % 32)));
	}
	*(volatile uint8_t *)(gicd_base + GICD_IPRIORITYR(intid)) = GIC_PRIORITY_DEFAULT;
	config = gic_read32(gicd_base + GICD_ICFGR(intid / 16)) & ~(3u << (intid % 16 * 2));
	gic_write32(gicd_base + GICD_ICFGR(intid / 16), config | (edge ? 2u : 0u) << (intid % 16 * 2));
	if (gic_v2) {
		/* GICD_ITARGETSR: a byte of CPU-interface bits; this processor's own */
		*(volatile uint8_t *)(gicd_base + GICD_ITARGETSR(intid)) = gic_v2_cpu[cpu_number()].target;
	} else {
		/* GICD_IROUTER: Aff3 in [39:32], Aff2.Aff1.Aff0 in [23:0]; bit 31 (any processor) clear */
		*(volatile uint64_t *)(gicd_base + GICD_IROUTER(intid)) = (mpidr & 0xff00000000ull) | (mpidr & 0xffffff);
	}
	gic_distributor_settle();
	gic_v3_spi_unmask(intid);
	return KERN_SUCCESS;
}

/* ... and gives it back: disabled, nothing pending, and no handler of it running when this returns. */
void
gic_v3_spi_detach(uint32_t intid)
{
	gic_v3_spi_mask(intid);
	if (gicd_base != 0 && intid >= GIC_INTID_SPI_MIN && intid < GIC_INTID_SPURIOUS_MIN) {
		gic_write32(gicd_base + GICD_ICPENDR(intid / 32), 1u << (intid % 32));
	}
	for (unsigned i = 0; i < GIC_SPI_MOST; i++) {
		if (gic_spi[i].intid == intid) {
			os_atomic_store(&gic_spi[i].intid, 0, release);
			while (os_atomic_load(&gic_spi[i].busy, acquire) != 0) {
				/* a handler of it on another processor is finishing */
			}
		}
	}
}

/* How many have arrived since it was attached. */
uint64_t
gic_v3_spi_count(uint32_t intid)
{
	for (unsigned i = 0; i < GIC_SPI_MOST; i++) {
		if (gic_spi[i].intid == intid) {
			return gic_spi[i].count;
		}
	}
	return 0;
}

/* End an interrupt: the whole IAR value goes back (GICv2: with the SGI's sender). */
static void
gic_eoi(uint64_t iar)
{
	if (gic_v2) {
		gic_write32(gicc_base + GICC_EOIR, (uint32_t)iar);
		__builtin_arm_dsb(DSB_SY);
	} else {
		__builtin_arm_wsr64("ICC_EOIR1_EL1", iar);
	}
	__builtin_arm_isb(ISB_SY);
}

static void
gic_irq_handler(__unused void *target, __unused void *refCon, __unused void *nub, __unused int source)
{
	int cpu = cpu_number();

	for (;;) {
		uint64_t iar;
		uint32_t intid;

		if (gic_v2) {
			iar = gic_read32(gicc_base + GICC_IAR);     /* (an SGI's sender in 12..10) */
			intid = (uint32_t)iar & GICC_IAR_INTID;
		} else {
			iar = __builtin_arm_rsr64("ICC_IAR1_EL1");
			intid = (uint32_t)(iar & 0xffffff);
		}

		if (intid >= GIC_INTID_SPURIOUS_MIN) {
			break;
		}
		gic_active_iar[cpu] = iar | GIC_IAR_TAKEN;

		if (intid == GIC_INTID_VTIMER) {
			/* same sequence as the FIQ path in sleh_fiq() */
			getCpuDatap()->cpu_decrementer = -1; /* Large */
			rtclock_intr(TRUE);
		} else if (intid == GIC_SGI_SIGNAL) {
			cpu_signal_handler();
		} else if (intid == GIC_SGI_STOP) {
			/* comes back only if nobody has in fact asked for that */
			psci_smp_stop_here();
		} else if (intid >= GIC_INTID_SPI_MIN && gic_spi_handle(intid)) {
			/* a driver's */
		} else {
			/* nobody owns this interrupt yet: keep it from storming */
			gic_mask(intid);
			gic_unhandled_count++;
			gic_last_unhandled = intid;
		}

		gic_eoi(iar);
		gic_active_iar[cpu] = 0;
	}
}

/*
 * Leave the controller in a state another environment can take over from:
 * finish any interrupt that this processor acknowledged but did not complete.
 * Used when control goes back to the boot loader (see loader_return.c), and
 * by a processor that is about to be switched off for that (psci_smp.c).
 */
void
gic_v3_irq_quiesce(void)
{
	int cpu;

	if (gicd_base == 0) {
		return;         /* as early as this there is no interrupt, nor a cpu number to ask for */
	}
	cpu = cpu_number();
	/* (what drivers had of the shared interrupts goes with this kernel: none of them may fire under the loader) */
	for (unsigned i = 0; i < GIC_SPI_MOST; i++) {
		uint32_t intid = gic_spi[i].intid;

		if (intid != 0) {
			gic_write32(gicd_base + GICD_ICENABLER(intid / 32), 1u << (intid % 32));
		}
	}
	if (gic_active_iar[cpu] != 0) {
		gic_eoi(gic_active_iar[cpu] & ~GIC_IAR_TAKEN);
		gic_active_iar[cpu] = 0;
	}
}

/*
 * This processor is leaving for good: the firmware is about to be asked to switch it off
 * (psci_smp_cpu_off(), and the boot processor in the loader's stub when the kernel has a core of
 * its own). Nothing may be left that could interrupt it. The redistributor outlives the core, and
 * so does what is pending in it: the "stop" signal that reached a core whose interrupts were off
 * (every core is in that state while another one panics), or its timer. A core asked to go with
 * an interrupt pending and the CPU interface still passing it on does not go cleanly, and the
 * next kernel that is started on it hangs.
 */
void
gic_v3_irq_cpu_shutdown(void)
{
	vm_offset_t gicr;

	if (gicd_base == 0) {
		return;
	}
	gic_v3_irq_quiesce();
	if (gic_v2) {
		/* the banked SGI/PPI registers are this processor's; then its CPU interface, off */
		gic_write32(gicd_base + GICD_ICENABLER(0), 0xffffffffu);
		gic_write32(gicd_base + GICD_ICPENDR(0), 0xffffffffu);      /* (PPIs; SGIs below) */
		for (unsigned n = 0; n < 4; n++) {
			gic_write32(gicd_base + GICD_CPENDSGIR(n), 0xffffffffu);
		}
		gic_write32(gicd_base + GICD_ICACTIVER(0), 0xffffffffu);
		gic_write32(gicc_base + GICC_CTLR, gic_read32(gicc_base + GICC_CTLR) & ~GICC_CTLR_ENABLE);
		__builtin_arm_dsb(DSB_SY);
		__builtin_arm_isb(ISB_SY);
		return;
	}
	gicr = gicr_cpu_base[cpu_number()];
	if (gicr != 0) {
		gic_write32(gicr + GICR_ICENABLER0, 0xffffffffu);
		gic_write32(gicr + GICR_ICPENDR0, 0xffffffffu);
		gic_write32(gicr + GICR_ICACTIVER0, 0xffffffffu);
	}
	__builtin_arm_wsr64("ICC_IGRPEN1_EL1", 0);
	__builtin_arm_isb(ISB_SY);
}

static vm_offset_t
gic_find_redistributor(void)
{
	uint64_t mpidr = __builtin_arm_rsr64("MPIDR_EL1");
	/* GICR_TYPER[63:32] packs Aff3.Aff2.Aff1.Aff0 */
	uint32_t affinity = (uint32_t)(((mpidr >> 32) & 0xff) << 24 | (mpidr & 0xffffff));

	for (vm_offset_t frame = gicr_base; frame + GICR_FRAME_SIZE <= gicr_base + gicr_size; frame += GICR_FRAME_SIZE) {
		uint64_t typer = *(volatile uint64_t *)(frame + GICR_TYPER);

		if ((uint32_t)(typer >> 32) == affinity) {
			return frame;
		}
		if (typer & GICR_TYPER_LAST) {
			break;
		}
	}
	panic("gic: no redistributor for MPIDR 0x%llx", mpidr);
}

/* Is the device tree's compatible (a list of strings) one of a GICv2's? */
static bool
gic_dt_is_v2(char const *list, unsigned int size)
{
	static char const *const v2_names[] = { "arm,gic-400", "arm,cortex-a15-gic", "arm,cortex-a9-gic" };
	unsigned int at = 0;

	while (at < size) {
		char const *name = list + at;
		size_t length = strnlen(name, size - at);

		for (unsigned i = 0; i < sizeof(v2_names) / sizeof(v2_names[0]); i++) {
			if (length == strlen(v2_names[i]) && strncmp(name, v2_names[i], length) == 0) {
				return true;
			}
		}
		at += (unsigned int)length + 1;
	}
	return false;
}

/*
 * A GICv2 processor sets itself up: its CPU-interface bit, its banked SGIs and PPIs, its CPU
 * interface. The same steps as below for a GICv3, in a GIC-400's registers.
 */
static void
gic_v2_cpu_init(int cpu)
{
	uint32_t mine = 1u << GIC_INTID_VTIMER;
	/* GICD_ITARGETSR0..7 are banked and read as the reading processor's own bit, in every byte */
	uint8_t target = (uint8_t)(gic_read32(gicd_base + GICD_ITARGETSR(0)) & 0xff);

	if (target == 0 || (target & (target - 1)) != 0) {
		panic("gic: v2: cpu %d reads 0x%x as its CPU-interface bit", cpu, target);
	}
	gic_v2_cpu[cpu].phys_id = (uint32_t)(__builtin_arm_rsr64("MPIDR_EL1") & 0xffffff);

	if (ml_get_cpu_count() > 1) {
		uint32_t sgis = (1u << GIC_SGI_SIGNAL) | (1u << GIC_SGI_STOP);

		/* the same reasons as below: an earlier kernel's signal left active, or never taken */
		gic_write32(gicd_base + GICD_ICACTIVER(0), sgis);
		gic_write32(gicd_base + GICD_CPENDSGIR(0), 0xffffu);       /* SGIs 0 and 1, from any sender */
		*(volatile uint8_t *)(gicd_base + GICD_IPRIORITYR(GIC_SGI_SIGNAL)) = GIC_PRIORITY_DEFAULT;
		*(volatile uint8_t *)(gicd_base + GICD_IPRIORITYR(GIC_SGI_STOP)) = GIC_PRIORITY_DEFAULT;
		mine |= sgis;
	}

	/* Virtual timer PPI (and those): default priority, enabled. Their group is the firmware's. */
	*(volatile uint8_t *)(gicd_base + GICD_IPRIORITYR(GIC_INTID_VTIMER)) = GIC_PRIORITY_DEFAULT;
	gic_write32(gicd_base + GICD_ISENABLER(0), mine);

	/* Distributor: forwarding on (normally already so) */
	uint32_t ctlr = gic_read32(gicd_base + GICD_CTLR);
	if (!(ctlr & GICD_CTLR_ENABLE_V2)) {
		gic_write32(gicd_base + GICD_CTLR, ctlr | GICD_CTLR_ENABLE_V2);
	}

	/*
	 * CPU interface: no priority active, all priorities, no grouping, on -- and EOImodeNS clear, or
	 * EOIR would only drop the priority and the first timer interrupt would also be the last.
	 */
	gic_write32(gicc_base + GICC_APR0, 0);
	gic_write32(gicc_base + GICC_PMR, 0xff);
	gic_write32(gicc_base + GICC_BPR, 0);
	gic_write32(gicc_base + GICC_CTLR, (gic_read32(gicc_base + GICC_CTLR) | GICC_CTLR_ENABLE) & ~GICC_CTLR_EOIMODENS);
	__builtin_arm_dsb(DSB_SY);
	__builtin_arm_isb(ISB_SY);

	/* last: from now on another processor can signal this one */
	os_atomic_store(&gic_v2_cpu[cpu].target, target, release);

	ml_install_interrupt_handler(NULL, 0, NULL, gic_irq_handler, NULL);
	kprintf("gic: v2, distributor %p, CPU interface %p, cpu %d (MPIDR 0x%x) is interface bit 0x%x, virtual timer on PPI %d\n",
	    (void *)gicd_base, (void *)gicc_base, cpu, gic_v2_cpu[cpu].phys_id, target, GIC_INTID_VTIMER);
}

/* Per-CPU bring-up: every processor calls this for itself, the boot processor first. */
void
gic_v3_irq_cpu_init(void)
{
	int cpu = cpu_number();
	vm_offset_t gicr;
	uint32_t mine = 1u << GIC_INTID_VTIMER;

	if (gicd_base == 0) {
		DTEntry entry;
		void const *prop;
		unsigned int prop_size;
		uint64_t dist_paddr = MT6768_GICD_BASE;
		uint64_t dist_size = MT6768_GICD_SIZE;
		uint64_t redist_paddr = MT6768_GICR_BASE;      /* (GICv2: the CPU interface) */
		uint64_t redist_size = MT6768_GICR_SIZE;

		if (SecureDTLookupEntry(NULL, "/arm-io/gic", &entry) == kSuccess &&
		    SecureDTGetProperty(entry, "reg", &prop, &prop_size) == kSuccess &&
		    prop_size >= 4 * sizeof(uint64_t)) {
			uint64_t const *reg = prop;
			vm_offset_t soc_base = pe_arm_get_soc_base_phys();
			uint64_t io_size = 0x01000000ULL;
			DTEntry arm_io;
			void const *ranges;
			unsigned int ranges_size;

			/*
			 * reg is an offset in /arm-io's window (the loaders write it so: loader/mtkloader.c,
			 * loader/sboot/xnu.h), unless it lies beyond the window: then it's taken as an address.
			 * The window's size is /arm-io's ranges[2]. (A fixed 16 MB here took the Galaxy A40's
			 * 0x2301000 for an address: an external abort at its first access, 2026-11-26.)
			 */
			if (SecureDTLookupEntry(NULL, "/arm-io", &arm_io) == kSuccess &&
			    SecureDTGetProperty(arm_io, "ranges", &ranges, &ranges_size) == kSuccess &&
			    ranges_size >= 3 * sizeof(uint64_t) && ((uint64_t const *)ranges)[2] != 0) {
				io_size = ((uint64_t const *)ranges)[2];
			}
			dist_paddr = (reg[0] >= io_size) ? reg[0] : (soc_base + reg[0]);
			dist_size = reg[1];
			redist_paddr = (reg[2] >= io_size) ? reg[2] : (soc_base + reg[2]);
			redist_size = reg[3];
			if (SecureDTGetProperty(entry, "compatible", &prop, &prop_size) == kSuccess) {
				gic_v2 = gic_dt_is_v2(prop, prop_size);
			}
		} else {
			kprintf("gic: using default MT6768 GICv3 addresses (GICD=0x%llx, GICR=0x%llx)\n",
			    dist_paddr, redist_paddr);
		}

		simple_lock_init(&gic_spi_lock, 0);
		gicd_base = ml_io_map(dist_paddr, dist_size);
		if (gic_v2) {
			gicc_base = ml_io_map(redist_paddr, redist_size);
		} else {
			gicr_base = ml_io_map(redist_paddr, redist_size);
			gicr_size = redist_size;
		}
		if (gicd_base == 0 || (gic_v2 ? gicc_base : gicr_base) == 0) {
			panic("gic: cannot map the distributor/%s (GICD=0x%llx, 0x%llx)",
			    gic_v2 ? "CPU interface" : "redistributor", dist_paddr, redist_paddr);
		}
		/* before the first access: if that one faults (the Galaxy A40's first run that got this far
		 * ended in an external abort here or near, 2026-11-26), the panic's far is one of these */
		kprintf("gic: %s: distributor 0x%llx+0x%llx at %p, %s 0x%llx+0x%llx at %p\n", gic_v2 ? "v2" : "v3",
		    dist_paddr, dist_size, (void *)gicd_base, gic_v2 ? "CPU interface" : "redistributors",
		    redist_paddr, redist_size, (void *)(gic_v2 ? gicc_base : gicr_base));
	} else if (gic_v2 ? gic_v2_cpu[cpu].target != 0 : gicr_cpu_base[cpu] != 0) {
		return;
	}
	if (gic_v2) {
		gic_v2_cpu_init(cpu);
		return;
	}

	/* System-register CPU interface */
	__builtin_arm_wsr64("ICC_SRE_EL1", __builtin_arm_rsr64("ICC_SRE_EL1") | 1);
	__builtin_arm_isb(ISB_SY);

	gicr = gicr_cpu_base[cpu] = gic_find_redistributor();

	uint32_t waker = gic_read32(gicr + GICR_WAKER);
	if (waker & (GICR_WAKER_PROCSLEEP | GICR_WAKER_CHILDASLEEP)) {
		gic_write32(gicr + GICR_WAKER, waker & ~GICR_WAKER_PROCSLEEP);
		while (gic_read32(gicr + GICR_WAKER) & GICR_WAKER_CHILDASLEEP) {
			/* spin until the redistributor is awake */
		}
	}

	/*
	 * The interrupts between processors, where there is more than one. A core that an earlier
	 * kernel switched off in the middle of one (a return to the boot loader, started again
	 * since) may still have it marked active, and would then never see another.
	 */
	if (ml_get_cpu_count() > 1) {
		uint32_t sgis = (1u << GIC_SGI_SIGNAL) | (1u << GIC_SGI_STOP);

		gic_write32(gicr + GICR_ICACTIVER0, sgis);
		gic_write32(gicr + GICR_ICPENDR0, sgis);        /* ... or one that it never took */
		*(volatile uint8_t *)(gicr + GICR_IPRIORITYR(GIC_SGI_SIGNAL)) = GIC_PRIORITY_DEFAULT;
		*(volatile uint8_t *)(gicr + GICR_IPRIORITYR(GIC_SGI_STOP)) = GIC_PRIORITY_DEFAULT;
		mine |= sgis;
	}

	/* Virtual timer PPI (and those): Group 1 (IRQ), default priority, enabled */
	gic_write32(gicr + GICR_IGROUPR0, gic_read32(gicr + GICR_IGROUPR0) | mine);
	gic_write32(gicr + GICR_IGRPMODR0, gic_read32(gicr + GICR_IGRPMODR0) & ~mine);
	*(volatile uint8_t *)(gicr + GICR_IPRIORITYR(GIC_INTID_VTIMER)) = GIC_PRIORITY_DEFAULT;
	gic_write32(gicr + GICR_ISENABLER0, mine);

	/* Distributor: affinity routing, Group 1 enabled (normally already so) */
	uint32_t ctlr = gic_read32(gicd_base + GICD_CTLR);
	if ((ctlr & (GICD_CTLR_ENABLE_G1NS | GICD_CTLR_ARE_NS)) != (GICD_CTLR_ENABLE_G1NS | GICD_CTLR_ARE_NS)) {
		gic_write32(gicd_base + GICD_CTLR, ctlr | GICD_CTLR_ENABLE_G1NS | GICD_CTLR_ARE_NS);
		while (gic_read32(gicd_base + GICD_CTLR) & GICD_CTLR_RWP) {
			/* wait for the write to take effect */
		}
	}

	/*
	 * CPU interface: accept all priorities, no preemption grouping, Group 1 on. And no priority
	 * active: a core that the firmware switches off and on again need not lose that, and a
	 * kernel that left in the middle of an interrupt without ending it would leave this one
	 * waiting for an end that never comes.
	 */
	__builtin_arm_wsr64("ICC_AP1R0_EL1", 0);
	__builtin_arm_wsr64("ICC_PMR_EL1", 0xff);
	__builtin_arm_wsr64("ICC_BPR1_EL1", 0);
	__builtin_arm_wsr64("ICC_IGRPEN1_EL1", 1);
	__builtin_arm_isb(ISB_SY);

	ml_install_interrupt_handler(NULL, 0, NULL, gic_irq_handler, NULL);
	kprintf("gic: v3, distributor %p, cpu %d's redistributor %p, virtual timer on PPI %d\n",
	    (void *)gicd_base, cpu, (void *)gicr, GIC_INTID_VTIMER);
}

#endif /* GENERIC_GIC_V3_IRQ */

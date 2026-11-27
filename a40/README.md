# a40: Samsung Galaxy A40 (SM-A405F)

| | |
| --- | --- |
| SoC | Samsung Exynos 7904 (`soc/exynos7904.toml`): 6× Cortex-A53 + 2× Cortex-A73, GIC-400 |
| Panel | 1080 x 2340, ARGB8888, pitch 4320; video mode (Samsung S6E8FC0 AMOLED, 60 Hz, 4 DSI lanes) |
| Storage | eMMC (DW-MSHC dwmmc0); the system image is meant to go on the microSD card (dwmmc2) |
| Verified | 2026-11-24 on one SM-A405FN (bootloader A405FNXXU4CWC3, CherishOS 4.12 / Android 13), against branch `a40-exynos7904` on `fa0e15f` |

## What works

- **Our code runs before the kernel, under S-Boot** (2026-11-24, `fbtest`). A 344-byte stub in front
  of CherishOS's kernel in `boot` painted four bands at `0xEC000000`, waited 3 s, moved the kernel to
  its load address and entered it. The bands showed red, green, blue and white and were straight, and
  CherishOS then booted completely (`sys.boot_completed = 1`). The stub and its tests live outside the
  repository, in the porter's `a40-hackios/fbtest/`.
- **sboot, the S-Boot loader, runs** (2026-11-24, `loader/sboot`, milestone 1). It shows its console,
  reads S-Boot's device tree without root (`0x8a000000`; 3 RAM banks, 4028 MB; 9 reserved regions),
  reports EL1, MPIDR `0x100` and CNTFRQ 26 MHz, reads Volume Down (GPA1 bit 6, active low: DAT `0xf2`
  released, `0xb2` held), and boots CherishOS. **S-Boot loaded it at `0x8015c000`, not at a fixed
  base + `0x80000`.**
- **sboot reads the eMMC** (2026-11-24, commit `678953f`):
  - DW-MSHC 2.70a with a 64-bit FIFO at `+0x200`
  - the GPT's 32 partitions, CRCs right; `boot` at block `0x37800` reads `ANDROID!`
  - with Volume Down held, the XNU path read the payload header at the tail of `cache` (none
    there), then Android started
- **The watchdog resets the phone** (2026-11-24, commit `e74a083`, a hang-test build). The watchdog
  at `0x10060000` counts at 26 MHz / 128 / prescaler, as computed. With bit 24 cleared in the PMU's
  `DISABLE_WDT`/`MASK_WDT_RESET`, it reset the phone 20 s after being armed, and the next boot read
  `RST_STAT` bit 24 set. **S-Boot leaves it running** (`WTCON 0x8021`) **with its reset blocked**
  (both PMU registers `0xffffffff`).
- **The RAM keeps its contents across the watchdog's reset** (2026-11-24, commit `14a290a`,
  `prevlog.h`). sboot's log at `0x8FFF80000` (the last 512 KB of XNU's bank) came back whole after
  the reset: 2188 bytes, the sum right. This is the log channel the A40 lacked. A software reset
  (`adb reboot`) reads `RST_STAT 0x20000000`; the watchdog's reads `0x1000000`.
- **The GIC-400 gives an EL1 kernel its timer and its signals** (2026-11-24, `gicprobe`). Set up
  as `gic_v3_irq.c`'s GICv2 path does, the boot core:
  - reads one CPU-interface bit
  - finds EOImodeNS off
  - takes the virtual timer's PPI 27 through `GICC_IAR`, and a second one after EOI
  - receives an SGI sent to itself
  
  S-Boot enters at EL1.
- **The hardware description matches the phone.** `tools/devicetree.py` on the live tree (read under
  TWRP) reports nothing that differs from `soc/exynos7904.toml`: the GIC-400 at
  `0x12301000`/`0x12302000`, the `mpidr` list, big cores 6 and 7, PSCI over SMC, the UART at
  `0x13820000` (the only one that is on), and the framebuffer.
- **Written, compiled, not yet run:**
  - the loader's GICv2 code: the device tree, EOImode, the timer probe, the IRQ handler and the
    watcher's report
  - the kernel's GICv2 driver (`gic_v3_irq.c`, chosen at boot from `/arm-io/gic`)

## What does not

The port can't start XNU before these exist:

- **XNU from sboot:** sboot (milestone 1) boots only Android. Still to do: carrying or reading the
  XNU payload, the Apple-format device tree, `boot_args`, and the jump.
- **XNU's log:** Android has no ramoops node, an empty `/sys/fs/pstore` and no `/proc/last_kmsg`,
  but sboot's kept RAM works (above). XNU doesn't write into it yet: its panic log (pram) and its
  early console still have to be shown by sboot after the reset.
- **The other cores:** their CPU-interface bits, and PSCI `CPU_ON` with the `mpidr` list, are
  untested.
- **Storage:** a DW-MSHC driver for the eMMC and the microSD card.
- **Touch:** a Zinitix ZT7548 on I2C_4, with no driver. Its firmware isn't in `/vendor/firmware`; it
  is probably built into Samsung's kernel.
- **Keys:** GPIO keys on GPA1 (vol− 6, vol+ 5, power 7), with no PMIC keypad.
- **GPU:** a Mali-G71 MP2; the existing driver is for a G52.
- **Radios:** Wi-Fi, Bluetooth and the modem are Samsung parts (SCSC, Shannon) with no path.

## Where the values are from

- **Samsung's A40 kernel source:** `arch/arm64/boot/dts/exynos/exynos7885.dts`,
  `exynos7885-rmem.dtsi`, `exynos7904-a40_common.dtsi`, `display-lcd_a40_common.dtsi` and
  `arch/arm64/configs/exynos7885-a40_defconfig` of
  github.com/kevios12/android_kernel_samsung_universal7885 (branch Nameless).
- **The phone:**
  - over adb without root under CherishOS: `getprop`, `/proc/cmdline`, `/proc/cpuinfo`, the input
    devices
  - as root under TWRP 3.7.0: `/sys/firmware/fdt`, `/proc/iomem`
  
  Where the phone and the source disagree, `board.toml` says so and keeps the phone's value: the RAM
  bank sizes, the modem size, the CP log address.
- **Not trustworthy:** CherishOS reports `flash.locked=1` and `verifiedbootstate=green` through
  `getprop`, but `/proc/cmdline` says `warranty_bit=1` and TWRP sees `orange`.

## Yours to bring

These come off your own phone and never go in the repository:

- the live device tree (`cat /sys/firmware/fdt` as root, under TWRP)
- `/proc/iomem`
- a backup of `boot` (and `dtb`, `dtbo`, `recovery`, `vbmeta`)
- the touch firmware, if the controller needs one uploaded
- the stock firmware for an Odin restore (`A405FNXXU4CWC3`)

Where the port stands, what was seen on the phone and what comes next: [bringup/STATUS.md](bringup/STATUS.md).

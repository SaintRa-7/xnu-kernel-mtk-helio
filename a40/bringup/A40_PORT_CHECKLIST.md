# HackiOS → Samsung Galaxy A40 (SM-A405F, Exynos 7904): port checklist

Research notes, made without the phone. **Nothing here has been built or tested on hardware.**
Each value cites the file it was read from. The phone's own live device tree (§6) must confirm a value
before any code uses it.

Sources downloaded to `sources/` (zip archives, since git isn't installed on this PC):

| Folder | Repo | What it is |
|---|---|---|
| `a40-kernel-ref/` | kevios12/android_kernel_samsung_universal7885 (branch `Nameless`) | Samsung's A40 Linux 4.4 kernel. Only the DTS, dt-bindings and the A40 defconfig were extracted. |
| `s8-fork/` | kingdotlol/hackios-xnu-kernel | Galaxy S8 fork. Its `xnu/patches/0082–0123` also hold an **a5xelte** (Galaxy A5 2016, Exynos 7580) port. |
| `mtk-helio/` | oosexgang/xnu-kernel-mtk-helio | The official non-Qualcomm port: a data-driven chainloader plus board/SoC files. |
| `hakios-uefi/` | oosexgang/hakios-uefi | U-Boot-based EFI path (alternative boot chain). |

---

## 1. Verdict in one paragraph

The A40 is a better fit than the S8 for one reason: the **a5xelte series** already solved the three
hardest Exynos-specific pieces for a chip family very close to the A40's. Those are the GIC-400
(GICv2) interrupt controller, read-only DesignWare eMMC, and a DECON framebuffer console. The
**MediaTek port** shows the best boot chain to copy: a chainloader in front of Android's own
kernel, Android by default, XNU on request. On Samsung that chain is unusually safe, because
**Download Mode lives in the bootloader, not in `boot`**: a broken boot image is always fixable
with Odin. What's left is real engineering:
- a loader for Samsung's S-Boot
- GICv2 support across all 8 cores
- a non-zero boot cluster
- a log channel
- a Zinitix touch driver

Expect months, not days. A minimum usable result means the lock screen, drawn by the CPU, with touch.

---

## 2. A40 hardware map (from the Linux source)

All from `a40-kernel-ref/arch/arm64/boot/dts/exynos/exynos7885.dts` unless noted. Linux treats the
7904 as `SOC_EXYNOS7885` plus the `SOC_EXYNOS7884` variant (`exynos7885-a40_defconfig`). The A40
board files are **overlays** (`/plugin/`, `exynos7904-a40_*.dts`) applied on top of the 7885 SoC tree.

### Core platform

| Item | Value | Note |
|---|---|---|
| CPUs | 6× Cortex-A53 + 2× Cortex-A73 | ARMv8.0: no PAC, no LSE. The a5xelte `-march=armv8-a+crypto` fits. |
| MPIDR / `reg` | A53: `0x100 0x101 0x102 0x103 0x200 0x201`; A73: `0x000 0x001` | **The boot core is `0x100` (cluster 1)**, not 0. The cluster is in Aff1 (shift 8) and the core in Aff0, so neither the MTK `core << 8` scheme nor the a5xelte numbering fits as-is. |
| PSCI | `method = "smc"` | `cpu_suspend 0xC4000001`, `cpu_off 0x84000002` |
| Interrupt controller | **GIC-400 (GICv2)**, `arm,cortex-a15-gic` | GICD `0x12301000`, GICC `0x12302000`, GICH `0x12304000`, GICV `0x12306000`. **The official HackiOS kernel supports GICv3 only.** a5xelte patch `0086` adds GICv2. |
| Arch timer | 26 MHz; PPIs 13/14/11/10 | The virtual timer is PPI 11 = **INTID 27**, the same as `A5XELTE_VTIMER_INTID`. |
| Watchdog | `0x10060000` (`samsung,exynos8-wdt`), SPI 233 | |
| Chip ID | `0x10000000` | |
| Suggested `io_base` / `io_size` | `0x10000000` / `0x05000000` | Covers chipid through the ABOX SRAM (`0x14B00000`). Must be non-zero (see `s8-fork/docs/PORTING.md`). |

### Memory (S-Boot fills in the real sizes at boot, so read them from the phone)

| Region | Address / size | Source |
|---|---|---|
| DRAM bank 0 | `0x80000000`, `0x3DA00000` in source | `memory@80000000` |
| DRAM bank 1 | `0xC0000000`, `0x40000000` | `memory@C0000000` |
| DRAM above 4 GB | `0x880000000`, size 0 in source | Filled in by the bootloader on 4 GB / 6 GB models |
| **Bootloader framebuffer** | **`0xEC000000`, `0x1400000` (20 MB)** | `fb_handover` in `exynos7885-rmem.dtsi`, the best candidate for `fb_base` |
| `/memreserve/` | `0xE0000000`, `0xD00000` | `exynos7885-rmem.dtsi` |
| Modem / CP log / GNSS | `0xF5400000`+`0x8800000`, `0xFDC00000`+`0x2000000`, `0xFFC00000`+`0x400000` | Keep XNU out of these |
| TIMA | `0xB8000000`, `0x200000` | |
| `sec_debug_magic` | `0x80000000`, `0x1000` | |
| `seclog` | `0xC0000000`, `0x80000` | Samsung's own RAM log, a possible log channel (§4.4) |
| Wi-Fi/BT, ABOX | `0xE9000000`, `0xE9400000` (`0x400000` each) | |

### Peripherals

| Part | Hardware | Address / pins | Source |
|---|---|---|---|
| Display | DECON-F → MIPI DSI, 4 lanes → **Samsung S6E8FC0 AMOLED 1080×2340 @ 60 Hz, video mode** | DECON `0x14860000`, DSIM `0x148C0000` | `display-lcd_a40_common.dtsi`. In video mode, pixels written to the framebuffer appear by themselves, which avoids a problem the MTK guide warns about. |
| Internal storage | eMMC on DW-MSHC `dwmmc_0` | `0x13500000` (+ cmdq `0x13508000`), SPI 146 | The same IP family as a5xelte's `a5xelte_emmc.c`. The A40 adds an FMP/SMU inline-crypto block. |
| microSD | DW-MSHC `dwmmc_2` | `0x13550000` | **Proposed home for `system.apfs`** (§4.6) |
| Touch | **Zinitix ZT7548** (`zinitix,bt532_ts_device`) | I2C_4 `0x13870000` (`s3c2440-i2c` type), addr `0x20`, IRQ GPA0[0], FW `tsp_zinitix/zt7548_a40.fw` | `exynos7904-a40_common.dtsi:1141–1165` |
| Keys | gpio-keys: Vol− GPA1[6], Vol+ GPA1[5], Power GPA1[7] | GPA bank in `pinctrl_0` `0x11CB0000` (alive) | `exynos7904-a40_common.dtsi:468–497` |
| GPU | Mali-G71 MP2 (Bifrost, first generation) | `0x11500000` +`0x5000`, SPI 159 (JOB/MMU/GPU) | `exynos7885-mali_common.dtsi`. The MTK port drives a Mali-G52 (also Bifrost) with Mesa panfrost, so it's related but not identical. |
| Debug UART | `serial_2` (`ecduart`) `0x13820000`, Samsung UART (not PL011) | | Physically reachable only with a Samsung "JIG"/UART cable through USB-C. **Unverified for the A40.** |
| PMIC / charger | S2MPU08 over SPEEDY `0x11CE0000`; S2MU106 charger | | Needed later for the battery gauge and charging |
| USB | DWC3 `0x13600000` | | A USB log/network channel, as in the sweet patches `0072–0077` |
| Wi-Fi / BT | Samsung SCSC (`CONFIG_SCSC_*`) | | **No driver exists in any HackiOS tree. Treat it as out of reach.** |
| Modem | Shannon (`modem_if`) | | Out of reach |

### Boot image (from `kevios12/android_device_samsung_a40-twrp` BoardConfig.mk)

`header_version 1`, pagesize 2048, base `0x10000000`, kernel offset `0x8000`, ramdisk offset
`0x01000000`, tags offset `0x100`, board name `SRPSA10A004RU`. The DTB and DTBO sit in separate
partitions. **This base is almost certainly not where S-Boot really puts the kernel** (DRAM starts
at `0x80000000`). The real address shows as "Kernel code" in the phone's `/proc/iomem`.

---

## 3. What already exists that the A40 can reuse

| Need | Closest existing work | Fit |
|---|---|---|
| GICv2 interrupts | `s8-fork/xnu/patches/0086-a5xelte-gicv2-platform.patch`, `0114-…sgi-intid` | Good. Same GIC-400, same timer INTID 27. **But** it is single-core: `signalCPU` panics for other cores. `0112`/`0113`/`0115` extend it to 2 and then 8 cores. |
| Board target in XNU | `0085-a5xelte-board-target.patch` (`A5XELTE.h`, `MASTER.arm64.a5xelte`) | Copy it as `A40.h`. Set `MAX_CPU_CLUSTERS` to 2 or 3. |
| 26 MHz timer, counter, CPU IDs | `0099`, `0100`, `0101` | Needs the A73 part number (`0xd09`) added next to the A53's (`0xd03`) |
| Read-only eMMC + GPT | `0104-a5xelte-emmc-gpt-probe.patch` (`a5xelte_emmc.c`, DW-MSHC) | Good starting point. Change the addresses, check the FIFO offset and the A40's FMP state. |
| Framebuffer console | `0090`, `0089`, `0109` (DECON scanout, IOSurface bridge) | Change the address (`0x67000000` → probably `0xEC000000`), the stride and the height. |
| Touch over Exynos I2C | `0119`, `0122`, `0123` (a5xelte touch on I2C2) | Reuse the bus code. The Zinitix protocol is new work, read from Linux's `zinitix_bt532` driver (GPL: read it, never copy it). |
| Chainloader, Android-default boot | `mtk-helio/loader/` + `docs/porting.md` | The method fits, the code doesn't: it assumes LK, MSDC, TOPRGU and OVL. The A40 needs S-Boot, DW-MSHC, Exynos WDT and DECON. |
| Board/SoC as data | `mtk-helio/devices/_template/board.toml`, `soc/mt6768.toml` | Write `soc/exynos7904.toml` and `devices/a40/board.toml` in this format. |

**Bugs and guesses found in the S8 fork** (don't carry them over):
- Its `dreamlte_uart.c` uses **PL011** register names (`DR`, `FR`, `IBRD`). Samsung UARTs use a
  different layout (`ULCON`/`UCON`/`UTRSTAT`/`UTXH`).
- Its GIC addresses (`0x2C000000`) and `fb_base` are guesses. Its README says so itself.
- The S8 tree is built on the older "sweet" codebase, while the official project has moved to the
  data-driven layout. Mixing the two takes a deliberate decision (§5).

---

## 4. Work list for an A40 port, in order

The order is taken from `mtk-helio/docs/porting.md`. Don't start a step until the check for the
step before it has been seen on the phone.

1. **Device inventory and live device tree.** Run the commands in §6. *Check:* the model, the real
   memory map and "Kernel code" from `/proc/iomem`.
2. **Does our code run under S-Boot?** A tiny "fbdiag"-style stub in front of CherishOS's own
   kernel in `boot.img`. It paints bars at `0xEC000000`, then jumps to Linux. *Check:* the bars
   appear and Android still boots. Recovery is Odin with your current boot image.
3. **A log channel.** Pick one: (a) a framebuffer text console, as a5xelte does (always
   available); (b) Samsung `seclog`/`last_kmsg` at `0xC0000000`, if CherishOS exposes it;
   (c) ramoops, if CherishOS's kernel turns on `PSTORE_RAM`. The stock defconfig has only
   `PSTORE_CONSOLE` and no RAM backend. *Check:* a line written before a reset can be read in
   Android afterwards.
4. **GIC and timer probe from the loader.** Set up GICv2 the way `0086` does and arm the virtual
   timer. Clear `GICC_CTLR.EOImode` if the firmware left it set, the GICv2 version of the trap the
   MTK guide describes. *Check:* the timer interrupt fires more than once.
5. **Kernel's first lines** with `cpus=1` on the boot core (`0x100`). *Check:* the version line.
6. **Memory and the Apple-format device tree.** Read DRAM ranges from the phone and keep clear of
   every reserved region in §2. *Check:* `vm_page_bootstrap` page counts.
7. **The other cores.** Bring up the A53s first, then the A73s, through PSCI with their real
   MPIDRs. *Check:* each CPU checks in.
8. **The root filesystem.** Read-only eMMC first, then the system image on **microSD**
   (`dwmmc_2`) so `userdata` is never resized. *Check:* `launchd` starts, then SpringBoard
   appears, drawn by the CPU.
9. **Touch** (Zinitix ZT7548 on I2C_4) and **keys** (GPA1 5/6/7).
10. Later and optional: Mali-G71 with panfrost, battery (S2MU106), USB networking. Wi-Fi,
    Bluetooth and the modem have no realistic path.

---

## 5. Decisions to make

- **Which tree to build on.** (A) Port a5xelte's GICv2, eMMC and DECON work into the official,
  data-driven tree (`oosexgang/hakios-xnu-kernel` or `xnu-kernel-mtk-helio`): cleaner, and gets
  upstream fixes. (B) Continue in the kingdotlol tree, where a5xelte already compiles in theory:
  faster to a first build, but it's a dead-end codebase. **Recommendation: (A).** Use the MTK
  repo's loader method and board files, and carry a5xelte's patches over one at a time.
- **Boot chain.** A chainloader in `boot` (MTK-style) versus U-Boot/EFI (`hakios-uefi`).
  **Recommendation: the chainloader.** It needs no U-Boot board port for Exynos 7904, which nobody
  has written.
- **Build host.** The kernel needs macOS with Xcode, or Linux plus the `iPhoneOS16.5.sdk` (see
  `mtk-helio/docs/building.md`). This Windows PC would need **WSL2 (Ubuntu)** and git. You
  download the iOS 16.5 files yourself from Apple's server with `system/fetch.sh`; they're never
  shared.

---

## 6. To run when you have an A40 with you

Read-only. Nothing here writes to the phone. Root (`su`) is needed for some commands. Save the
output into `a40-hackios/phone/`.

```sh
adb shell getprop ro.product.model          # expect SM-A405F*
adb shell getprop ro.product.device         # expect a40
adb shell getprop ro.boot.bootloader        # bootloader version (needed for an Odin restore)
adb shell getprop ro.build.version.release
adb shell cat /proc/cpuinfo
adb shell su -c 'cat /sys/firmware/fdt' > a40-live.dtb      # the live tree, with S-Boot's real memory sizes
adb shell su -c 'cat /proc/iomem' > a40-iomem.txt           # "Kernel code" = where S-Boot loads the kernel
adb shell su -c 'ls -la /sys/fs/pstore /proc/last_kmsg'     # is there a log channel that survives a reset?
adb shell su -c 'cat /proc/cmdline'
adb shell su -c 'ls -la /dev/block/by-name/'                # partition names
adb shell su -c 'dd if=/dev/block/by-name/boot of=/sdcard/boot-cherish.img'  # backup of your current boot image
adb pull /sdcard/boot-cherish.img
adb shell su -c 'ls /vendor/firmware/tsp_zinitix/'          # touch firmware location
```

Also keep the exact stock firmware for your bootloader version, and confirm Odin can flash it,
**before** any experimental boot image goes onto either A40.

---

## 7. Build machine and draft board files (2026-11-23)

- **Build host:** WSL2 Ubuntu 24.04, user `qmeister`. The tools are installed: clang 18, lld, dtc,
  the aarch64 GCC, meson, ninja, python3 and 7z. 7z is 16.02, too old for Apple's disk images;
  version 23 or newer is needed later. `shellcheck` is not installed.
- **Repo:** `~/hakios/xnu-kernel-mtk-helio` (oosexgang, commit `fa0e15f`). `make check` passes.
- **Draft files** (git ignores `devices/a40/`; `soc/exynos7904.toml` is a new, uncommitted file):
  - `soc/exynos7904.toml`: io window, GIC distributor, UART, cores, big cores, PSCI, Mali. The
    other Exynos blocks are written as comments.
  - `devices/a40/board.toml`: `[display]` only (framebuffer `0xEC000000`, 1080×2340, pitch
    assumed to be 4320). `[loader]`, `[ramoops]` and `[fbdiag]` wait for the phone.
  - `devices/a40/README.md`: the package README.
- **`tools/boards.py check`** reports exactly the two keys that were left out on purpose:
  - `gic_redist` is missing, because the A40's GIC-400 is GICv2 and has no redistributor.
  - `core_shift` is missing, because the A40's MPIDRs are not `n << shift`.
  
  Clearing these takes a schema change in `tools/boards.py` and `hakios_board.h` plus the loader
  (`gic_version`/`gic_cpu`, an explicit MPIDR list). It can't be done by putting values in the
  files.
  **Done later the same day:** the schema now has `gic = "v2"`, `gic_cpu` and `mpidr`, and the A40
  passes. See `a40-hackios-usb/README-CONTINUE.md`.

---

## 8. First look at a real A40 (2026-11-24, adb, no root)

Raw output is in `phone/` (made by `phone/collect.ps1`, read-only).

**The phone:** SM-A405FN, codename `a40`, bootloader `A405FNXXU4CWC3`, running CherishOS on
Android 13 (`TQ3C.230901.001.B1`), kernel `4.4.302-p6`. SELinux is enforcing and **there's no root**.

**Knox:** `/proc/cmdline` says `androidboot.warranty_bit=1`, but `getprop` reports `warranty_bit 0`,
`flash.locked 1` and verifiedbootstate `green`. The ROM spoofs these properties, so trust
`/proc/cmdline`.

**Confirmed against the source-based files:**

| What | Seen on the phone | Matches |
|---|---|---|
| Framebuffer | `s3cfb.bootloaderfb=0xec000000`; reserved-memory `framebuffer@0xEC000000` | `fb_base` ✔ |
| Panel / touch | `wm size` 1080x2340; `sec_touchscreen` X 0–1079, Y 0–2339, 5 fingers | `width`/`height` ✔ |
| Cores | cpu0–5 part `0xd03` (A53), cpu6–7 `0xd09` (A73); `/cpus` has cpu@0, cpu@1, cpu@100–103, cpu@200, cpu@201 | `mpidr`, `big_cores = [6, 7]` ✔ |
| GIC node | `interrupt-controller@123001000` | ✔ (its contents can't be read without root) |
| Debug UART | `androidboot.sec_atd.tty=/dev/ttySAC2` | `uart0` = serial_2 ✔ |
| Reserved memory | the same node names as the source tree (abox, framebuffer, modem_if, seclog, tima, wifibt …) | ✔ |
| Keys | `gpio_keys`: VOLUMEDOWN, VOLUMEUP, POWER | ✔ |
| RAM | `dram_info=…,4G`, MemTotal 3.8 GB; the `memory@880000000` node is present | 4 GB model |
| Storage | eMMC `mmcblk0`: system p25, vendor p26, userdata p32 (50 GB), boot p15, dtb p17, dtbo p18 | eMMC ✔ |
| microSD | 119 GB card present | a home for `system.apfs` |

**New from `/proc/cmdline`** (not in the source tree; XNU must keep clear of these): `kaslr_region`
`0x80001000`, `ess_setup` `0x91200000`, the `sec_*_log` buffers `0x9150a000`–`0x916b2000`,
`sec_debug.base` `0x915a0000` (+1 MB), `tima_log` `0xb8000000` (+2 MB). `console=ram` is set and
`/sys/fs/pstore` exists, which makes a reset-surviving log likely, but listing it needs root.

**Blocked without root:** `/proc/iomem` (where S-Boot loads the kernel), `/sys/firmware/fdt` (the
live tree, needed for `boards.py new --dtb`), the memory nodes' sizes, `/sys/fs/pstore`, the boot
partition backup, and the touch firmware in `/vendor/firmware`. All but one of these were read as
root under TWRP (§9). Android's own kernel address still isn't known.

---

## 9. Root reads under TWRP (2026-11-24)

TWRP 3.7.0_9-0 (kernel 4.4.177), with root through `adb shell`. This was read-only: partitions were
streamed to this PC and `/vendor` was mounted read-only and unmounted again. `efs`, `sec_efs`,
`cpefs`, `m9kefs*`, `param` and `persistent` were deliberately not read. The output and script are in
`phone/twrp/` and `phone/collect-twrp.ps1`.

**Saved:**
- `a40-live.dtb` (156 KB, the running tree)
- backups: `boot.img` (36 MB, CherishOS), `dtb.img`, `dtbo.img`, `recovery.img` (TWRP) and
  `vbmeta.img`
- `iomem.txt`, `cmdline.txt`

**HackiOS's reader on the live tree** (with this branch's GICv2/MPIDR changes) reports `gic = "v2"`,
`gic_cpu 0x12302000`, `mpidr [0x100…0x201, 0x0, 0x1]`, `big_cores [6, 7]`, `psci smc`, framebuffer
`0xEC000000 + 20 MB`. **It finds no differences with `soc/exynos7904.toml`.**
- Reader gap: it looks for `/serial@…`, but Exynos names the node `/uart@…`, so `uart0` wasn't found
  automatically. The value in the file is from the source and `ttySAC2`.
- `io_base`/`io_size` as guessed by the reader only cover the Mali GPU. Keep the file's wider window.

**Corrections to the source-based values** (now in `devices/a40/board.toml`):

| | Source tree | Live tree / iomem |
|---|---|---|
| RAM bank 0 | `0x80000000 + 0x3DA00000` | **`0x80000000 + 0x3BC00000`** (to `0xBBBFFFFF`) |
| RAM above 4 GB | size 0 (filled by S-Boot) | **`0x880000000 + 0x80000000`** (2 GB) |
| Modem | `0xF5400000 + 0x8800000` | **`0xF5400000 + 0x7800000`** |
| CP RAM log | `0xFDC00000 + 0x2000000` | **`0xFCC00000 + 0x2000000`** |

**Other findings:**
- The TWRP kernel's code is at `0x8013C000–0x8118BFFF`. Android's own kernel address still needs root
  under Android, and `kaslr_region` suggests S-Boot can move it.
- **Log channel:** there's no ramoops node, `/sys/fs/pstore` is empty and there's no
  `/proc/last_kmsg`. Nothing found survives a reset. The candidates are `seclog` (`0xC0000000`), the
  `sec_debug` buffers (`0x915A0000`), or a framebuffer console like a5xelte's.
- **Touch firmware** isn't in `/vendor/firmware`. Samsung probably builds it into the kernel. The
  ZT7548 may not need the firmware uploaded at all (unlike the TD4160).
- The device tree model is `Samsung A40 EUR OPEN 01`. TWRP booted with `dtbo_idx=1` and Android with
  `dtbo_idx=0`, so recovery uses its own overlay.
- Under TWRP, `verifiedbootstate` is `orange` (unlocked). Android reports `green` because the ROM
  spoofs it.

---

## 10. GICv2 in the loader (2026-11-24, branch `a40-exynos7904`)

**What the loader now does with `gic = "v2"`** (`loader/mtkloader.c`, `loader/start.S`; the old
`#error` is gone):

| Piece | GICv3 (unchanged) | GICv2 (new) |
|---|---|---|
| Device tree `/arm-io/gic` | `arm,gic-v3`, distributor + redistributors | `arm,gic-400`, distributor (4 KB) + CPU interface (8 KB) |
| EOImode fix (boot core) | `ICC_CTLR_EL1` bit 1 | `GICC_CTLR` bit 9 (EOImodeNS) |
| Timer probe (`TIMER_PROBE=1`) | `ICC_*` system registers; PPI registers in the redistributor's SGI page | `GICC_PMR`/`BPR`/`CTLR`/`APR0` in memory; PPIs banked in the distributor. Group registers are left alone: they can't be written from the non-secure side. |
| IRQ handler (`start.S`) | `ICC_IAR1_EL1` / `ICC_EOIR1_EL1` | `GICC_IAR` / `GICC_EOIR`; the interrupt number is masked to bits 9:0 |
| Watcher's report | `GICR_*` | `GICC_CTLR`/`PMR`/`RPR`/`HPPIR`, the distributor bank, `ITARGETSR27` |
| Kernel patch (`gic_v3_irq_cpu_init`) | patches the BPR1 write so every core clears EOImode | skipped; the log says the kernel has no GICv2 driver |

**How it was checked:**
- `make check` now also builds the loader (`mtkloader.c` and `start.S`) for a GICv2 copy of the
  stand-in phone, with warnings treated as errors.
- Both GICv3 and GICv2 compile with `TIMER_PROBE` 0 and 1.
- The GICv2 objects contain **0** GICv3 system-register instructions, which would trap on a GIC-400.
- The GICv3 `start.S` is **byte-identical** to upstream's.
- The GICv3 `mtkloader.c` differs only by one extra read of `ICC_CTLR_EL1` in the shared EOImode
  helper, and the register allocation that follows from it.

**Not done, and still needed before anything runs on the A40:**
1. ~~**Kernel:** a GICv2 interrupt driver for XNU on all 8 cores~~. Written (§11), not yet run on a
   phone.
2. **Boot chain:** the loader still assumes LK (entry at `0x40080000`, LK's device tree in `x0`,
   ramoops, MSDC, TOPRGU, OVL). The A40 needs an S-Boot entry, the Exynos watchdog for resets, and a
   log channel.
3. **First test on the phone:** an fbdiag-style stub in front of CherishOS's kernel in `boot.img`,
   which draws at `0xEC000000` and then boots Android. Backups of `boot.img` and the rest are in
   `phone/twrp/`.

---

## 16. sboot reads the A40's eMMC (2026-11-24, on the phone)

Commit `678953f` on the phone (`sboot/TEST_PLAN_EMMC.md`):
- **DW-MSHC 2.70a, 64-bit FIFO at `+0x200`**
- **GPT: 32 partitions, both CRCs right**; `boot` starts at block `0x37800`, and its first block reads
  `ANDROID!`
- 34 reads, none failed
- with Volume Down held, the XNU path ran: it read the payload header block at the tail of `cache`,
  found none, and started Android

So the payload can come from a partition, and the A40's layout is now known:
- `cache` is 400M
- `omr` 50M, `product` 496M, `system` 4920M, `userdata` 52816M

S-Boot's load address varies per boot (`0x80114000` this time, `0x8015c000` before). The original
boot image was restored and verified. The partition list's layout is fixed (uncommitted).

**Next decision:** where the payload lives. It's the tail of a partition, 96 MiB by default, and
writing it there **changes that partition**. Candidates and what they cost:
- `cache` (400M): /cache may be in use by Android or TWRP; its tail would need the ext4 shrunk first
- `omr` (50M): too small for 96 MiB, but the tail size can be lowered
- the microSD card: a different controller, not yet driven

---

## 15. sboot milestone 2: the eMMC and the way to XNU (2026-11-24, emulator only)

Committed on `a40-exynos7904`: `3eeff86` (boards), `5dfa7bd` (GICv2), `0ee3456` (sboot + eMMC).
After those, uncommitted:
- **`xnu.h`, the way to XNU:**
  - the payload from a partition's tail (HKPL + Fletcher-64 + XNUP, the repo's own format)
  - the Mach-O segments, bounds-checked
  - md0, the Apple device tree (identity, `chosen`, `memory-map`, `pram`, `cpus`, `arm-io` with the
    GIC-400 and UART), `boot_args` revision 2
  - the jump
- **A block-device interface:** the eMMC on the phone, a RAM disk in QEMU.
- **`tools/identity_inline.py`**, which makes `loader/identity.h` pointer-free for sboot.
- **`SBOOT_CHAIN`** is now 64 KB; sboot is 22.6 KB.

**Tested in QEMU (`emutest_xnu.sh`):**
- a real Mach-O stand-in and a payload from `mkpayload.py` in a GPT partition's tail
- the stand-in ran at its entry with `x0` = `boot_args`; every field is right; the device tree
  checks node by node; md0 matches byte for byte
- a payload with one byte changed is refused by its sum, and Android starts

`emutest.sh`, the GPT test and `make check` pass too.

**Not tested on the phone.** In order, it still needs:
1. the eMMC read (`sboot/TEST_PLAN_EMMC.md`, image `boot-sboot-emmc.img`)
2. **a decision on where the payload lives** (a partition's tail: `cache` is only a placeholder,
   since writing it changes that partition)
3. a real XNU kernel, which needs `kernel/build.sh` and the iPhoneOS 16.5 SDK

Also missing: the other cores, `mtkloader`'s kernel patches (console, panic return), and a watchdog.
**XNU's memory on the A40** is the 2 GB bank at `0x880000000` (no reserved regions); its last 1 MB
is `pram`, and the 256 MB below that stage the payload.

---

## 14. The S-Boot loader, milestone 1: sboot runs on the phone (2026-11-24)

`loader/sboot/` in the repo (branch `a40-exynos7904`) is the loader for S-Boot phones, beside LK's
`mtkloader`. It's 6.8 KB:
- `entry.S` (the chain proven by fbtest)
- `sboot.c`: a console in DejaVu Sans Mono 8×16 at 3× scale, rendered by `tools/mkfont8x16.py`; a
  reader for S-Boot's device tree; the Volume Down choice
- `build.sh`, `pack.py`, `emutest.sh` (QEMU, key up and held: ALL OK)

`make check` builds it.

**On the phone** (photos, 15 s countdown build):
- EL1, MPIDR `0x100`, **CNTFRQ 26 MHz**
- **loaded at `0x8015c000`**
- **device tree at `0x8a000000`** (160768 bytes)
- 3 RAM banks, 4028 MB, 9 reserved regions
- **Volume Down = GPA1 bit 6, active low** (DAT `0xf2` → `0xb2`)
- "XNU asked for: there is no XNU payload yet", then CherishOS booted

The original `boot` was restored from the PC and verified. Details: `sboot/TEST_PLAN.md`.

**What changes for the next step:** S-Boot picks the kernel's load address (not base + `0x80000`), so
the XNU path finds everything at run time: its own address, the device tree's, and free RAM from the
tree, never from constants.

**Next (milestone 2):**
- the XNU payload: carried in `boot` after the room, or read from the microSD card
- the Apple-format device tree and `boot_args`, from `mtkloader.c`'s builder
- the Exynos watchdog, as the way back from a hung XNU

---

## 13. The GIC-400 on the phone: gicprobe PASSED (2026-11-24)

`gicprobe/` is a 2020-byte stub in `boot`, built the same way as fbtest. It sets up the GIC-400 the
way the kernel's GICv2 driver does, arms the virtual timer, polls `GICC_IAR` with interrupts masked,
and sends itself an SGI. It answers on screen, then restores the GIC and starts CherishOS. It was
checked in QEMU (GICv2, 8 cores) first.

**On the phone: blue, green, green, green, green, green, white.** That means:
- **EL1**
- the CPU-interface bit reads correctly
- **EOImodeNS is off**
- **PPI 27 (the virtual timer) is delivered to a non-secure EL1 kernel**
- EOI lets a second interrupt through
- **SGI to self works**

The open question from §11 is answered: the firmware leaves the timer and the SGIs in group 1. Still
unseen: the other cores (their CPU-interface bits, and PSCI `CPU_ON` with the `mpidr` list).
Details: `gicprobe/TEST_PLAN.md`.

**Found on the way:** the TWRP-screen restore after fbtest hadn't written `boot`. It still held
fbtest's image. Restores are now done from the PC with `fbtest/flash.ps1`, which reads the partition
back.

---

## 12. First code on the phone: fbtest PASSED (2026-11-24)

`fbtest/` is a 344-byte stub in front of CherishOS's kernel in `boot`. It paints four bands at
`0xEC000000`, waits 3 s, moves the real kernel to its own load address and enters it. It was tested
in QEMU first (`emutest.sh`, ALL OK), then on the phone: **the bands appeared and CherishOS booted
completely**. So on the A40:
- S-Boot runs a chainloader in `boot`
- the framebuffer is live at `0xEC000000` at hand-over
- moving the kernel and entering it works

That's the boot chain HackiOS uses, now confirmed. Details and the restore are in
`fbtest/TEST_PLAN.md`.

The bands showed **red, green, blue, white**, so the framebuffer is **ARGB8888** (bytes B, G, R, A),
which is what XNU's console and iOS's BGRA surfaces use. The bands were straight, so the **pitch is
4320** bytes (1080 × 4). Every value in the board file's `[display]` section is now confirmed on the
phone.

**Next for the loader:** an S-Boot entry in place of LK's, reusing what fbtest proved. A40-specific
details:
- S-Boot loads the boot image's kernel as a raw arm64 Image, with no gzip
- `x0` = the device tree
- the boot image is header v0
- the partition is 36 MB, with about 3.3 MB free beyond the CherishOS image

---

## 11. GICv2 in the kernel (2026-11-24, branch `a40-exynos7904`)

`kernel/overlay/osfmk/arm64/gic_v3_irq.c` now drives a GICv2 as well. There's still one kernel for
every board: the driver chooses at boot, from `/arm-io/gic`'s `compatible`, which the loader writes
as `arm,gic-400` for `gic = "v2"`. The functions keep their `gic_v3_*` names, so `psci_smp.c`,
`GenericARMPE.cpp` and `loader_return.c` are unchanged.

| Job | GICv3 (unchanged) | GICv2 (new) |
|---|---|---|
| Map | distributor + redistributors | distributor + CPU interface (`reg` entries 2 and 3) |
| Per-core setup | system registers, the core's redistributor | reads the core's **CPU-interface bit** from banked `GICD_ITARGETSR0`, sets up the banked SGIs and PPIs in the distributor, `GICC_APR0`/`PMR`/`BPR`, `GICC_CTLR` on with **EOImodeNS cleared** |
| Take / end an interrupt | `ICC_IAR1_EL1` / `ICC_EOIR1_EL1` | `GICC_IAR` (the interrupt number is bits 9:0; the sending core is in 12:10) / `GICC_EOIR` with the full value |
| Signal another core | `ICC_SGI1R_EL1` by affinity | `GICD_SGIR` with that core's CPU-interface bit, looked up by its MPIDR. It panics with a clear message if that core isn't up yet. |
| A driver's SPI | `IROUTER` by MPIDR; group set to 1 | `ITARGETSR` byte = this core's bit. The group registers are left to the firmware, because the non-secure side can't write them. |
| Shut a core down | the redistributor's registers, `ICC_IGRPEN1_EL1` = 0 | the banked enable/pending/active registers, `GICD_CPENDSGIR` for SGIs, `GICC_CTLR` off |
| `RWP` wait | spins on `GICD_CTLR` bit 31 | skipped: GICv2 has no RWP |

**How it was checked:**
- Apple's `xnu-8796.121.2` was downloaded and assembled at `~/hakios/xnu-8796-hakios` with
  `kernel/assemble.sh`.
- The repo's `syntax-check.sh` skips this file on purpose, because it needs the kernel's private build
  flags. So it was compiled separately (scratch script `gic-compile.sh`) with the syntax check's flags
  plus `MACH_KERNEL_PRIVATE` and the scheduler settings.
- Upstream's and the new driver both compile with **0 errors**, and with `-Wall -Wextra` they show
  **0 warnings** in the driver itself.
- **Not run anywhere.** It uses ARM-only instructions, so there's no host test, and nothing has been
  booted. The real kernel build (`kernel/build.sh`) needs the iPhoneOS 16.5 SDK, which isn't on this
  PC.

**Open questions only the phone can answer:**
- Does S-Boot/EL3 leave the timer PPI 27 and SGIs 0/1 in **group 1 (non-secure)**? If they're in group
  0, they're invisible to this kernel. The loader's `TIMER_PROBE=1` answers this.
- Is EOImodeNS set by the firmware? Both the loader and the driver clear it either way.
- Do all 8 cores come up through PSCI with the `mpidr` list, including the A73s in cluster 0?

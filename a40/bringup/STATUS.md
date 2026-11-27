# The A40 port: where it stands (2026-11-27)

Branch `a40-exynos7904` at the end of 2026-11-27 (after `51fa99a` of the day before):

| Commit | What | Seen where |
| --- | --- | --- |
| `cc34597` | the panel stays XNU's console; loader_log keeps a copy | **phone**: the whole boot and `hello` as process 1 on the panel |
| `3e51bed` | XNU feeds the Exynos watchdog for `wdt_secs` (default 600 s), then the phone goes back to Android | **phone**: `alive` ran past 60 s, feeding stopped at 120 s (test build), reset into Android at ~165 s |
| `36feccd` | sboot takes the payload's `cmdline` (boot-args) and `ramdisk1` (→ `RAMDisk1`, md1) | QEMU only: **the phone's `boot` still holds the earlier sboot** |
| `9bc9820` | at the window server's first frame the text console pauses (never write `cons_ops_index`: read-only after lockdown) | QEMU |
| (next) | `tools/a40/`: the tools below | |

## Proven

- **On the phone:** sboot → XNU → panel console → md0 root → a Mach-O as process 1, user mode, system calls,
  exit. Kept log after the watchdog's reset. Watchdog feeding.
- **The CPU:** Apple's iOS 16.5 (20F66, iPhone10,3) `launchd` and `dyld` are plain arm64 with no ARMv8.1+
  instruction (`tools/a40/isascan.py`). The dyld shared cache has 3,650 such instructions in 47 of 2,710
  images (LSE in libdispatch/pthread/platform/malloc, SHA-512 in corecrypto/dyld/MobileGestalt, FP16 in
  Accelerate/BNNS), all runtime variants chosen by the commpage's CPU bits: the A40's cores report
  `fp asimd aes pmull sha1 sha2 crc32` (all 8 the same) and XNU's commpage reads them from the ID registers.
- **The real system:** in QEMU as a Cortex-A53 (no LSE, no SHA-512), 1 CPU, the same 2 GB window sboot
  gives XNU on the phone, Apple's images on a virtio disk in the darwin layout: launchd, 59 processes,
  SpringBoard, **the home screen**, no crash in 9 minutes, ~1.6 GB free (`tools/a40/xnusys.sh`).

## Next: the system's disk on the phone (the microSD card)

The card (SM-A405FN's slot, a 119 GB FAT32 card with the owner's files) is to hold Apple's three images as
**files** in its free space, read through their blocks: nothing on the card moved, no partitioning. To be
asked before anything is written to it.

The slot, from Samsung's A40 kernel (`exynos7885.dts`, `exynos7904-a40_common.dtsi`, `cmucal-sfr.c`,
`pinctrl-exynos.c`, `dw_mmc*.h`; kevios12/android_kernel_samsung_universal7885, branch Nameless):

| | |
| --- | --- |
| controller | dwmmc2 `0x13550000` (VERID `5342270a`, HCON `00e42541`: 64-bit FIFO at `+0x200`), IRQ 147 |
| clocks | CMU `0x12060000`: mux `+0x102c`, div `+0x1848`, gate `+0x2048`; FSYS `0x13400000`: user mux `+0x120`, gates `+0x2030/+0x2034`, QCH `+0x3018` |
| pins | gpf4-0..5 (pinctrl FSYS `0x13430000`, bank `+0x060`), function 2 |
| card detect | gpa0-7 (alive pinctrl `0x11CB0000`, bank `+0x040`, DAT `+0x044`), low = card in |
| timing | CLKSEL (`+0xa8`) `0x03020000` (sdr-timing `<3 0 2 0>`), fifo-depth 0x40 |
| **power** | **S2MPU08 LDO35 = vmmc** (L35CTRL `0x4F`), **LDO2 = vqmmc** (L2CTRL1/2 `0x2D/0x2E`), enable bits [7:6]; neither always-on |
| PMIC bus | SPEEDY `0x11CE0000` (CTRL `0x000`, FIFO_CTRL `0x004`, CMD `0x008`, INT_STATUS `0x010`, FIFO_STATUS `0x030`, TX `0x034`, RX `0x038`, TIMEOUT `0x048`); Linux: `drivers/i2c/busses/i2c-speedy.c`, `drivers/mfd/s2mpu08_core.c`, `include/linux/mfd/samsung/s2mpu08.h` |

Probes on the phone (test kernels, read only, `tools/a40/sdprobe2.py`):

1. Registers only: after S-Boot the slot's clocks are **on**, gpf4 is `00222222` (the SD function), card
   detect says **a card**, the controller answers (VERID as the eMMC's) and sits at its reset values.
2. Bring-up: PWREN, the slowest clock and Samsung's CLKSEL taken; CMD0 done (`rint 00000004`); **CMD8 and
   CMD55 time out** (`rint 00000100`): the card does not answer. Its supply is the open question: LDO35
   off after S-Boot, or the card still in Android's 1.8 V UHS signalling (it keeps that until a power cycle)
   while the pads are not.

So next: a **read-only** SPEEDY probe of S2MPU08's L35CTRL and L2CTRL; then, only with the owner's yes and
touching only those two LDOs, a power cycle of the card and 3.3 V signalling; then the SD driver for XNU
(read only), the block map of the image files on the FAT32 card, and a block device over them for
`root_apfs=`. The phone's `boot` also needs the new sboot (`36feccd`) for the payload's boot-args and md1:
flashed from TWRP with read-back, the original image kept, only with the owner's yes.

Also open: the kept-log screen overflows and hides the panic's first lines (sboot's `xnulog.h`); touch
(Zinitix ZT7548), keys, the other cores (PSCI), speed.

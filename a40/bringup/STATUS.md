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
| **power** (off after S-Boot; on through ACPM, see 2026-11-29 below) | **S2MPU08 LDO35 = vmmc** (L35CTRL `0x4F`), **LDO2 = vqmmc** (L2CTRL1/2 `0x2D/0x2E`), enable bits [7:6]; neither always-on |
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

## What works and what will not (2026-11-27)

The repo's drivers are mostly MediaTek's (`mtk_*`: Wi-Fi, Bluetooth, camera, GPU glue, battery, keys, eMMC);
the A40 is an Exynos and reuses only the generic parts (kernel, console, APFS, user space, framebuffer).

**Works on the A40 now (seen on the phone):** sboot in front of CherishOS (Volume Down for XNU); XNU's VM,
IOKit, BSD, scheduler, timer, GICv2; the panel as XNU's console (its 1125x2436 screen scaled to 1080x2340);
a process 1 with system calls; the watchdog fed and its return to Android; the kept log after a reset.

**Works in QEMU on the A40's CPU, waits for storage on the phone:** Apple's launchd and 59 processes,
SpringBoard and the home screen drawn by the CPU, in the same 2 GB window (~1.6 GB free). Opening apps
not tried (no input in QEMU).

| Should be doable (new work) | Needs | Difficulty |
| --- | --- | --- |
| microSD as the system's disk | SPEEDY/PMIC for the card's power, a read-only SD driver | medium: **the blocker now** |
| Touch (Zinitix ZT7548, I2C_4) | a new driver | medium |
| Buttons (Vol±, Power: GPA1 5/6/7) | a small GPIO driver | easy |
| The other cores (6× A53, 2× A73) | PSCI with the A40's MPIDRs (boot core `0x100`) | medium |
| Battery level | S2MU106 fuel gauge / PMIC | medium |
| Brightness | panel or PMIC | medium |
| USB (network, log) | DWC3 | medium-hard |
| Vibration | PMIC or GPIO | easy once the PMIC works |
| Kept-log screen not hiding the panic | sboot `xnulog.h` | easy, needs a `boot` flash |

| Possible but hard | Why |
| --- | --- |
| GPU (Mali-G71 MP2) | the repo's Mesa/panfrost path is for the G52; G71 is first-generation Bifrost |
| Audio (ABOX DSP + codec) | Samsung's DSP firmware path; the MediaTek audio code does not apply |
| Charging | S2MU106 charger driver; until then XNU runs on the battery |
| Sensors | one driver each, behind Samsung's sensor hub |

| No realistic path | Why |
| --- | --- |
| Wi-Fi / Bluetooth | Samsung SCSC: no driver in any XNU port, closed firmware protocol |
| Mobile network, calls, SMS | Shannon modem, closed |
| Camera | Samsung ISP and sensors; the camera code is MediaTek's |
| Fingerprint | Samsung's secure sensor |
| Apple services (iCloud, App Store sign-in, iMessage), Face ID / Touch ID | not on hardware that is not Apple's |

A realistic aim: the system's home and lock screen on the phone, with touch and buttons, from the microSD card, on
all eight cores; no Wi-Fi, network or camera.

## 2026-11-29: the microSD card read from XNU

The card's supplies are **off** after S-Boot: S2MPU08 LDO35 (vmmc) `0x4F` = `30` and LDO2 (vqmmc) `0x2D` = `00`
(enable bits [7:6] clear; voltage 1.8 V + step × 25 mV). That is why the card did not answer.

The PMIC is reached **only through ACPM** (Samsung's power firmware, which owns SPEEDY for the DVFS rails):
`s2mpu08_read_reg()` → `exynos_acpm_read_reg()`. Never drive SPEEDY from the AP. The protocol, as XNU now uses
it (`tools/a40/acpmprobe3.py`, `sdpower.py`; Linux: `drivers/soc/samsung/acpm/acpm_ipc.c`, `acpm_mfd.c`):

| | |
| --- | --- |
| APM SRAM | `0x02052000` (+`0x1B000`); `initdata` at `+0x4B80`: word 2 = channel table offset, word 6 = AP channels (8) |
| channel table entry | 18 words: id, field, owner, type, `channel_info` (rx_rear, rx_front, rx_base, rx_indr_*, tx_rear, tx_front, tx_base, q_len, q_elem_size, ...), ap_poll |
| PMIC channel | id 2 (type 1, poll 1, 5 × 16 bytes); the AP sends into the channel's rx_* queue, replies come in tx_* |
| mailbox | AP2APM `0x11C40000`: `INTGR0` (+0x08) = `(1 << id) << 16` rings APM; `INTCR1` (+0x20) clears its reply |
| command | word 0 = `type << 8 | reg | seq << 16`; word 1 = func (0 read, 1 write) `| value << 8`; reply: value bits 15:8, return bits 31:24 |
| buses | type 0 = TOP (revision at `0x00`: **4**), type 1 = PMIC (the LDOs) |

Revision 4, so the LDO35/LDO36 work-around of revision 0 (registers `0x75`, `0xFF`) does not apply.

Seen on the phone (test kernel, owner's yes): LDO2 `0x2D` `00 → F0` and LDO35 `0x4F` `30 → F0` (on, 3.0 V, read
back, ret 0), then dwmmc2 from its reset state (PWREN, CLKDIV `0xFF`, CLKSEL `0x03020000`, 1-bit):
CMD8 → `1aa`, ACMD41 ready after 8 (OCR `c0ff8000`, SDHC), CID maker `03` "SD128", CSD v2 122000 MB, RCA `5048`,
CMD7, **CMD17 sector 0: `55aa`, partition 1 type `0b` from sector 32768, 121992 MB** -- the same as Linux reads.
Nothing written to the card. S-Boot switches both LDOs off again at every boot.

Next for the card: a real XNU driver (4-bit bus, a faster clock, multi-block reads), a block map of Apple's
images stored as files on the FAT32 card, and a block device over it for `root_apfs=`.

## 2026-11-29: the SD driver (`4219e43`)

`bsd/dev/exynos_acpm.c` (the PMIC through ACPM) and `bsd/dev/a40_sdcard.c`: on the A40 the card's LDOs on,
the card up, 4-bit, the fastest divider that reads right, CMD17/CMD18 polled; `/dev/sdcard0`, read only.
Boot-args `sdcard=0` (off), `sdcard_test=1` (a self-test at start).

On the phone (test build: self-test on, stop after it): **SanDisk SD128, 122000 MB, SDHC/SDXC, 4-bit, divider 2;
FAT32 from 32768 ("BSD  4.4"); 32 MB in 2.9 s = 11.1 MB/s, 0 retries.**

Next: Apple's images as files on the card (free space only, with the owner's yes) and a block device over
their blocks for `root_apfs=`; the new sboot into `boot` (with the owner's yes) so that the payload's
boot-args reach the kernel.

Small things seen on 2026-11-29: in the kept log (not on the panel) `board: a40 ...` is there twice, most
likely the same line through both of loader_log's ways in (the console's copy and the kernel's own);
harmless, to tidy.

Next, the system on the card: [SDCARD_PLAN.md](SDCARD_PLAN.md).

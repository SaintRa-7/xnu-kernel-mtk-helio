# sboot: the loader for S-Boot phones

`mtkloader` (`loader/`) is LK's: it assumes MediaTek's LK, MSDC, TOPRGU, OVL and ramoops. Samsung's
Exynos phones boot through **S-Boot**, and this is their loader. The first phone is the Galaxy A40
(`devices/a40`, `soc/exynos7904.toml`).

## How S-Boot starts it

S-Boot loads the boot image's "kernel" as a raw Linux arm64 Image (no gzip) somewhere in DRAM. It
enters the first byte at EL1, with the MMU and data cache off and `x0` = its device tree. So sboot
goes **in front of Android's own kernel**, in the phone's own boot image:

```
[ sboot (entry.S + sboot.c), padded to SBOOT_CHAIN ][ Android's Image ][ room: mover, RAM log, stack ]
```

When sboot is done, Android's Image is copied down onto sboot's own address, where an arm64 Image
has to be, and entered with `x0`–`x3` as S-Boot gave them. **Android is the default.** This chain was
proven on the A40 before sboot existed (`a40-hackios/fbtest`, `a40-hackios/gicprobe`, 2026-11-24).

## What it does (milestone 1)

- **A text console on the panel S-Boot leaves on**, 3× scale (45 × 48 on the A40). The A40 keeps no
  log across a reset (no ramoops, no `last_kmsg`), so the screen is the log. Every line also goes to
  a RAM log (`SBOOTLOG`, in the room after Android's Image), which `emutest.sh` reads.
- **What S-Boot hands over:** the exception level, MPIDR, CNTFRQ, the load address, and from its
  device tree the RAM banks it filled in, the number of reserved regions, and the length of the
  command line.
- **The choice:** hold **Volume Down** during the 3-second countdown to ask for XNU. (Volume Up at
  power-on is S-Boot's recovery.) The key's state is shown live, raw register included. **There's no
  XNU payload yet**, so asking says so and Android starts anyway.

## Milestone 2a: the eMMC, read only

Before anything is shown, sboot reads the eMMC through its DesignWare host (`dwmmc.h`, `0x13500000`
on the A40), as S-Boot left it after reading `boot`. The clocks, pads, bus width and timing are kept.
It reads single blocks (CMD17) by polling and **never sends a command that writes**. It prints:
- the host's version and FIFO width
- the **partition table** (`gpt.h`: the signature, both CRC32s, the names and sizes)
- whether `boot`'s first block reads `ANDROID!`, the image sboot itself came from, which proves the
  data path

This is "the flash", step 3 of `docs/porting.md`, and the way the XNU payload will come in: the
A40's `boot` partition (36 MB) has no room for it beside Android's kernel. `gpt.h` is tested on the
host by `tests/sboot_gpt_test.c`, in `make check`.

## Milestone 2b: the way to XNU (`xnu.h`)

With Volume Down held, sboot:
1. Reads the **payload** from the tail of `SBOOT_PAYLOAD_PART`. The format is
   `tools/payload-flash.sh`'s: the last 96 MiB, a 512-byte "HKPL" header with the size and a
   Fletcher-64, then `tools/mkpayload.py`'s "XNUP" with `kernel` and `ramdisk`. It reads the payload
   into the top of XNU's memory and checks it.
2. Puts **XNU's Mach-O** segments where their addresses say. Virtual `0xfffffff004000000` is
   `XNU_BASE`. A segment outside XNU's memory, or outside its file, is refused.
3. Puts the small root (md0) after the kernel, then the **Apple device tree**: the reference phone's
   identity (`loader/identity.h`, made pointer-free by `tools/identity_inline.py`), `chosen` with
   the RAM and an empty NVRAM, `memory-map`, `pram`, `cpus` (the boot core `0x100` alone for now),
   and `arm-io` with the GIC-400 and the UART, from `soc/exynos7904.toml`.
4. Fills **`boot_args`** (revision 2, XNU's text console on the panel; boot-args
   `debug=0x8 serial=3 rd=md0 -v cpus=1`) and **jumps**, as `mtkloader`'s `jump_to_kernel` does.

If anything is wrong (no payload, a bad sum, a bad Mach-O), sboot says so on the screen and starts
Android.

**XNU's memory on the A40** is the 2 GB bank at `0x880000000`, which no reserved region of S-Boot's
tree touches. Its last 1 MB is the panic log, and the 256 MB below that stage the payload.

**Where the payload lives on the A40 is not decided.** `build.sh` names `cache` as a placeholder.
sboot only reads, but writing a payload into a partition's tail changes that partition, so it's a
decision for the phone's owner. `SBOOT_PAYLOAD_PART=… build.sh a40` picks another.

**Tested:** `emutest_xnu.sh` (QEMU, 8 GB) makes a real Mach-O stand-in and a payload with the repo's
own `mkpayload.py`, puts it in the tail of a partition of a disk image in RAM, and checks:
- that the stand-in ran at its entry with `x0` = `boot_args`
- every `boot_args` field
- the device tree, node by node, to its exact length
- the root, byte for byte

Then, with one byte of the payload changed, that sboot refuses it and starts Android.

**Not yet:**
- the other cores
- the patches `mtkloader` makes in the kernel (its console, the way back on a panic)

## The watchdog (`wdt.h`)

- **Every boot** sboot shows the watchdog as S-Boot left it (`WTCON`, running or off) and the PMU's
  `RST_STAT`, `DISABLE_WDT` and `MASK_WDT_RESET`. When `RST_STAT` bit 24 says the last reset was the
  watchdog's, it says so in yellow. That one bit survives a reset, so it shows whether the last XNU
  boot hung (or ran out its time). **After the watchdog's reset there's no question: Android starts,
  whatever the keys say**, so a hung XNU can't start XNU again. On the A40 the reset test looped,
  because Volume Down read held on every boot that followed.
- **Just before the jump to XNU** sboot arms it: the watchdog stopped, its count set, bit 24 cleared
  in the PMU's `DISABLE_WDT` and `MASK_WDT_RESET` (as Linux's `s3c2410_wdt.c` does for
  `samsung,exynos8-wdt`), then started with the reset on. If XNU hangs, the phone resets. S-Boot
  starts sboot again, and sboot starts Android by default.
- **Nothing in XNU feeds it yet**, so it resets the phone after `WDT_XNU_SECONDS` (60) even when XNU
  runs well. For the first boots that's what we want: the screen is the log, and the phone comes back
  by itself. `SBOOT_XNU_WDT_S=0` leaves it off. The A40's longest is 82 s.
- **The A40's values:** the watchdog at `0x10060000` (OSCCLK, 26 MHz, ÷128, prescaler up to 256) and
  the PMU at `0x11c80000`, from `exynos7885.dts` and `s3c2410_wdt.c` (`drv_data_exynos8`).
- **Tested on the A40** (2026-11-24, the hang-test build): the watchdog counts as computed (26 MHz /
  128 / 62 for 20 s), resets the phone, and the next boot reads `RST_STAT` bit 24. S-Boot leaves it
  running (`WTCON 0x8021`) but with its reset blocked in the PMU (both registers `0xffffffff`).
- **Tested** in QEMU, where both are RAM filled as a phone's might be: `emutest_xnu.sh` checks the
  report, `WTCON 0xb939` / count `0xfff5` for 60 s, and that only bit 24 changed in the PMU. With
  a bad payload, nothing is touched. After a watchdog reset, with a good payload and the key held,
  Android starts.
- **A test build of the reset:** `SBOOT_WDT_HANG_S=20 build.sh a40 …`. With Volume Down held, it arms
  the watchdog for 20 s and hangs on purpose, printing `WTCNT` each second (on the phone the count
  goes down; in QEMU, where it's RAM, it doesn't). It's only for the phone test of the reset itself,
  which QEMU can't show.

## The log of the boot before (`prevlog.h`)

The A40 keeps no log across a reset: no ramoops, no `last_kmsg`. So, just before the jump to XNU, sboot
copies its own log into RAM: the last 512 KB of XNU's memory, the half of the kept 1 MB that isn't
XNU's panic log ("pram"). It writes `SBOOTPRV`, the length and a sum, and the magic goes in last. At
the next boot, if the header and sum are right, sboot shows the log's last 8 lines in grey and clears
it, so it's shown once. A damaged one is said and cleared. The hang-test build saves it every second
while it waits, so the lines kept are the last ones before the reset.

**The A40's RAM keeps it across the watchdog's reset** (2026-11-24, the hang-test build): the boot
after the reset showed 2188 bytes kept, the sum right, its last line `19 s, WTCNT 0xcca`, the one
written just before the reset. So the same place can carry XNU's own panic log back to sboot. Android uses this memory too, so a
log is there only after a reset that came before Android started.

Tested in QEMU (`emutest_xnu.sh`): the log kept before the jump equals the screen's text byte for
byte; a kept log is shown (its size, its last 8 lines) and then cleared; a damaged one is refused.

## Build and test

```sh
loader/sboot/build.sh a40 BOOT.img OUT.img 37748736   # sboot for the A40, packed in front of your boot image's kernel
loader/sboot/build.sh qemu                            # the same code for QEMU's virt machine
loader/sboot/emutest.sh                               # runs it in QEMU twice (key up, key held) and checks the log
loader/sboot/emutest_xnu.sh                           # the way to XNU in QEMU: a stand-in Mach-O, boot_args, the device tree, the watchdog
loader/sboot/xnurun.sh [SECS [PAYLOAD]]               # the REAL kernel (build/a40-payload) through sboot in QEMU, as a Cortex-A53 with a GICv2
```

`xnurun.sh` builds sboot for the "qemuxnu" board (QEMU virt, `soc/qemu-virt.toml`: its own GIC, put more
than 16 MB into the io window as the A40's is, XNU's 2 GB as on the A40, no watchdog) and shows sboot's
log, the end of XNU's `loader_log` from RAM, and the last exceptions QEMU saw. It reproduced the A40's
first two crashes off the phone (2026-11-26): `msr PAN` (ARMv8.1, the A40's cores are v8.0) and the
GIC's offset taken for an address. With both fixed, the kernel boots there, and on the A40, as far as
`/sbin/launchd` (the stand-in root is empty). Not covered: the A40's boot core is MPIDR 0x100, which
QEMU's virt can't give with a GICv2; the real timer and caches.

Build-time choices: `SBOOT_COUNTDOWN_MS` (a longer countdown, to photograph the screen),
`SBOOT_PAYLOAD_PART`, `SBOOT_XNU_WDT_S` (the watchdog after the jump, 0 = off) and `SBOOT_WDT_HANG_S`
(the reset test).

- The panel's values come from `devices/a40/board.toml`. The key's register (`0x11CB0064`, GPA1 bit
  6, active low) and the 26 MHz counter come from `build.sh`, which says where each was read; the
  schema has no keys for them yet.
- The font is rendered at build time from DejaVu Sans Mono (`tools/mkfont8x16.py`; Ubuntu packages
  `python3-pil` and `fonts-dejavu-core`) and never committed.
- `build.sh` refuses a build with globals, with absolute relocations, or larger than `SBOOT_CHAIN`.
  `make check` builds the QEMU version.

## Next

1. **On the phone:** a payload in a partition the owner chooses, and a real XNU, which needs the kernel build (`kernel/build.sh`, iPhoneOS 16.5 SDK).
2. **XNU's own log through the kept RAM:** its panic log (pram) and its early console, shown by
   sboot after the watchdog's reset.
3. **XNU feeding the watchdog** once it runs, so that only a hang resets the phone.

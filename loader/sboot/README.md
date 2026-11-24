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

## Build and test

```sh
loader/sboot/build.sh a40 BOOT.img OUT.img 37748736   # sboot for the A40, packed in front of your boot image's kernel
loader/sboot/build.sh qemu                            # the same code for QEMU's virt machine
loader/sboot/emutest.sh                               # runs it in QEMU twice (key up, key held) and checks the log
```

- The panel's values come from `devices/a40/board.toml`. The key's register (`0x11CB0064`, GPA1 bit
  6, active low) and the 26 MHz counter come from `build.sh`, which says where each was read; the
  schema has no keys for them yet.
- The font is rendered at build time from DejaVu Sans Mono (`tools/mkfont8x16.py`; Ubuntu packages
  `python3-pil` and `fonts-dejavu-core`) and never committed.
- `build.sh` refuses a build with globals, with absolute relocations, or larger than `SBOOT_CHAIN`.
  `make check` builds the QEMU version.

## Next

1. **The XNU payload, read from a partition** through `dwmmc.h`: `boot` has no room for it. Then the
   Apple-format device tree, `boot_args`, and the jump, as `mtkloader.c` does after LK.
2. **A log that survives a reset**, for when XNU hangs: the A40's `seclog` (`0xC0000000`) or the
   `sec_debug` buffers.
3. **The Exynos watchdog** (`0x10060000`), so a hung kernel resets the phone back to Android.

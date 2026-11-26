# sboot on the A40: first run

## Result, 2026-11-24: PASSED

**Runs:**
1. `boot-sboot.img` (3 s countdown): CherishOS booted completely behind it, but the screen was too fast
   to read.
2. `boot-sboot-15s.img` (`87b36f1b…`, built with `SBOOT_COUNTDOWN_MS=15000`): the owner photographed
   the screen, released and with Volume Down held. CherishOS booted (adb at 52 s, 15 s later than
   with the 3 s build).

**What sboot read on the phone, live and without root:**

| Line | Value |
|---|---|
| Exception level, core, counter | **EL1**, MPIDR **0x100**, CNTFRQ **26000000**: CNTFRQ *is* programmed |
| **Load address** | **`0x8015c000`**. Not base + `0x80000`: S-Boot chooses it (TWRP's kernel was at `0x8013c000`; the command line has `kaslr_region=0x1000@0x80001000`) |
| Android's Image | `0x80164000` + `0x1f8d7e0` (load address + `SBOOT_CHAIN`) |
| **Device tree** | **`0x8a000000`**, 160768 bytes; `bootargs` 2261 bytes |
| RAM | `0x80000000`+`0x3bc00000`, `0xc0000000`+`0x40000000`, `0x880000000`+`0x80000000`: 3 banks, **4028 MB**, the same as the live tree under TWRP |
| Reserved regions with `reg` | 9 |
| Keys | GPA1 CON `0x0`; DAT `0xf2` released, **`0xb2` with Volume Down held**: bit 6, **active low**, confirmed |
| The choice | Volume Down held to the end, so "XNU asked for: there is no XNU payload in this image yet", then Android |

**What it means for the loader:**
- **The XNU loader must not assume a load address**; sboot's position independence is required, not
  merely nice.
- **The device tree is at `0x8a000000`.** XNU's memory has to stay clear of it, and of
  [`load`, `load + image_size`), while the decision is made.
- CNTFRQ can be used instead of the hard-coded 26 MHz.
- The Volume Down register in `build.sh` is right as it stands.

**Restored from the PC and verified:** `boot` reads back `d498d8fb…`, and the phone rebooted into
CherishOS.

**Goal:** the S-Boot loader's first milestone on the real phone. It shows what S-Boot hands over, read
from the phone's **own device tree, live, with no root**, and lets Volume Down ask for XNU.

| | |
|---|---|
| Image | `boot-sboot.img`, sha256 `4ad62500f70716a2…c1fd325dc8833f7974`, 37748736 bytes |
| Made by | `loader/sboot/build.sh a40 ../phone/twrp/boot.img boot-sboot.img 37748736` (repo branch `a40-exynos7904`) |
| sboot | 6837 bytes, in front of CherishOS's kernel. Ramdisk, command line and size unchanged. |
| Checked first | `loader/sboot/emutest.sh` in QEMU (GICv2, 8 cores, EL1, MMU off), with Volume Down up and held: **ALL OK**. `screen-preview.png` is the emulated screen. |

## What the screen should show

A black screen with cyan, white and green text, about 4 seconds in all (5 with Volume Down held), then
CherishOS:

```
HakiOS sboot <version> (a40)
EL1, MPIDR 0x100, CNTFRQ <?>
loaded at 0x8.......
Android's Image 0x8....... + 0x1f8d....
device tree 0x........, <n> bytes
  RAM 0x80000000 + 0x3bc00000
  RAM 0xc0000000 + 0x40000000
  RAM 0x880000000 + 0x80000000
  3 RAM banks, 4028 MB; <n> reserved regions
keys: GPA1 CON 0x........ DAT 0x..

Hold VOLUME DOWN to start XNU
  3 s  Volume Down: up  (DAT 0x..)
Starting Android
```

**What to note,** ideally as a photo:
1. **Where S-Boot loads the kernel** (`loaded at`). Nobody knows this yet: `/proc/iomem` only gave
   TWRP's kernel.
2. **Where S-Boot puts the device tree** (`device tree 0x…`) and its size.
3. The RAM banks, which should match the live tree read under TWRP; and **CNTFRQ** (0 or 26000000?).
4. **Volume Down:** press and hold it during the countdown. Does it switch to **HELD**, and what does
   `DAT` show, released and held? If it never changes, the bit or the polarity is wrong, which is
   harmless: Android starts anyway.

## Steps (as for fbtest and gicprobe)

1. With the phone connected and authorized: `adb reboot recovery`.
2. `..\fbtest\flash.ps1 -Image boot-sboot.img`, which checks before writing and reads back afterwards.
3. `adb reboot`, and read or photograph the screen. Run it a second time holding Volume Down.
4. Back to normal: `adb reboot recovery`, then `..\fbtest\flash.ps1 -Image ..\phone\twrp\boot.img`
   (it must read back `d498d8fb…`), then `adb reboot`.

**If it hangs:** hold **Vol Down + Power** about 7 s, then **Vol Up + Power** into TWRP, and restore
with `flash.ps1` from the PC. Restore from the PC, not TWRP's screen: that restore didn't take last
time.

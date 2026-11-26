# fbtest: the first code of ours on the A40

## Result, 2026-11-24: PASSED

- 10:06 `boot-fbtest.img` was written to `boot` from TWRP. The sha256 was checked on the phone before
  writing and read back afterwards. A rescue copy of the original went to
  `/external_sd/boot-cherish-original.img`, with a matching sha256.
- On reboot **the four bands appeared** (the owner saw them), then CherishOS started. adb was back
  after 37 s, and `sys.boot_completed = 1`.
- **Confirmed:** S-Boot enters our code first; the panel shows `0xEC000000` at that moment; and the
  mover's hand-over (copy to the load address, I-cache invalidate, `x0`–`x3` passed on) boots the real
  kernel.
- **Colours, top to bottom: red, green, blue, white.** The framebuffer is **ARGB8888**: a pixel is
  a 32-bit word `0xAARRGGBB`, stored as bytes B, G, R, A. No conversion is needed for XNU's
  32-bit console or for iOS's BGRA surfaces.
- **The bands were straight,** so the pitch is 4320 bytes (1080 × 4, no padding at the end of a
  line).
- **Restore:** `adb reboot recovery` brought TWRP up, but this time it never appeared on USB, even
  after replugging. The owner restored from TWRP's screen (Install → Install Image →
  `boot-cherish-original.img` → Boot), and CherishOS booted. **Not verified by checksum:** the phone
  wasn't visible over USB afterwards, in Android either, so it's probably the cable or port. Check
  with `adb shell sha256sum /dev/block/by-name/boot` from TWRP next time; it should start
  `d498d8fb`.
- **Checked later the same day: that restore had NOT taken.** The partition still read `e87e7b85…`
  (fbtest's image). The next test, `gicprobe`, replaced it, and the original was then written back
  from the PC with `flash.ps1` and verified as `d498d8fb…`. Lesson: always restore from the PC with
  the read-back.

**Goal:** prove that code we place in front of the kernel runs on the A40 under Samsung's bootloader
(S-Boot), can draw on the screen, and can hand over to the real kernel. That is the base everything
else in the port needs.

**What you should see:** after the Samsung logo or the unlocked-bootloader warning, four coloured
bands at the top of the screen for about 3 seconds, then CherishOS starting as usual.

| Band (top to bottom) | Value written | Seen as |
|---|---|---|
| 1 | `0xFFFF0000` | red |
| 2 | `0xFF00FF00` | green |
| 3 | `0xFF0000FF` | blue |
| 4 | `0xFFFFFFFF` | white |

Write down which colour each band shows. That tells us the framebuffer's pixel format: if band 1 is
red, it's ARGB; if blue, ABGR/BGRA. If the bands look slanted or striped, the line width (4320 bytes)
is wrong.

## The images

| File | sha256 | |
|---|---|---|
| `../phone/twrp/boot.img` | `d498d8fb…941411f` | CherishOS's own boot partition, read on 2026-11-24 |
| `build/boot-fbtest.img` | `e87e7b85…4c92f92` | the same image with `stub.S` (344 bytes) in front of the kernel |

Only the kernel field differs. The ramdisk, command line, header fields and size (36 MB, the
partition's) are the same, and `emutest.sh` checks that.

## Checked before the phone

- `emutest.sh` runs the stub in QEMU on an emulated Cortex-A53 with the MMU off, as S-Boot leaves it.
  It confirmed that the bands are written to `0xEC000000`, and that a 3 MB stand-in kernel is moved
  byte for byte to the stub's address and runs there with `x0` unchanged: **ALL OK**.
- Not checkable without the phone: where exactly S-Boot loads the kernel (the stub doesn't care: it
  works from wherever it is), whether the panel shows `0xEC000000` while S-Boot hands over, and the
  pixel format.

## The steps

Only the **boot** partition is written. **TWRP (recovery) is never touched**, so it's always there
to put things back.

1. **Into TWRP:** `adb reboot recovery`, with the phone in Android and plugged in.
2. **A rescue copy on the microSD card**, so you can restore without this PC:
   `adb push ..\phone\twrp\boot.img /external_sd/boot-cherish-original.img`
3. **Write the test:** `.\flash.ps1 -Image build\boot-fbtest.img`. It checks that the phone is the
   A40 in TWRP and that the size matches. It checks the sha256 on the phone before writing and reads
   the partition back afterwards.
4. **Reboot:** `adb reboot`, and watch the top of the screen.
5. **Back to normal** (the stub adds 3 seconds to every boot): `adb reboot recovery`, then
   `.\flash.ps1 -Image ..\phone\twrp\boot.img`, then `adb reboot`.

## If it doesn't come up

- **Black screen, a loop, or stuck on the logo:** hold **Volume Down + Power** for about 7 seconds
  to force a restart. As soon as the screen goes dark, hold **Volume Up + Power** until TWRP appears.
  On some A40s the USB cable must be plugged into a PC for this key combination.
- **In TWRP:** `.\flash.ps1 -Image ..\phone\twrp\boot.img` from this PC. Without a PC, use TWRP's
  screen: **Install → Install Image → `boot-cherish-original.img` (microSD) → Boot**.
- **The last resort**, if TWRP were ever gone: Download Mode and Odin with stock firmware for
  `A405FNXXU4CWC3`. This test doesn't write the recovery partition, so it can't cause that.

## What each result tells us

| Seen | Meaning |
|---|---|
| Bands, then CherishOS | S-Boot runs our code first, the framebuffer is at `0xEC000000` and shown, and the hand-over works. **The chainloader approach works on the A40.** |
| Bands, then a hang | our code runs and the screen works. Moving the kernel or entering it went wrong; restore, and we look at the mover. |
| No bands, CherishOS boots after about 3 s more than usual | our code runs, but the panel isn't showing `0xEC000000` at that moment. |
| No bands and no boot | S-Boot doesn't start our image the way we think. Restore, and look at how S-Boot loads `boot`. |

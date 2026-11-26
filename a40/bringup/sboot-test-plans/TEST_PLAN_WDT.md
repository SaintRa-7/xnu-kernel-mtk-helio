# sboot on the A40: does the watchdog reset the phone?

## Result, 2026-11-24: PASSED, the watchdog resets the phone

The image was written to `boot` (`2f68af4b…`, read back), the same phone as the backup (serial checked).
One photo, with Volume Down held after a watchdog reset:

| On screen | What it means |
|---|---|
| `watchdog: WTCON 0x8021 (running)` | **S-Boot leaves the watchdog running**: enable + reset, ÷16, prescaler 0x80 |
| `PMU: RST_STAT 0x1000000`, `WDT DISABLE 0xffffffff MASK 0xffffffff` | ... but with its reset blocked in the PMU (bit 24 set in both), so it can't reset. That's why the earlier 15 s countdowns never reset the phone |
| `The last reset was the watchdog's` (yellow) | **RST_STAT bit 24 says what it should**: the boot before was reset by our watchdog |
| `WTCON 0x3d39, count 0xfff5`; `WTCNT 0xfff8, 0xf326, 0xe659 …, 0x1996` at 0 to 18 s | **it counts as computed**: about 3277 a second = 26 MHz / 128 / 62, so 65525 counts last 20.0 s. The phone reset just after 18 s |
| it reset and started sboot again | **a hang comes back by itself** |

**It looped:** each boot read Volume Down `HELD` (`DAT 0xb2`) at the end of the countdown, so it hung
and reset again. The key line at the top of the same boot read released (`DAT 0xf2`). Once the owner
let go of the keys, it went to Android. So the loop came from the key, not from the watchdog (the owner
may still have been holding it). **Either way, sboot should start Android after a watchdog reset
whatever the key reads**, so a hung XNU can't start XNU again.

CherishOS booted completely (`sys.boot_completed = 1`). The original was then restored from TWRP on
the PC and read back (`d498d8fb…`), and CherishOS booted completely again.

**Goal:** before XNU ever runs on the phone, prove the way back from a hang. sboot arms the Exynos
watchdog just before it jumps to XNU (`loader/sboot/wdt.h`). If XNU then hangs, the watchdog should
reset the phone, and sboot starts CherishOS by default. QEMU has no watchdog to reset it, so only the
phone can show that the reset really happens. This test arms it and then hangs **on purpose**, with no
XNU and no payload.

**Nothing is written** except `boot`, as in every test so far. sboot reads the eMMC (as in the eMMC
test) and writes only the watchdog's own registers and two bits of the PMU. A reset during the hang
interrupts no write.

| | |
|---|---|
| Image | `boot-sboot-wdt.img`, sha256 `2f68af4b091fc8fd…e856380a`, 37748736 bytes |
| Built from | the phone's own `boot` backup (`d498d8fb…`), with sboot 12153 bytes in front of CherishOS's kernel; `SBOOT_COUNTDOWN_MS=15000 SBOOT_WDT_HANG_S=20`, the working tree after `f8b0047` (the watchdog, not yet committed) |
| Checked first | QEMU: `emutest_xnu.sh` ALL OK (the report, `WTCON 0xb939` for 60 s, only bit 24 changed in the PMU, nothing touched with a bad payload), `emutest.sh` ALL OK, the hang build (`WTCON 0x3d39`, 20 s, keeps counting), `make check` ok |

## What the screen should show

On **every** boot, below the key line:

```
watchdog: WTCON 0x.... (running|off)        what S-Boot left
PMU: RST_STAT 0x........                    why the phone last reset
  WDT DISABLE 0x........ MASK 0x........
```

**With Volume Down held** (the test):

```
WATCHDOG TEST: hanging on purpose            (yellow)
watchdog: resets in 20 s
  WTCON 0x3d39, count 0xfff5
  0 s, WTCNT 0x....
  1 s, WTCNT 0x....                          the count going down: the watchdog is counting
  ...
```

About 20 s later the screen should go dark and the phone should start again. On that boot (keys
released) sboot should say, in yellow, **`The last reset was the watchdog's`**, and CherishOS should
then start.

**What to photograph:**
1. The first boot, keys released: the three watchdog/PMU lines. This is the baseline, after a
   software reset by `adb reboot`.
2. The test boot, Volume Down held: the `WATCHDOG TEST` lines with a few seconds counted.
3. The boot after the reset: the PMU lines and the yellow line.

## What each outcome means

| Seen | Meaning |
|---|---|
| The count goes down, the phone resets by itself, `The last reset was the watchdog's` | **The watchdog works.** A hung XNU will come back to Android on its own |
| The count goes down, then **"Upload mode"** or a RAM-dump screen | The reset works, but S-Boot treats a watchdog reset as a crash (its debug level). Leave with **Volume Down + Power** (about 7 s). sboot can't change this; we'd note it for XNU's boots |
| The count goes down past 20 s and nothing happens | The reset is blocked elsewhere (another PMU register, e.g. `0x414` CPU_RESET_DISABLE_FROM_WDTRESET, or a mask S-Boot set). Force a restart with **Volume Down + Power**, about 7 s; the PMU values on screen tell us where to look |
| The count stays the same | The watchdog isn't clocked (its clock gate is off after S-Boot). Same forced restart |
| It resets, but `RST_STAT` bit 24 isn't set afterwards | It reset, but by another path; the values on screen say which |

In every case `boot` still holds the test image, so **restore from the PC** afterwards (step 6).

## Steps

1. With the phone connected and authorized: `adb reboot recovery`.
2. `..\fbtest\flash.ps1 -Image boot-sboot-wdt.img`, which checks before writing and reads back.
3. `adb reboot`. Keys released: photograph the screen during the 15 s countdown (1). CherishOS
   starts.
4. `adb reboot` again. This time **hold Volume Down** through the countdown until `WATCHDOG TEST`
   shows, then let go. Photograph it counting (2), and wait.
5. After the reset, **don't touch the keys**: photograph the countdown screen (3). CherishOS
   starts.
6. Back to normal: `adb reboot recovery`, then `..\fbtest\flash.ps1 -Image ..\phone\twrp\boot.img`
   (it must read back `d498d8fb…`), then `adb reboot`.

**If it hangs, or Upload mode shows:** hold **Volume Down + Power** about 7 s, then **Volume Up +
Power** into TWRP, and restore from the PC.

# The A40's first XNU boot

**Goal:** see whether Apple's kernel (XNU 22.5.0, built 2026-11-24 from `5d6d173` with the iPhoneOS 16.5
SDK) starts on the A40 at all, and how far it gets. There's no real root yet (that needs Apple's
iOS 16.5 system image, not downloaded), so the best this run can do is XNU printing on the screen up to
where it looks for its root, then stopping. The watchdog (60 s) resets the phone, and sboot starts
CherishOS.

## What gets written (each step only with the owner's yes)

| | Where | Undo |
|---|---|---|
| 1. `payload-flash.ps1 -Shrink` | cache's ext4 file system made 300 MiB (it's 400 MiB, 68 KB used), so its last 96 MiB are free | not needed: Android mounts it as it is. A TWRP "wipe cache" makes it 400 MiB again (and overwrites the payload) |
| 2. `payload-flash.ps1 -Tail a40-payload-tail.bin` | cache's last 96 MiB: the payload, 15669552 bytes, sha256 `52a1ccb1…5e267012` | leave it, or write zeros; Android never reads there |
| 3. `..\fbtest\flash.ps1 -Image boot-sboot-xnu1.img` | `boot`, sha256 `c194fea6…a8710fe` (sboot `5d6d173`, 15 s countdown) | the original `d498d8fb…`, as after every test |

The kernel's board table has only the A40, with no optional drivers (`features = 0`). It touches the
GIC, the timer and the framebuffer. It has no eMMC driver for this phone, and `serial=0` leaves the UART
alone.

## The boot

Hold **Volume Down** during the countdown. sboot should show:

```
payload: 15302 KB from cache: ... ms, sum right
kernel entry 0x8804164a8 (or near it), md0 1024 KB
device tree ... bytes, boot_args 0x...
boot-args: debug=0x8 serial=0 rd=md0 -v cpus=1
watchdog: resets in 60 s
Jumping to XNU
```

Then the screen belongs to XNU. **Photograph whatever it shows**, more than once if it changes, until
the phone resets (60 s after the jump at the latest).

| Seen | Meaning |
|---|---|
| nothing changes after `Jumping to XNU` | XNU stopped before its console: an early exception or a wrong boot_args/device tree. The next step is the log rescue (XNU's log from RAM, as mtkloader does) |
| a black screen, or one in other colours | XNU's console started but draws differently (pixel format or alpha) |
| white text, `Darwin Kernel Version 22.5.0 …` and more | **XNU runs on the A40.** The last lines say where it stops (expected: the root, md0 being a stand-in) |
| a `panic(cpu 0 …)` | the panic's text is the next thing to fix |

After the reset sboot should say `The last reset was the watchdog's`, show the kept log (its own
screen up to `Jumping to XNU`), and start CherishOS whatever the keys say.

## Back to normal

`adb reboot recovery`, `..\fbtest\flash.ps1 -Image ..\phone\twrp\boot.img` (read back `d498d8fb…`),
`adb reboot`. The payload can stay in cache's tail.

# sboot on the A40: does the RAM keep a log across the watchdog's reset?

## Result, 2026-11-24: PASSED, the RAM keeps it

The image was written to `boot` (`c39d9624…`, read back). The first run's after-reset screen was
missed, so it was run twice. The second run, photographed:

| On screen | What it means |
|---|---|
| the test boot (after `adb reboot`): `RST_STAT 0x20000000`, `no log kept from the boot before` | the baseline: a software reset is bit 29, and nothing was kept yet |
| the hang: `0 s` … `19 s, WTCNT 0xcca`, then the reset | the watchdog as before; the log saved each second |
| after the reset: `RST_STAT 0x1000000`, `The last reset was the watchdog's` | bit 24, as before |
| **`kept from the boot before (2188 bytes)`**, then in grey `12 s, WTCNT 0x665f` … `19 s, WTCNT 0xcca` | **the RAM at `0x8FFF80000` kept the log across the reset**: the whole 2188 bytes (the sum right), and its last line is the last one written before the reset |
| `so Android, whatever the keys say`, `Starting Android` | the rule from `3d94f94`: no loop, though the test had Volume Down held |
| `loaded at 0x800ec000` | yet another load address from S-Boot |

**Found:** the yellow header wrapped on the 45-column screen ("its e / nd:"). It's now
`kept from the boot before: N bytes`.

CherishOS booted completely. The original was restored from TWRP on the PC, read back (`d498d8fb…`),
and CherishOS booted completely again.

**Goal:** the A40 has no log that survives a reset (no ramoops, no `last_kmsg`), so when XNU hangs,
whatever it printed is lost. sboot now copies its screen log into RAM before the jump (`prevlog.h`,
at `0x8FFF80000`, the last 512 KB of XNU's 2 GB bank), and shows it at the next boot if it's still
there and whole. This test finds out whether the A40's RAM keeps it across the watchdog's reset. If
it does, the same place can bring back XNU's own panic log.

As before, only `boot` is written. sboot reads the eMMC, and writes only RAM, the watchdog and two
PMU bits. **No loop this time:** after the watchdog's reset sboot starts Android whatever the keys say
(`3d94f94`).

| | |
|---|---|
| Image | `boot-sboot-prevlog.img`, sha256 `c39d96241ca81258…aa14b13ea`, 37748736 bytes |
| Built from | the phone's own `boot` backup (`d498d8fb…`), sboot 13026 bytes in front of CherishOS's kernel; `SBOOT_COUNTDOWN_MS=15000 SBOOT_WDT_HANG_S=20`, the working tree after `3d94f94` |
| Checked first | QEMU `emutest_xnu.sh` ALL OK (the kept log equals the screen's text byte for byte; a kept log shown and cleared; a damaged one refused), `emutest.sh` ALL OK, `make check` ok |

## What to do, and what to photograph

1. The first boot after flashing (keys released): the lines under `keys:`. Expected:
   `no log kept from the boot before`.
2. `adb reboot`, **hold Volume Down** until `WATCHDOG TEST` shows, then let go. It counts to about
   18 s and resets. (Each second it saves its log.)
3. The boot after the reset (**no keys**): photograph the top of the screen. CherishOS then starts.

## What each outcome means

| Seen after the reset | Meaning |
|---|---|
| yellow `kept from the boot before (N bytes), its end:` and, in grey, the last lines: `WATCHDOG TEST …`, `… 17 s, WTCNT …` | **The RAM keeps it.** The log channel exists: XNU's panic log and early prints can come back this way |
| `no log kept from the boot before` | The RAM was cleared or retrained by the reset, or S-Boot overwrote it. Then the candidates are `seclog` (`0xC0000000`) and the `sec_debug` buffers |
| red `a log from the boot before, but damaged` | The RAM kept *something* but not all of it (a refresh gap during the reset). Worth knowing: a weaker channel, perhaps usable with a smaller log |

The watchdog lines should again say `The last reset was the watchdog's`, then `so Android, whatever
the keys say`.

## Steps

1. With the phone connected and authorized: `adb reboot recovery`.
2. `..\fbtest\flash.ps1 -Image boot-sboot-prevlog.img`, which checks before writing and reads back.
3. The boots above.
4. Back to normal: `adb reboot recovery`, then `..\fbtest\flash.ps1 -Image ..\phone\twrp\boot.img`
   (it must read back `d498d8fb…`), then `adb reboot`.

**If anything hangs:** hold **Volume Down + Power** about 7 s, then **Volume Up + Power** into TWRP,
and restore from the PC.

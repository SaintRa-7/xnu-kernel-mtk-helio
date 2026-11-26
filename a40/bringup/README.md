# The A40's bring-up, step by step

What was used on the way to XNU on the Galaxy A40 (SM-A405FN), from a Windows PC with WSL and adb,
kept beside the package. None of it is needed to build: loader/sboot is the loader.

| Where | What |
| --- | --- |
| `A40_PORT_CHECKLIST.md` | the port's checklist: what is known about the phone, what was done, what is next |
| `fbtest/` | the first test: a stub in front of the phone's kernel that paints the panel (`flash.ps1`: a boot image to `boot` from TWRP, read back) |
| `gicprobe/` | the GIC-400 and timer probe that the loader's GICv2 code came from |
| `windows/payload-flash.ps1` | the XNU payload into the last 96 MiB of `cache`, from TWRP (`-Check`, `-Shrink`, `-Tail`) |
| `sboot-test-plans/` | each sboot step's plan and what the phone showed (watchdog, kept log, eMMC, XNU) |
| `screens/` | sboot's screen as QEMU drew it |

The phone's own files (its boot image, TWRP backups, anything with its serial number) are never here.

## Where it stands (2026-11-26)

XNU boots on the A40 as far as `/sbin/launchd`: GICv2 (boot core MPIDR 0x100), timer, VM, IOKit,
BSD, its console on the panel; then "Process 1 exec of /sbin/launchd failed, errno 8", because the
stand-in root is empty. `loader/sboot/xnurun.sh` runs the same payload in QEMU as a Cortex-A53.
Next: a real root file system.

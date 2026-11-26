# gicprobe: does the A40's GIC-400 give a kernel its timer and its signals?

## Result, 2026-11-24: PASSED, best case

- **What ran:** `boot-gicprobe.img` (`598c9fb8…`) was written to `boot` from TWRP, checked before
  writing and read back afterwards. It was run once at 10:49.
- **Bands, as the owner saw them: blue, green, green, green, green, green, white.**
  1. **EL1.** S-Boot starts the kernel at EL1, not EL2.
  2. The core reads **exactly one CPU-interface bit** from the banked `GICD_ITARGETSR0`.
  3. **EOImodeNS was off.** The firmware leaves it clear.
  4. **The virtual timer's PPI 27 is taken through `GICC_IAR`.** It's in non-secure group 1, given
     to a kernel at EL1.
  5. **A second timer interrupt came after EOI,** so ending one through `GICC_EOIR` deactivates it.
  6. **SGI 1, sent to this core through `GICD_SGIR`, arrived.** Signals between cores work.
  7. The hand-over happened, and CherishOS started (adb back after 37 s).
- **What it means:** every assumption the loader's and the kernel's GICv2 code make about the
  A40's interrupts holds on the real phone, for the boot core. The other 7 cores (their own banked
  bits, PSCI bring-up) are still to be seen.
- **Found on the way:** the earlier restore of fbtest from TWRP's screen hadn't taken. The partition
  still held `e87e7b85…` (fbtest) until the probe replaced it.
- **Restored from the PC and verified:** `flash.ps1 -Image ..\phone\twrp\boot.img` read the
  partition back as `d498d8fb…` (CherishOS's own), and CherishOS booted completely (adb after 31 s,
  `sys.boot_completed = 1`). The phone is as it was before both tests.

**Goal:** answer on the real phone what the port's GICv2 code assumes but nothing has shown yet:
- that the virtual timer's interrupt (PPI 27) reaches a non-secure kernel
- that ending it (EOI) lets the next one through
- that a core can signal itself (SGI)

If PPI 27 doesn't arrive, XNU's clock never ticks on the A40, whatever else works.

**How:** like `fbtest`, a stub in front of CherishOS's kernel in `boot` (2020 bytes,
`entry.S` + `probe.c`). It probes, shows the answers as bands at the top of the screen, waits 5 s on a
white band, puts the GIC back the way it found it, then starts CherishOS. Interrupts stay masked at the
core: it **polls** `GICC_IAR`, so no exception vectors are needed.

## Reading the screen

Seven bands from the top. Each is drawn **grey** while its step runs, so a band that stays grey is
the step that hung.

| Band | Question | Colours |
|---|---|---|
| 1 | Which exception level does S-Boot start the kernel at? | **blue** = EL1 · **magenta** = EL2 · red = something else |
| 2 | Does this core read exactly one CPU-interface bit (banked `GICD_ITARGETSR0`)? | **green** = yes · red = no |
| 3 | Did the firmware leave EOImode on? | **green** = it was off · **yellow** = it was on (cleared for the test) |
| 4 | **Is the virtual timer's PPI 27 taken through `GICC_IAR`?** | **green** = yes · **yellow** = pending in the distributor but never given to us (wrong group or priority) · **red** = never even pending |
| 5 | After EOI, does a second timer interrupt come? | **green** = yes · red = no · dark grey = not tried (band 4 failed) |
| 6 | Does an SGI sent to this core (SGI 1) arrive? | **green** = yes · yellow = pending, not given · red = no |
| 7 | Handing over to the kernel | **white**, for 5 s, then CherishOS |

**Best case:** blue (or magenta), green, green or yellow, green, green, green, white.

**Checked in QEMU** (`emutest.sh`: virt machine, GICv2, 8 Cortex-A53s at EL1, MMU off): blue, green,
green, green, green, green, white, then the stand-in kernel ran at its address with `x0` intact:
**ALL OK**. QEMU's GIC has no security extensions, so it can't say anything about groups. That's what
the phone is for.

## The image

| File | sha256 |
|---|---|
| `build/boot-gicprobe.img` | `598c9fb8065ed055…df09798f`, 37748736 bytes (the partition's size) |

It's built from `../phone/twrp/boot.img` (`d498d8fb…`) by `build.sh`, with `../fbtest/pack.py`.
`pack.py` now reads the stub's size from its header; fbtest rebuilt with it gives the same image as
before (`e87e7b85…`).

## Steps

The same as fbtest: only `boot` is written, and TWRP is the way back.

1. With the phone connected and authorized in CherishOS: `adb reboot recovery`.
2. Check the earlier restore: `adb shell sha256sum /dev/block/by-name/boot` should give `d498d8fb…`.
   If not, write the original back first.
3. `..\fbtest\flash.ps1 -Image build\boot-gicprobe.img`, which checks the sha256 before writing and
   reads the partition back afterwards.
4. `adb reboot`, and note the seven bands from the top.
5. Back to normal: `adb reboot recovery`, then `..\fbtest\flash.ps1 -Image ..\phone\twrp\boot.img`,
   then `adb reboot`. If USB fails in TWRP again: **Install → Install Image →
   `boot-cherish-original.img` (microSD) → Boot**.

## Risks

- **The probe touches the GIC before Linux does.** It restores what it changed (`GICC_CTLR`, `PMR`,
  `BPR`, `GICD_CTLR`, the enables, the pending and active states), and Linux's GIC driver sets
  everything up again anyway.
- **If PPI 27 is a secure group 0 interrupt routed to EL3,** arming the virtual timer could send the
  secure firmware an interrupt it doesn't expect. The worst case is a hang or reboot at that band
  (band 4 grey). Hold **Vol Down + Power** about 7 s, then **Vol Up + Power** into TWRP and restore.

# The system on the microSD card: the plan (2026-11-29)

Goal: the A40 boots the system (20F66) from its microSD card the way QEMU already does from a virtio disk
(`tools/a40/xnusys.sh`): sboot → XNU → md0 the boot volume (`userland/flashboot.apfs`, stage0) → md1 `/hakios`
(`userland/root.apfs`) → `root_apfs=` the system's volume and its two cryptexes, Apple's images as they are.

What is there already: the card read from XNU (`/dev/sdcard0`, `bsd/dev/a40_sdcard.c`, 4-bit, 11.1 MB/s on the
phone), sboot taking the payload's boot-args and md1 (`36feccd`, QEMU only), the darwin layout
(`tools/a40/mkdarwin.py`: three APFS containers back to back, 8.4 GB).

## Rules

- The card is the owner's: **nothing on it is moved, changed or deleted**; no partitioning, no formatting. Only
  new files in its free space (8.4 of 111 GB), written by Android itself, so FAT32 stays Android's to keep.
- XNU only ever reads the card. Undo = delete the folder `HAKIOS` from Android.
- Every write to the phone (the card's files, `boot`) only with the owner's yes, step by step.

## 1. The image on the card: files, not a partition

FAT32 holds no file of 4 GiB or more, so the darwin layout goes in **1 GiB pieces** with 8.3 names (no long
names to parse): `HAKIOS/DARWIN00.IMG` … `HAKIOS/DARWIN08.IMG` (the last one shorter), and
`HAKIOS/DARWIN.SUM`: each piece's size and sha256, and the whole image's.

- Made on the PC: `split -b 1G` of `~/hakios/qemu-sys/darwin.img` + `sha256sum`.
- Onto the card from Android (CherishOS up, USB debugging): `adb push` into `/storage/785C-1D1B/HAKIOS/`
  (~5 min at ~30 MB/s), then `sha256sum` of each piece on the phone against `DARWIN.SUM`.

## 2. XNU finds the pieces itself: a read-only FAT32 walker

Not a block map made on the PC: a map goes wrong as soon as a file is moved or rewritten. Instead
`bsd/dev/hakios_fatimg.c`, over **any** block device:

1. the MBR's first partition (type 0x0B/0x0C) → the FAT32 boot sector (BPB: sectors per cluster, reserved
   sectors, FAT size, the root directory's cluster); everything checked against the BPB's own limits;
2. the root directory → `HAKIOS` → `DARWINnn.IMG` by their 8.3 names (deleted entries and long-name entries
   skipped), sizes from the entries;
3. each piece's cluster chain through the FAT → a list of extents (card sectors), merged where contiguous;
   a chain that ends early, loops, or leaves the volume stops it, with a line saying so.

Read only: it never writes the FAT or a directory.

## 3. `/dev/sddarwin`: the pieces as one disk

A block device whose sector N is found through the extent list (piece = N / 2 MiB-sectors, then the extent)
and read from the device underneath. Read only, `DKIOCGETBLOCKCOUNT` = the sum of the pieces. APFS sees the
darwin layout: container 0 the system's volume, 1 the OS cryptex, 2 the App cryptex, so
`root_apfs=sddarwin` with `userland/src/init.c`'s `flash_root` unchanged (containers `,c=1`, `,c=2` of the same
device). APFS counts it as a disk whose requests cost time (`apfs_vfsops.c`, as `/dev/sdcard0`).

Boot-arg `fatimg=DEV` (default `sdcard0` on the A40): the device under it.

## 4. Proven in QEMU before the phone

The walker and the device sit on any block device, so QEMU can do the phone's whole path except the card's
controller: a raw disk image with an MBR and a FAT32 partition (`mkfs.vfat -F 32`, the pieces copied in with
`mcopy`) on virtio, `fatimg=rvblk0 root_apfs=sddarwin`: the home screen again, now through FAT32. Also tried
there: a piece written in two fragments (the extent list), a missing piece (it stops and says so).

## 5. The phone

1. **The new sboot into `boot`** (owner's yes): `loader/sboot/build.sh a40` from `36feccd` or later, packed
   with the phone's own boot image (`phone/twrp/boot.img` on the work PC, d498d8fb…, or a read-back), flashed
   from TWRP with `fbtest/flash.ps1` (read back; the current `boot` image kept to put back).
2. **The pieces onto the card** (owner's yes): step 1 above, checked by sha256.
3. **The payload** in `cache`'s tail: the kernel + `ramdisk=flashboot.apfs` + `ramdisk1=root.apfs` +
   `--cmdline "debug=0x8 serial=3 rd=md0 -v cpus=1 root_apfs=sddarwin wdt_secs=1800"` (23 MB of the 96 MiB).
   `wdt_secs`: the first boot on one A53 may take long; the watchdog still brings the phone back.
4. Boot with Volume Down. Expected in order: `sdcard: /dev/sdcard0 …`, `fatimg: 9 pieces, 8.4 GB, N extents`,
   stage0 and init, the volume mounted and the root switched, both cryptexes, `exec /sbin/launchd.system`,
   SpringBoard drawing the home screen on the panel (CPU only).

## What may go wrong, and what then

| | |
| --- | --- |
| Slow: 11 MB/s, one core | the first boot reads a few hundred MB: minutes, not hours. Later: DMA, a faster bus mode (CMD6 high speed), more cores (PSCI) |
| SpringBoard's watchdogs (its main thread not answering) | QEMU showed it recovers; a longer `wdt_secs` keeps the phone up meanwhile |
| Memory (2 GB window) | QEMU: ~1.6 GB free with 59 processes |
| A piece moved or rewritten on the card | the walker reads the FAT as it is at every boot; a wrong size or chain stops it, the system is not mounted |
| The card removed | `sdcard: no answer to CMD8`: no root, the watchdog brings Android back |
| Touch | none yet (Zinitix ZT7548): the home screen is to be looked at, not used. `rc.jobs.unlock` swipes the lock screen away |

## Order of work

1. `hakios_fatimg.c` + `/dev/sddarwin` (kernel), and a tool that splits the image and writes `DARWIN.SUM`.
2. QEMU: the FAT32 disk image, the home screen through it.
3. With the owner's yes: the pieces onto the card, checked.
4. With the owner's yes: the new sboot into `boot`.
5. The payload, the first boot of the system on the phone.

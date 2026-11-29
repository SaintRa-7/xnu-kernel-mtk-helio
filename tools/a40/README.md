# tools/a40: the Galaxy A40's bring-up tools

Made on 2026-11-27 for the A40 port (Exynos 7904, sboot). Run on Linux (WSL Ubuntu 24.04 is what they
were run on); the scripts assume the layout of `AT_HOME.md`: this clone in `~/hakios/xnu-kernel-mtk-helio`,
the kernel tree in `~/hakios/xnu-8796-hakios`, QEMU's disk in `~/hakios/qemu-sys`.

| File | What |
| --- | --- |
| `mkstatic.py` | turns an `ld64.lld` arm64 executable into a static one (LC_MAIN → LC_UNIXTHREAD, no dyld): Ubuntu's `ld64.lld` cannot link `-static`. For `userland/src/hello.c` and `alive.c` without the cctools linker |
| `alive.c` | a test `/sbin/launchd` that prints "alive N s" every 5 s and never exits: for the watchdog feeding (`wdt_secs`) |
| `mktail.py` | `payload.bin` → the 512-byte HKPL header + payload, what `devices/a40/bringup/windows/payload-flash.ps1 -Tail` writes into `cache`'s last 96 MiB (gives the same bytes as `tools/payload-flash.sh`) |
| `isascan.py` | which instructions an ARMv8.0 core (the A40's A53/A73: `fp asimd aes pmull sha1 sha2 crc32`) lacks: LSE, PAC, RCPC, FP16, DotProd, SHA512/SHA3, RDM, FlagM, ... in Mach-O files or the whole dyld shared cache (`tools/dsc/dsc.py`). `isascan.py selftest` checks its table against `llvm-mc` |
| `ipsw_cat.py` | single files out of the 20F66 IPSW's root filesystem over HTTP ranges (`system/fetch-from-ipsw.py` + `tools/apfs`), Ubuntu's `liblzfse` for the LZFSE chunks: `/sbin/launchd` and `/usr/lib/dyld` for 10 MB |
| `mkdarwin.py` | the phone's "darwin" layout as one raw disk: Apple's root volume, OS cryptex and App cryptex, their APFS containers back to back (containers 0, 1, 2 for `userland/src/init.c`, `root_apfs=`) |
| `xnusys.sh` | the whole system in QEMU as the A40 starts it: sboot (qemuxnu) → XNU on a Cortex-A53, md0 `userland/flashboot.apfs`, md1 `userland/root.apfs`, the payload's boot-args with `virtio_blk=1 root_apfs=rvblk0`, `mkdarwin.py`'s disk on virtio; saves the framebuffer |
| `fb2png.py` | QEMU's saved framebuffer (1080×2340 BGRA) → PNG |
| `sdprobe2.py` | the read-only microSD probe of 2026-11-27 (a test kernel only, never committed into the kernel): dwmmc2 bring-up, CMD0/CMD8/ACMD41..., a read of sector 0 |

The whole system in QEMU, from a clone with the system image fetched (`KEEP=1 system/fetch.sh`):

```sh
FLASHBOOT=1 CRYPTEXES=flash userland/build.sh
python3 tools/a40/mkdarwin.py $PWD ~/hakios/qemu-sys/darwin.img system/rootfs.dmg system/cryptex-os.dmg system/cryptex-app.dmg
tools/a40/xnusys.sh 540        # 9 min: the home screen; ~/hakios/qemu-sys/run/fb.raw, xnu.txt
python3 tools/a40/fb2png.py ~/hakios/qemu-sys/run/fb.raw screen.png
```
| `acpmprobe3.py` | read-only: S2MPU08 registers through ACPM (Samsung's power firmware), the way Linux's `acpm_mfd.c` does: TOP revision, LDO35, LDO2, LDO36 |
| `sdpower.py` | the card's supplies on through ACPM (LDO2 `0x2D`, LDO35 `0x4F` → `F0`, read back), then `sdprobe2.py`'s bring-up and a read of sector 0: the card read from XNU on 2026-11-29 |
| `sdtest-build.py` | makes a **test** kernel of the SD driver: applied to the tree's `bsd/dev/a40_sdcard.c` (never the repo's), the self-test on without a boot-arg and a stop after it, so that its lines are the last of XNU's log and sboot shows them large after the watchdog's reset. Build, payload, then copy the repo's file back into the tree |

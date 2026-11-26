# sboot milestone 2a on the A40: can it read the eMMC?

## Result, 2026-11-24: PASSED

The image was rebuilt from commit `678953f` (`boot-sboot-emmc.img`, `9d48ba15…`, 15 s countdown),
written to `boot` and read back. The owner photographed the screen, released and with Volume Down
held. CherishOS booted completely afterwards. The original was then restored from the PC and verified
(`d498d8fb…`).

| On screen | What it means |
|---|---|
| `eMMC 0x13500000: DW-MSHC 0x270a, FIFO 64-bit at +0x200` | the host as S-Boot leaves it: 2.70a, a 64-bit FIFO at `0x200`, as the A40 kernel's dw_mmc says |
| `GPT: 32 partitions, CRCs right` | **sboot reads the eMMC**: the header and entries CRC32s both check |
| the list | bota0, bota1, efs, sec_efs, cpefs, bota2, cm, m9kefs1–3, nad_refer, param, up_param, misc, **boot 36M**, recovery 53M, dtb, dtbo, radio 45M, persistent, steady, vbmeta, bota3, reserved2, **system 4920M**, **vendor 656M**, **product 496M**, omr 50M, **cache 400M**, cp_debug, nad_fw, **userdata 52816M** |
| `boot @0x37800: ANDROID! (read right)`, `34 blocks read` | **the data path is right**: `boot` starts at block `0x37800`, and no read failed |
| Volume Down held: `XNU memory 0x880000000 + 0x80000000`, `payload: none in the tail of cache`, `Starting Android` | **the XNU path ran on the phone** as far as it can: it read the HKPL header block at the tail of `cache`, found none, and started Android |
| `loaded at 0x80114000` | S-Boot picked another load address than the run before (`0x8015c000`): it varies each boot |

**Found:** the partition list's columns ran together ("cache 400Momr"). They're now fixed at 15
characters (name 8, size ≤ 5), and sizes from 10000 MB up are shown in GB. Checked on a QEMU screen
with the A40's 32 partitions (`screen-gpt.png`).

**The slow boot** (adb at 119 s): the 15 s countdown, the XNU path's 3 s wait, and Android itself.
No read failed and nothing on screen points to a time limit being hit.

**Goal:** the first step towards loading XNU. The A40's `boot` partition has no room for the XNU
payload, so sboot has to read it from the eMMC itself. This tests whether the eMMC can be read through
its DW-MSHC host (`0x13500000`) as S-Boot leaves it. **Reads only:** sboot sends nothing but CMD17
(read one block), never a write, and puts back the registers it changes.

| | |
|---|---|
| Image | `boot-sboot-emmc.img`, sha256 `e7854a4498c709ae…4b60435c27f49`, 37748736 bytes, **15 s countdown** |
| sboot | 11084 bytes, in front of CherishOS's kernel; everything else unchanged |
| Checked first | `gpt.h` on the host (`tests/sboot_gpt_test.c`: a 32-partition table, the CRC check value, 6 kinds of damage refused): all ok. QEMU (`emutest.sh`, no eMMC host there: "no DesignWare host there", then Android): ALL OK |

## What the screen should show (below the lines from milestone 1)

```
eMMC 0x13500000: DW-MSHC 0x....., FIFO 64-bit at +0x200
GPT: 32 partitions, CRCs right
 bota0     ...    bota1     ...    efs       ...
 ...                                (11 lines, 3 partitions a line, with sizes)
 userdata  50...M
boot @0x...: ANDROID! (read right)
  34 blocks read                   (the header, 32 blocks of entries, boot's first)
```

**What to photograph:** the whole screen, during the countdown.

## What each outcome means

| Seen | Meaning |
|---|---|
| The table, then **ANDROID! (read right)** in green | **sboot can read the eMMC.** The payload can come from a partition. |
| `GPT: …` in red, with `RINTSTS` | the host answered but the read failed; `RINTSTS` says how (timeout, CRC …) |
| `the card stays busy` / `no data in 200 ms` | S-Boot left the host in a state we don't handle |
| `no DesignWare host there` / `not powered or not clocked` | S-Boot switched the host off before entering the kernel |
| A hang after the key line | a read that doesn't end; the time limits should prevent this. Restore as below. |

In every case CherishOS should still start afterwards: sboot only reads, and Linux's own driver sets
the host up from scratch.

## Steps (as before)

1. With the phone connected and authorized: `adb reboot recovery`.
2. `..\fbtest\flash.ps1 -Image boot-sboot-emmc.img`, which checks before writing and reads back.
3. `adb reboot`, and photograph the screen during the 15 s countdown.
4. Back to normal: `adb reboot recovery`, then `..\fbtest\flash.ps1 -Image ..\phone\twrp\boot.img`
   (it must read back `d498d8fb…`), then `adb reboot`.

**If it hangs:** hold **Vol Down + Power** about 7 s, then **Vol Up + Power** into TWRP, and restore
from the PC.

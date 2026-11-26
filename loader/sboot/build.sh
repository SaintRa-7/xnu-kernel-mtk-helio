#!/bin/bash
# Build sboot for one board: build/sboot/NAME/sboot.bin. With IN and OUT, also the test boot image:
# sboot in front of the kernel of IN (the phone's own boot image, never in the repository).
#
#   loader/sboot/build.sh [BOARD [IN_BOOT.img OUT.img [PARTITION_SIZE]]]
#   loader/sboot/build.sh qemu          the same code for QEMU's virt machine (loader/sboot/emutest.sh)
#   SBOOT_COUNTDOWN_MS=15000 loader/sboot/build.sh a40 ...   a countdown long enough to read the screen
#   SBOOT_XNU_WDT_S=30 loader/sboot/build.sh a40 ...         the watchdog's time after the jump to XNU (60; 0 = off)
#   SBOOT_WDT_HANG_S=20 loader/sboot/build.sh a40 ...        a test of the watchdog's reset: Volume Down hangs
#
# The panel's values come from devices/BOARD/board.toml ([display]); the keys and the counter, which
# the schema has no keys for yet, from the table below, each with where it was read.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
BOARD=${1:-a40}
OUT=$ROOT/build/sboot/$BOARD
mkdir -p "$OUT"

case "$BOARD" in
a40)
	get() { "$ROOT/tools/boards.py" get a40 "$1"; }
	DEFS=(-DFB_BASE="$(get display.fb_base)UL" -DFB_PITCH="$(get display.fb_pitch)u"
		-DFB_WIDTH="$(get display.width)u" -DFB_HEIGHT="$(get display.height)u"
		# Volume Down: GPA1[6] of the alive pin controller (pinctrl@11CB0000; exynos7885_pin_banks0:
		# gpa1 at 0x060, bank_type_7: CON +0, DAT +4), active low (gpio-keys, exynos7904-a40_common.dtsi)
		-DKEY_CON=0x11CB0060UL -DKEY_DAT=0x11CB0064UL -DKEY_BIT=6 -DKEY_ACTIVE_LOW=1
		# the arch timer's 26 MHz (exynos7885.dts: timer clock-frequency; the phone's CNTFRQ agrees, sboot 2026-11-24)
		-DTICKS_PER_MS=26000u
		# the eMMC: dwmmc_0 (exynos7885.dts dwmmc0@13500000), as S-Boot leaves it after reading boot
		-DMMC_BASE=0x13500000UL
		# XNU's memory: the 2 GB bank above 4 GB, which no reserved region of S-Boot's tree touches
		# (sboot 2026-11-24: memory@880000000 = 0x880000000 + 0x80000000)
		-DXNU_BASE=0x880000000ULL -DXNU_SIZE=0x80000000ULL
		# the payload: the last 96 MiB of this partition (tools/payload-flash.sh's format). NOT DECIDED
		# for the A40: writing a payload there changes the disk; sboot only reads, and says if none is there
		-DSBOOT_PAYLOAD_PART="\"${SBOOT_PAYLOAD_PART:-cache}\"" -DSBOOT_PAYLOAD_TAIL=0x6000000ULL
		# the watchdog (wdt.h): exynos7885.dts watchdog@10060000, "samsung,exynos8-wdt", OSCCLK 26 MHz;
		# its syscon, the PMU (system-controller@11c80000)
		-DWDT_BASE=0x10060000UL -DPMU_BASE=0x11c80000UL -DWDT_CLK_HZ=26000000u)
	SOC=exynos7904
	;;
qemu)
	# QEMU virt: RAM from 0x40000000, so the "panel" and the "key" are RAM the test sets; 62.5 MHz
	DEFS=(-DFB_BASE=0xEC000000UL -DFB_PITCH=4320u -DFB_WIDTH=1080u -DFB_HEIGHT=2340u
		-DKEY_CON=0x91000000UL -DKEY_DAT=0x91000004UL -DKEY_BIT=6 -DKEY_ACTIVE_LOW=1 -DTICKS_PER_MS=62500u
		# no DesignWare host in QEMU: the disk is an image in RAM the test puts there (32 MB)
		-DMMC_BASE=0x92000000UL -DSBOOT_RAMDISK_BASE=0xA0000000UL -DSBOOT_RAMDISK_BLOCKS=65536u
		# XNU's memory: 1 GB above 4 GB (the test runs QEMU with 8 GB); a payload in a 4 MiB tail
		-DXNU_BASE=0x100000000ULL -DXNU_SIZE=0x40000000ULL
		-DSBOOT_PAYLOAD_PART="\"xnupay\"" -DSBOOT_PAYLOAD_TAIL=0x400000ULL
		# the watchdog and the PMU as RAM the test fills and reads back (the A40's clock, for the same values)
		-DWDT_BASE=0x93000000UL -DPMU_BASE=0x93100000UL -DWDT_CLK_HZ=26000000u)
	SOC=exynos7904          # (the device tree XNU gets says the A40's chip: what the test checks)
	;;
qemuxnu)
	# QEMU virt again, for the real kernel (loader/sboot/xnurun.sh): its own GIC and io window in the
	# device tree (soc/qemu-virt.toml), XNU's 2 GB as on the A40, and room for a real payload (a 32 MiB
	# tail of an 80 MiB disk: sboot wants the partition twice the tail)
	DEFS=(-DFB_BASE=0xEC000000UL -DFB_PITCH=4320u -DFB_WIDTH=1080u -DFB_HEIGHT=2340u
		-DKEY_CON=0x91000000UL -DKEY_DAT=0x91000004UL -DKEY_BIT=6 -DKEY_ACTIVE_LOW=1 -DTICKS_PER_MS=62500u
		-DMMC_BASE=0x92000000UL -DSBOOT_RAMDISK_BASE=0xA0000000UL -DSBOOT_RAMDISK_BLOCKS=163840u
		-DXNU_BASE=0x100000000ULL -DXNU_SIZE=0x80000000ULL
		-DSBOOT_PAYLOAD_PART="\"xnupay\"" -DSBOOT_PAYLOAD_TAIL=0x2000000ULL
		-DWDT_BASE=0x93000000UL -DPMU_BASE=0x93100000UL -DWDT_CLK_HZ=26000000u -DWDT_XNU_SECONDS=0u)
	SOC=qemu-virt
	;;
*)
	echo "build.sh: no sboot values for board \"$BOARD\" (a40, qemu, qemuxnu)" >&2
	exit 1
	;;
esac

# the font: a rendering of a font of this machine, made here and never committed (as loader/build.sh's)
if [ ! -s "$ROOT/build/sboot/font8x16.h" ]; then
	python3 "$ROOT/tools/mkfont8x16.py" > "$ROOT/build/sboot/font8x16.h.new" ||
		{ echo "build.sh: no font: install python3-pil and fonts-dejavu-core" >&2; exit 1; }
	mv "$ROOT/build/sboot/font8x16.h.new" "$ROOT/build/sboot/font8x16.h"
fi

# the SoC's values for the device tree XNU gets, from soc/SOC.toml: the io window, the GIC-400, the
# UART, each core's MPIDR, the first big core, and the order the cores are offered in (the boot core,
# the big ones, the rest)
read -r -a SOCDEFS < <(python3 - "$ROOT/tools" "$ROOT/soc/$SOC.toml" << 'EOF'
import sys
sys.path.insert(0, sys.argv[1])
import minitoml
p = minitoml.loads(open(sys.argv[2]).read())['platform']
if p.get('gic') != 'v2' or 'mpidr' not in p:
    sys.exit('build.sh: sboot needs a SoC file with gic = "v2" and an mpidr list')
big = sorted(p['big_cores'])
order = [0] + big + [c for c in range(1, p['cores']) if c not in big]
print(f'-DSOC_IO_BASE={p["io_base"]:#x}ULL -DSOC_IO_SIZE={p["io_size"]:#x}ULL',
      f'-DSOC_GIC_DIST={p["gic_dist"]:#x}ULL -DSOC_GIC_CPU={p["gic_cpu"]:#x}ULL -DSOC_UART0={p["uart0"]:#x}ULL',
      '-DSOC_MPIDR_LIST={' + ','.join(hex(m) for m in p['mpidr']) + '}',
      '-DSOC_CORE_ORDER={' + ','.join(map(str, order)) + '}',
      f'-DSOC_FIRST_BIG_CORE={big[0] if big else p["cores"]}')
EOF
)
[ ${#SOCDEFS[@]} -gt 0 ] || exit 1
DEFS+=("${SOCDEFS[@]}")

# the reference phone's identity (loader/identity.h) with its names inline: no pointers in sboot
python3 "$ROOT/tools/identity_inline.py" "$ROOT/loader/identity.h" > "$ROOT/build/sboot/identity_sboot.h"

VERSION=$(cd "$ROOT" && git describe --always --dirty 2> /dev/null || echo unknown)
# -fno-jump-tables: a switch made into a table of pointers would hold absolute addresses (the check
# below finds them: gpt_error_text's was the first)
CFLAGS=(--target=aarch64-none-elf -ffreestanding -fno-builtin -nostdlib -mgeneral-regs-only -mstrict-align
	-Os -fno-stack-protector -fno-pic -fno-jump-tables -Wall -Wextra -Werror -I"$HERE" -I"$ROOT/build/sboot")
clang "${CFLAGS[@]}" -c "$HERE/entry.S" -o "$OUT/entry.o"
[ -z "${SBOOT_COUNTDOWN_MS:-}" ] || DEFS+=(-DCOUNTDOWN_MS="${SBOOT_COUNTDOWN_MS}u")   # a longer one: time to read
[ -z "${SBOOT_XNU_WDT_S:-}" ] || DEFS+=(-DWDT_XNU_SECONDS="${SBOOT_XNU_WDT_S}u")    # the watchdog after the jump; 0 = off
# a test build of the reset: Volume Down arms the watchdog for this long and hangs (wdt.h)
[ -z "${SBOOT_WDT_HANG_S:-}" ] || DEFS+=(-DWDT_HANG_TEST="${SBOOT_WDT_HANG_S}u")
clang "${CFLAGS[@]}" "${DEFS[@]}" -DSBOOT_BOARD="\"$BOARD\"" -DSBOOT_VERSION="\"$VERSION\"" -c "$HERE/sboot.c" -o "$OUT/sboot.o"
# -N: text and read-only data packed together, no page alignment between them (one flat image)
ld.lld -N -Ttext=0 -e _start "$OUT/entry.o" "$OUT/sboot.o" -o "$OUT/sboot.elf"

# what has to be true of it: entry first, no data or bss (no globals: they would need a place),
# nothing absolute, smaller than SBOOT_CHAIN
[ "$(llvm-nm "$OUT/sboot.elf" | awk '$3 == "_start" { print $1 }')" = 0000000000000000 ] ||
	{ echo "build.sh: _start is not at 0" >&2; exit 1; }
if llvm-readelf -S "$OUT/sboot.elf" | grep -E ' \.(data|bss)' > /dev/null; then
	echo "build.sh: sboot has .data or .bss: it may have no globals" >&2; exit 1
fi
if llvm-readelf -r "$OUT/sboot.o" "$OUT/entry.o" | grep -E 'R_AARCH64_(ABS64|ABS32|MOVW)' > /dev/null; then
	echo "build.sh: absolute relocations: not position independent" >&2; exit 1
fi
llvm-objcopy -O binary "$OUT/sboot.elf" "$OUT/sboot.bin"
SIZE=$(stat -c %s "$OUT/sboot.bin")
CHAIN=$(( $(sed -n 's/^#define SBOOT_CHAIN *\(0x[0-9a-fA-F]*\).*/\1/p' "$HERE/sboot_layout.h") ))
[ "$SIZE" -le "$CHAIN" ] || { echo "build.sh: $SIZE bytes, more than SBOOT_CHAIN ($CHAIN)" >&2; exit 1; }
echo "build.sh: $BOARD: sboot $SIZE bytes ($VERSION) in build/sboot/$BOARD/sboot.bin"

if [ $# -ge 3 ]; then
	python3 "$HERE/pack.py" "$OUT/sboot.bin" "$2" "$3" ${4:+--partition-size "$4"}
fi

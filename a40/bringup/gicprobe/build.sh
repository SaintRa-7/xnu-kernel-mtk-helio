#!/bin/bash
# Build gicprobe: for the A40 (build/probe.bin) and for QEMU's virt machine with a GICv2
# (build/probe-qemu.bin: its GIC addresses, its 62.5 MHz counter). With IN and OUT, also the A40's
# test boot image (../fbtest/pack.py).
#   gicprobe/build.sh [IN_BOOT.img OUT.img [PARTITION_SIZE]]
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=$HERE/build
mkdir -p "$OUT"
CFLAGS=(--target=aarch64-none-elf -ffreestanding -fno-builtin -nostdlib -mgeneral-regs-only -mstrict-align
	-Os -fno-stack-protector -fno-pic -Wall -Wextra -Werror)
build() {   # NAME DEFINES...
	local name=$1; shift
	clang "${CFLAGS[@]}" -c "$HERE/entry.S" -o "$OUT/entry-$name.o"
	clang "${CFLAGS[@]}" "$@" -c "$HERE/probe.c" -o "$OUT/probe-$name.o"
	ld.lld -Ttext=0 -e _start --no-relax "$OUT/entry-$name.o" "$OUT/probe-$name.o" -o "$OUT/$name.elf"
	# nothing in it may point at an absolute address: it runs wherever S-Boot puts it
	if llvm-readelf -r "$OUT/probe-$name.o" | grep -E 'R_AARCH64_(ABS64|ABS32|MOVW)' > /dev/null; then
		echo "build.sh: $name has absolute relocations: not position independent" >&2; exit 1
	fi
	llvm-objcopy -O binary "$OUT/$name.elf" "$OUT/$name.bin"
	echo "build.sh: $name $(stat -c %s "$OUT/$name.bin") bytes"
}
build probe
build probe-qemu -DGICD=0x08000000UL -DGICC=0x08010000UL -DFB=0xEC000000UL -DPITCH=4320u -DWIDTH=1080u -DTICKS_PER_MS=62500u
if [ $# -ge 2 ]; then
	python3 -I "$HERE/../fbtest/pack.py" "$OUT/probe.bin" "$1" "$2" ${3:+--partition-size "$3"}
fi

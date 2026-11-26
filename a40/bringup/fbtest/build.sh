#!/bin/bash
# Build the fbtest stub and the test boot image.
#   fbtest/build.sh IN_BOOT.img OUT.img [PARTITION_SIZE]
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=$HERE/build
mkdir -p "$OUT"
clang --target=aarch64-linux-gnu -c "$HERE/stub.S" -o "$OUT/stub.o"
ld.lld -Ttext=0 "$OUT/stub.o" -o "$OUT/stub.elf"                   # (to read: llvm-objdump -d)
llvm-objcopy -O binary "$OUT/stub.elf" "$OUT/stub.bin"
echo "build.sh: stub $(stat -c %s "$OUT/stub.bin") bytes"
if [ $# -ge 2 ]; then
	python3 -I "$HERE/pack.py" "$OUT/stub.bin" "$1" "$2" ${3:+--partition-size "$3"}
fi

#!/bin/bash
# sboot in QEMU: virt machine, GICv2, Cortex-A53 at EL1, MMU off, as S-Boot leaves an Exynos phone.
# sboot (built for QEMU: loader/sboot/build.sh qemu) runs in front of a stand-in "Android kernel"
# that writes where it ran and what x0 it got. x0 is QEMU's own device tree, so the tree reading is
# tested on a real one. Run twice: Volume Down up, then held (a word of RAM the build points the key at).
# Checks the RAM log's lines and that the stand-in kernel ran at sboot's address with x0 unchanged.
#   loader/sboot/emutest.sh
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
command -v qemu-system-aarch64 > /dev/null || { echo "emutest: no qemu-system-aarch64 (Ubuntu: qemu-system-arm)"; exit 1; }
bash "$HERE/build.sh" qemu > /dev/null
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
LOAD=0x80080000
DTB=0x40000000          # where QEMU's virt machine puts its device tree
KEY=0x91000004          # KEY_DAT of the qemu build

cat > "$W/fake.S" << 'EOF'
    .text
    .global _start
_start:
    b       1f
    .word   0
    .quad   0x80000, 0x400000, 0xa, 0, 0, 0
    .ascii  "ARM\x64"
    .word   0
1:  adr     x1, _start
    ldr     x2, =0x90000000
    str     x1, [x2]
    str     x0, [x2, #8]
    ldr     x3, =0x0c0ffee0ddba11ed
    str     x3, [x2, #16]
2:  wfe
    b       2b
    .ltorg
EOF
clang --target=aarch64-linux-gnu -c "$W/fake.S" -o "$W/fake.o"
ld.lld -Ttext=0 "$W/fake.o" -o "$W/fake.elf"
llvm-objcopy -O binary "$W/fake.elf" "$W/fake.bin"
python3 -I - "$W/fake.bin" "$W/fake-boot.img" << 'EOF'
import struct, sys
k = open(sys.argv[1], 'rb').read()
k += b'\0' * (-len(k) % 8) + b'\0' * 65536
r = b'RAMDISK!' * 512
h = bytearray(2048)
h[0:8] = b'ANDROID!'
struct.pack_into('<10I', h, 8, len(k), 0x10008000, len(r), 0x11000000, 0, 0, 0x10000100, 2048, 0, 0)
pad = lambda b: b + b'\0' * (-len(b) % 2048)
open(sys.argv[2], 'wb').write(bytes(h) + pad(k) + pad(r))
EOF
python3 -I "$HERE/pack.py" "$ROOT/build/sboot/qemu/sboot.bin" "$W/fake-boot.img" "$W/test.img" > /dev/null
python3 -I - "$W/test.img" "$W/blob.bin" "$W/tramp.bin" "$LOAD" "$DTB" "$W/log_at" << 'EOF'
import struct, sys
d = open(sys.argv[1], 'rb').read()
n = struct.unpack_from('<I', d, 8)[0]
blob = d[2048:2048 + n]
open(sys.argv[2], 'wb').write(blob)
load, dtb = int(sys.argv[4], 0), int(sys.argv[5], 0)
chain, length = struct.unpack_from('<Q', blob, 48)[0], struct.unpack_from('<Q', blob, 32)[0]
open(sys.argv[6], 'w').write(hex(load + chain + length + 0x100))        # SBOOT_ROOM_LOG
code = struct.pack('<IIII', 0x58000080, 0x580000a9, 0xd61f0120, 0xd503201f) + struct.pack('<QQ', dtb, load)
open(sys.argv[3], 'wb').write(code)
EOF
LOG=$(cat "$W/log_at")

run() {   # NAME KEY_VALUE: one boot; leaves $W/NAME.log and $W/NAME.mark
	local name=$1 key=$2
	(sleep 9; echo "pmemsave $LOG 0x4000 \"$W/$name.log\""; echo "pmemsave 0x90000000 24 \"$W/$name.mark\""; sleep 2; echo q) |
		timeout 40 qemu-system-aarch64 -M virt,gic-version=2 -cpu cortex-a53 -smp 8 -m 4G -display none -serial none \
		-monitor stdio \
		-device loader,file="$W/blob.bin",addr=$LOAD,force-raw=on \
		-device loader,file="$W/tramp.bin",addr=0x40200000,force-raw=on \
		-device loader,addr=$KEY,data="$key",data-len=4 \
		-device loader,addr=0x40200000,cpu-num=0 > "$W/$name.qemu" 2>&1 || true
	[ -f "$W/$name.log" ] || { echo "emutest: QEMU wrote nothing ($name):"; tail -20 "$W/$name.qemu"; exit 1; }
}
run up 0xff         # GPA1 DAT bit 6 = 1: not pressed (active low)
run held 0xbf       # bit 6 = 0: pressed

python3 -I - "$W" "$LOAD" "$DTB" << 'EOF'
import struct, sys
w, load, dtb = sys.argv[1], int(sys.argv[2], 0), int(sys.argv[3], 0)
ok = True
def check(what, good):
    global ok
    ok &= good
    print(('  ok   ' if good else '  FAIL ') + what)
for name, held in (('up', False), ('held', True)):
    raw = open(f'{w}/{name}.log', 'rb').read()
    check(f'{name}: the RAM log starts with SBOOTLOG', raw[:8] == b'SBOOTLOG')
    text = raw[8:].split(b'\0', 1)[0].decode('ascii', 'replace')
    if name == 'up':
        print('  --- the log of the first run ---')
        print('\n'.join('  | ' + l for l in text.splitlines()))
        print('  ---')
    check(f'{name}: names itself', 'HakiOS sboot' in text and '(qemu)' in text)
    check(f'{name}: EL1, at the load address', 'EL1,' in text and f'loaded at {load:#x}' in text)
    check(f'{name}: read the device tree at x0', f'device tree {dtb:#x}' in text)
    check(f'{name}: found QEMU\'s RAM (0x40000000 + 4 GB)', 'RAM 0x40000000 + 0x100000000' in text and '4096 MB' in text)
    check(f'{name}: an empty disk (no GPT), said so, went on', 'disk: a RAM disk' in text and 'GPT: no EFI PART' in text)
    check(f'{name}: the key read as ' + ('HELD' if held else 'up'), ('Volume Down: HELD' in text) == held)
    check(f'{name}: XNU ' + ('asked for, and said there is no disk for a payload' if held else 'not asked for'),
          ('XNU asked for, but there is no disk' in text) == held)
    check(f'{name}: went on to Android', 'Starting Android' in text)
    where, x0, magic = struct.unpack('<QQQ', open(f'{w}/{name}.mark', 'rb').read())
    check(f'{name}: the stand-in kernel ran at {where:#x} with x0 {x0:#x}',
          magic == 0x0c0ffee0ddba11ed and where == load and x0 == dtb)
print('emutest: ALL OK' if ok else 'emutest: FAILED')
sys.exit(0 if ok else 1)
EOF

#!/bin/bash
# gicprobe in QEMU: virt machine, GICv2 (gic-version=2), 8 Cortex-A53s (the others stay off, as under
# S-Boot; with one CPU a GIC-400's banked ITARGETSR0 reads 0, as the spec says), EL1, MMU off. The probe built
# for QEMU's addresses (build/probe-qemu.bin), in front of a stand-in kernel as in ../fbtest/emutest.sh.
# Reads each band's colour back from the framebuffer and checks the stand-in kernel ran afterwards.
#   gicprobe/emutest.sh
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
LOAD=0x80080000
DTB=0x9f000000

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
k = open(sys.argv[1], 'rb').read() + b'\0' * 65536
r = b'RAMDISK!' * 512
h = bytearray(2048)
h[0:8] = b'ANDROID!'
struct.pack_into('<10I', h, 8, len(k), 0x10008000, len(r), 0x11000000, 0, 0, 0x10000100, 2048, 0, 0)
pad = lambda b: b + b'\0' * (-len(b) % 2048)
open(sys.argv[2], 'wb').write(bytes(h) + pad(k) + pad(r))
EOF
python3 -I "$HERE/../fbtest/pack.py" "$HERE/build/probe-qemu.bin" "$W/fake-boot.img" "$W/test.img" > /dev/null
python3 -I - "$W/test.img" "$W/blob.bin" "$W/tramp.bin" "$LOAD" "$DTB" << 'EOF'
import struct, sys
d = open(sys.argv[1], 'rb').read()
n = struct.unpack_from('<I', d, 8)[0]
open(sys.argv[2], 'wb').write(d[2048:2048 + n])
load, dtb = int(sys.argv[4], 0), int(sys.argv[5], 0)
code = struct.pack('<IIII', 0x58000080, 0x580000a9, 0xd61f0120, 0xd503201f) + struct.pack('<QQ', dtb, load)
open(sys.argv[3], 'wb').write(code)
EOF
# the probe waits 5 s at the end (on QEMU's faster counter, about 2 s): look after 8 s
(sleep 8; echo "pmemsave 0xec000000 0x600000 \"$W/fb.bin\""; echo "pmemsave 0x90000000 24 \"$W/mark.bin\""; sleep 2; echo q) |
	timeout 40 qemu-system-aarch64 -M virt,gic-version=2 -cpu cortex-a53 -smp 8 -m 4G -display none -serial none -monitor stdio \
	-device loader,file="$W/blob.bin",addr=$LOAD,force-raw=on \
	-device loader,file="$W/tramp.bin",addr=0x40200000,force-raw=on \
	-device loader,addr=0x40200000,cpu-num=0 > "$W/qemu.out" 2>&1 || true
[ -f "$W/fb.bin" ] || { echo "emutest: QEMU wrote nothing:"; tail -20 "$W/qemu.out"; exit 1; }

python3 -I - "$W" "$LOAD" "$DTB" << 'EOF'
import struct, sys
w, load, dtb = sys.argv[1], int(sys.argv[2], 0), int(sys.argv[3], 0)
names = {0xFF00C000: 'green', 0xFFFF0000: 'red', 0xFFFFD000: 'yellow', 0xFF0040FF: 'blue', 0xFFFF00FF: 'magenta',
         0xFF808080: 'grey', 0xFF303030: 'dark', 0xFFFFFFFF: 'white', 0: 'black'}
fb = open(f'{w}/fb.bin', 'rb').read()
want = ['blue', 'green', 'green', 'green', 'green', 'green', 'white']
what = ['exception level (blue = EL1)', 'CPU-interface bit', 'EOImode left clear', 'virtual timer PPI 27 taken',
        'second timer interrupt after EOI', 'SGI to self taken', 'handed over']
ok = True
for i, (good, label) in enumerate(zip(want, what)):
    first = struct.unpack_from('<I', fb, i * 200 * 4320)[0]
    last = struct.unpack_from('<I', fb, (i * 200 + 179) * 4320 + 1079 * 4)[0]
    seen = names.get(first, hex(first))
    good_here = seen == good and first == last
    ok &= good_here
    print(f"  {'ok  ' if good_here else 'FAIL'} band {i + 1}: {seen:8} {label}")
gap = struct.unpack_from('<I', fb, 190 * 4320)[0]
print(f"  {'ok  ' if gap == 0 else 'FAIL'} the gap between bands is untouched")
ok &= gap == 0
where, x0, magic = struct.unpack('<QQQ', open(f'{w}/mark.bin', 'rb').read())
good = magic == 0x0c0ffee0ddba11ed and where == load and x0 == dtb
print(f"  {'ok  ' if good else 'FAIL'} then the stand-in kernel ran at {where:#x} with x0 {x0:#x}")
ok &= good
print('emutest: ALL OK' if ok else 'emutest: FAILED')
sys.exit(0 if ok else 1)
EOF

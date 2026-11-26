#!/bin/bash
# Run the fbtest stub in QEMU (an emulated Cortex-A53, MMU off, as S-Boot leaves the A40) with a stand-in
# "real kernel": 3 MB whose first instructions write where they run and what x0 they got to memory.
# Checks: the bands are in the framebuffer, the stand-in was copied whole to the stub's address and ran
# there, x0 came through. Also checks that the test boot image carries the real kernel and the ramdisk
# unchanged.
#   fbtest/emutest.sh ORIGINAL_BOOT.img TEST_BOOT.img
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
LOAD=0x80080000        # where S-Boot puts a kernel on the A40 (base 0x80000000 + text_offset)
DTB=0x9f000000         # a made-up device tree address, for x0
MARK=0x90000000

# the stand-in kernel: an arm64 Image header, then: store its own address, x0 and a magic at MARK, stop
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
llvm-objcopy -O binary "$W/fake.elf" "$W/fake.code"
# 3 MB: the code, then random bytes (they have to arrive whole too)
python3 -I - "$W/fake.code" "$W/fake.bin" << 'EOF'
import os, sys
code = open(sys.argv[1], 'rb').read()
open(sys.argv[2], 'wb').write(code + os.urandom(3 * 1024 * 1024 - len(code)))
EOF

# a boot image around it, then ours around that (pack.py, as for the phone)
python3 -I - "$W/fake.bin" "$W/fake-boot.img" << 'EOF'
import struct, sys
k = open(sys.argv[1], 'rb').read()
r = b'RAMDISK!' * 512
h = bytearray(2048)
h[0:8] = b'ANDROID!'
struct.pack_into('<10I', h, 8, len(k), 0x10008000, len(r), 0x11000000, 0, 0, 0x10000100, 2048, 0, 0)
pad = lambda b: b + b'\0' * (-len(b) % 2048)
open(sys.argv[2], 'wb').write(bytes(h) + pad(k) + pad(r))
EOF
python3 -I "$HERE/pack.py" "$HERE/build/stub.bin" "$W/fake-boot.img" "$W/test.img" > /dev/null
python3 -I - "$W/test.img" "$W/blob.bin" << 'EOF'
import struct, sys
d = open(sys.argv[1], 'rb').read()
n = struct.unpack_from('<I', d, 8)[0]
open(sys.argv[2], 'wb').write(d[2048:2048 + n])
EOF

# run it: blob at LOAD, PC there, x0 = DTB (set by a 3-instruction trampoline at 0x40200000, above QEMU's own tree)
python3 -I - "$W/tramp.bin" "$LOAD" "$DTB" << 'EOF'
import struct, sys
load, dtb = int(sys.argv[2], 0), int(sys.argv[3], 0)
# ldr x0, =dtb ; ldr x9, =load ; br x9 ; (literals)
code = struct.pack('<III', 0x58000080, 0x580000a9, 0xd61f0120) + struct.pack('<I', 0xd503201f)
code += struct.pack('<QQ', dtb, load)
open(sys.argv[1], 'wb').write(code)
EOF
(sleep 6; echo "pmemsave 0xec000000 0x4000 \"$W/fb.bin\""; echo "pmemsave 0x90000000 24 \"$W/mark.bin\"";
 echo "pmemsave $LOAD $(stat -c %s "$W/fake.bin") \"$W/moved.bin\""; echo "info registers"; sleep 2; echo q) |
	timeout 30 qemu-system-aarch64 -M virt -cpu cortex-a53 -m 4G -display none -serial none -monitor stdio \
	-device loader,file="$W/blob.bin",addr=$LOAD,force-raw=on \
	-device loader,file="$W/tramp.bin",addr=0x40200000,force-raw=on \
	-device loader,addr=0x40200000,cpu-num=0 > "$W/qemu.out" 2>&1 || true
grep -E '^ ?PC=' "$W/qemu.out" | head -1 || true
[ -f "$W/fb.bin" ] || { echo "emutest: QEMU wrote nothing; its output:"; tail -25 "$W/qemu.out"; exit 1; }

python3 -I - "$W" "$LOAD" "$DTB" "$1" "$2" << 'EOF'
import struct, sys
w, load, dtb, orig, test = sys.argv[1], int(sys.argv[2], 0), int(sys.argv[3], 0), sys.argv[4], sys.argv[5]
ok = True
def check(what, good):
    global ok
    ok &= good
    print(('  ok   ' if good else '  FAIL ') + what)
fb = open(f'{w}/fb.bin', 'rb').read()
check('band 1 (0xFFFF0000) at the framebuffer start', struct.unpack_from('<I', fb, 0)[0] == 0xFFFF0000)
pitch, lines = 4320, 200
band2 = open(f'{w}/fb.bin', 'rb').read()  # (0x4000 bytes only: the first band's start)
mark = open(f'{w}/mark.bin', 'rb').read()
where, x0, magic = struct.unpack('<QQQ', mark)
check(f'the stand-in kernel ran (magic {magic:#x})', magic == 0x0c0ffee0ddba11ed)
check(f'... at the stub\'s own address ({where:#x} == {load:#x})', where == load)
check(f'... with x0 as given ({x0:#x} == {dtb:#x})', x0 == dtb)
check('... copied there byte for byte (3 MB)', open(f'{w}/moved.bin', 'rb').read() == open(f'{w}/fake.bin', 'rb').read())
# the real test image: the real kernel and the ramdisk unchanged
def sections(path):
    d = open(path, 'rb').read()
    ks, _, rs = struct.unpack_from('<III', d, 8)
    page = struct.unpack_from('<I', d, 36)[0]
    k = d[page:page + ks]
    at = page + -(-ks // page) * page
    return d, k, d[at:at + rs]
od, ok_k, ok_r = sections(orig)
td, tk, tr = sections(test)
check('test image: the real kernel is carried whole at +0x1000', tk[0x1000:0x1000 + len(ok_k)] == ok_k)
check('test image: the ramdisk is unchanged', tr == ok_r)
check('test image: the command line is unchanged', td[64:576] == od[64:576] and td[608:1632] == od[608:1632])
check('test image: the size is the partition\'s', len(td) == len(od))
print('emutest: ALL OK' if ok else 'emutest: FAILED')
sys.exit(0 if ok else 1)
EOF

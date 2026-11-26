#!/bin/bash
# The real kernel, started the way sboot starts it on the Galaxy A40, in QEMU: virt with a GICv2 and a
# Cortex-A53 (ARMv8.0: what the A40's cores are, so an instruction the A40 does not have stops here as it
# does there), at EL1 with the MMU off, XNU in 2 GB above 4 GB. sboot is the "qemuxnu" build
# (soc/qemu-virt.toml in the device tree), the payload the one made for the phone (build/a40-payload),
# Volume Down held. After SECS seconds: sboot's log, the end of XNU's loader_log (from RAM, as sboot
# reads it on the phone after the watchdog's reset), and the last exceptions QEMU saw.
#
#   loader/sboot/xnurun.sh [SECS [PAYLOAD.bin]]      (30; build/a40-payload/payload.bin)
#   XNURUN_LINES=200 ...                              how much of XNU's log to show (80)
#   XNURUN_KEEP=DIR ...                               keep the run's files there
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
SECS=${1:-30}
PAYLOAD=${2:-$ROOT/build/a40-payload/payload.bin}
command -v qemu-system-aarch64 > /dev/null || { echo "xnurun: no qemu-system-aarch64"; exit 1; }
[ -f "$PAYLOAD" ] || { echo "xnurun: no payload $PAYLOAD"; exit 1; }
bash "$HERE/build.sh" qemuxnu > /dev/null
if [ -n "${XNURUN_KEEP:-}" ]; then W=$XNURUN_KEEP; rm -rf "$W"; mkdir -p "$W"; else W=$(mktemp -d); trap 'rm -rf "$W"' EXIT; fi
LOAD=0x80080000
DTB=0x40000000
DISK=0xA0000000
XNU_BASE=0x100000000

# the Android stand-in (sboot goes there only if it refuses the payload)
cat > "$W/android.S" << 'EOF'
    .text
    .global _start
_start:
    b       1f
    .word   0
    .quad   0x80000, 0x400000, 0xa, 0, 0, 0
    .ascii  "ARM\x64"
    .word   0
1:  wfe
    b       1b
EOF
clang --target=aarch64-linux-gnu -c "$W/android.S" -o "$W/android.o"
ld.lld -Ttext=0 "$W/android.o" -o "$W/android.elf"
llvm-objcopy -O binary "$W/android.elf" "$W/android.bin"

python3 -I - "$W" "$PAYLOAD" << 'EOF'
import struct, sys, zlib
w, payload_path = sys.argv[1], sys.argv[2]
payload = open(payload_path, 'rb').read()
payload += b'\0' * (-len(payload) % 4)
def fletcher(data):
    a = b = 0
    for (word,) in struct.iter_unpack('<I', data):
        a = (a + word) % 0xffffffff
        b = (b + a) % 0xffffffff
    return (b << 32) | a
BLOCKS, TAIL = 163840, 0x2000000 // 512
assert len(payload) + 512 <= TAIL * 512, 'the payload is bigger than the qemuxnu tail'
d = bytearray(BLOCKS * 512)
parts = [('boot', 64, 2111), ('xnupay', 2112, BLOCKS - 34)]
e = bytearray(128 * 128)
for i, (name, first, last) in enumerate(parts):
    o = 128 * i
    e[o:o + 16] = b'\x11' * 16
    e[o + 16:o + 32] = bytes([i + 1]) * 16
    struct.pack_into('<QQ', e, o + 32, first, last)
    e[o + 56:o + 56 + 2 * len(name)] = name.encode('utf-16-le')
d[1024:1024 + len(e)] = e
h = bytearray(92)
h[0:8] = b'EFI PART'
struct.pack_into('<IIIIQQQQ', h, 8, 0x10000, 92, 0, 0, 1, BLOCKS - 1, 64, BLOCKS - 34)
struct.pack_into('<QII I', h, 72, 2, 128, 128, zlib.crc32(bytes(e)))
struct.pack_into('<I', h, 16, zlib.crc32(bytes(h)))
d[512:512 + 92] = h
d[64 * 512:64 * 512 + 8] = b'ANDROID!'
at = (BLOCKS - 34 + 1 - TAIL) * 512
d[at:at + 512] = struct.pack('<IIQQ', 0x4c504b48, 1, len(payload), fletcher(payload)).ljust(512, b'\0')
d[at + 512:at + 512 + len(payload)] = payload
open(f'{w}/disk.img', 'wb').write(d)
k = open(f'{w}/android.bin', 'rb').read()
k += b'\0' * (-len(k) % 8) + b'\0' * 65536
h = bytearray(2048); h[0:8] = b'ANDROID!'
struct.pack_into('<10I', h, 8, len(k), 0x10008000, 0, 0x11000000, 0, 0, 0x10000100, 2048, 0, 0)
open(f'{w}/boot.img', 'wb').write(bytes(h) + k + b'\0' * (-len(k) % 2048))
EOF
python3 -I "$HERE/pack.py" "$ROOT/build/sboot/qemuxnu/sboot.bin" "$W/boot.img" "$W/test.img" > /dev/null
python3 -I - "$W/test.img" "$W/blob.bin" "$W/tramp.bin" "$LOAD" "$DTB" "$W/log_at" << 'EOF'
import struct, sys
d = open(sys.argv[1], 'rb').read()
n = struct.unpack_from('<I', d, 8)[0]
blob = d[2048:2048 + n]
open(sys.argv[2], 'wb').write(blob)
load, dtb = int(sys.argv[4], 0), int(sys.argv[5], 0)
chain, length = struct.unpack_from('<Q', blob, 48)[0], struct.unpack_from('<Q', blob, 32)[0]
open(sys.argv[6], 'w').write(hex(load + chain + length + 0x100))
code = struct.pack('<IIII', 0x58000080, 0x580000a9, 0xd61f0120, 0xd503201f) + struct.pack('<QQ', dtb, load)
open(sys.argv[3], 'wb').write(code)
EOF
LOG=$(cat "$W/log_at")

# where loader_log and its counter are, from the kernel in the payload (its LC_SYMTAB: llvm-nm reads
# the Mach-O straight out of the payload file once it is cut out)
python3 -I - "$PAYLOAD" "$W/kernel.macho" << 'EOF'
import struct, sys
d = open(sys.argv[1], 'rb').read()
# mkpayload.py's XNUP container: find the Mach-O by its magic and size it by its last segment
i = d.find(struct.pack('<I', 0xfeedfacf))
assert i >= 0, 'no Mach-O in the payload'
ncmds, sizeofcmds = struct.unpack_from('<II', d, i + 16)
end, lc = 0, i + 32
for _ in range(ncmds):
    cmd, size = struct.unpack_from('<II', d, lc)
    if cmd == 0x19:
        fileoff, filesize = struct.unpack_from('<QQ', d, lc + 40)
        end = max(end, fileoff + filesize)
    elif cmd == 0x2:
        symoff, nsyms, stroff, strsize = struct.unpack_from('<IIII', d, lc + 8)
        end = max(end, symoff + nsyms * 16, stroff + strsize)
    lc += size
open(sys.argv[2], 'wb').write(d[i:i + end])
EOF
sym() { llvm-nm "$W/kernel.macho" | awk -v s="$1" '$3 == s { print $1 }'; }
VLOG=0x$(sym _loader_log); VLEN=0x$(sym _loader_log_len)
PLOG=$(( VLOG - 0xfffffff004000000 + XNU_BASE )); PLEN=$(( VLEN - 0xfffffff004000000 + XNU_BASE ))

(sleep "$SECS"; echo "pmemsave $LOG 0x4000 \"$W/sboot.log\""; echo "pmemsave $PLOG 0x140000 \"$W/xnu.log\"";
 echo "pmemsave $PLEN 4 \"$W/xnu.len\""; echo "info registers"; sleep 2; echo q) |
	timeout $((SECS + 60)) qemu-system-aarch64 -M virt,gic-version=2 -cpu cortex-a53 -smp 8 -m 8G -display none \
	-serial none -monitor stdio -d int,unimp,guest_errors -D "$W/qemu-int.log" \
	-device loader,file="$W/blob.bin",addr=$LOAD,force-raw=on \
	-device loader,file="$W/tramp.bin",addr=0x40200000,force-raw=on \
	-device loader,file="$W/disk.img",addr=$DISK,force-raw=on \
	-device loader,addr=0x91000004,data=0xbf,data-len=4 \
	-device loader,addr=0x40200000,cpu-num=0 > "$W/qemu.out" 2>&1 || true

python3 -I - "$W" "${XNURUN_LINES:-80}" << 'EOF'
import struct, sys
w, nlines = sys.argv[1], int(sys.argv[2])
raw = open(f'{w}/sboot.log', 'rb').read()
print('==== sboot ====')
print(raw[8:].split(b'\0', 1)[0].decode('ascii', 'replace').rstrip())
x = open(f'{w}/xnu.log', 'rb').read()
n = struct.unpack('<I', open(f'{w}/xnu.len', 'rb').read())[0]
end = len(x.rstrip(b'\0'))
print(f'==== XNU loader_log: len {n}, {end} bytes before the zeros; last {nlines} lines ====')
print('\n'.join(x[:end].decode('ascii', 'replace').splitlines()[-nlines:]))
EOF
echo "==== QEMU: last exceptions ===="
grep -E "Taking exception|ESR|ELR|FAR|Undefined|unimplemented|invalid" "$W/qemu-int.log" | tail -24 || true
echo "==== registers at the end ===="
grep -E "^PC=|^X0[0-3]|PSTATE" "$W/qemu.out" | head -6 || true

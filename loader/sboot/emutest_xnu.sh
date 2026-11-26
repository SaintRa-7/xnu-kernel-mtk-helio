#!/bin/bash
# sboot's way to XNU, in QEMU (virt, GICv2, Cortex-A53 at EL1, MMU off, 8 GB): with Volume Down held,
# sboot reads a payload from the tail of the partition "xnupay" of a disk image in RAM, loads its
# Mach-O kernel, builds the device tree and boot_args, and jumps. The "kernel" is a stand-in: a real
# Mach-O (__TEXT at 0xfffffff007004000, LC_UNIXTHREAD) whose code writes where it runs and its x0.
# The payload is made by tools/mkpayload.py and put in the tail as tools/payload-flash.sh does.
#
# Checked: the stand-in ran at its entry with x0 = boot_args; every boot_args field; the device tree,
# node by node; the root (md0) byte for byte; the watchdog armed for 60 s and the PMU letting its reset
# through (wdt.h: both are RAM here, filled as a phone's might be); sboot's log kept in RAM before the
# jump, and a kept log shown at the next boot, then cleared, a damaged one refused (prevlog.h); where
# XNU's loader_log is, from the stand-in's symbol table, kept before the jump, and after a reset a log
# put there shown, its end found though its counter says 0 (xnulog.h). Then again with one byte of the payload wrong: sboot has
# to refuse it by its sum and start Android.
#   loader/sboot/emutest_xnu.sh
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
command -v qemu-system-aarch64 > /dev/null || { echo "emutest_xnu: no qemu-system-aarch64 (Ubuntu: qemu-system-arm)"; exit 1; }
bash "$HERE/build.sh" qemu > /dev/null
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
LOAD=0x80080000          # where the "boot image's kernel" (sboot) is put
DTB=0x40000000           # QEMU's own device tree, as S-Boot's
DISK=0xA0000000          # SBOOT_RAMDISK_BASE of the qemu build
XNU_BASE=0x100000000     # XNU_BASE of the qemu build

# two stand-ins, both writing at 0x90000000: where they ran, x0, a magic (one for Android, one for XNU)
for who in android:0x0a0d401d0a0d401d xnu:0x0c0ffee0ddba11ed; do
	name=${who%%:*} magic=${who#*:}
	cat > "$W/$name.S" << EOF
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
    ldr     x3, =$magic
    str     x3, [x2, #16]
2:  wfe
    b       2b
    .ltorg
EOF
	clang --target=aarch64-linux-gnu -c "$W/$name.S" -o "$W/$name.o"
	ld.lld -Ttext=0 "$W/$name.o" -o "$W/$name.elf"
	llvm-objcopy -O binary "$W/$name.elf" "$W/$name.bin"
done

python3 -I - "$W" "$ROOT" << 'EOF'
import os, struct, subprocess, sys, zlib
w, root = sys.argv[1], sys.argv[2]
# the XNU stand-in as a Mach-O: header, LC_SEGMENT_64 __TEXT, LC_UNIXTHREAD (pc = its start)
code = open(f'{w}/xnu.bin', 'rb').read()
VM = 0xfffffff007004000
seg = struct.pack('<II16sQQQQIIII', 0x19, 72, b'__TEXT', VM, 0x8000, 0x4000, len(code), 5, 5, 0, 0)
state = [0] * 33
state[32] = VM
thread = struct.pack('<IIII', 0x5, 16 + 33 * 8 + 8, 6, 68) + struct.pack('<33Q', *state) + struct.pack('<II', 0, 0)
SYMS = {'_loader_log': VM + 0x100000, '_loader_log_len': VM + 0xf0000, '_loader_log_ring_at': VM + 0xf0004,
        '_loader_log_wrapped': VM + 0xf0008, '_loader_logger_not_this': VM + 0xe0000, '_other': VM}
body = code + b'\0' * (-len(code) % 8)
symoff = 0x4000 + len(body)
strtab = b'\0'
nl = b''
for name, value in SYMS.items():
    nl += struct.pack('<IBBHQ', len(strtab), 0xf, 1, 0, value)
    strtab += name.encode() + b'\0'
symtab = struct.pack('<IIIIII', 0x2, 24, symoff, len(SYMS), symoff + len(nl), len(strtab))
cmds = seg + thread + symtab
macho = struct.pack('<IIIIIIII', 0xfeedfacf, 0x0100000c, 0, 2, 3, len(cmds), 0, 0) + cmds
macho += b'\0' * (0x4000 - len(macho)) + body + nl + strtab
open(f'{w}/kernel.macho', 'wb').write(macho)
open(f'{w}/root.apfs', 'wb').write(os.urandom(65536 + 1234))        # (not a multiple of a page)
subprocess.run([sys.executable, '-I', f'{root}/loader/mkpayload.py', '-o', f'{w}/payload.bin',
                f'kernel={w}/kernel.macho', f'ramdisk={w}/root.apfs'], check=True, stdout=subprocess.DEVNULL)
payload = open(f'{w}/payload.bin', 'rb').read()
payload += b'\0' * (-len(payload) % 4)

def fletcher(data):          # as tools/payload-flash.sh
    a = b = 0
    for (word,) in struct.iter_unpack('<I', data):
        a = (a + word) % 0xffffffff
        b = (b + a) % 0xffffffff
    return (b << 32) | a

def disk(payload, path, flip=None):
    """the disk image; with flip, one byte of the payload is changed after its sum went in the header"""
    BLOCKS, TAIL = 65536, 0x400000 // 512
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
    at = (BLOCKS - 34 + 1 - TAIL) * 512                            # the tail of xnupay
    d[at:at + 512] = struct.pack('<IIQQ', 0x4c504b48, 1, len(payload), fletcher(payload)).ljust(512, b'\0')
    d[at + 512:at + 512 + len(payload)] = payload
    if flip is not None:
        d[at + 512 + flip] ^= 0x40                                  # the sum in the header no longer fits
    open(path, 'wb').write(d)
    return at
disk(payload, f'{w}/disk.img')
disk(payload, f'{w}/disk-bad.img', flip=len(payload) // 2)

def prevlog(text, path, damage=False):
    h = 0
    for b in text:
        h = (h * 31 + b) & 0xffffffff
    body = bytearray(text)
    if damage:
        body[3] ^= 1
    open(path, 'wb').write(b'SBOOTPRV' + struct.pack('<II', len(text), h) + bytes(body))
kept = ''.join(f'line {i} of the boot before\n' for i in range(1, 13)) + 'XNU: the last words'
prevlog(kept.encode(), f'{w}/prev.bin')
prevlog(kept.encode(), f'{w}/prev-bad.bin', damage=True)
open(f'{w}/xsym.bin', 'wb').write(b'SBOOTSYM' + struct.pack('<4Q', SYMS['_loader_log'], SYMS['_loader_log_len'],
                                                       SYMS['_loader_log_ring_at'], SYMS['_loader_log_wrapped']))
# ... ending as a panic's does: a stackshot's binary lines among the text (left out on the screen)
# ... with an early panic's text in it (before XNU's panic buffer: only here), shown first
xpanic = ['panic(cpu 0 caller 0xfffffff007414e80): Kernel data abort. at pc 0xfffffff0074c0de0, lr 0x1',
          '\x80\x81 binary in the panic',
          '  x0:  0x0000000000000000 x1:  0x0000000000000001'] + [f'  regs {i}' for i in range(20)]
open(f'{w}/xlog.bin', 'wb').write(''.join(f'xnu: line {i} of its console\n' for i in range(1, 11)).encode() +
                                  '\n'.join(xpanic).encode('latin-1') + b'\n' +
                                  ''.join(f'xnu: line {i} of its console\n' for i in range(11, 29)).encode() +
                                  b'\x93\x01binary\xff\xfe stackshot\n\x00\x05\x80\x81\n' +
                                  b'xnu: line 29 of its console\n\x9a\x9b\x9c\nxnu: line 30 of its console\n')
# pram after a panic: the embedded_panic_header's magic, something printable in the header, then the text
panic = 'panic(cpu 0 caller 0xfffffff007123456): a test panic @sboot.c:1\n' + ''.join(f'frame {i}\n' for i in range(20))
open(f'{w}/pram.bin', 'wb').write(struct.pack('<I', 0x46554e4b) + b'\0' * 60 + b'20F66 os version' + b'\0' * 176 + panic.encode())

# the boot image: sboot in front of the Android stand-in (pack.py, as for the phone)
k = open(f'{w}/android.bin', 'rb').read()
k += b'\0' * (-len(k) % 8) + b'\0' * 65536
h = bytearray(2048); h[0:8] = b'ANDROID!'
struct.pack_into('<10I', h, 8, len(k), 0x10008000, 0, 0x11000000, 0, 0, 0x10000100, 2048, 0, 0)
open(f'{w}/boot.img', 'wb').write(bytes(h) + k + b'\0' * (-len(k) % 2048))
EOF
python3 -I "$HERE/pack.py" "$ROOT/build/sboot/qemu/sboot.bin" "$W/boot.img" "$W/test.img" > /dev/null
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

PREV=$((XNU_BASE + 0x40000000 - 0x80000))   # prevlog.h PREVLOG_BASE in the qemu build
run() {   # NAME DISK [RST_STAT [KEPT_LOG]]: Volume Down held; leaves NAME.log, NAME.mark, NAME.xnu (XNU's
	      # memory from +0x3000000), NAME.wdt, NAME.pmu, NAME.prev (the kept log's place, after)
	local name=$1 image=$2 rst=${3:-0} prev=()
	[ -z "${4:-}" ] || prev=(-device loader,file="$4",addr=$PREV,force-raw=on)
	shift $(( $# < 4 ? $# : 4 ))          # the rest: more of QEMU's loader devices (what a reset left in RAM)
	(sleep 14; echo "pmemsave $LOG 0x4000 \"$W/$name.log\""; echo "pmemsave 0x90000000 24 \"$W/$name.mark\"";
	 echo "pmemsave $((XNU_BASE + 0x3000000)) 0x200000 \"$W/$name.xnu\"";
	 echo "pmemsave 0x93000000 12 \"$W/$name.wdt\""; echo "pmemsave 0x93100404 12 \"$W/$name.pmu\"";
	 echo "pmemsave $PREV 0x4010 \"$W/$name.prev\""; echo "pmemsave $((PREV + 0x40000)) 40 \"$W/$name.sym\""; sleep 3; echo q) |
		timeout 60 qemu-system-aarch64 -M virt,gic-version=2 -cpu cortex-a53 -smp 8 -m 8G -display none -serial none \
		-monitor stdio \
		-device loader,file="$W/blob.bin",addr=$LOAD,force-raw=on \
		-device loader,file="$W/tramp.bin",addr=0x40200000,force-raw=on \
		-device loader,file="$image",addr=$DISK,force-raw=on \
		-device loader,addr=0x91000004,data=0xbf,data-len=4 \
		-device loader,addr=0x93000000,data=0xff21,data-len=4 \
		-device loader,addr=0x93100404,data=$rst,data-len=4 \
		-device loader,addr=0x93100408,data=0xffffffff,data-len=4 \
		-device loader,addr=0x9310040c,data=0xffffffff,data-len=4 "${prev[@]}" "$@" \
		-device loader,addr=0x40200000,cpu-num=0 > "$W/$name.qemu" 2>&1 || true
	[ -f "$W/$name.log" ] || { echo "emutest_xnu: QEMU wrote nothing ($name):"; tail -20 "$W/$name.qemu"; exit 1; }
}
run good "$W/disk.img"
run bad "$W/disk-bad.img" 0 "$W/prev-bad.bin"           # (and a kept log that is damaged)
run afterwdt "$W/disk.img" 0x01000000 "$W/prev.bin" \
	-device loader,file="$W/xsym.bin",addr=$((PREV + 0x40000)),force-raw=on \
	-device loader,file="$W/xlog.bin",addr=$((XNU_BASE + 0x3104000)),force-raw=on \
	-device loader,file="$W/pram.bin",addr=$((XNU_BASE + 0x40000000 - 0x100000)),force-raw=on
	# the last reset was the watchdog's: Android, key held or not; and XNU's log in RAM

python3 -I - "$W" "$LOAD" "$XNU_BASE" << 'EOF'
import struct, sys
w, load, base = sys.argv[1], int(sys.argv[2], 0), int(sys.argv[3], 0)
VIRT = 0xfffffff004000000
DUMP = base + 0x3000000
ok = True
def check(what, good):
    global ok
    ok &= bool(good)
    print(('  ok   ' if good else '  FAIL ') + what)
def text(name):
    raw = open(f'{w}/{name}.log', 'rb').read()
    return raw[8:].split(b'\0', 1)[0].decode('ascii', 'replace')

# ---- the good payload: XNU ----
log = text('good')
print('  --- the log ---')
print('\n'.join('  | ' + l for l in log.splitlines() if not l.startswith('  3 s') and 'Volume Down' not in l))
print('  ---')
check('the payload was found and its sum is right', 'sum right' in log)
check('it says it jumps to XNU', 'Jumping to XNU' in log)
where, x0, magic = struct.unpack('<QQQ', open(f'{w}/good.mark', 'rb').read())
mem = open(f'{w}/good.xnu', 'rb').read()
def at(pa, n):
    o = pa - DUMP
    assert 0 <= o and o + n <= len(mem), hex(pa)
    return mem[o:o + n]
check(f'the XNU stand-in ran (magic {magic:#x})', magic == 0x0c0ffee0ddba11ed)
check(f'... at its entry, XNU_BASE + 0x3004000 ({where:#x})', where == base + 0x3004000)
ba = at(x0, 736)
rev, ver = struct.unpack_from('<HH', ba, 0)
virt, phys, memsize, top = struct.unpack_from('<QQQQ', ba, 8)
vbase, vdisp, vrow, vw, vh, vdepth = struct.unpack_from('<6Q', ba, 40)
dtp, dtlen = struct.unpack_from('<QI', ba, 96)
cmdline = ba[108:108 + 608].split(b'\0', 1)[0].decode()
check(f'x0 = boot_args ({x0:#x}), revision 2, version 2', rev == 2 and ver == 2)
check('virtBase 0xfffffff004000000, physBase XNU_BASE', virt == VIRT and phys == base)
check(f'memSize 1 GB less the kept 1 MB ({memsize:#x})', memsize == 0x40000000 - 0x100000)
check('topOfKernelData = boot_args + 16 KB', top == x0 + 0x4000)
check('video: 0xEC000000, 4320 a row, 1080 x 2340, 32 bits, text console', (vbase, vrow, vw, vh, vdepth, vdisp) == (0xEC000000, 4320, 1080, 2340, 32, 0))
check(f'boot-args "{cmdline}"', cmdline == 'debug=0x8 serial=3 rd=md0 -v cpus=1')
check(f'the kernel\'s code is at the entry', at(where, 16) == open(f'{w}/xnu.bin', 'rb').read()[:16])

# the device tree, Apple's format: node = u32 nprops, u32 nchildren, props {char name[32]; u32 len; data, 4-aligned}, children
dt = at(dtp - VIRT + base, dtlen)
check(f'deviceTreeP is a virtual address in XNU\'s memory, {dtlen} bytes', dtlen > 1000)
def node(o):
    np, nc = struct.unpack_from('<II', dt, o); o += 8
    props = {}
    for _ in range(np):
        name = dt[o:o + 32].split(b'\0', 1)[0].decode(); length = struct.unpack_from('<I', dt, o + 32)[0] & 0x7fffffff
        props[name] = dt[o + 36:o + 36 + length]; o += 36 + ((length + 3) & ~3)
    kids = []
    for _ in range(nc):
        kid, o = node(o); kids.append(kid)
    return {'props': props, 'kids': {k['props']['name'].rstrip(b'\0').decode(): k for k in kids}}, o
tree, used = node(0)
check('the tree parses to its exact length', used == dtlen)
s = lambda b: b.rstrip(b'\0').decode()
u32 = lambda b: struct.unpack('<I', b)[0]
u64 = lambda b: struct.unpack('<Q', b)[0]
p = tree['props']
check('root: platform-name t8015, the identity (model iPhone10,3)', s(p['platform-name']) == 't8015' and s(p['model']) == 'iPhone10,3')
c = tree['kids']['chosen']['props']
check('chosen: darwin-board qemu, dram-base XNU_BASE, dram-size 1 GB - 1 MB', s(c['darwin-board']) == 'qemu' and u64(c['dram-base']) == base and u64(c['dram-size']) == 0x3ff00000)
check('chosen: psci-method smc, an 8 KB NVRAM image ("nvram" partition)', s(c['psci-method']) == 'smc' and len(c['nvram-proxy-data']) == 0x2000 and c['nvram-proxy-data'][4:9] == b'nvram')
rd = tree['kids']['chosen']['kids']['memory-map']['props']['RAMDisk']
rd_pa, rd_size = struct.unpack('<QQ', rd)
root = open(f'{w}/root.apfs', 'rb').read()
check(f'memory-map RAMDisk (md0) {rd_pa:#x} + {rd_size:#x}: page-rounded, after the kernel', rd_size == (len(root) + 0x3fff) & ~0x3fff and rd_pa == base + 0x300c000)
check('... and the root is there byte for byte', at(rd_pa, len(root)) == root)
cpu0 = tree['kids']['cpus']['kids']['cpu0']['props']
check('cpus: one, cpu0 reg 0x100 (the A40\'s boot core), running, small, the counter\'s timebase (62.5 MHz in QEMU)', len(tree['kids']['cpus']['kids']) == 1 and
      u32(cpu0['reg']) == 0x100 and s(cpu0['state']) == 'running' and u32(cpu0['small-core']) == 1 and u64(cpu0['timebase-frequency']) == 62500000)
io = tree['kids']['arm-io']
check('arm-io: ranges 0 -> 0x10000000 + 0x5000000', struct.unpack('<3Q', io['props']['ranges']) == (0, 0x10000000, 0x5000000))
g = io['kids']['gic']['props']
check('arm-io/gic: arm,gic-400, distributor +0x2301000, CPU interface +0x2302000', s(g['compatible']) == 'arm,gic-400' and
      struct.unpack('<4Q', g['reg']) == (0x2301000, 0x1000, 0x2302000, 0x2000))
check('arm-io/serial-exynos: +0x3820000, and no node named uart0 (XNU would drive it as a PL011)',
      struct.unpack('<2Q', io['kids']['serial-exynos']['props']['reg'])[0] == 0x3820000 and 'uart0' not in io['kids'])
check('product (and haptics): the identity\'s properties', len(tree['kids']['product']['props']) > 50 and 'haptics' in tree['kids']['product']['kids'])
check('pram: the last 1 MB, 512 KB', struct.unpack('<2Q', tree['kids']['pram']['props']['reg']) == (base + 0x40000000 - 0x100000, 0x80000))

# the watchdog: 26 MHz / 128 = 203125 Hz; 60 s = 12187500, prescaler 186, count 65525
wtcon, wtdat, wtcnt = struct.unpack('<3I', open(f'{w}/good.wdt', 'rb').read())
stat, disable, mask = struct.unpack('<3I', open(f'{w}/good.pmu', 'rb').read())
check('at boot: what S-Boot left, and a last reset that was not the watchdog\'s', 'WTCON 0xff21 (running)' in log and 'RST_STAT 0x0' in log and "watchdog's" not in log)
check(f'watchdog armed: WTCON {wtcon:#x} = enable, /128, reset, prescaler 186; count {wtdat:#x}', (wtcon, wtdat, wtcnt) == (0xb939, 0xfff5, 0xfff5))
check(f'PMU: bit 24 cleared in DISABLE_WDT and MASK_WDT_RESET only ({disable:#x}, {mask:#x}), RST_STAT left', (stat, disable, mask) == (0, 0xfeffffff, 0xfeffffff))
check('it says so on the screen', 'watchdog: resets in 60 s' in log)
prev = open(f'{w}/good.prev', 'rb').read()
n, h = struct.unpack_from('<II', prev, 8)
kept = prev[16:16 + n]
hh = 0
for b in kept:
    hh = (hh * 31 + b) & 0xffffffff
check('no log kept from the boot before, said so', 'no log kept from the boot before' in log)
check(f'its log kept for the next boot: "SBOOTPRV", {n} bytes, the sum right', prev[:8] == b'SBOOTPRV' and hh == h)
check('... the screen\'s text to "Jumping to XNU", byte for byte', kept.decode() == log and log.endswith('Jumping to XNU\n'))
rec = open(f'{w}/good.sym', 'rb').read()
check('where XNU\'s log is, from its symbols, kept for after a reset ("SBOOTSYM", the four addresses)',
      rec[:8] == b'SBOOTSYM' and struct.unpack('<4Q', rec[8:40]) == (0xfffffff007104000, 0xfffffff0070f4000, 0xfffffff0070f4004, 0xfffffff0070f4008))
check('... and said so: "XNU\'s log at" its physical address', f"XNU's log at {base + 0x3104000:#x}" in log)
check('no XNU log shown at a boot with none kept', "XNU's log, from RAM" not in log and "panic" not in log)

# ---- one byte wrong: refused, Android ----
log = text('bad')
where, x0, magic = struct.unpack('<QQQ', open(f'{w}/bad.mark', 'rb').read())
check('a payload with a byte wrong: refused by its sum', 'ITS SUM IS NOT' in log and 'Jumping to XNU' not in log)
check(f'... and Android started instead, at sboot\'s address ({where:#x})', magic == 0x0a0d401d0a0d401d and where == load)
wdt = struct.unpack('<3I', open(f'{w}/bad.wdt', 'rb').read())
pmu = struct.unpack('<3I', open(f'{w}/bad.pmu', 'rb').read())
check('... with the watchdog and the PMU as they were', wdt[0] == 0xff21 and pmu == (0, 0xffffffff, 0xffffffff))
check('a damaged kept log: refused, and cleared', 'a log from the boot before, but damaged' in log and
      open(f'{w}/bad.prev', 'rb').read()[:8] == bytes(8))

# ---- after the watchdog's reset, a good payload and the key held: Android all the same ----
log = text('afterwdt')
where, x0, magic = struct.unpack('<QQQ', open(f'{w}/afterwdt.mark', 'rb').read())
wdt = struct.unpack('<3I', open(f'{w}/afterwdt.wdt', 'rb').read())
check("after the watchdog's reset: said so, no question, no payload read", "The last reset was the watchdog's" in log and
      'whatever the keys say' in log and 'Hold VOLUME DOWN' not in log and 'payload' not in log)
check(f'... Android started, at sboot\'s address ({where:#x}), the watchdog untouched', magic == 0x0a0d401d0a0d401d and where == load and wdt[0] == 0xff21)
shown = log.split('kept from the boot before: ', 1)[-1].split('\n')[1:9]
want = [f'line {i} of the boot before' for i in range(6, 13)] + ['XNU: the last words']
check('the kept log: its size and its last 8 lines', 'kept from the boot before: ' + str(len(''.join(f'line {i} of the boot before\n' for i in range(1, 13)) + 'XNU: the last words')) + ' bytes\n' in log and shown == want)
check('... then cleared, so that it is shown once', open(f'{w}/afterwdt.prev', 'rb').read()[:8] == bytes(8))
xl = open(f'{w}/xlog.bin', 'rb').read()          # (its text and its binary lines)
check(f"XNU's log from RAM: its end found though its counter says 0 ({len(xl)} bytes)", f"XNU's log, from RAM: {len(xl)} bytes (len 0)" in log)
shown = log.split("XNU's log, its last lines:\n", 1)[-1].split('\n')[0:12]
pshown = log.split("XNU's panic, from its log:\n", 1)[-1].split('\n')[:14]
check("... its panic first, from its panic( on: 14 lines of text", "XNU's panic, from its log:" in log and
      pshown == ['panic(cpu 0 caller 0xfffffff007414e80): Kernel data abort. at pc 0xfffffff0074c0de0, lr 0x1',
                 '  x0:  0x0000000000000000 x1:  0x0000000000000001'] + [f'  regs {i}' for i in range(12)])
check('... no partitions listed after the reset (they pushed the panic off the screen)', 'partitions' not in log)
check('... its last 12 lines of text, the binary ones left out and said so',
      shown == [f'xnu: line {i} of its console' for i in range(19, 31)] and '3 lines not text left out' in log)
ptext = log.split("XNU's panic (pram):\n", 1)[-1].split('\n')[:14]
check("XNU's panic from pram: from its panic( on, 14 lines", "XNU's panic (pram):" in log and
      ptext == ['panic(cpu 0 caller 0xfffffff007123456): a test panic @sboot.c:1'] + [f'frame {i}' for i in range(13)])
check('... then forgotten, so that it is shown once', open(f'{w}/afterwdt.sym', 'rb').read()[:8] == bytes(8))
print('emutest_xnu: ALL OK' if ok else 'emutest_xnu: FAILED')
sys.exit(0 if ok else 1)
EOF

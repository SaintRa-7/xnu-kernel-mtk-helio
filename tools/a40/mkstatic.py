#!/usr/bin/env python3
"""Turn an ld64.lld arm64 executable into a static one the kernel runs without dyld:
LC_MAIN -> LC_UNIXTHREAD (pc = entry), drop LC_LOAD_DYLINKER / LC_DYLD_INFO_ONLY / LC_ENCRYPTION_INFO_64 /
LC_CODE_SIGNATURE / chained fixups, clear MH_DYLDLINK and MH_PIE.  Only for code with no fixups
(position-independent, no pointers in data), like userland/src/hello.c."""
import struct, sys

LC_SEGMENT_64, LC_UNIXTHREAD, LC_MAIN = 0x19, 0x5, 0x80000028
DROP = {0x80000022, 0x22, 0xe, 0x2C, 0x1D, 0x80000034, 0x80000033}  # dyld_info(_only), dylinker, encryption, codesig, chained fixups, exports trie
MH_DYLDLINK, MH_PIE = 0x4, 0x200000

src, dst = sys.argv[1], sys.argv[2]
d = bytearray(open(src, 'rb').read())
magic, cpu, sub, ftype, ncmds, sizeofcmds, flags, _ = struct.unpack_from('<IiiIIIII', d, 0)
assert magic == 0xfeedfacf and cpu == 0x0100000c, 'not an arm64 Mach-O'
text_vm = None
entryoff = None
keep = []
off = 32
for _ in range(ncmds):
    cmd, size = struct.unpack_from('<II', d, off)
    body = bytes(d[off:off + size])
    if cmd == LC_SEGMENT_64:
        name = body[8:24].rstrip(b'\0')
        vmaddr, vmsize, fileoff = struct.unpack_from('<QQQ', body, 24)
        if name == b'__TEXT':
            assert fileoff == 0
            text_vm = vmaddr
        keep.append(body)
    elif cmd == LC_MAIN:
        entryoff = struct.unpack_from('<Q', body, 8)[0]
    elif cmd in DROP:
        print(f'dropped load command 0x{cmd:x}')
    else:
        keep.append(body)
    off += size
assert text_vm is not None and entryoff is not None
pc = text_vm + entryoff
# ARM_THREAD_STATE64 (flavor 6), count 68: x0..x28, fp, lr, sp, pc, cpsr, pad
thread = struct.pack('<II', 6, 68) + struct.pack('<32Q', *([0] * 32)) + struct.pack('<QII', pc, 0, 0)
assert len(thread) == 8 + 68 * 4
unix = struct.pack('<II', LC_UNIXTHREAD, 8 + len(thread)) + thread
keep.append(unix)
cmds = b''.join(keep)
first_section = min(struct.unpack_from('<I', d, 32 + 72 + 48)[0] if False else 0x4000, 0x4000)
assert 32 + len(cmds) <= 0x4000, 'load commands do not fit before __text'
d[32:32 + sizeofcmds] = b'\0' * sizeofcmds
d[32:32 + len(cmds)] = cmds
flags &= ~(MH_DYLDLINK | MH_PIE)
struct.pack_into('<IiiIIIII', d, 0, magic, cpu, sub, ftype, len(keep), len(cmds), flags, 0)
open(dst, 'wb').write(d)
print(f'{dst}: entry pc 0x{pc:x}, {len(keep)} load commands, flags 0x{flags:x}')

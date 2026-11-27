#!/usr/bin/env python3
"""The phone's "darwin" layout as one raw disk image for QEMU's virtio-blk: Apple's images as they are, their
APFS containers back to back -- the root volume (container 0), the OS cryptex with the dyld shared cache (1),
the App cryptex (2) -- which is what userland/src/init.c (flash_root, mount_cryptex ",c=1"/",c=2") expects.

usage: mkdarwin.py REPO OUT ROOTFS.dmg OS_CRYPTEX.dmg APP_CRYPTEX.dmg"""
import ctypes, os, struct, sys

repo, out, dmgs = sys.argv[1], sys.argv[2], sys.argv[3:]
sys.path.insert(0, f'{repo}/tools/apfs')
import dmg

_lz = ctypes.CDLL('liblzfse.so.1')
_lz.lzfse_decode_buffer.restype = ctypes.c_size_t
_lz.lzfse_decode_buffer.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_void_p]


def _lzfse(src, out_len):
    buf = ctypes.create_string_buffer(out_len + 4096)
    n = _lz.lzfse_decode_buffer(buf, len(buf), src, len(src), None)
    assert n >= out_len, f'lzfse: {n} of {out_len}'
    return buf.raw[:out_len]


dmg._lzfse_decompress = _lzfse
BLK = 4096
with open(out, 'wb') as o:
    for i, path in enumerate(dmgs):
        with open(path, 'rb') as f:
            f.seek(-512, 2)
            udif = f.read(4) == b'koly'
        if udif:
            d = dmg.Dmg(path)
            dsize = d.size() if callable(d.size) else d.size
            try:
                parts = [p for p in dmg.read_gpt(d) if p.type_guid == dmg.APFS_PART_TYPE]
            except Exception:
                parts = []
        else:   # a raw APFS container, as Apple ships some cryptexes
            class Raw:
                def __init__(self, p):
                    self.f = open(p, 'rb')

                def read(self, off, n):
                    self.f.seek(off)
                    return self.f.read(n)
            d, dsize, parts = Raw(path), os.path.getsize(path), []
        print(f'{os.path.basename(path)}: {"UDIF" if udif else "raw"}, {len(parts)} APFS partition(s)')
        start, length = (parts[0].offset, parts[0].length) if parts else (0, dsize)
        head = d.read(start, 4096)
        assert head[32:36] == b'NXSB', f'{path}: no APFS container at {start}'
        bs, bc = struct.unpack_from('<IQ', head, 36)
        size = bs * bc
        assert bs == BLK and size <= length, (path, bs, bc, length)
        at = o.tell()
        done = 0
        while done < size:
            n = min(64 << 20, size - done)
            o.write(d.read(start + done, n))
            done += n
            print(f'\r{os.path.basename(path)}: {done >> 20} / {size >> 20} MB', end='', flush=True)
        print(f'\ncontainer {i}: {os.path.basename(path)}, {size} bytes at offset {at}')
print(f'{out}: {os.path.getsize(out)} bytes')

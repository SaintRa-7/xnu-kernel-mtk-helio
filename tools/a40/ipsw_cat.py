#!/usr/bin/env python3
"""Read single files out of the 20F66 IPSW's root filesystem image without downloading it:
the zip member (stored, not compressed) is read with HTTP ranges in 1 MiB blocks, the repo's
tools/apfs/dmg.py and apfs.py do the UDIF and APFS parts on top of that.

usage: ipsw_cat.py REPO OUTDIR PATH...   (PATH inside the root filesystem, e.g. /sbin/launchd)
"""
import os, sys, struct

repo, outdir, paths = sys.argv[1], sys.argv[2], sys.argv[3:]
sys.path.insert(0, f'{repo}/system')
sys.path.insert(0, f'{repo}/tools/apfs')
import importlib.util
spec = importlib.util.spec_from_file_location('fip', f'{repo}/system/fetch-from-ipsw.py')
fip = importlib.util.module_from_spec(spec); spec.loader.exec_module(fip)
import dmg, apfs

MEMBER = '096-04088-077.dmg'   # the root filesystem (system/fetch.sh's ROOTFS_DMG)
BLK = 1 << 20
fetched = [0]


class RemoteMember:
    """A read-only file object over one stored member of the IPSW."""
    def __init__(self, data_off, size):
        self.base, self.size, self.pos, self.cache = data_off, size, 0, {}

    def seek(self, off, whence=0):
        self.pos = off if whence == 0 else (self.pos + off if whence == 1 else self.size + off)
        return self.pos

    def tell(self):
        return self.pos

    def _block(self, n):
        b = self.cache.get(n)
        if b is None:
            start = n * BLK
            end = min(self.size, start + BLK) - 1
            for attempt in range(5):
                try:
                    b = fip.fetch(self.base + start, self.base + end).read()
                    break
                except Exception as e:  # noqa: BLE001 - network hiccup, try again
                    if attempt == 4:
                        raise
            fetched[0] += len(b)
            self.cache[n] = b
        return b

    def read(self, n=-1):
        if n < 0:
            n = self.size - self.pos
        n = max(0, min(n, self.size - self.pos))
        out = bytearray()
        while n > 0:
            blk, o = divmod(self.pos, BLK)
            b = self._block(blk)[o:o + n]
            out += b
            self.pos += len(b)
            n -= len(b)
        return bytes(out)

    def close(self):
        pass


for name, method, csize, usize, offset in fip.directory():
    if name == MEMBER:
        break
else:
    sys.exit(f'{MEMBER} not in the IPSW')
assert method == 0, 'the root filesystem image is expected to be stored, not deflated'
head = fip.fetch(offset, offset + 29).read()
nl, el = struct.unpack('<HH', head[26:30])
data = offset + 30 + nl + el
print(f'{MEMBER}: {csize} bytes at {data} in the IPSW', flush=True)
remote = RemoteMember(data, csize)

import ctypes
_lz = ctypes.CDLL('liblzfse.so.1')   # Ubuntu's liblzfse1
_lz.lzfse_decode_buffer.restype = ctypes.c_size_t
_lz.lzfse_decode_buffer.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_void_p]


def _lzfse_decompress(src, out_len):
    out = ctypes.create_string_buffer(out_len + 4096)
    n = _lz.lzfse_decode_buffer(out, len(out), src, len(src), None)
    assert n >= out_len, f'lzfse: {n} bytes out, {out_len} expected'
    return out.raw[:out_len]


dmg._lzfse_decompress = _lzfse_decompress
apfs_lzfse = getattr(apfs, '_lzfse_decompress', None)  # (apfs.py may need it for decmpfs too)
dmg.open = lambda path, mode='rb': remote          # dmg.Dmg opens its file through this name
apfs.open_image = lambda path: apfs.DmgImage(path)  # it is a UDIF image (koly at the end)

c = apfs.Container(MEMBER)
v = apfs.pick_volume(c, None)
print(f'volume: {v.volname}', flush=True)
os.makedirs(outdir, exist_ok=True)
for p in paths:
    hit = v.lookup(p)
    if hit is None:
        print(f'{p}: not found'); continue
    ino = v.inode(hit[0])
    data_ = ino.contents()
    out = os.path.join(outdir, os.path.basename(p))
    open(out, 'wb').write(data_)
    print(f'{p}: {len(data_)} bytes -> {out}', flush=True)
print(f'downloaded {fetched[0] / 1e6:.1f} MB in {len(remote.cache)} blocks of 1 MiB')

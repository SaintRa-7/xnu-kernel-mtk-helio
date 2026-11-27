#!/usr/bin/env python3
"""payload.bin -> tail.bin for the A40's cache tail: 512-byte HKPL header (magic, version 1, size,
Fletcher-64 of the 32-bit words) + the payload, as tools/payload-flash.sh and xnurun.sh make it."""
import struct, sys
data = open(sys.argv[1], 'rb').read()
data += b'\0' * (-len(data) % 4)
assert len(data) <= 96 * 1024 * 1024 - 512
a = b = 0
for (w,) in struct.iter_unpack('<I', data):
    a = (a + w) % 0xffffffff
    b = (b + a) % 0xffffffff
head = struct.pack('<IIQQ', 0x4c504b48, 1, len(data), (b << 32) | a).ljust(512, b'\0')
open(sys.argv[2], 'wb').write(head + data)
print(f'{sys.argv[2]}: {512 + len(data)} bytes, payload {len(data)}, sum {(b << 32) | a:016x}')

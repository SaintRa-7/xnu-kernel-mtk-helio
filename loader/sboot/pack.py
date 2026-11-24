"""Make the fbtest boot image: our stub in front of the real kernel of a boot image (header v0 or v1).

  python3 -I pack.py STUB.bin IN.img OUT.img [--partition-size BYTES]

Everything of IN.img but the kernel is kept as it was: header fields, ramdisk, second, recovery dtbo,
command line. The kernel becomes  stub (padded to CHAIN) + real Image (padded to 8) + 4 KB for the mover.
The image is zero-padded to the partition's size when one is given, as the original was.
"""
import hashlib
import struct
import sys

CHAIN = 0x1000
MOVER_ROOM = 0x1000


def pad(data, to):
    return data + b'\0' * (-len(data) % to)


def main():
    args = sys.argv[1:]
    partition = None
    if '--partition-size' in args:
        i = args.index('--partition-size')
        partition = int(args[i + 1], 0)
        del args[i:i + 2]
    stub_path, in_path, out_path = args
    stub = open(stub_path, 'rb').read()
    img = open(in_path, 'rb').read()
    if img[:8] != b'ANDROID!':
        sys.exit('pack.py: not an Android boot image')
    head = bytearray(img[:2048])
    (kernel_size, _, ramdisk_size, _, second_size, _, _, page, version, _) = struct.unpack_from('<10I', img, 8)
    if version > 1:
        sys.exit(f'pack.py: header v{version}: only v0 and v1')
    # res4 of the stub's header: where the real Image goes and how much room follows it (0: 4 KB, fbtest)
    chain = struct.unpack_from('<Q', stub, 48)[0] or CHAIN
    room = chain if chain != CHAIN else MOVER_ROOM
    if chain % 0x1000 or chain > 0x100000:
        sys.exit(f'pack.py: the stub asks for CHAIN {chain:#x}: a multiple of 4 KB up to 1 MB')
    if len(stub) > chain:
        sys.exit(f'pack.py: the stub is {len(stub)} bytes, more than {chain:#x}')

    def sections():
        at = page
        out = []
        for size in (kernel_size, ramdisk_size, second_size):
            out.append(img[at:at + size])
            at += -(-size // page) * page
        return out, at
    (kernel, ramdisk, second), at = sections()
    dtbo = b''
    if version == 1:
        dtbo_size, dtbo_offset, _ = struct.unpack_from('<IQI', img, 1632)
        dtbo = img[dtbo_offset:dtbo_offset + dtbo_size]

    if kernel[56:60] != b'ARM\x64':
        sys.exit('pack.py: the kernel is not an uncompressed arm64 Image')
    if stub[56:60] != b'ARM\x64' or stub[40:48] != struct.pack('<Q', 0x7473657462663034):   # res3 = "40fbtest"
        sys.exit('pack.py: the stub is not ours')
    real = pad(kernel, 8)
    image_size = struct.unpack_from('<Q', kernel, 16)[0]
    blob = bytearray(pad(stub, chain) + real + b'\0' * room)
    # the stub's header: image_size = the real one's + what precedes and follows it; res2 = its length
    struct.pack_into('<Q', blob, 16, max(image_size, len(real)) + chain + room)
    struct.pack_into('<Q', blob, 32, len(real))

    struct.pack_into('<I', head, 8, len(blob))
    out = bytearray(head[:page] if page <= 2048 else head + b'\0' * (page - 2048))
    parts = [bytes(blob), ramdisk, second]
    for part in parts:
        out += pad(part, page)
    if version == 1:
        offset = len(out)
        out += pad(dtbo, page)
        struct.pack_into('<Q', out, 1636, offset)            # recovery_dtbo_offset moves with the kernel
    # the id, as mkbootimg computes it
    h = hashlib.sha1()
    for part in parts:
        h.update(part)
        h.update(struct.pack('<I', len(part)))
    if version == 1 and dtbo:
        h.update(dtbo)
        h.update(struct.pack('<I', len(dtbo)))
    out[576:608] = h.digest().ljust(32, b'\0')
    if partition is not None:
        if len(out) > partition:
            sys.exit(f'pack.py: {len(out)} bytes do not fit the partition ({partition})')
        out += b'\0' * (partition - len(out))
    open(out_path, 'wb').write(out)
    print(f'pack.py: {out_path}: kernel {len(kernel)} -> {len(blob)} bytes (stub {len(stub)}, real Image at +{chain:#x}, '
          f'{len(real)} bytes), image {len(out)} bytes')


main()

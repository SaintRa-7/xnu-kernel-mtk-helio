#!/usr/bin/env python3
"""Which instructions in arm64 code would an ARMv8.0 core with CRC32 and the v8.0 crypto extension
(the Galaxy A40's Cortex-A53/A73: fp asimd aes pmull sha1 sha2 crc32) not have?

usage: isascan.py selftest
       isascan.py macho FILE...              the __TEXT,__text of plain Mach-O files
       isascan.py cache [DIR]                every image's __TEXT,__text in the dyld shared cache (tools/dsc/dsc.py)

Encodings from the Arm ARM (DDI 0487), as mask/value pairs on the 32-bit word. Hint-space forms
(PACIASP, AUTIASP, BTI...) are NOPs on v8.0 and are not counted."""
import os, struct, subprocess, sys, tempfile
import numpy as np

PATTERNS = [
    # group, name, mask, value
    ('LSE (v8.1)', 'LDADD/LDCLR/LDEOR/LDSET/LD{S,U}{MAX,MIN}/SWP', 0x3F200C00, 0x38200000),
    ('LSE (v8.1)', 'CAS{A,L,AL}{B,H}', 0x3FA07C00, 0x08A07C00),
    ('LSE (v8.1)', 'CASP', 0xBFA07C00, 0x08207C00),
    ('RDM (v8.1)', 'SQRDMLAH/SH vector', 0xBF20F400, 0x2E008400),
    ('RDM (v8.1)', 'SQRDMLAH/SH scalar', 0xFF20F400, 0x7E008400),
    ('RDM (v8.1)', 'SQRDMLAH/SH by element', 0xBF00D400, 0x2F00D000),
    ('FP16 (v8.2)', 'half-precision 3-same vector', 0x9F60C400, 0x0E400400),
    ('FP16 (v8.2)', 'half-precision scalar 2-source', 0xFFE00C00, 0x1EE00800),
    ('FP16 (v8.2)', 'half-precision FMADD family', 0xFFC00000, 0x1FC00000),
    ('DotProd (v8.2)', 'SDOT/UDOT vector', 0xBFE0FC00, 0x0E809400),
    ('DotProd (v8.2)', 'SDOT/UDOT by element', 0x9FC0F400, 0x0F80E000),
    ('SHA512/SHA3 (v8.2)', 'SHA512H/H2/SU1, RAX1', 0xFFE0F000, 0xCE608000),
    ('SHA512/SHA3 (v8.2)', 'SHA512SU0', 0xFFFFFC00, 0xCEC08000),
    ('SHA512/SHA3 (v8.2)', 'EOR3', 0xFFE08000, 0xCE000000),
    ('SHA512/SHA3 (v8.2)', 'BCAX', 0xFFE08000, 0xCE200000),
    ('SHA512/SHA3 (v8.2)', 'XAR', 0xFFE00000, 0xCE800000),
    ('DC CVAP (v8.2)', 'DC CVAP / CVADP', 0xFFFFFEE0, 0xD50B7C20),
    ('PAC (v8.3)', 'PACIx/PACDx/AUTIx/AUTDx/XPACx (register forms)', 0xFFFF8000, 0xDAC10000),
    ('PAC (v8.3)', 'BRAA/BLRAA/RETAA/ERETAA...', 0xFE1FF800, 0xD61F0800),
    ('PAC (v8.3)', 'LDRAA/LDRAB', 0xFF200400, 0xF8200400),
    ('PAC (v8.3)', 'PACGA', 0xFFE0FC00, 0x9AC03000),
    ('RCPC (v8.3)', 'LDAPR{B,H}', 0x3FFFFC00, 0x38BFC000),
    ('RCPC2 (v8.4)', 'LDAPUR/STLUR', 0x3F200C00, 0x19000000),
    ('JSCVT (v8.3)', 'FJCVTZS', 0xFFFFFC00, 0x1E7E0000),
    ('FlagM (v8.4)', 'CFINV/XAFLAG/AXFLAG', 0xFFFFFF9F, 0xD500401F),
    ('FlagM (v8.4)', 'RMIF', 0xFFE07C10, 0xBA000400),
    ('FlagM (v8.4)', 'SETF8/SETF16', 0xFFFFBC1F, 0x3A00080D),
    ('FRINTTS (v8.5)', 'FRINT32/64{X,Z}', 0xFFBE7C00, 0x1E284000),
]
# LDAPR sits inside the LSE atomics' encoding space: those words are RCPC, not LSE
LSE_ATOMIC = 0


def classify(words):
    """counts per pattern index, and the word indices of every hit"""
    w = np.frombuffer(words, dtype='<u4')
    hits = {}
    ldapr = (w & 0x3FFFFC00) == 0x38BFC000
    for i, (_, _, mask, val) in enumerate(PATTERNS):
        m = (w & np.uint32(mask)) == np.uint32(val)
        if i == LSE_ATOMIC:
            m &= ~ldapr
        idx = np.nonzero(m)[0]
        if len(idx):
            hits[i] = idx
    return hits


def text_of_macho(path):
    d = open(path, 'rb').read()
    magic, cpu, _, _, ncmds = struct.unpack_from('<IiiII', d, 0)
    assert magic == 0xfeedfacf, path
    p = 32
    for _ in range(ncmds):
        cmd, cs = struct.unpack_from('<II', d, p)
        if cmd == 0x19:
            ns = struct.unpack_from('<I', d, p + 64)[0]
            for k in range(ns):
                q = p + 72 + 80 * k
                sn, seg = d[q:q + 16].rstrip(b'\0'), d[q + 16:q + 32].rstrip(b'\0')
                addr, size, off = struct.unpack_from('<QQI', d, q + 32)
                if seg == b'__TEXT' and sn == b'__text':
                    return addr, d[off:off + size]
        p += cs
    return 0, b''


def report(name, base, code, hits, show=4):
    n = sum(len(v) for v in hits.values())
    if n == 0:
        return 0
    print(f'{name}: {n} hits in {len(code) // 4} instructions')
    for i, idx in sorted(hits.items()):
        g, desc, _, _ = PATTERNS[i]
        addrs = ', '.join(f'0x{base + 4 * int(j):x}' for j in idx[:show])
        print(f'   {g:20s} {desc:45s} {len(idx):6d}   {addrs}{" ..." if len(idx) > show else ""}')
    return n


def selftest():
    good = {
        'ldadd w0, w1, [x2]': 'LSE', 'swpal x0, x1, [x2]': 'LSE', 'casal w0, w1, [x2]': 'LSE', 'casb w0, w1, [x2]': 'LSE',
        'casp x0, x1, x2, x3, [x4]': 'LSE', 'ldumaxah w5, w15, [x27]': 'LSE',
        'sqrdmlah v0.4s, v1.4s, v2.4s': 'RDM', 'sqrdmlah s0, s1, s2': 'RDM', 'sqrdmlsh v0.4s, v1.4s, v2.s[1]': 'RDM',
        'fadd v0.8h, v1.8h, v2.8h': 'FP16', 'fadd h0, h1, h2': 'FP16', 'fmadd h0, h1, h2, h3': 'FP16',
        'sdot v0.4s, v1.16b, v2.16b': 'DotProd', 'udot v0.4s, v1.16b, v2.4b[1]': 'DotProd',
        'sha512h q0, q1, v2.2d': 'SHA512', 'sha512su0 v0.2d, v1.2d': 'SHA512', 'eor3 v0.16b, v1.16b, v2.16b, v3.16b': 'SHA512',
        'bcax v0.16b, v1.16b, v2.16b, v3.16b': 'SHA512', 'rax1 v0.2d, v1.2d, v2.2d': 'SHA512', 'xar v0.2d, v1.2d, v2.2d, #3': 'SHA512',
        'dc cvap, x0': 'DC CVAP', 'pacia x0, x1': 'PAC', 'autdb x0, x1': 'PAC', 'xpaci x0': 'PAC', 'blraa x0, x1': 'PAC',
        'retab': 'PAC', 'braaz x3': 'PAC', 'ldraa x0, [x1, #8]': 'PAC', 'pacga x0, x1, x2': 'PAC',
        'ldapr w0, [x1]': 'RCPC', 'ldaprb w0, [x1]': 'RCPC', 'ldapur x0, [x1, #-8]': 'RCPC2', 'stlur w0, [x1]': 'RCPC2',
        'fjcvtzs w0, d1': 'JSCVT', 'cfinv': 'FlagM', 'axflag': 'FlagM', 'rmif x0, #3, #2': 'FlagM', 'setf8 w0': 'FlagM',
        'frint32z s0, s1': 'FRINTTS', 'frint64x d0, d1': 'FRINTTS',
    }
    plain = ['ldxr w0, [x1]', 'stlxr w2, w0, [x1]', 'ldar x0, [x1]', 'stlr x0, [x1]', 'ldaxr x0, [x1]', 'ldr x0, [x1, #8]',
             'ldur x0, [x1, #-8]', 'str x0, [x1, #-8]!', 'fcvt s0, h1', 'fcvt h0, s1', 'fadd s0, s1, s2', 'fmadd d0, d1, d2, d3',
             'paciasp', 'autiasp', 'bti c', 'ret', 'br x0', 'blr x1', 'eret', 'dc civac, x0', 'dc cvau, x0', 'dc zva, x0',
             'crc32cx w0, w1, x2', 'aese v0.16b, v1.16b', 'sha256h q0, q1, v2.4s', 'pmull v0.1q, v1.1d, v2.1d', 'sqrdmulh v0.4s, v1.4s, v2.4s',
             'add v0.4s, v1.4s, v2.4s', 'mul v0.4s, v1.4s, v2.4s', 'fcmla v0.4s, v1.4s, v2.4s, #90'.replace('fcmla', 'fmla').replace(', #90', ''),
             'frintx s0, s1', 'frintz d0, d1', 'fcvtzs w0, d1', 'mrs x0, tpidrro_el0', 'prfm pldl1keep, [x0]', 'ldp x0, x1, [x2]']
    ok = True
    with tempfile.TemporaryDirectory() as t:
        for insns, want in ((list(good), True), (plain, False)):
            src = os.path.join(t, 'a.s')
            open(src, 'w').write('\n'.join(insns) + '\n')
            obj = os.path.join(t, 'a.o')
            subprocess.run(['llvm-mc', '-triple=arm64-apple-ios', '-mattr=+v8.5a,+lse,+rcpc,+rcpc-immo,+fullfp16,+dotprod,'
                            '+sha3,+sm4,+pauth,+crc,+aes,+sha2,+flagm,+fptoint,+jsconv,+rdm', '-filetype=obj', src, '-o', obj],
                           check=True)
            _, code = text_of_macho_obj(obj)
            hits = classify(code)
            got = set()
            for i, idx in hits.items():
                got |= set(int(j) for j in idx)
            for j, ins in enumerate(insns):
                if (j in got) != want:
                    ok = False
                    print(f'SELFTEST {"MISSED" if want else "FALSE HIT"}: {ins}')
    print('selftest:', 'ok' if ok else 'FAILED', f'({len(good)} newer instructions found, {len(plain)} v8.0 ones left alone)')
    return ok


def text_of_macho_obj(path):
    """the __text of an MH_OBJECT (one LC_SEGMENT_64 with all sections)"""
    d = open(path, 'rb').read()
    ncmds = struct.unpack_from('<I', d, 16)[0]
    p = 32
    for _ in range(ncmds):
        cmd, cs = struct.unpack_from('<II', d, p)
        if cmd == 0x19:
            ns = struct.unpack_from('<I', d, p + 64)[0]
            for k in range(ns):
                q = p + 72 + 80 * k
                if d[q:q + 16].rstrip(b'\0') == b'__text':
                    addr, size, off = struct.unpack_from('<QQI', d, q + 32)
                    return addr, d[off:off + size]
        p += cs
    return 0, b''


def main():
    if sys.argv[1] == 'selftest':
        sys.exit(0 if selftest() else 1)
    if sys.argv[1] == 'macho':
        for f in sys.argv[2:]:
            base, code = text_of_macho(f)
            n = report(f, base, code, classify(code))
            print(f'{f}: {len(code) // 4} instructions, {n} hits')
        return
    if sys.argv[1] == 'cache':
        sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'dsc'))
        import dsc
        c = dsc.Cache(sys.argv[2]) if len(sys.argv) > 2 else dsc.Cache()
        total = images = dirty = 0
        groups = {}
        per_image = []
        for name in sorted(c.images):
            try:
                im = dsc.Image(c, name)
                sa, ss = im.sects[('__TEXT', '__text')]
            except Exception:
                continue
            code = c.read(sa, ss)
            images += 1
            total += len(code) // 4
            hits = classify(code)
            if hits:
                dirty += 1
                per_image.append((sum(len(v) for v in hits.values()), name, sa, code, hits))
                for i, idx in hits.items():
                    g = PATTERNS[i][0]
                    groups.setdefault(g, [0, 0])
                    groups[g][0] += len(idx)
                    groups[g][1] += 1
        print(f'{images} images, {total} instructions in their __text, {dirty} images with hits')
        for g, (n, k) in sorted(groups.items(), key=lambda t: -t[1][0]):
            print(f'  {g:20s} {n:8d} instructions in {k} images')
        print('--- images with the most hits:')
        for n, name, sa, code, hits in sorted(per_image, reverse=True)[:40]:
            report(name, sa, code, hits, show=2)
        with open('/tmp/isascan-images.txt', 'w') as f:
            for n, name, sa, code, hits in sorted(per_image, reverse=True):
                f.write(f'{n}\t{name}\t' + ' '.join(f'{PATTERNS[i][0]}={len(v)}' for i, v in sorted(hits.items())) + '\n')


main()

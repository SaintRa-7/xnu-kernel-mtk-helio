#!/usr/bin/env python3
"""QEMU's saved framebuffer (1080 x 2340, 32 bpp BGRA, 4320 bytes a row) -> a half-size PNG"""
import sys
from PIL import Image
raw = open(sys.argv[1], 'rb').read()
im = Image.frombuffer('RGBA', (1080, 2340), raw, 'raw', 'BGRA', 4320, 1).convert('RGB')
small = im.resize((108, 234))
lit = sum(1 for p in small.getdata() if p != (0, 0, 0))
im.resize((540, 1170)).save(sys.argv[2])
print(f'{sys.argv[2]}: {lit} of {108 * 234} sample pixels not black')

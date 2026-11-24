#!/usr/bin/env python3
"""loader/identity.h for a loader that may hold no pointers (loader/sboot: position independent, flat):
the same properties and data, the names inline (char name[32]) instead of pointers to strings.

  tools/identity_inline.py loader/identity.h > build/sboot/identity_sboot.h

Writes struct identity_prop_sboot, the arrays identity_root, identity_product, identity_haptics (with
IDENTITY_*_COUNT) and their *_data arrays unchanged. Refuses a name longer than 31 characters: an
Apple device tree property name is at most 32 bytes with its NUL.
"""
import re
import sys

text = open(sys.argv[1]).read()
out = ['/* Made by tools/identity_inline.py from loader/identity.h: not kept, not edited. */',
       '#ifndef IDENTITY_SBOOT_H', '#define IDENTITY_SBOOT_H',
       'struct identity_prop_sboot { char name[32]; unsigned offset, length; };', '']
arrays = re.findall(r'static const struct identity_prop (\w+)\[\] = \{(.*?)\n\};', text, re.S)
if not arrays:
    sys.exit('identity_inline.py: no identity_prop arrays in ' + sys.argv[1])
for name, body in arrays:
    entries = re.findall(r'\{\s*"([^"]*)",\s*(\d+),\s*(\d+)\s*\}', body)
    for prop, _, _ in entries:
        if len(prop) > 31:
            sys.exit(f'identity_inline.py: {prop!r} is longer than 31 characters')
    out.append(f'#define {name.upper()}_COUNT {len(entries)}u')
    out.append(f'static const struct identity_prop_sboot {name}[] = {{')
    out += [f'\t{{ "{p}", {o}, {l} }},' for p, o, l in entries]
    out += ['};', '']
for data in re.findall(r'(static const unsigned char \w+\[\] = \{.*?\n\};)', text, re.S):
    out += [data, '']
out.append('#endif')
print('\n'.join(out))

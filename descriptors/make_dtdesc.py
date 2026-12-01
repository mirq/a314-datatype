#!/usr/bin/env python3
"""Writes the DEVS:DataTypes descriptors of a314pic.

usage: make_dtdesc.py outdir animation-hook-binary

A descriptor is IFF FORM DTYP with the chunks NAME, FVER, DTHD and, for the
animations, DTCD (68k code). DTHD is a struct DataTypeHeader whose pointers are
offsets from the start of the chunk, followed by the mask and the strings.
"""

import os
import struct
import sys

# Pointers (name, base name, pattern, mask), group, ID, mask length, pad,
# flags, priority.
HEADER = struct.Struct('>IIII4s4shhHH')
ANY = None
DTF_BINARY = 0
DATE = '30.11.2026'

# Pictures outrank the usual datatypes; animations outrank pictures, and only
# match what their code accepts.
PICTURE_PRIORITY = 10
ANIMATION_PRIORITY = 20

JPEG = [0xff, 0xd8, 0xff]
PNG = list(b'\x89PNG\r\n\x1a\n')
GIF = list(b'GIF8')
WEBP = list(b'RIFF') + [ANY] * 4 + list(b'WEBP')

# file name, mask, ID, animation
DESCRIPTORS = (
    ('A314-JPEG', JPEG, b'jpeg', False),
    ('A314-PNG', PNG, b'png ', False),
    ('A314-GIF', GIF, b'gif ', False),
    ('A314-WEBP', WEBP, b'webp', False),
    ('A314-GIFAnim', GIF, b'giaf', True),
    ('A314-WEBPAnim', WEBP, b'wban', True),
)


def chunk(name, data):
    return name + struct.pack('>I', len(data)) + data + b'\0' * (len(data) & 1)


def header_chunk(name, base_name, mask, group, type_id, priority,
                 flags=DTF_BINARY, pattern='#?'):
    mask_data = b''.join(
        struct.pack('>h', -1 if v is ANY else v) for v in mask)
    offset = HEADER.size + len(mask_data)
    pointers = []
    strings = b''
    for text in (name, base_name, pattern):
        pointers.append(offset + len(strings))
        strings += text.encode('latin-1') + b'\0'
    return HEADER.pack(*pointers, HEADER.size, group, type_id, len(mask), 0,
                       flags, priority) + mask_data + strings


def descriptor(name, mask, type_id, animation, code=None):
    base_name = 'a314anim' if animation else 'a314pic'
    version = f'$VER: {name} 40.1 ({DATE})'.encode() + b'\0'
    body = (b'DTYP'
            + chunk(b'NAME', name.encode() + b'\0')
            + chunk(b'FVER', version)
            + chunk(b'DTHD', header_chunk(
                name, base_name, mask,
                b'anim' if animation else b'pict', type_id,
                ANIMATION_PRIORITY if animation else PICTURE_PRIORITY)))
    if code is not None:
        body += chunk(b'DTCD', code)
    return chunk(b'FORM', body)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    outdir, hook = sys.argv[1:]
    with open(hook, 'rb') as f:
        code = f.read()
    if code[:4] != b'\x00\x00\x03\xf3':
        sys.exit(f'{hook} is not an Amiga load file')
    os.makedirs(outdir, exist_ok=True)
    for name, mask, type_id, animation in DESCRIPTORS:
        with open(os.path.join(outdir, name), 'wb') as f:
            f.write(descriptor(name, mask, type_id, animation,
                               code if animation else None))
        print('wrote', os.path.join(outdir, name))


if __name__ == '__main__':
    main()

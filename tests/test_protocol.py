"""protocol.h and a314pic_protocol.py must describe the same bytes."""

import os
import re
import shutil
import subprocess
import tempfile
import unittest

from fake_a314d import HERE, proto

HEADER = os.path.join(HERE, '..', 'amiga', 'protocol.h')

STRUCTS = {
    'A314PicHdr': (proto.HDR, None),
    'A314PicHello': (proto.HELLO_BODY, 'hdr'),
    'A314PicHelloAck': (proto.HELLO_ACK_BODY, 'hdr'),
    'A314PicFileChunk': (proto.FILE_CHUNK_BODY, 'hdr'),
    'A314PicOpenPath': (proto.OPEN_PATH_BODY, 'hdr'),
    'A314PicDecode': (proto.DECODE_BODY, 'hdr'),
    'A314PicParams': (proto.PARAMS, None),
    'A314PicInfo': (proto.INFO_BODY, 'hdr'),
    'A314PicBand': (proto.BAND_BODY, 'hdr'),
    'A314PicError': (proto.ERROR_BODY, 'hdr'),
    'A314PicSlot': (proto.SLOT, None),
    'A314PicGetFrame': (proto.GET_FRAME_BODY, 'hdr'),
    'A314PicFrame': (proto.FRAME_BODY, 'hdr'),
}

TYPES = {'UBYTE': 1, 'UWORD': 2, 'ULONG': 4}


def c_layouts(text):
    """{struct: [(field, offset, size)]}, checking natural alignment."""
    layouts = {}
    for name, body in re.findall(r'struct (\w+)\s*\{(.*?)\};', text, re.S):
        body = re.sub(r'/\*.*?\*/', '', body, flags=re.S)
        offset = 0
        fields = []
        for kind, field, count in re.findall(
                r'(?:struct )?(\w+)\s+(\w+)(?:\[(\d+)\])?;', body):
            if kind == 'A314PicHdr':
                size = unit = 4
                align = 2
            else:
                unit = align = TYPES[kind]
                size = unit * int(count or 1)
            assert offset % align == 0, f'{name}.{field} is misaligned'
            fields.append((field, offset, size))
            offset += size
        layouts[name] = fields
    return layouts


class ProtocolTest(unittest.TestCase):
    def setUp(self):
        with open(HEADER) as f:
            self.text = f.read()
        self.layouts = c_layouts(self.text)

    def test_struct_sizes_and_field_offsets(self):
        self.assertEqual(set(self.layouts), set(STRUCTS))
        for name, (packer, header) in STRUCTS.items():
            fields = self.layouts[name]
            total = sum(size for _, _, size in fields)
            base = 4 if header else 0
            self.assertEqual(total, base + packer.size, name)
            # Walk the Python format and compare every field's place.
            offsets = []
            at = base
            for count, code in re.findall(r'(\d*)([BHIx])',
                                          packer.format[1:]):
                width = {'B': 1, 'H': 2, 'I': 4, 'x': 1}[code]
                for _ in range(int(count or 1)):
                    if code != 'x':
                        offsets.append((at, width))
                    at += width
            members = [(o, s) for f, o, s in fields
                       if f not in ('hdr', 'reserved')]
            self.assertEqual(offsets, members, name)

    def test_constants(self):
        defines = dict(re.findall(
            r'#define A314PIC_(\w+)\s+(0x[0-9a-fA-F]+|\d+)(?:UL)?\b',
            self.text))
        self.assertGreater(len(defines), 40)
        for name, value in defines.items():
            if name == 'READ_SIZE':
                continue
            self.assertTrue(hasattr(proto, name), name)
            self.assertEqual(getattr(proto, name), int(value, 0), name)

    @unittest.skipUnless(shutil.which('gcc'), 'no host compiler')
    def test_header_compiles_with_these_sizes(self):
        with tempfile.TemporaryDirectory() as d:
            os.mkdir(os.path.join(d, 'exec'))
            with open(os.path.join(d, 'exec', 'types.h'), 'w') as f:
                f.write('#include <stdint.h>\ntypedef uint8_t UBYTE;\n'
                        'typedef uint16_t UWORD;\ntypedef uint32_t ULONG;\n')
            source = os.path.join(d, 't.c')
            with open(source, 'w') as f:
                f.write('#include "protocol.h"\n')
                for name, (packer, header) in STRUCTS.items():
                    size = packer.size + (4 if header else 0)
                    f.write(f'_Static_assert(sizeof(struct {name}) == {size},'
                            f' "{name}");\n')
            subprocess.run(
                ['gcc', '-std=c11', '-Wall', '-Werror', '-fsyntax-only',
                 '-I', d, '-I', os.path.dirname(HEADER), source], check=True)


if __name__ == '__main__':
    unittest.main()

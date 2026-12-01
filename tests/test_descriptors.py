"""The DEVS:DataTypes files, and the 68k comparison code of two of them."""

import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

import images
from fake_a314d import HERE

sys.path.append(os.path.join(HERE, '..', 'descriptors'))

import make_dtdesc                                      # noqa: E402

# The DTHD chunk of AmigaOS's own DEVS:DataTypes/ILBM.
ILBM_DTHD = bytes.fromhex(
    '000000380000003d0000004200000020' '70696374' '696c626d'
    '000c000000020000'
    '0046004f0052004dffffffffffffffff0049004c0042004d'
    '494c424d00' '696c626d00' '233f00')


def chunks(data):
    assert data[:4] == b'FORM' and data[8:12] == b'DTYP'
    assert struct.unpack_from('>I', data, 4)[0] == len(data) - 8
    at = 12
    found = {}
    while at < len(data):
        name, size = struct.unpack_from('>4sI', data, at)
        found[name] = data[at + 8:at + 8 + size]
        at += 8 + size + (size & 1)
    assert at == len(data)
    return found


def parse_header(dthd):
    (name, base, pattern, mask, group, type_id, length, pad, flags,
     priority) = make_dtdesc.HEADER.unpack_from(dthd)

    def string(offset):
        return dthd[offset:dthd.index(b'\0', offset)].decode()

    words = struct.unpack_from(f'>{length}h', dthd, mask)
    return (string(name), string(base), string(pattern), words, group,
            type_id, flags, priority)


def matches(words, data):
    return len(data) >= len(words) and all(
        w == -1 or w == b for w, b in zip(words, data))


class DescriptorTest(unittest.TestCase):
    def test_header_layout_is_the_systems(self):
        mask = list(b'FORM') + [None] * 4 + list(b'ILBM')
        self.assertEqual(make_dtdesc.header_chunk(
            'ILBM', 'ilbm', mask, b'pict', b'ilbm', 0, flags=2), ILBM_DTHD)

    def test_masks_match_their_formats_only(self):
        img = images.blocks()
        files = {fmt: images.encode(img, fmt)
                 for fmt in ('JPEG', 'PNG', 'GIF', 'WEBP', 'BMP')}
        for name, mask, type_id, animation in make_dtdesc.DESCRIPTORS:
            body = make_dtdesc.descriptor(name, mask, type_id, animation,
                                          b'code!' if animation else None)
            found = chunks(body)
            self.assertEqual(found[b'NAME'], name.encode() + b'\0')
            header = parse_header(found[b'DTHD'])
            self.assertEqual(header[0], name)
            self.assertEqual(header[1], 'a314anim' if animation
                             else 'a314pic')
            self.assertEqual(header[4], b'anim' if animation else b'pict')
            self.assertEqual(header[7], 20 if animation else 10)
            self.assertEqual(b'DTCD' in found, animation)
            kind = name.split('-')[1].replace('Anim', '')
            self.assertEqual(
                [f for f, d in files.items() if matches(header[3], d)],
                [kind])


@unittest.skipUnless(os.environ.get('A314PIC_HOOKTEST')
                     and os.environ.get('A314PIC_HOOK')
                     and shutil.which('vamos'),
                     'needs the 68k hook and vamos (make test-68k)')
class HookTest(unittest.TestCase):
    def test_68k_hook(self):
        frames = images.animation_frames()
        files = [
            (images.animation('GIF')[0], 1),
            (images.animation('WEBP')[0], 1),
            (images.encode(frames[0], 'GIF', save_all=True,
                           append_images=frames[1:], duration=50), 1),
            (images.encode(images.noise(200, 150), 'GIF'), 0),
            (images.encode(images.blocks(), 'WEBP'), 0),
            (images.encode(images.blocks(), 'PNG'), 0),
            (b'GIF89a', 0),
        ]
        with tempfile.TemporaryDirectory() as d:
            shutil.copy(os.environ['A314PIC_HOOKTEST'],
                        os.path.join(d, 'hooktest'))
            shutil.copy(os.environ['A314PIC_HOOK'], os.path.join(d, 'hook'))
            names = []
            for n, (data, _) in enumerate(files):
                names.append(f'f{n}')
                with open(os.path.join(d, names[-1]), 'wb') as f:
                    f.write(data)
            run = subprocess.run(
                ['vamos', '-q', '-C', '68040', '-s', '32', 'hooktest', 'hook',
                 *names], cwd=d, capture_output=True, text=True, timeout=120)
            self.assertEqual(run.returncode, 0, run.stderr + run.stdout)
            self.assertEqual([int(v) for v in run.stdout.split()],
                             [expected for _, expected in files])


if __name__ == '__main__':
    unittest.main()

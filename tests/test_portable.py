"""Animation detection and frame timing, compiled for the host."""

import os
import shutil
import subprocess
import tempfile
import unittest

import numpy as np

import images
from fake_a314d import HERE
from test_amiga_core import AMIGA, STUB_TYPES


@unittest.skipUnless(shutil.which('gcc'), 'no host compiler')
class PortableTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory()
        os.mkdir(os.path.join(cls.dir.name, 'exec'))
        with open(os.path.join(cls.dir.name, 'exec', 'types.h'), 'w') as f:
            f.write(STUB_TYPES)
        cls.binary = os.path.join(cls.dir.name, 'portable')
        subprocess.run(
            ['gcc', '-std=c99', '-g', '-Wall', '-Wextra', '-Werror',
             '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
             '-I', cls.dir.name, '-I', AMIGA, '-o', cls.binary,
             os.path.join(HERE, 'portable.c'),
             os.path.join(AMIGA, 'animdetect.c'),
             os.path.join(AMIGA, 'timing.c')], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.dir.cleanup()

    def run_c(self, *args):
        return subprocess.run([self.binary, *args], check=True,
                              capture_output=True, text=True).stdout

    def animated(self, data):
        path = os.path.join(self.dir.name, 'file')
        with open(path, 'wb') as f:
            f.write(data)
        return int(self.run_c('detect', path))

    def timing(self, durations):
        lines = self.run_c('timing', *map(str, durations)).split('\n')
        return int(lines[0]), [int(v) for v in lines[1].split()]

    def test_detects_animations(self):
        frames = images.animation_frames()
        self.assertTrue(self.animated(images.animation('GIF')[0]))
        self.assertTrue(self.animated(images.animation('WEBP')[0]))
        # Without the loop extension the second picture has to be found.
        unlooped = images.encode(frames[0], 'GIF', save_all=True,
                                 append_images=frames[1:], duration=50)
        self.assertNotIn(b'NETSCAPE', unlooped)
        self.assertTrue(self.animated(unlooped))

    def test_stills_are_not_animations(self):
        for img in (images.noise(300, 200), images.blocks(),
                    images.holes()):
            for fmt in ('GIF', 'PNG', 'WEBP', 'JPEG'):
                if img.mode == 'RGBA' and fmt == 'JPEG':
                    continue
                self.assertFalse(self.animated(images.encode(img, fmt)),
                                 fmt)

    def test_damaged_files(self):
        data = images.animation('GIF')[0]
        rng = np.random.default_rng(2)
        for length in range(0, 60):
            self.animated(data[:length])
        for _ in range(200):
            damaged = bytearray(data)
            for _ in range(4):
                damaged[int(rng.integers(6, len(data)))] = \
                    int(rng.integers(256))
            self.animated(bytes(damaged))

    def test_even_timing(self):
        fps, ticks = self.timing([40, 80, 40, 120])
        self.assertEqual(fps, 25)
        self.assertEqual(ticks, [0, 1, 1, 2, 3, 3, 3])

    def test_total_length_is_kept(self):
        rng = np.random.default_rng(4)
        for _ in range(60):
            durations = [int(v) for v in rng.integers(20, 900, 20)]
            fps, ticks = self.timing(durations)
            self.assertTrue(1 <= fps <= 50)
            self.assertEqual(sorted(set(ticks)), list(range(20)))
            self.assertEqual(ticks, sorted(ticks))
            self.assertAlmostEqual(len(ticks) / fps, sum(durations) / 1000,
                                   delta=0.05 * sum(durations) / 1000 + 0.1)

    def test_very_long_animations(self):
        fps, ticks = self.timing([60000] * 100 + [20])
        self.assertLessEqual(len(ticks), 32000)
        self.assertEqual(ticks[-1], 100)


if __name__ == '__main__':
    unittest.main()

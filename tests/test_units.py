"""Pieces that are easier to test directly."""

import os
import tempfile
import unittest

import numpy as np
from PIL import Image

import images
from fake_a314d import proto

import a314pic
import a314pic_bands
import a314pic_paths
import a314pic_render as render


class FitTest(unittest.TestCase):
    def test_true_size_without_limits(self):
        p = render.Params()
        self.assertEqual(render.fit_size(4000, 3000, proto.PATH_PLANAR, p),
                         (4000, 3000))

    def test_every_budget_is_respected(self):
        rng = np.random.default_rng(1)
        for _ in range(500):
            w, h = (int(v) for v in rng.integers(1, 40000, 2))
            path = int(rng.integers(1, 6))
            budget = int(rng.integers(5000, 4_000_000))
            p = render.Params(max_planar_bytes=budget, max_deep_bytes=budget,
                              depth=int(rng.integers(1, 9)))
            try:
                ow, oh = render.fit_size(w, h, path, p)
            except render.RenderError:
                continue
            self.assertLessEqual(
                render.stored_bytes(path, ow, oh, p.depth), budget)
            self.assertLessEqual(max(ow, oh), 32767)
            self.assertTrue(ow <= w and oh <= h)

    def test_params_round_trip(self):
        p = render.Params(1, 2, 3, 4, 1, 5, 2, 1, 0x91, 0xabcdef, 24, 8192,
                          bytes(range(12)))
        self.assertEqual(render.Params.unpack(p.pack()), p)

    def test_damaged_params(self):
        for data in (b'', render.Params(depth=9).pack(),
                     render.Params(palette_mode=1).pack(),
                     render.Params(palette_mode=1,
                                   locked=b'abc').pack()[:-1]):
            with self.assertRaises(render.RenderError):
                render.Params.unpack(data)


class PackingTest(unittest.TestCase):
    def test_chunky_to_planar(self):
        indices = np.zeros((1, 17), np.uint8)
        indices[0, 0] = 1
        indices[0, 16] = 2
        self.assertEqual(render.chunky_to_planar(indices, 2),
                         bytes([0x80, 0, 0, 0, 0, 0, 0x80, 0]))

    def test_rgb565_primaries(self):
        img = Image.new('RGB', (3, 1))
        img.putdata([(255, 0, 0), (0, 255, 0), (0, 0, 255)])
        self.assertEqual(render.pack_rgb565(img, proto.DITHER_NONE),
                         bytes([0xf8, 0, 0x07, 0xe0, 0, 0x1f]))

    def test_floyd_steinberg_beats_nearest_on_average(self):
        img = Image.new('RGB', (64, 64), (128, 128, 128))
        palette = np.array([[0, 0, 0], [255, 255, 255]], np.uint8)
        indices = render._map_to_palette(img, palette, proto.DITHER_FS)
        self.assertAlmostEqual(float(indices.mean()), 0.5, delta=0.06)

    def test_unused_pillow_entries_never_leak(self):
        palette = np.array([[10, 10, 10], [200, 0, 0], [0, 200, 0]], np.uint8)
        for dither in range(3):
            indices = render._map_to_palette(images.noise(), palette, dither)
            self.assertLess(int(indices.max()), 3)


class PaletteTest(unittest.TestCase):
    def test_large_smooth_pictures_keep_their_colours(self):
        """libimagequant returned one colour for this."""
        data = images.encode(images.gradient(1280, 960), 'JPEG', quality=90)
        for depth, budget in ((4, 600000), (8, 600000), (4, 0)):
            result = render.render(data, render.Params(
                depth=depth, max_planar_bytes=budget))
            self.assertGreaterEqual(result.ncolors, (1 << depth) // 2)
            self.assertEqual(result.depth, depth)


class BandTest(unittest.TestCase):
    def test_changed_rects_cover_all_changes(self):
        rng = np.random.default_rng(7)
        for _ in range(100):
            d = rng.random((60, 96)) > 0.995
            covered = np.zeros_like(d)
            for x, y, w, h in a314pic_bands.changed_rects(d):
                self.assertEqual((x % 16, w % 16), (0, 0))
                covered[y:y + h, x:x + w] = True
            self.assertFalse((d & ~covered).any())

    def test_split_respects_the_limit(self):
        plane = a314pic_bands.Plane(bytes(300 * 7), 300, 3, 1)
        for limit in (3, 100, 299, 300, 700, 5000):
            seen = np.zeros((7, 100), int)
            for x, y, w, h in plane.split(0, 0, 100, 7, limit):
                self.assertLessEqual(len(plane.extract(x, y, w, h)), limit)
                seen[y:y + h, x:x + w] += 1
            self.assertTrue((seen == 1).all(), limit)


class CacheTest(unittest.TestCase):
    def result(self, size):
        return render.Result(1, 1, 1, 1, 1, 1, 2, bytes(size))

    def test_evicts_the_oldest(self):
        cache = a314pic.Cache(100)
        for key in 'abc':
            cache.put(key, self.result(40))
        self.assertIsNone(cache.get('a'))
        self.assertIsNotNone(cache.get('c'))
        self.assertLessEqual(cache.size, 100)
        cache.put('big', self.result(60))
        self.assertIsNone(cache.get('big'))


class PathTest(unittest.TestCase):
    def test_resolve(self):
        with tempfile.TemporaryDirectory() as d:
            os.makedirs(os.path.join(d, 'A', 'b'))
            target = os.path.join(d, 'A', 'b', 'C.png')
            open(target, 'wb').close()
            volumes = {'pidisk': d}
            for name in ('PiDisk:A/b/C.png', 'pidisk:a/B/c.PNG'):
                self.assertEqual(a314pic_paths.resolve(name, volumes),
                                 os.path.realpath(target))
            for name in ('A/b/C.png', 'PiDisk:/A', 'PiDisk:A//C.png',
                         'PiDisk:A/b/../b/C.png', 'PiDisk:A/b', 'PiDisk:',
                         'PiDisk:A/b/C.png\0x', 'Other:A/b/C.png'):
                self.assertIsNone(a314pic_paths.resolve(name, volumes), name)

    def test_missing_configuration(self):
        self.assertEqual(a314pic_paths.load_volumes('/nonexistent'), {})


if __name__ == '__main__':
    unittest.main()

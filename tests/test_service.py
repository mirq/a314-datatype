"""Whole sessions: fake Amiga <-> fake a314d <-> the real service."""

import json
import os
import tempfile
import unittest

import numpy as np
from PIL import Image

import images
from fake_a314d import FakeA314d, proto
from fake_amiga import FakeAmiga, lz4block

from a314pic_render import Params

V43_RTG24 = proto.P_V43 | proto.P_RTG


def params(**kw):
    kw.setdefault('screen_depth', 24)
    kw.setdefault('max_raw_band', 16384)
    return Params(**kw)


def error_of(a, b):
    return float(np.mean(np.abs(a.astype(int) - b.astype(int))))


class ServiceTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory()
        cls.share = os.path.join(cls.dir.name, 'share')
        os.makedirs(os.path.join(cls.share, 'Pics'))
        cls.conf = os.path.join(cls.dir.name, 'a314fs.conf')
        with open(cls.conf, 'w') as f:
            json.dump({'devices': {'PI0': {'volume': 'PiDisk',
                                           'path': cls.share}}}, f)
        cls.log = open(os.path.join(cls.dir.name, 'service.log'), 'w+')
        cls.daemon = FakeA314d(fsconf=cls.conf, log=cls.log)
        cls.next_stream = 1

    @classmethod
    def tearDownClass(cls):
        cls.daemon.close()
        cls.log.seek(0)
        text = cls.log.read()
        cls.log.close()
        cls.dir.cleanup()
        assert 'Traceback' not in text, text

    polled = False

    def amiga(self, data, p, **kw):
        stream = type(self).next_stream
        type(self).next_stream += 2
        kw.setdefault('polled', self.polled)
        return FakeAmiga(stream, data, p, **kw)

    def run_one(self, data, p, **kw):
        a = self.amiga(data, p, **kw)
        self.daemon.run([a])
        return a

    def assert_ok(self, a):
        self.assertIsNone(a.error)
        self.assertIsNotNone(a.info)

    # -- Still pictures -----------------------------------------------------

    def test_every_format_planar(self):
        source = images.blocks()
        for fmt, options, tolerance in (
                ('PNG', {}, 0), ('GIF', {}, 0),
                ('WEBP', {'lossless': True}, 0),
                ('JPEG', {'quality': 100, 'subsampling': 0}, 6)):
            with self.subTest(fmt):
                data = images.encode(source, fmt, **options)
                a = self.run_one(data, params(depth=8,
                                              dither=proto.DITHER_NONE))
                self.assert_ok(a)
                self.assertEqual(a.info['path'], proto.PATH_PLANAR)
                self.assertEqual((a.info['width'], a.info['height']),
                                 source.size)
                self.assertLessEqual(error_of(a.rgb(), np.asarray(source)),
                                     tolerance)

    def test_few_colours_use_few_planes(self):
        data = images.encode(images.blocks(ncolors=3), 'PNG')
        a = self.run_one(data, params(depth=8))
        self.assertEqual((a.info['depth'], a.info['ncolors']), (2, 3))

    def test_every_staging_size(self):
        source = images.gradient(333, 40)
        data = images.encode(source, 'PNG')
        for staging in (1024, 2048, 4096, 8192, 14336):
            with self.subTest(staging):
                a = self.run_one(data, params(flags=V43_RTG24 |
                                              proto.P_FULL_QUALITY),
                                 staging=staging, lazy=staging == 2048)
                self.assert_ok(a)
                self.assertEqual(a.info['path'], proto.PATH_RGB24)
                np.testing.assert_array_equal(a.rgb(), np.asarray(source))
        self.assertLessEqual(self.daemon.largest_transfer, 7168)

    def test_rows_wider_than_the_staging_buffer(self):
        source = images.gradient(2000, 3)
        data = images.encode(source, 'PNG')
        for flags in (V43_RTG24 | proto.P_FULL_QUALITY, 0):
            a = self.run_one(data, params(flags=flags, depth=4),
                             staging=1024)
            self.assert_ok(a)
            self.assertEqual(a.info['width'], 2000)

    def test_rgb565_is_close(self):
        source = images.gradient()
        data = images.encode(source, 'PNG')
        for dither, tolerance in ((proto.DITHER_NONE, 2.5),
                                  (proto.DITHER_ORDERED, 4)):
            a = self.run_one(data, params(flags=V43_RTG24, dither=dither))
            self.assertEqual(a.info['path'], proto.PATH_RGB565)
            self.assertLess(error_of(a.rgb(), np.asarray(source)), tolerance)

    def test_path_selection(self):
        few = images.blocks().convert('P')
        alpha = images.holes()
        grey = images.gradient().convert('L')
        cases = [
            (images.gradient(), 'JPEG', V43_RTG24, 24, proto.PATH_RGB565),
            (images.gradient(), 'JPEG', V43_RTG24, 8, proto.PATH_CHUNKY),
            (images.gradient(), 'JPEG', proto.P_V43, 24, proto.PATH_PLANAR),
            (images.gradient(), 'JPEG', 0, 24, proto.PATH_PLANAR),
            (few, 'PNG', V43_RTG24, 24, proto.PATH_CHUNKY),
            (grey, 'JPEG', V43_RTG24, 24, proto.PATH_CHUNKY),
            (alpha, 'PNG', V43_RTG24 | proto.P_ALPHA, 24, proto.PATH_ARGB),
        ]
        for img, fmt, flags, depth, expected in cases:
            a = self.run_one(images.encode(img, fmt),
                             params(flags=flags, screen_depth=depth))
            self.assert_ok(a)
            self.assertEqual(a.info['path'], expected, (fmt, flags, depth))

    def test_alpha_channel(self):
        source = images.holes()
        a = self.run_one(images.encode(source, 'PNG'),
                         params(flags=V43_RTG24 | proto.P_ALPHA))
        got = np.frombuffer(bytes(a.planes[0]), np.uint8).reshape(30, 40, 4)
        np.testing.assert_array_equal(got[..., 0],
                                      np.asarray(source)[..., 3])

    def test_transparent_colour_and_background(self):
        data = images.encode(images.holes(), 'PNG')
        a = self.run_one(data, params(depth=4, flags=proto.P_KEEP_TRANSP))
        t = a.info['transparent']
        self.assertNotEqual(t, proto.NO_TRANSPARENT)
        mask = a.indices() == t
        self.assertEqual(int(mask.sum()), 100)
        self.assertTrue(mask[5:15, 10:20].all())
        a = self.run_one(data, params(depth=4, background=0x123456))
        self.assertEqual(a.info['transparent'], proto.NO_TRANSPARENT)
        self.assertEqual(list(a.rgb()[7, 12]), [0x12, 0x34, 0x56])

    def test_locked_palette(self):
        locked = bytes([0, 0, 0, 255, 255, 255, 255, 0, 0, 0, 0, 255])
        data = images.encode(images.gradient(), 'PNG')
        for dither in (proto.DITHER_NONE, proto.DITHER_ORDERED,
                       proto.DITHER_FS):
            a = self.run_one(data, params(
                depth=3, dither=dither, locked=locked,
                palette_mode=proto.PALETTE_LOCKED))
            self.assertEqual(bytes(a.palette), locked)
            self.assertEqual(a.info['depth'], 2)
            self.assertLess(int(a.indices().max()), 4)
            self.assertGreater(len(np.unique(a.indices())), 2)

    def test_locked_palette_of_256_colours_and_small_staging(self):
        locked = bytes(range(256)) * 3
        a = self.run_one(images.encode(images.gradient(), 'PNG'), params(
            depth=8, locked=locked, palette_mode=proto.PALETTE_LOCKED),
            staging=1024)
        self.assert_ok(a)
        self.assertEqual(bytes(a.palette), locked)

    def test_ham(self):
        source = images.gradient(48, 32)
        data = images.encode(source, 'PNG')
        for depth, tolerance in ((6, 14), (8, 5)):
            a = self.run_one(data, params(depth=depth, flags=proto.P_HAM,
                                          dither=proto.DITHER_NONE))
            self.assertTrue(a.info['flags'] & proto.I_HAM)
            self.assertEqual(a.info['depth'], depth)
            self.assertEqual(a.info['ncolors'], 1 << (depth - 2))
            self.assertLess(error_of(a.rgb(), np.asarray(source)), tolerance)

    def test_scaling_only_when_limited(self):
        data = images.encode(images.gradient(640, 400), 'JPEG')
        a = self.run_one(data, params(depth=4))
        self.assertEqual((a.info['width'], a.info['height']), (640, 400))
        self.assertFalse(a.info['flags'] & proto.I_SCALED)
        for limits in (dict(max_width=100), dict(max_height=50),
                       dict(max_planar_bytes=5000)):
            a = self.run_one(data, params(depth=4, **limits))
            self.assert_ok(a)
            w, h = a.info['width'], a.info['height']
            self.assertTrue(a.info['flags'] & proto.I_SCALED)
            self.assertEqual((a.info['original_width'],
                              a.info['original_height']), (640, 400))
            self.assertAlmostEqual(w / h, 1.6, delta=0.15)
            self.assertLessEqual(w, limits.get('max_width', 640))
            self.assertLessEqual(h, limits.get('max_height', 400))
            if 'max_planar_bytes' in limits:
                self.assertLessEqual(a.info['row_bytes'] * h * 4, 5000)

    def test_exif_rotation(self):
        img = images.gradient(40, 20)
        exif = Image.Exif()
        exif[0x0112] = 6
        data = images.encode(img, 'JPEG', exif=exif.tobytes(), quality=95)
        a = self.run_one(data, params(flags=V43_RTG24))
        self.assertEqual((a.info['width'], a.info['height']), (20, 40))
        self.assertEqual((a.info['original_width'],
                          a.info['original_height']), (20, 40))

    def test_odd_modes(self):
        grey16 = Image.fromarray(
            (np.arange(600).reshape(20, 30) * 100).astype(np.uint16))
        cases = [(images.gradient().convert('CMYK'), 'JPEG'),
                 (images.gradient().convert('1'), 'PNG'),
                 (images.gradient().convert('LA'), 'PNG'),
                 (grey16, 'PNG'),
                 (Image.new('RGB', (1, 1), (9, 8, 7)), 'PNG')]
        for img, fmt in cases:
            with self.subTest(img.mode):
                a = self.run_one(images.encode(img, fmt), params(depth=8))
                self.assert_ok(a)
        a = self.run_one(images.encode(grey16, 'PNG'), params(depth=8))
        self.assertGreater(int(a.rgb()[-1, -1, 0]), 220)

    @unittest.skipIf(lz4block is None, 'python lz4 is not installed')
    def test_lz4(self):
        source = images.blocks(320, 200)
        data = images.encode(source, 'PNG')
        for flags in (V43_RTG24, 0):
            before = self.daemon.bytes_moved
            plain = self.run_one(data, params(flags=flags))
            middle = self.daemon.bytes_moved
            packed = self.run_one(data, params(flags=flags | proto.P_LZ4))
            after = self.daemon.bytes_moved
            self.assertGreater(packed.lz4_bands, 0)
            self.assertEqual(packed.planes, plain.planes)
            self.assertLess(after - middle, (middle - before) // 2)
        # Incompressible pictures fall back to raw bands.
        a = self.run_one(images.encode(images.noise(), 'PNG'), params(
            flags=V43_RTG24 | proto.P_FULL_QUALITY | proto.P_LZ4))
        self.assert_ok(a)
        self.assertEqual(a.lz4_bands, 0)

    def test_cached_result_is_the_same(self):
        data = images.encode(images.noise(), 'PNG')
        first = self.run_one(data, params(depth=5))
        again = self.run_one(data, params(depth=5))
        self.assertEqual(first.planes, again.planes)
        self.assertEqual(first.palette, again.palette)

    def test_many_sessions_at_once(self):
        sources = [images.noise(50 + n, 30, seed=n) for n in range(6)]
        clients = [self.amiga(images.encode(s, 'PNG'),
                              params(flags=V43_RTG24 | proto.P_FULL_QUALITY),
                              staging=1024, address=1024 + n * 1024,
                              lazy=n % 2 == 0)
                   for n, s in enumerate(sources)]
        self.daemon.run(clients)
        for client, source in zip(clients, sources):
            self.assert_ok(client)
            np.testing.assert_array_equal(client.rgb(), np.asarray(source))

    def test_slow_bus(self):
        self.daemon.stall = 0.2
        try:
            a = self.run_one(images.encode(images.gradient(), 'PNG'),
                             params(flags=V43_RTG24))
            self.assert_ok(a)
        finally:
            self.daemon.stall = 0.0

    # -- Files on PI0: ------------------------------------------------------

    def test_open_path(self):
        source = images.blocks()
        data = images.encode(source, 'PNG')
        with open(os.path.join(self.share, 'Pics', 'Test.png'), 'wb') as f:
            f.write(data)
        a = self.run_one(data, params(), path=('PiDisk:pics/TEST.PNG',
                                               len(data)))
        self.assert_ok(a)
        self.assertTrue(a.used_path)
        self.assertEqual(a.offset, 0)
        np.testing.assert_array_equal(a.rgb(), np.asarray(source))

    def test_open_path_falls_back_to_upload(self):
        data = images.encode(images.blocks(), 'PNG')
        outside = os.path.join(self.dir.name, 'secret.png')
        with open(outside, 'wb') as f:
            f.write(data)
        os.symlink(outside, os.path.join(self.share, 'link.png'))
        for path in (('PiDisk:../secret.png', len(data)),
                     ('PiDisk:link.png', len(data)),
                     ('PiDisk:nothing.png', len(data)),
                     ('Work:Pics/Test.png', len(data)),
                     ('PiDisk:Pics', len(data))):
            with self.subTest(path[0]):
                a = self.run_one(data, params(), path=path)
                self.assert_ok(a)
                self.assertFalse(a.used_path)
                self.assertEqual(a.offset, len(data))

    # -- Animations ---------------------------------------------------------

    def check_animation(self, fmt, flags):
        data, frames, durations = images.animation(fmt)
        n = len(frames)
        order = [(0, proto.NO_FRAME)] + [(i, i - 1) for i in range(1, n)]
        order += [(0, n - 1), (3, 0), (2, proto.NO_FRAME)]
        before = self.daemon.bytes_moved
        a = self.run_one(data, params(depth=5, flags=proto.P_ANIM | flags),
                         frames=order, staging=2048)
        self.assert_ok(a)
        self.assertEqual(a.info['nframes'], n)
        self.assertEqual(a.durations, durations)
        self.assertEqual(a.info['total_ms'], sum(durations))
        self.assertEqual([f[0] for f in a.frames], [o[0] for o in order])
        for index, duration, planes in a.frames:
            self.assertEqual(duration, durations[index])
            np.testing.assert_array_equal(a.rgb(planes),
                                          np.asarray(frames[index]))
        # Deltas, not whole frames.
        whole = a.info['row_bytes'] * a.info['height'] * a.info['depth']
        self.assertLess(self.daemon.bytes_moved - before,
                        len(data) + whole * 5)

    def test_gif_animation(self):
        self.check_animation('GIF', 0)

    def test_webp_animation(self):
        self.check_animation('WEBP', 0)

    @unittest.skipIf(lz4block is None, 'python lz4 is not installed')
    def test_compressed_animation(self):
        self.check_animation('GIF', proto.P_LZ4)

    @unittest.skipIf(lz4block is None, 'python lz4 is not installed')
    def test_linked_animation(self):
        self.check_animation('GIF', proto.P_LZ4 | proto.P_LINKED)

    @unittest.skipIf(lz4block is None, 'python lz4 is not installed')
    def test_linked_blocks(self):
        """Rectangles larger than a band, compressed against the rows above."""
        linked = proto.P_LZ4 | proto.P_LINKED
        # A dithered gradient: nothing for a block alone, much with history.
        smooth = images.encode(images.gradient(500, 300), 'PNG')
        for data, p, shrinks in (
                (smooth, params(depth=8, flags=proto.P_V43 | proto.P_RTG),
                 True),
                (smooth, params(flags=V43_RTG24 | proto.P_FULL_QUALITY), True),
                (smooth, params(depth=5), True),
                (images.encode(images.noise(300, 200), 'PNG'),
                 params(flags=V43_RTG24 | proto.P_FULL_QUALITY), False)):
            with self.subTest(path=p.path, flags=p.flags, shrinks=shrinks):
                before = self.daemon.bytes_moved
                plain = self.run_one(data, p, staging=2048)
                middle = self.daemon.bytes_moved
                p.flags |= linked
                p.max_raw_band = 8192
                packed = self.run_one(data, p, staging=2048)
                after = self.daemon.bytes_moved
                self.assert_ok(packed)
                self.assertEqual(packed.planes, plain.planes)
                self.assertGreater(packed.part_bands, 0)
                if shrinks:
                    self.assertGreater(packed.linked_blocks, 0)
                    self.assertLess(after - middle, (middle - before) * 0.9)
                else:
                    self.assertEqual(packed.linked_blocks, 0)

    def test_animation_fits_the_total_budget(self):
        data, frames, _ = images.animation('GIF')
        a = self.run_one(data, params(depth=4, flags=proto.P_ANIM,
                                      max_deep_bytes=6000))
        self.assert_ok(a)
        self.assertTrue(a.info['flags'] & proto.I_SCALED)
        self.assertLessEqual(a.info['row_bytes'] * a.info['height'] * 4
                             * len(frames), 6000)

    def test_still_picture_as_animation(self):
        source = images.blocks()
        a = self.run_one(images.encode(source, 'PNG'),
                         params(depth=6, flags=proto.P_ANIM),
                         frames=[(0, proto.NO_FRAME)])
        self.assertEqual(a.info['nframes'], 1)
        np.testing.assert_array_equal(a.rgb(a.frames[0][2]),
                                      np.asarray(source))

    def test_animation_opened_as_still(self):
        data, frames, _ = images.animation('GIF')
        a = self.run_one(data, params())
        self.assertTrue(a.info['flags'] & proto.I_ANIMATED)
        np.testing.assert_array_equal(a.rgb(), np.asarray(frames[0]))

    def test_bad_frame_number(self):
        data, _, _ = images.animation('GIF')
        a = self.run_one(data, params(flags=proto.P_ANIM),
                         frames=[(99, proto.NO_FRAME)])
        self.assertEqual(a.error[0], proto.ERR_PROTOCOL)

    # -- Failures -----------------------------------------------------------

    def test_bad_files(self):
        good = images.encode(images.noise(), 'PNG')
        cases = [(b'not an image at all', proto.ERR_UNSUPPORTED),
                 (images.encode(images.noise(), 'BMP'),
                  proto.ERR_UNSUPPORTED),
                 (good[:len(good) // 2], proto.ERR_CORRUPT),
                 (b'', proto.ERR_CORRUPT)]
        for data, code in cases:
            a = self.run_one(data, params())
            self.assertIsNotNone(a.error, data[:8])
            self.assertEqual(a.error[0], code, a.error)

    def test_impossible_limit(self):
        a = self.run_one(images.encode(images.noise(), 'PNG'),
                         params(max_planar_bytes=4))
        self.assertEqual(a.error[0], proto.ERR_TOO_LARGE)

    def test_decompression_bomb(self):
        data = images.encode(Image.new('1', (20000, 20000)), 'PNG')
        a = self.run_one(data, params())
        self.assertEqual(a.error[0], proto.ERR_TOO_LARGE)

    def test_small_staging_is_refused(self):
        a = self.run_one(b'x', params(), staging=512)
        self.assertEqual(a.error[0], proto.ERR_PROTOCOL)

    def test_abort(self):
        a = self.run_one(images.encode(images.noise(200, 100), 'PNG'),
                         params(flags=V43_RTG24), staging=1024,
                         abort_after=3)
        self.assertEqual(a.error[0], proto.ERR_ABORTED)
        # The service is still well.
        self.assert_ok(self.run_one(
            images.encode(images.noise(), 'PNG'), params()))


class PolledServiceTest(ServiceTest):
    """The same, with bands handed over without messages."""

    polled = True

    def test_bands_are_polled(self):
        a = self.run_one(images.encode(images.gradient(), 'PNG'),
                         params(flags=V43_RTG24))
        self.assert_ok(a)
        self.assertTrue(a.polled_on)
        self.assertGreater(a.band_count, 2)

    def test_message_mode_still_works(self):
        a = self.run_one(images.encode(images.gradient(), 'PNG'),
                         params(flags=V43_RTG24), polled=False)
        self.assert_ok(a)
        self.assertFalse(a.polled_on)


if __name__ == '__main__':
    unittest.main()

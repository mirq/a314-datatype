"""The C code the Amiga runs, against the real service.

harness.c is compiled for the host with the sanitizers. To also run it as a 68k
program under vamos, build it with vbcc and -DHEX_IO and set A314PIC_M68K to
the binary (see ../Makefile, target test-68k).
"""

import io
import os
import shutil
import struct
import subprocess
import tempfile
import unittest

import numpy as np

import images
from fake_a314d import HERE, A314d, FakeA314d, proto
from fake_amiga import FakeAmiga, lz4block

AMIGA = os.path.join(HERE, '..', 'amiga')
SOURCES = ['session.c', 'prefs.c', 'lz4dec.c']
STUB_TYPES = '''#include <stdint.h>
typedef uint8_t UBYTE; typedef int8_t BYTE;
typedef uint16_t UWORD; typedef int16_t WORD;
typedef uint32_t ULONG; typedef int32_t LONG;
'''


def build_host(directory):
    os.mkdir(os.path.join(directory, 'exec'))
    with open(os.path.join(directory, 'exec', 'types.h'), 'w') as f:
        f.write(STUB_TYPES)
    binary = os.path.join(directory, 'harness')
    subprocess.run(
        ['gcc', '-std=c99', '-g', '-Wall', '-Wextra', '-Werror',
         '-Wno-unused-parameter',
         '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
         '-I', directory, '-I', AMIGA, '-o', binary,
         os.path.join(HERE, 'harness.c')]
        + [os.path.join(AMIGA, s) for s in SOURCES], check=True)
    return [binary]


class Harness(FakeAmiga):
    """A fake_a314d client that is driven by the C program."""

    def __init__(self, command, stream_id, data, args, corrupt=None,
                 hex_io=False, corrupt_slot=None):
        self.corrupt_slot = corrupt_slot    # (offset, bytes) in a trailer
        self.hex_io = hex_io
        self.command = command
        self.stream_id = stream_id
        self.data = data
        self.args = args
        self.corrupt = corrupt      # function(message) -> message
        self.lazy = False
        self.owned = []
        self.finished = False
        self.inbox = []

    def start(self, daemon):
        self.daemon = daemon

    def receive(self, msg_type, payload):
        self.inbox.append((msg_type, payload))

    def serve(self, daemon, staging, address):
        """Runs the program to its end; returns its result records."""
        daemon.clients = {self.stream_id: self}
        self.daemon = daemon
        daemon.send(A314d.MSG_CONNECT, self.stream_id, b'a314pic')
        assert self.next_message() == (A314d.MSG_CONNECT_RESPONSE, b'\0')
        proc = subprocess.Popen(
            self.command + [str(address), str(staging)] + self.args,
            stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE)
        records = []
        offset = 0

        def get(n):
            if self.hex_io:
                return bytes.fromhex(proc.stdout.read(2 * n).decode())
            return proc.stdout.read(n)

        def put(data):
            proc.stdin.write(data.hex().encode() if self.hex_io else data)

        try:
            while True:
                line = proc.stdout.readline()
                if not line:
                    break
                op, a, n = line.split()
                a, n = int(a), int(n)
                if op == b'S':
                    daemon.send(A314d.MSG_DATA, self.stream_id, get(n))
                elif op == b'W':
                    assert a + n <= staging, 'write outside staging'
                    daemon.sram[address + a:address + a + n] = get(n)
                elif op == b'Q':
                    assert a + n <= staging, 'read outside staging'
                    part = bytes(daemon.sram[address + a:address + a + n])
                    if self.corrupt_slot and n == proto.SLOT.size:
                        at, new = self.corrupt_slot
                        part = part[:at] + new + part[at + len(new):]
                    put(part)
                elif op == b'F':
                    part = self.data[offset:offset + n]
                    offset += len(part)
                    proc.stdin.write(b'%d\n' % len(part))
                    put(part)
                elif op == b'R':
                    message = self.next_message()
                    assert message[0] == A314d.MSG_DATA, message
                    message = message[1]
                    if self.corrupt:
                        message = self.corrupt(message)
                    if message is None:
                        proc.stdin.write(b'-2\n')       # a timeout
                    else:
                        proc.stdin.write(b'%d\n' % len(message))
                        put(message)
                elif op == b'I':
                    if not self.inbox:
                        daemon.pump(0.001)
                    proc.stdin.write(b'1\n' if self.inbox else b'0\n')
                elif op == b'O':
                    records.append(parse(get(n)))
                elif op == b'X':
                    break
                proc.stdin.flush()
            _, err = proc.communicate(timeout=30)
        finally:
            if proc.poll() is None:
                proc.kill()
        assert proc.returncode == 0, (proc.returncode, err.decode())
        self.finished = True
        daemon.send(A314d.MSG_RESET, self.stream_id)
        return records

    def next_message(self):
        for _ in range(600):
            if self.inbox:
                return self.inbox.pop(0)
            self.daemon.pump(0.05)
        raise TimeoutError('the service said nothing')


def parse(record):
    tag, a, b, c, d, n = struct.unpack('>cIIIII', record[:21])
    return tag.decode(), a, b, c, record[21:21 + n]


class Picture:
    """Applies the records the way the datatype does."""

    def __init__(self, records):
        self.frames = []
        self.durations = []
        self.info = None
        for tag, a, b, c, data in records:
            if tag == 'I':
                values = struct.unpack('>12I', data)
                view = FakeAmiga(0, b'', None)
                view.params = type('P', (), {'flags': proto.P_LZ4,
                                             'max_raw_band': 16384})
                view.got_info(values)
                self.view = view
                self.info = view.info
            elif tag == 'P':
                self.view.palette[a * 3:(a + b) * 3] = data
            elif tag == 'B':
                self.view.apply(a >> 16, a & 0xffff, b >> 16, b & 0xffff, c,
                                proto.CODEC_RAW, data)
            elif tag == 'D':
                self.durations += struct.unpack(f'>{b}H', data)
            elif tag == 'F':
                self.frames.append(
                    (a, b, [bytes(p) for p in self.view.planes]))
            elif tag == 'E':
                self.error = a - (1 << 32) if a >= 1 << 31 else a
                self.from_pi = bool(b)
                self.abort_result = c
                self.text = data.decode('latin-1')

    def rgb(self, planes=None):
        return self.view.rgb(planes)


class CoreTest:
    """Run once per way of building the harness."""

    command = None
    hex_io = False

    @classmethod
    def start_daemon(cls):
        cls.log = tempfile.TemporaryFile('w+')
        cls.daemon = FakeA314d(fsconf=os.path.join(cls.dir.name, 'none'),
                               log=cls.log)
        cls.stream = 1

    @classmethod
    def tearDownClass(cls):
        cls.daemon.close()
        cls.log.seek(0)
        text = cls.log.read()
        cls.log.close()
        cls.dir.cleanup()
        assert 'Traceback' not in text, text

    def run_c(self, data, version=45, rtg=1, depth=24, anim=0, path='-',
              staging=4096, prefs=(), corrupt=None, size=None,
              corrupt_slot=None):
        type(self).stream += 2
        args = [str(version), str(rtg), str(depth), str(anim), path,
                str(len(data) if size is None else size), *prefs]
        harness = Harness(self.command, self.stream, data, args, corrupt,
                          self.hex_io, corrupt_slot)
        return Picture(harness.serve(self.daemon, staging, 1024))

    def check(self, picture, source, tolerance=0.0):
        self.assertEqual(picture.error, 0, picture.text)
        difference = np.abs(picture.rgb().astype(int)
                            - np.asarray(source).astype(int))
        self.assertLessEqual(float(difference.mean()), tolerance)

    def test_planar(self):
        source = images.blocks()
        data = images.encode(source, 'PNG')
        for staging in (1024, 4096, 14336):
            p = self.run_c(data, version=40, rtg=0, depth=8, staging=staging)
            self.check(p, source)
            self.assertEqual(p.info['path'], proto.PATH_PLANAR)

    def test_truecolour_paths(self):
        source = images.gradient()
        data = images.encode(source, 'PNG')
        for prefs, path, tolerance in (
                ([], proto.PATH_RGB565, 4),
                (['quality=full'], proto.PATH_RGB24, 0),
                (['path=argb'], proto.PATH_ARGB, 0)):
            p = self.run_c(data, prefs=prefs)
            self.check(p, source, tolerance)
            self.assertEqual(p.info['path'], path)

    @unittest.skipIf(lz4block is None, 'python lz4 is not installed')
    def test_lz4_is_decoded(self):
        source = images.blocks(320, 100)
        data = images.encode(source, 'PNG')
        before = self.daemon.bytes_moved
        self.check(self.run_c(data, prefs=['lz4=no', 'path=rgb24']), source)
        middle = self.daemon.bytes_moved
        self.check(self.run_c(data, prefs=['path=rgb24']), source)
        self.assertLess(self.daemon.bytes_moved - middle,
                        (middle - before) // 3)

    def test_locked_palette(self):
        data = images.encode(images.gradient(), 'PNG')
        p = self.run_c(data, version=40, rtg=0, depth=3,
                       prefs=['lockcolors=8'])
        self.assertEqual(p.error, 0)
        self.assertEqual(p.info['ncolors'], 8)
        self.assertEqual(bytes(p.view.palette[-3:]), b'\xff\xff\xff')

    def test_ham(self):
        source = images.gradient(48, 20)
        data = images.encode(source, 'PNG')
        for ham, tolerance in (('6', 16), ('8', 7)):
            p = self.run_c(data, rtg=0, depth=8, prefs=['ham=' + ham])
            self.check(p, source, tolerance)
            self.assertTrue(p.info['flags'] & proto.I_HAM)

    def test_unknown_size(self):
        source = images.noise()
        data = images.encode(source, 'PNG')
        self.check(self.run_c(data, size=0, prefs=['quality=full']), source)

    def test_file_that_is_a_multiple_of_the_half(self):
        data = images.encode(images.noise(), 'PNG')
        data += bytes(-len(data) % 512)
        for size in (len(data), 0):
            p = self.run_c(data, staging=1024, size=size,
                           prefs=['quality=full'])
            self.check(p, images.noise())

    def test_path_falls_back_to_upload(self):
        source = images.blocks()
        p = self.run_c(images.encode(source, 'PNG'), path='Work:x.png',
                       prefs=['quality=full'])
        self.check(p, source)
        self.assertFalse(p.from_pi)

    def test_animation(self):
        data, frames, durations = images.animation('GIF')
        p = self.run_c(data, anim=1, staging=2048)
        self.assertEqual(p.error, 0, p.text)
        self.assertEqual(p.durations, durations)
        self.assertEqual(len(p.frames), len(frames) + 1)
        for index, ms, planes in p.frames:
            self.assertEqual(ms, durations[index])
            np.testing.assert_array_equal(p.rgb(planes),
                                          np.asarray(frames[index]))

    def test_error_from_the_pi(self):
        p = self.run_c(b'garbage')
        self.assertEqual(p.error, proto.ERR_UNSUPPORTED)
        self.assertIn('not a JPEG', p.text)
        self.assertEqual(p.abort_result, 0)

    def test_timeout_is_not_followed_by_abort(self):
        p = self.run_c(images.encode(images.noise(), 'PNG'),
                       corrupt=lambda m: None if m[0] == proto.INFO else m)
        self.assertEqual(p.error, -2)
        self.assertNotEqual(p.abort_result, 0)

    def hostile(self, kind, offset, replacement):
        def corrupt(message):
            if message[0] != kind:
                return message
            return (message[:offset] + replacement
                    + message[offset + len(replacement):])
        return self.run_c(images.encode(images.gradient(), 'PNG'),
                          corrupt=corrupt, prefs=['polled=no'])

    def test_hostile_slots_are_refused(self):
        """The same for what a polled band claims about itself."""
        wide = struct.pack('>H', 0xffff)
        cases = [(0, wide), (2, wide), (4, wide), (6, wide),    # x, y, w, h
                 (8, wide),                                     # length
                 (8, struct.pack('>H', 0)),
                 (10, b'\x07'), (11, b'\x01'), (12, b'\x01'),   # kind...
                 (15, b'\x00')]                                 # seq
        for offset, replacement in cases:
            with self.subTest(offset=offset, replacement=replacement):
                p = self.run_c(images.encode(images.gradient(), 'PNG'),
                               corrupt_slot=(offset, replacement))
                self.assertEqual(p.error, -3)
                self.assertEqual(p.abort_result, 0)

    @unittest.skipIf(lz4block is None, 'python lz4 is not installed')
    def test_linked_blocks(self):
        """More pixel bytes than the history window holds, in every mix of
        polled and linked."""
        source = images.gradient(420, 300)
        data = images.encode(source, 'PNG')
        moved = {}
        for prefs in ([], ['linked=no'], ['polled=no'],
                      ['polled=no', 'linked=no'], ['lz4=no']):
            before = self.daemon.bytes_moved
            p = self.run_c(data, prefs=prefs + ['quality=full'])
            self.check(p, source)
            moved[' '.join(prefs)] = self.daemon.bytes_moved - before
        self.assertLess(moved[''], moved['lz4=no'] * 0.9, moved)
        self.assertLess(moved['polled=no'], moved['lz4=no'] * 0.9, moved)
        # Dithered to a palette: only the rows above make it compressible.
        before = self.daemon.bytes_moved
        plain = self.run_c(data, rtg=0, depth=8, version=40,
                           prefs=['linked=no'])
        middle = self.daemon.bytes_moved
        packed = self.run_c(data, rtg=0, depth=8, version=40)
        self.assertEqual(packed.error, 0, packed.text)
        np.testing.assert_array_equal(packed.rgb(), plain.rgb())
        self.assertLess(self.daemon.bytes_moved - middle,
                        (middle - before) * 0.9)

    def test_both_ways_of_handing_over_bands(self):
        source = images.gradient()
        data = images.encode(source, 'PNG')
        for prefs in ([], ['polled=no']):
            p = self.run_c(data, prefs=prefs + ['quality=full'])
            self.check(p, source)

    def test_hostile_messages_are_refused(self):
        """Nothing the Pi says may take the Amiga outside its buffers."""
        big = struct.pack('>I', 0x7fffffff)
        wide = struct.pack('>H', 0xffff)
        cases = [
            (proto.INFO, 12, big),                      # width
            (proto.INFO, 16, struct.pack('>I', 0)),     # height
            (proto.INFO, 20, b'\x09'),                  # path
            (proto.INFO, 24, wide),                     # ncolors
            (proto.INFO, 28, big),                      # row_bytes
            (proto.BAND, 4, big),                       # staging offset
            (proto.BAND, 8, big),                       # length
            (proto.BAND, 12, wide),                     # x
            (proto.BAND, 14, wide),                     # y
            (proto.BAND, 16, wide),                     # w
            (proto.BAND, 18, wide),                     # h
            (proto.BAND, 20, b'\x07'),                  # kind
            (proto.BAND, 21, b'\x01'),                  # plane
            (proto.BAND, 22, b'\x01'),                  # raw claimed LZ4
        ]
        for kind, offset, replacement in cases:
            with self.subTest(kind=kind, offset=offset):
                p = self.hostile(kind, offset, replacement)
                self.assertEqual(p.error, -3)
                self.assertEqual(p.abort_result, 0)

    def test_truncated_message(self):
        p = self.run_c(images.encode(images.noise(), 'PNG'),
                       corrupt=lambda m: m[:6] if m[0] == proto.INFO else m)
        self.assertEqual(p.error, -3)


@unittest.skipUnless(shutil.which('gcc'), 'no host compiler')
class HostCoreTest(CoreTest, unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory()
        cls.command = build_host(cls.dir.name)
        cls.start_daemon()


@unittest.skipUnless(os.environ.get('A314PIC_M68K') and shutil.which('vamos'),
                     'set A314PIC_M68K to a harness built by vbcc')
class M68kCoreTest(CoreTest, unittest.TestCase):
    """The same code as a big-endian 68k program."""

    hex_io = True

    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory()
        binary = os.path.abspath(os.environ['A314PIC_M68K'])
        shutil.copy(binary, os.path.join(cls.dir.name, 'harness'))
        cls.command = ['vamos', '-q', '-C', '68040', '-s', '64',
                       os.path.join(cls.dir.name, 'harness')]
        cls.start_daemon()


if __name__ == '__main__':
    unittest.main()

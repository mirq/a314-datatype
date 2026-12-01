"""Plays the Amiga's side of the a314pic protocol against fake_a314d."""

import struct

import numpy as np

from fake_a314d import A314d, proto

try:
    import lz4.block as lz4block
except ImportError:
    lz4block = None


def next_seq(seq):
    return 1 if seq == 255 else seq + 1


class FakeAmiga:
    polled_on = False

    def __init__(self, stream_id, data, params, staging=4096, address=1024,
                 path=None, lazy=False, frames=(), abort_after=None,
                 polled=False):
        self.stream_id = stream_id
        self.data = data
        self.params = params
        # Like the Amiga, only with room for the control bytes.
        polled = polled and staging >= proto.MIN_STAGING + proto.CONTROL_SIZE
        self.offer_polled = polled
        if polled:
            staging -= proto.CONTROL_SIZE
        self.staging = staging
        self.address = address
        self.half = (staging // 2) & ~3
        self.slot = 0
        self.expect = [0, 0]
        self.acked = [0, 0]
        self.pack = bytearray()         # a rectangle arriving in parts
        self.history = bytearray()      # pixel bytes linked blocks reach
        self.part_bands = 0
        self.linked_blocks = 0
        self.path = path                # (amiga path, size) for OPEN_PATH
        self.lazy = lazy                # acknowledge only when idle
        self.wanted = list(frames)      # (index, base) to fetch
        self.abort_after = abort_after  # bands before sending ABORT
        self.finished = False
        self.error = None
        self.hello_ack = None
        self.info = None
        self.palette = bytearray()
        self.durations = []
        self.planes = []
        self.coverage = []
        self.frames = []                # (index, duration, planes)
        self.current = None
        self.pending = []               # bands not acknowledged yet
        self.owned = []                 # staging ranges the Amiga is reading
        self.used_path = False
        self.band_count = 0
        self.lz4_bands = 0
        self.offset = 0
        self.outstanding = {}           # chunk seq -> half
        self.free = [0, self.half]
        self.seq = 0
        self.sent_last = False
        self.aborting = False

    # -- Plumbing -----------------------------------------------------------

    def start(self, daemon):
        self.daemon = daemon
        daemon.send(A314d.MSG_CONNECT, self.stream_id, b'a314pic')

    def send(self, msg_type, body=b'', flags=0, seq=0):
        self.daemon.send(A314d.MSG_DATA, self.stream_id,
                         proto.pack(msg_type, body, flags, seq))

    def poke(self, offset, data):
        assert offset + len(data) <= self.staging
        start = self.address + offset
        self.daemon.sram[start:start + len(data)] = data

    def check_write(self, address, length):
        for start, end in self.owned:
            assert address + length <= start or address >= end, \
                'the Pi wrote over a half the Amiga had not released'
        if not self.polled_on or self.finished:
            return
        control = self.address + self.staging
        assert address + length <= control or \
            address >= control + proto.CONTROL_SIZE, \
            'the Pi wrote to the control bytes'
        for slot in range(2):
            start = self.address + slot * self.half
            if address + length <= start or address >= start + self.half:
                continue
            assert self.daemon.sram[start + self.half - 1] == \
                self.acked[slot], 'the Pi wrote over a band not yet taken'

    def seq_byte(self, slot):
        return self.daemon.sram[self.address + (slot + 1) * self.half - 1]

    def expect_bands(self, first):
        """Before the request that bands answer, as session.c does."""
        self.pack = bytearray()
        self.history = bytearray()
        if self.polled_on:
            self.acked = [self.seq_byte(0), self.seq_byte(1)]
            self.expect = [next_seq(v) for v in self.acked]
            if first:
                self.slot = 0

    def wrote(self):
        if self.polled_on and self.info is not None and not self.lazy:
            self.take_slots()

    def take_slots(self):
        """Takes every band that has arrived, in order."""
        while not self.finished and not self.aborting:
            slot = self.slot
            seq = self.seq_byte(slot)
            if seq != self.expect[slot]:
                return
            end = self.address + (slot + 1) * self.half
            trailer = self.daemon.sram[end - proto.SLOT.size:end]
            x, y, w, h, length, kind, plane, codec, seq2 = \
                proto.SLOT.unpack(trailer)
            assert seq2 == seq and length <= self.half - proto.SLOT.size
            start = end - proto.SLOT.size - length
            data = bytes(self.daemon.sram[start:end - proto.SLOT.size])
            self.band_count += 1
            if self.abort_after is not None and \
                    self.band_count >= self.abort_after:
                self.aborting = True
                self.send(proto.ABORT, seq=77)
                return
            self.daemon.sram[self.address + self.staging + slot] = seq
            self.acked[slot] = seq
            self.expect[slot] = next_seq(seq)
            self.slot = slot ^ 1
            if kind == proto.BAND_END:
                assert length == 0
                self.done()
                return
            assert length > 0
            self.take(kind, x, y, w, h, plane, codec, data)

    def finish(self):
        self.finished = True
        self.owned = []
        self.daemon.send(A314d.MSG_EOS, self.stream_id)

    # -- Protocol -----------------------------------------------------------

    def receive(self, msg_type, payload):
        if msg_type == A314d.MSG_CONNECT_RESPONSE:
            assert payload == b'\0'
            if self.offer_polled:
                control = self.address + self.staging
                self.daemon.sram[control:control + proto.CONTROL_SIZE] = \
                    bytes(proto.CONTROL_SIZE)
            self.send(proto.HELLO, proto.HELLO_BODY.pack(
                proto.VERSION, self.address, self.staging,
                proto.HELLO_POLLED if self.offer_polled else 0))
        elif msg_type == A314d.MSG_DATA:
            kind, flags, seq = proto.HDR.unpack_from(payload)
            self.message(kind, flags, seq, payload[proto.HDR.size:])
        elif msg_type in (A314d.MSG_RESET, A314d.MSG_EOS):
            if not self.finished:
                self.error = (None, 'stream closed')
                self.finished = True

    def message(self, kind, flags, seq, body):
        if kind == proto.HELLO_ACK:
            self.hello_ack = proto.HELLO_ACK_BODY.unpack(body)
            self.polled_on = self.offer_polled and bool(
                self.hello_ack[1] & proto.CAP_POLLED)
            if self.path:
                name = self.path[0].encode('latin-1')
                self.poke(0, name)
                self.send(proto.OPEN_PATH, proto.OPEN_PATH_BODY.pack(
                    0, len(name), self.path[1]), seq=999)
            else:
                self.upload()
        elif kind == proto.CHUNK_ACK:
            if seq == 999:
                self.used_path = True
                self.decode()
                return
            self.free.append(self.outstanding.pop(seq))
            self.upload()
            if self.sent_last and not self.outstanding:
                self.decode()
        elif kind == proto.INFO:
            self.got_info(proto.INFO_BODY.unpack(body))
        elif kind == proto.BAND:
            assert not self.polled_on, 'a BAND message in a polled session'
            band = proto.BAND_BODY.unpack(body)
            offset, length = band[0], band[1]
            assert offset in (0, self.half) and length <= self.half
            self.owned.append((self.address + offset,
                               self.address + offset + self.half))
            self.pending.append((seq, band))
            self.band_count += 1
            if self.abort_after is not None and \
                    self.band_count >= self.abort_after:
                if not self.aborting:
                    self.aborting = True
                    self.send(proto.ABORT, seq=77)
            elif not self.lazy:
                self.take_band()
        elif kind == proto.FRAME:
            index, duration = proto.FRAME_BODY.unpack(body)
            self.current = (index, duration)
        elif kind == proto.DONE:
            assert not self.polled_on, 'DONE in a polled session'
            assert not self.pending, 'DONE before all bands were taken'
            self.done()
        elif kind == proto.ERROR:
            code = proto.ERROR_BODY.unpack_from(body)[0]
            if flags & proto.F_RECOVERABLE:
                self.path = None
                self.upload()
                return
            self.error = (code, body[4:].decode('latin-1'))
            self.finish()
        else:
            raise AssertionError(f'unexpected message {kind}')

    def idle(self):
        if self.polled_on:
            if self.info is not None:
                self.take_slots()
        elif self.pending and not self.aborting:
            self.take_band()

    def upload(self):
        while self.free and not self.sent_last:
            offset = self.free.pop(0)
            chunk = self.data[self.offset:self.offset + self.half]
            last = self.offset + len(chunk) >= len(self.data)
            self.seq += 1
            self.outstanding[self.seq] = offset
            self.poke(offset, chunk)
            self.send(proto.FILE_CHUNK, proto.FILE_CHUNK_BODY.pack(
                offset, len(chunk), self.offset, len(self.data)),
                proto.F_LAST if last else 0, self.seq)
            self.offset += len(chunk)
            self.sent_last = last

    def decode(self):
        block = self.params.pack()
        self.poke(0, block)
        self.expect_bands(True)
        self.send(proto.DECODE, proto.DECODE_BODY.pack(0, len(block)))

    def got_info(self, fields):
        names = ('original_width', 'original_height', 'width', 'height',
                 'path', 'depth', 'flags', 'ncolors', 'transparent',
                 'row_bytes', 'nframes', 'total_ms')
        self.info = dict(zip(names, fields))
        self.palette = bytearray(self.info['ncolors'] * 3)
        self.nplanes = (self.info['depth']
                        if self.info['path'] == proto.PATH_PLANAR else 1)
        size = self.info['row_bytes'] * self.info['height']
        self.planes = [bytearray(size) for _ in range(self.nplanes)]
        self.coverage = [np.zeros(size, dtype=np.uint8)
                         for _ in range(self.nplanes)]

    def take_band(self):
        seq, band = self.pending.pop(0)
        offset, length, x, y, w, h, kind, plane, codec = band
        start = self.address + offset
        data = bytes(self.daemon.sram[start:start + length])
        self.take(kind, x, y, w, h, plane, codec, data)
        self.owned.pop(0)
        self.send(proto.BAND_ACK, seq=seq)

    def take(self, kind, x, y, w, h, plane, codec, data):
        linked = bool(self.params.flags & proto.P_LINKED)
        if kind == proto.BAND_PART:
            assert linked, 'a rectangle in parts without P_LINKED'
            self.pack += data
            self.part_bands += 1
            assert len(self.pack) < self.params.max_raw_band
            return
        assert not self.pack or kind == proto.BAND_PIXELS
        if self.pack:
            data = bytes(self.pack) + data
            self.pack = bytearray()
            assert len(data) <= self.params.max_raw_band
        length = len(data)
        if kind == proto.BAND_PALETTE:
            assert length == w * 3
            self.palette[x * 3:(x + w) * 3] = data
        elif kind == proto.BAND_DURATIONS:
            assert x == len(self.durations) and length == w * 2
            self.durations += struct.unpack(f'>{w}H', data)
        else:
            assert kind == proto.BAND_PIXELS
            self.apply(x, y, w, h, plane, codec, data)

    def apply(self, x, y, w, h, plane, codec, data):
        info = self.info
        row_bytes = info['row_bytes']
        if info['path'] == proto.PATH_PLANAR:
            assert x % 16 == 0 and w % 16 == 0
            left, n = x // 8, w // 8
        else:
            bpp = row_bytes // info['width']
            left, n = x * bpp, w * bpp
        assert left + n <= row_bytes and y + h <= info['height']
        linked = bool(self.params.flags & proto.P_LINKED)
        if codec == proto.CODEC_LZ4:
            assert self.params.flags & proto.P_LZ4
            assert n * h <= self.params.max_raw_band
            data = lz4block.decompress(data, uncompressed_size=n * h)
            self.lz4_bands += 1
        elif codec == proto.CODEC_LZ4_LINKED:
            assert linked and n * h <= self.params.max_raw_band
            options = {'dict': bytes(self.history)} if self.history else {}
            data = lz4block.decompress(data, uncompressed_size=n * h,
                                       **options)
            self.linked_blocks += 1
        else:
            assert codec == proto.CODEC_RAW
        assert len(data) == n * h
        if linked:
            self.history += data
            del self.history[:-proto.HISTORY]
        for row in range(h):
            at = (y + row) * row_bytes + left
            self.planes[plane][at:at + n] = data[row * n:(row + 1) * n]
            self.coverage[plane][at:at + n] += 1

    def done(self):
        animated = bool(self.params.flags & proto.P_ANIM)
        if animated:
            if self.current is not None:
                self.frames.append((*self.current,
                                    [bytes(p) for p in self.planes]))
                self.current = None
            if self.wanted:
                index, base = self.wanted.pop(0)
                if base == proto.NO_FRAME:
                    for p in self.planes:
                        p[:] = bytes(len(p))
                self.expect_bands(False)
                self.send(proto.GET_FRAME,
                          proto.GET_FRAME_BODY.pack(index, base), seq=5)
                return
        else:
            for cover in self.coverage:
                assert np.all(cover == 1), 'pixels missing or sent twice'
        self.finish()

    # -- Looking at the result ----------------------------------------------

    def indices(self, planes=None):
        """Colour indices (or HAM values) as a height x width array."""
        info = self.info
        planes = planes or self.planes
        if info['path'] == proto.PATH_CHUNKY:
            return np.frombuffer(bytes(planes[0]), np.uint8).reshape(
                info['height'], info['width'])
        out = np.zeros((info['height'], info['row_bytes'] * 8), np.uint8)
        for n, plane in enumerate(planes):
            bits = np.unpackbits(np.frombuffer(bytes(plane), np.uint8))
            out |= bits.reshape(out.shape) << n
        return out[:, :info['width']]

    def rgb(self, planes=None):
        info = self.info
        shape = (info['height'], info['width'])
        path = info['path']
        raw = np.frombuffer(bytes((planes or self.planes)[0]), np.uint8)
        if path == proto.PATH_RGB24:
            return raw.reshape(*shape, 3)
        if path == proto.PATH_ARGB:
            return raw.reshape(*shape, 4)[:, :, 1:]
        if path == proto.PATH_RGB565:
            v = np.frombuffer(bytes(self.planes[0]), '>u2').reshape(shape)
            r, g, b = v >> 11, (v >> 5) & 63, v & 31
            return np.stack([(r << 3) | (r >> 2), (g << 2) | (g >> 4),
                             (b << 3) | (b >> 2)], -1).astype(np.uint8)
        palette = np.frombuffer(bytes(self.palette), np.uint8).reshape(-1, 3)
        values = self.indices(planes)
        if info['flags'] & proto.I_HAM:
            return decode_ham(values, palette, info['depth'])
        return palette[values]


def decode_ham(values, palette, depth):
    """What the display hardware shows."""
    height, width = values.shape
    out = np.zeros((height, width, 3), np.uint8)
    for y in range(height):
        held = [int(c) for c in palette[0]]
        for x in range(width):
            v = int(values[y, x])
            if depth == 6:
                control, level = v >> 4, v & 15
                wide = level * 17
            else:
                control, level = v & 3, v >> 2
                wide = level << 2
            if control == 0:
                held = [int(c) for c in palette[level]]
            else:
                channel = {1: 2, 2: 0, 3: 1}[control]
                if depth == 8:
                    wide |= held[channel] & 3
                held[channel] = wide
            out[y, x] = held
    return out

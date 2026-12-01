#!/usr/bin/env python3
"""The a314pic service: decodes images for a314pic.datatype on the Amiga.

One single-threaded event loop talks to a314d; decoding runs in worker
processes. Nothing here blocks on a reply from a314d: memory requests are
answered in order, so each one queues a callback.
"""

import collections
import hashlib
import logging
import multiprocessing
import os
import select
import socket
import struct
import sys
import time
from concurrent.futures import ProcessPoolExecutor
from concurrent.futures.process import BrokenProcessPool

HERE = os.path.dirname(os.path.abspath(__file__))
# Installed, a314d.py is next to this file; in the repository it is not.
sys.path.append(os.path.join(HERE, '..', 'a314'))

from a314d import A314d                         # noqa: E402

import a314pic_bands                            # noqa: E402
import a314pic_paths                            # noqa: E402
import a314pic_protocol as proto                # noqa: E402
import a314pic_render                           # noqa: E402

logger = logging.getLogger('a314pic')

MAX_FILE_SIZE = 64 * 1024 * 1024
WORKERS = 2
IDLE_TIMEOUT = float(os.environ.get('A314PIC_IDLE_TIMEOUT', 60))
# Staging buffers are a few KB on TF; this only guards against nonsense.
MAX_STAGING = 60 * 1024
MAX_RAW_BAND = 64 * 1024
CACHE_BYTES = 64 * 1024 * 1024
MESSAGE_HEADER = struct.Struct('=IIB')          # a314d client protocol

# READY: an animation waiting for the next GET_FRAME.
HELLO_WAIT, LOADING, DECODING, SENDING, READY, FINISHED = range(6)


def result_size(result):
    return (len(result.pixels) + len(result.palette)
            + sum(f.nbytes for f in result.frames))


class Cache:
    """Finished pictures, so that opening one again costs only the transfer."""

    def __init__(self, limit=CACHE_BYTES):
        self.limit = limit
        self.size = 0
        self.items = collections.OrderedDict()

    def get(self, key):
        result = self.items.get(key)
        if result is not None:
            self.items.move_to_end(key)
        return result

    def put(self, key, result):
        size = result_size(result)
        if size > self.limit // 2 or key in self.items:
            return
        self.items[key] = result
        self.size += size
        while self.size > self.limit:
            _, old = self.items.popitem(last=False)
            self.size -= result_size(old)


class Session:
    def __init__(self, service, stream_id):
        self.service = service
        self.stream_id = stream_id
        self.state = HELLO_WAIT
        self.address = 0
        self.staging_size = 0
        self.half = 0
        self.file = bytearray()
        self.next_offset = 0        # file offset the next chunk must have
        self.file_complete = False
        self.free = []              # staging halves the Pi may write to
        self.in_flight = {}         # BAND seq -> staging half
        self.pending_writes = 0
        self.bands = None
        self.band_seq = 0
        self.aborting = None        # seq of the ABORT being answered
        self.future = None
        self.result = None          # kept for animations
        self.raw_limit = 0
        self.linked = False         # LZ4 blocks that reach back, in parts
        self.cache_key = None
        # Polled bands (protocol.h, struct A314PicSlot).
        self.polled = False
        self.next_slot = 0
        self.slot_seq = [0, 0]      # last sequence number written
        self.slot_busy = [False, False]
        self.polling = False        # a look at the acknowledgements is out
        self.misses = 0             # looks in a row that freed nothing
        self.last_activity = time.monotonic()

    @property
    def alive(self):
        return self.service.sessions.get(self.stream_id) is self

    def send(self, msg):
        self.service.drv.send_data(self.stream_id, msg)

    def fail(self, code, text, seq=0):
        logger.info('Stream %d failed: %s', self.stream_id, text)
        self.state = FINISHED
        self.file = bytearray()
        self.bands = None
        self.result = None
        self.send(proto.error(code, text, seq=seq))

    def check_range(self, offset, length):
        if length < 1 or offset + length > self.staging_size:
            raise a314pic_render.RenderError(
                proto.ERR_PROTOCOL, 'range outside the staging buffer')

    # -- Messages from the Amiga -------------------------------------------

    def handle(self, msg):
        self.last_activity = time.monotonic()
        try:
            if len(msg) < proto.HDR.size:
                raise a314pic_render.RenderError(proto.ERR_PROTOCOL,
                                                 'short message')
            msg_type, flags, seq = proto.HDR.unpack_from(msg)
            body = msg[proto.HDR.size:]
            if msg_type == proto.ABORT:
                self.abort(seq)
            elif self.state == FINISHED:
                pass
            elif msg_type == proto.HELLO and self.state == HELLO_WAIT:
                self.hello(seq, *proto.HELLO_BODY.unpack(body))
            elif msg_type == proto.FILE_CHUNK and self.state == LOADING:
                self.file_chunk(flags, seq,
                                *proto.FILE_CHUNK_BODY.unpack(body))
            elif msg_type == proto.OPEN_PATH and self.state == LOADING:
                self.open_path(seq, *proto.OPEN_PATH_BODY.unpack(body))
            elif msg_type == proto.DECODE and self.state == LOADING:
                self.decode(*proto.DECODE_BODY.unpack(body))
            elif msg_type == proto.BAND_ACK and self.state == SENDING:
                self.band_ack(seq)
            elif msg_type == proto.GET_FRAME and (
                    self.state == READY or self.all_taken()):
                self.get_frame(seq, *proto.GET_FRAME_BODY.unpack(body))
            else:
                raise a314pic_render.RenderError(
                    proto.ERR_PROTOCOL,
                    f'unexpected message type {msg_type}')
        except a314pic_render.RenderError as e:
            self.fail(e.code, e.text)
        except struct.error:
            self.fail(proto.ERR_PROTOCOL, 'message of the wrong size')

    def hello(self, seq, version, address, size, caps):
        if version != proto.VERSION:
            raise a314pic_render.RenderError(
                proto.ERR_PROTOCOL, f'protocol version {version} unsupported')
        if not proto.MIN_STAGING <= size <= MAX_STAGING:
            raise a314pic_render.RenderError(
                proto.ERR_PROTOCOL, f'staging size {size} unsupported')
        self.address = address
        self.staging_size = size
        self.half = (size // 2) & ~3
        self.polled = bool(caps & proto.HELLO_POLLED)
        self.state = LOADING
        self.send(proto.pack(
            proto.HELLO_ACK,
            proto.HELLO_ACK_BODY.pack(
                proto.VERSION,
                self.service.caps | (proto.CAP_POLLED if self.polled else 0),
                MAX_FILE_SIZE),
            seq=seq))

    def file_chunk(self, flags, seq, offset, length, file_offset, total):
        last = flags & proto.F_LAST
        if self.file_complete or file_offset != self.next_offset:
            raise a314pic_render.RenderError(proto.ERR_PROTOCOL,
                                             'file chunk out of order')
        if max(total, file_offset + length) > MAX_FILE_SIZE:
            raise a314pic_render.RenderError(proto.ERR_TOO_LARGE,
                                             'file too large')
        self.next_offset += length
        self.file_complete = bool(last)
        ack = proto.pack(proto.CHUNK_ACK, seq=seq)
        if length == 0 and last:
            # Queued like a read, so that it stays behind earlier chunks.
            self.service.read_mem(self.address, 0,
                                  lambda _: self.chunk_read(b'', ack))
            return
        self.check_range(offset, length)
        self.service.read_mem(self.address + offset, length,
                              lambda data: self.chunk_read(data, ack))

    def chunk_read(self, data, ack):
        if self.alive and self.state == LOADING:
            self.file += data
            self.send(ack)

    def open_path(self, seq, offset, length, file_size):
        self.check_range(offset, length)
        if self.next_offset:
            raise a314pic_render.RenderError(proto.ERR_PROTOCOL,
                                             'path after file data')

        def path_read(data):
            if not self.alive or self.state != LOADING:
                return
            name = data.decode('latin-1')
            content = self.service.read_file(name, file_size)
            if content is None:
                self.send(proto.error(proto.ERR_NOT_FOUND,
                                      'not readable on the Pi',
                                      proto.F_RECOVERABLE, seq))
                return
            self.file = bytearray(content)
            self.next_offset = len(content)
            self.file_complete = True
            self.send(proto.pack(proto.CHUNK_ACK, seq=seq))

        self.service.read_mem(self.address + offset, length, path_read)

    def decode(self, offset, length):
        self.check_range(offset, length)

        def params_read(data):
            if not self.alive or self.state != DECODING:
                return
            if not self.file_complete or not self.file:
                self.fail(proto.ERR_CORRUPT, 'incomplete or empty file')
                return
            try:
                params = a314pic_render.Params.unpack(data)
            except a314pic_render.RenderError as e:
                self.fail(e.code, e.text)
                return
            content = bytes(self.file)
            self.file = bytearray()
            if params.flags & proto.P_LZ4:
                self.raw_limit = min(params.max_raw_band, MAX_RAW_BAND)
                self.linked = bool(params.flags & proto.P_LINKED)
            self.cache_key = (hashlib.sha1(content).digest(), bytes(data))
            result = self.service.cache.get(self.cache_key)
            if result is not None:
                self.rendered(result)
            else:
                self.future = self.service.submit(self, content, params)

        self.state = DECODING
        if self.polled:
            # Where the slots' numbers start; ahead of the parameters, whose
            # reply may send the first band at once.
            self.next_slot = 0
            self.slot_busy = [False, False]
            for slot in range(2):
                self.service.read_mem(
                    self.address + (slot + 1) * self.half - 1, 1,
                    lambda data, slot=slot: self.slot_seq.__setitem__(
                        slot, data[0]))
        self.service.read_mem(self.address + offset, length, params_read)

    def rendered(self, result):
        self.service.cache.put(self.cache_key, result)
        flags = ((proto.I_SCALED if result.scaled else 0)
                 | (proto.I_ANIMATED if result.nframes > 1 else 0)
                 | (proto.I_HAM if result.ham else 0))
        self.send(proto.pack(proto.INFO, proto.INFO_BODY.pack(
            result.original_width, result.original_height, result.width,
            result.height, result.path, result.depth, flags, result.ncolors,
            result.transparent, result.row_bytes, result.nframes,
            result.total_ms)))
        self.result = result if result.animated else None
        self.free = [0, self.half]
        self.start_sending(a314pic_bands.bands(
            result, self.band_limit, self.raw_limit, self.linked))

    def start_sending(self, bands):
        self.state = SENDING
        self.bands = bands
        self.pump()

    def get_frame(self, seq, index, base):
        count = len(self.result.frames)
        if index >= count or (base >= count and base != proto.NO_FRAME):
            raise a314pic_render.RenderError(proto.ERR_PROTOCOL,
                                             'no such frame')
        self.send(proto.pack(
            proto.FRAME,
            proto.FRAME_BODY.pack(index, self.result.durations[index]),
            seq=seq))
        self.start_sending(a314pic_bands.frame_bands(
            self.result, index, base, self.band_limit, self.raw_limit,
            self.linked))

    @property
    def band_limit(self):
        return self.half - proto.SLOT.size if self.polled else self.half

    def all_taken(self):
        """Polled, and the Amiga has taken the END band: it asks for more."""
        if not (self.polled and self.state == SENDING and self.bands is None
                and self.result):
            return False
        self.slot_busy = [False, False]
        self.state = READY
        return True

    def pump_polled(self):
        """Writes the next band into each slot the Amiga has emptied."""
        while self.bands is not None and not self.slot_busy[self.next_slot]:
            slot = self.next_slot
            band = next(self.bands, None)
            if band is None:
                self.bands = None
                band = a314pic_bands.Band(proto.BAND_END, 0, 0, 0, 0, 0, b'')
            seq = self.slot_seq[slot] % 255 + 1
            self.slot_seq[slot] = seq
            self.slot_busy[slot] = True
            self.next_slot = slot ^ 1
            data = band.data + proto.SLOT.pack(
                band.x, band.y, band.w, band.h, len(band.data), band.kind,
                band.plane, band.codec, seq)
            self.pending_writes += 1
            self.service.write_mem(
                self.address + (slot + 1) * self.half - len(data), data,
                self.slot_written)
        if any(self.slot_busy):
            self.poll()
        elif self.bands is None:
            self.state = READY if self.result else FINISHED

    def slot_written(self):
        self.pending_writes -= 1
        if self.alive and self.aborting is not None:
            self.finish_abort()

    def poll(self):
        if self.polling:
            return
        # An Amiga that is busy elsewhere is not asked a thousand times a
        # second.
        if self.misses > 2000:
            time.sleep(0.005)
        elif self.misses > 200:
            time.sleep(0.001)
        self.polling = True
        self.service.read_mem(self.address + self.staging_size, 2,
                              self.polled_acks)

    def polled_acks(self, acks):
        self.polling = False
        if not self.alive or self.state != SENDING:
            return
        freed = False
        for slot in range(2):
            if self.slot_busy[slot] and acks[slot] == self.slot_seq[slot]:
                self.slot_busy[slot] = False
                freed = True
        if freed:
            self.misses = 0
            self.last_activity = time.monotonic()
        else:
            self.misses += 1
        self.pump_polled()

    def pump(self):
        """Fills every free staging half with the next band."""
        if self.polled:
            self.pump_polled()
            return
        while self.free and self.bands is not None:
            band = next(self.bands, None)
            if band is None:
                self.bands = None
                break
            offset = self.free.pop(0)
            self.band_seq = (self.band_seq + 1) & 0xffff
            seq = self.band_seq
            self.in_flight[seq] = offset
            msg = proto.pack(proto.BAND, proto.BAND_BODY.pack(
                offset, len(band.data), band.x, band.y, band.w, band.h,
                band.kind, band.plane, band.codec), seq=seq)
            self.pending_writes += 1
            self.service.write_mem(
                self.address + offset, band.data,
                lambda msg=msg: self.band_written(msg))
        if self.bands is None and not self.in_flight:
            self.state = READY if self.result else FINISHED
            self.send(proto.pack(proto.DONE))

    def band_written(self, msg):
        self.pending_writes -= 1
        if not self.alive:
            return
        if self.aborting is not None:
            self.finish_abort()
        elif self.state == SENDING:
            self.send(msg)

    def band_ack(self, seq):
        offset = self.in_flight.pop(seq, None)
        if offset is None:
            raise a314pic_render.RenderError(proto.ERR_PROTOCOL,
                                             'unknown band acknowledged')
        self.free.append(offset)
        self.pump()

    def abort(self, seq):
        self.state = FINISHED
        self.bands = None
        self.file = bytearray()
        self.result = None
        self.aborting = seq
        self.finish_abort()

    def finish_abort(self):
        # Answered only when no write is queued any more: the Amiga frees the
        # staging buffer when it sees the answer.
        if self.pending_writes == 0:
            self.send(proto.error(proto.ERR_ABORTED, 'aborted',
                                  seq=self.aborting))
            self.aborting = None


class Service:
    def __init__(self, conf=None, workers=WORKERS):
        self.drv = A314d(proto.SERVICE)
        self.conf = (conf or os.environ.get('A314PIC_FSCONF')
                     or a314pic_paths.A314FS_CONF)
        self.workers = workers
        self.pool = None
        self.sessions = {}
        self.cache = Cache()
        self.mem_callbacks = collections.deque()
        self.completed = collections.deque()
        self.wake_r, self.wake_w = socket.socketpair()
        self.rbuf = bytearray()
        self.caps = proto.CAP_JPEG | proto.CAP_PNG | proto.CAP_GIF
        if a314pic_render.features.check('webp'):
            self.caps |= proto.CAP_WEBP

    # -- a314d memory access -----------------------------------------------

    def read_mem(self, address, length, callback):
        self.mem_callbacks.append((A314d.MSG_READ_MEM_RES, callback))
        self.drv.send_read_mem_req(address, length)

    def write_mem(self, address, data, callback):
        self.mem_callbacks.append((A314d.MSG_WRITE_MEM_RES, callback))
        self.drv.send_write_mem_req(address, data)

    def read_file(self, amiga_path, size):
        path = a314pic_paths.resolve(
            amiga_path, a314pic_paths.load_volumes(self.conf))
        if path is None or size > MAX_FILE_SIZE:
            return None
        try:
            with open(path, 'rb') as f:
                data = f.read(size + 1)
        except OSError:
            return None
        return data if len(data) == size else None

    # -- Workers ------------------------------------------------------------

    def submit(self, session, data, params):
        if self.pool is None:
            # Not fork: workers must not inherit the connection to a314d.
            self.pool = ProcessPoolExecutor(
                self.workers,
                mp_context=multiprocessing.get_context('forkserver'))
        try:
            future = self.pool.submit(a314pic_render.render, data, params)
        except BrokenProcessPool:
            self.pool = None
            return self.submit(session, data, params)

        def done(f):
            self.completed.append((session, f))
            self.wake_w.send(b'\0')

        future.add_done_callback(done)
        return future

    def collect_results(self):
        while self.completed:
            session, future = self.completed.popleft()
            if future.cancelled():
                continue
            error = future.exception()
            if isinstance(error, BrokenProcessPool):
                # A worker was killed, most likely for using too much memory.
                self.pool = None
            if not session.alive or session.state != DECODING:
                continue
            if error is None:
                session.rendered(future.result())
            elif isinstance(error, a314pic_render.RenderError):
                session.fail(error.code, error.text)
            elif isinstance(error, BrokenProcessPool):
                session.fail(proto.ERR_NO_MEMORY, 'the decoder was killed')
            else:
                logger.error('Decoding failed', exc_info=error)
                session.fail(proto.ERR_INTERNAL, 'decoder error')

    # -- Messages from a314d ------------------------------------------------

    def drop(self, stream_id):
        session = self.sessions.pop(stream_id, None)
        if session and session.future:
            session.future.cancel()

    def dispatch(self, stream_id, msg_type, payload):
        if msg_type in (A314d.MSG_READ_MEM_RES, A314d.MSG_WRITE_MEM_RES):
            expected, callback = self.mem_callbacks.popleft()
            if expected != msg_type:
                raise RuntimeError('Memory replies out of order')
            if msg_type == A314d.MSG_READ_MEM_RES:
                callback(payload)
            else:
                callback()
        elif msg_type == A314d.MSG_CONNECT:
            if payload == proto.SERVICE.encode():
                self.sessions[stream_id] = Session(self, stream_id)
                self.drv.send_connect_response(stream_id, 0)
            else:
                self.drv.send_connect_response(stream_id, 3)
        elif stream_id in self.sessions:
            if msg_type == A314d.MSG_DATA:
                self.sessions[stream_id].handle(payload)
            elif msg_type == A314d.MSG_EOS:
                self.drv.send_eos(stream_id)
                self.drop(stream_id)
            elif msg_type == A314d.MSG_RESET:
                self.drop(stream_id)

    def receive(self):
        try:
            data = self.drv.drv.recv(65536)
        except ConnectionResetError:
            return False
        if not data:
            return False
        self.rbuf += data
        while len(self.rbuf) >= MESSAGE_HEADER.size:
            length, stream_id, msg_type = MESSAGE_HEADER.unpack_from(self.rbuf)
            end = MESSAGE_HEADER.size + length
            if len(self.rbuf) < end:
                break
            payload = bytes(self.rbuf[MESSAGE_HEADER.size:end])
            del self.rbuf[:end]
            self.dispatch(stream_id, msg_type, payload)
        return True

    def expire_sessions(self):
        limit = time.monotonic() - IDLE_TIMEOUT
        for stream_id, session in list(self.sessions.items()):
            # An animation may sit paused for as long as it likes.
            if (session.state not in (DECODING, READY)
                    and session.last_activity < limit):
                logger.warning('Stream %d timed out', stream_id)
                self.drv.send_reset(stream_id)
                self.drop(stream_id)

    def run(self):
        logger.info('a314pic service is running')
        try:
            while True:
                ready, _, _ = select.select(
                    [self.drv, self.wake_r], [], [], 5.0)
                if self.wake_r in ready:
                    self.wake_r.recv(4096)
                    self.collect_results()
                if self.drv in ready and not self.receive():
                    logger.info('a314d closed the connection')
                    break
                self.expire_sessions()
        finally:
            if self.pool:
                self.pool.shutdown(wait=False, cancel_futures=True)
            self.drv.close()


def main():
    logging.basicConfig(format='%(levelname)s, %(name)s: %(message)s',
                        level=logging.INFO)
    Service().run()


if __name__ == '__main__':
    main()

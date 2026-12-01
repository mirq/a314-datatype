"""Cuts a rendered picture into pieces that fit half the staging buffer."""

from typing import NamedTuple

import numpy as np

import a314pic_protocol as proto
from a314pic_render import chunky_to_planar

try:
    import lz4.block as lz4block
except ImportError:                     # compression is optional
    lz4block = None

# A compressed band is only sent if it is this much smaller.
LZ4_WORTHWHILE = 0.85
# Linked blocks: any gain counts, the bands are filled to the brim anyway.
LINKED_WORTHWHILE = 0.97
# Level 3 gets within a tenth of level 9 at a quarter of the time.
LINKED_LEVEL = 3
# Changed rows closer than this are sent as one rectangle.
DELTA_MERGE_ROWS = 4


class Band(NamedTuple):
    kind: int
    x: int
    y: int
    w: int
    h: int
    plane: int
    data: bytes
    codec: int = proto.CODEC_RAW


class Plane:
    """Rows of pixels in one plane; the only plane unless planar."""

    def __init__(self, data, row_bytes, step_bytes, step_pixels):
        self.data = memoryview(data)
        self.row_bytes = row_bytes
        self.step_bytes = step_bytes        # smallest horizontal step
        self.step_pixels = step_pixels

    def width_bytes(self, w):
        return w // self.step_pixels * self.step_bytes

    def extract(self, x, y, w, h):
        start = x // self.step_pixels * self.step_bytes
        n = self.width_bytes(w)
        if start == 0 and n == self.row_bytes:
            return bytes(self.data[y * n:(y + h) * n])
        return b''.join(
            self.data[row * self.row_bytes + start:
                      row * self.row_bytes + start + n]
            for row in range(y, y + h))

    def split(self, x, y, w, h, limit):
        """Rectangles covering this one, each at most limit bytes."""
        n = self.width_bytes(w)
        if n <= limit:
            rows = limit // n
            for top in range(y, y + h, rows):
                yield x, top, w, min(rows, y + h - top)
        else:
            seg = limit // self.step_bytes * self.step_pixels
            for row in range(y, y + h):
                for left in range(x, x + w, seg):
                    yield left, row, min(seg, x + w - left), 1


def linked_bands(plane, number, rect, limit, raw_limit, history):
    """Rectangles of up to raw_limit bytes, each an LZ4 block that may copy
    from the pixel bytes before it (history, kept here), cut into bands."""
    for big in plane.split(*rect, raw_limit):
        raw = plane.extract(*big)
        options = {'dict': bytes(history)} if history else {}
        data = lz4block.compress(raw, mode='high_compression',
                                 compression=LINKED_LEVEL, store_size=False,
                                 **options)
        codec = proto.CODEC_LZ4_LINKED
        if len(data) > len(raw) * LINKED_WORTHWHILE:
            data, codec = raw, proto.CODEC_RAW
        history += raw
        del history[:-proto.HISTORY]
        for start in range(0, len(data), limit):
            last = start + limit >= len(data)
            yield Band(proto.BAND_PIXELS if last else proto.BAND_PART, *big,
                       number, data[start:start + limit], codec)


def pixel_bands(plane, number, rect, limit, raw_limit, history=None):
    """raw_limit above 0 allows LZ4, with that much after decompression.
    With a history (a bytearray, empty at first), as linked blocks."""
    if history is not None and lz4block is not None and raw_limit > 0:
        yield from linked_bands(plane, number, rect, limit, raw_limit,
                                history)
        return
    if lz4block is None or raw_limit <= 0:
        for r in plane.split(*rect, limit):
            yield Band(proto.BAND_PIXELS, *r, number, plane.extract(*r))
        return
    for big in plane.split(*rect, max(limit, raw_limit)):
        raw = plane.extract(*big)
        packed = lz4block.compress(raw, mode='high_compression',
                                   store_size=False)
        if len(packed) <= limit and len(packed) <= len(raw) * LZ4_WORTHWHILE:
            yield Band(proto.BAND_PIXELS, *big, number, packed,
                       proto.CODEC_LZ4)
        else:
            for r in plane.split(*big, limit):
                yield Band(proto.BAND_PIXELS, *r, number, plane.extract(*r))


def palette_bands(result, limit):
    per_band = limit // 3
    for first in range(0, result.ncolors, per_band):
        count = min(per_band, result.ncolors - first)
        yield Band(proto.BAND_PALETTE, first, 0, count, 1, 0,
                   result.palette[first * 3:(first + count) * 3])


def duration_bands(durations, limit):
    per_band = limit // 2
    for first in range(0, len(durations), per_band):
        part = durations[first:first + per_band]
        yield Band(proto.BAND_DURATIONS, first, 0, len(part), 1, 0,
                   np.array(part, dtype='>u2').tobytes())


def _planes(result, pixels):
    if result.path == proto.PATH_PLANAR:
        size = result.row_bytes * result.height
        view = memoryview(pixels)
        return [Plane(view[n * size:(n + 1) * size], result.row_bytes, 2, 16)
                for n in range(result.depth)]
    step = result.row_bytes // result.width
    return [Plane(pixels, result.row_bytes, step, 1)]


def bands(result, limit, raw_limit=0, linked=False):
    """The Bands of a still picture, or what precedes an animation."""
    history = bytearray() if linked else None
    yield from palette_bands(result, limit)
    if result.animated:
        yield from duration_bands(result.durations, limit)
        return
    full_width = (result.row_bytes * 8 if result.path == proto.PATH_PLANAR
                  else result.width)
    for number, plane in enumerate(_planes(result, result.pixels)):
        yield from pixel_bands(plane, number,
                               (0, 0, full_width, result.height),
                               limit, raw_limit, history)


def changed_rects(difference):
    """Rectangles (x, y, w, h), x and w in steps of 16, covering every True
    element of a height x width array."""
    rows = np.flatnonzero(difference.any(axis=1))
    if not len(rows):
        return []
    breaks = np.flatnonzero(np.diff(rows) > DELTA_MERGE_ROWS) + 1
    rects = []
    for run in np.split(rows, breaks):
        top, bottom = int(run[0]), int(run[-1]) + 1
        columns = np.flatnonzero(difference[top:bottom].any(axis=0))
        left = int(columns[0]) & ~15
        right = (int(columns[-1]) | 15) + 1
        rects.append((left, top, right - left, bottom - top))
    return rects


def frame_bands(result, index, base, limit, raw_limit=0, linked=False):
    """The Bands that turn frame base (NO_FRAME: nothing) into frame index."""
    history = bytearray() if linked else None
    frame = result.frames[index]
    planes = _planes(result, chunky_to_planar(frame, result.depth))
    full = (0, 0, result.row_bytes * 8, result.height)
    if base == proto.NO_FRAME:
        for number, plane in enumerate(planes):
            yield from pixel_bands(plane, number, full, limit, raw_limit,
                                   history)
        return
    difference = frame ^ result.frames[base]
    for number, plane in enumerate(planes):
        changed = (difference >> number) & 1
        for rect in changed_rects(changed.astype(bool)):
            yield from pixel_bands(plane, number, rect, limit, raw_limit,
                                   history)

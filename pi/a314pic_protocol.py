"""Wire protocol of the a314pic service. Mirrors ../amiga/protocol.h."""

import struct

SERVICE = 'a314pic'
VERSION = 1

MIN_STAGING = 1024
MAX_MESSAGE = 252

HELLO = 1
HELLO_ACK = 2
FILE_CHUNK = 3
CHUNK_ACK = 4
OPEN_PATH = 5
DECODE = 6
INFO = 7
BAND = 8
BAND_ACK = 9
DONE = 10
ERROR = 11
ABORT = 12
GET_FRAME = 13
FRAME = 14

F_LAST = 1
F_RECOVERABLE = 2

CAP_JPEG = 1
CAP_PNG = 2
CAP_GIF = 4
CAP_WEBP = 8
CAP_POLLED = 0x100

HELLO_POLLED = 1
CONTROL_SIZE = 8

PATH_AUTO = 0
PATH_PLANAR = 1
PATH_CHUNKY = 2
PATH_RGB565 = 3
PATH_RGB24 = 4
PATH_ARGB = 5

DITHER_NONE = 0
DITHER_ORDERED = 1
DITHER_FS = 2

PALETTE_FREE = 0
PALETTE_LOCKED = 1

P_V43 = 0x0001
P_RTG = 0x0002
P_FULL_QUALITY = 0x0004
P_KEEP_TRANSP = 0x0008
P_ALPHA = 0x0010
P_ANIM = 0x0020
P_HAM = 0x0040
P_LZ4 = 0x0080
P_LINKED = 0x0100

NO_TRANSPARENT = 0xffff

I_SCALED = 1
I_ANIMATED = 2
I_HAM = 4

BAND_PALETTE = 1
BAND_PIXELS = 2
BAND_DURATIONS = 3
BAND_END = 4
BAND_PART = 5

CODEC_RAW = 0
CODEC_LZ4 = 1
CODEC_LZ4_LINKED = 2
HISTORY = 65536

NO_FRAME = 0xffffffff
MAX_FRAMES = 2000

ERR_PROTOCOL = 1
ERR_UNSUPPORTED = 2
ERR_CORRUPT = 3
ERR_NO_MEMORY = 4
ERR_TOO_LARGE = 5
ERR_NOT_FOUND = 6
ERR_INTERNAL = 7
ERR_ABORTED = 8

# All big-endian. Every message starts with the header.
HDR = struct.Struct('>BBH')                 # type, flags, seq
HELLO_BODY = struct.Struct('>IIII')         # version, address, size, caps
HELLO_ACK_BODY = struct.Struct('>III')      # version, caps, max_file_size
FILE_CHUNK_BODY = struct.Struct('>IIII')    # offset, length, file_off, total
OPEN_PATH_BODY = struct.Struct('>III')      # offset, length, file_size
DECODE_BODY = struct.Struct('>II')          # offset, length
# max_width, max_height, max_planar_bytes, max_deep_bytes, path, depth,
# dither, palette_mode, flags, ncolors, background, screen_depth,
# max_raw_band
PARAMS = struct.Struct('>IIIIBBBBHHIB3xI')
# original_width, original_height, width, height, path, depth, flags,
# ncolors, transparent, row_bytes, nframes, total_ms
INFO_BODY = struct.Struct('>IIIIBBBxHHIII')
# offset, length, x, y, w, h, kind, plane, codec
BAND_BODY = struct.Struct('>IIHHHHBBBx')
# x, y, w, h, length, kind, plane, codec, seq: the end of a polled slot
SLOT = struct.Struct('>HHHHHBBB2xB')
ERROR_BODY = struct.Struct('>I')            # code, followed by the text
GET_FRAME_BODY = struct.Struct('>II')       # index, base
FRAME_BODY = struct.Struct('>II')           # index, duration_ms


def pack(msg_type, body=b'', flags=0, seq=0):
    return HDR.pack(msg_type, flags, seq) + body


def error(code, text, flags=0, seq=0):
    room = MAX_MESSAGE - HDR.size - ERROR_BODY.size
    return pack(ERROR,
                ERROR_BODY.pack(code) + text.encode('latin-1', 'replace')[:room],
                flags, seq)

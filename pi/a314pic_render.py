"""Decodes an image file and renders it into the layout the Amiga asked for.

render() is the only entry point. It is CPU bound and touches no I/O, so the
service runs it in a worker process.
"""

import io
import math
from dataclasses import dataclass

import numpy as np
from PIL import Image, ImageOps, features

import a314pic_protocol as proto

# What a Pi Zero 2 W (512 MB, two workers) can hold decoded.
MAX_DECODED_PIXELS = 40 * 1000 * 1000
# A JPEG may be bigger, as long as it can be decoded at a reduced scale.
MAX_JPEG_PIXELS = 200 * 1000 * 1000
MAX_DIMENSION = 32767

FORMATS = ('JPEG', 'PNG', 'GIF', 'WEBP')

EXIF_ORIENTATION = 0x0112
TRANSPOSED_ORIENTATIONS = (5, 6, 7, 8)

BAYER4 = (np.array([[0, 8, 2, 10],
                    [12, 4, 14, 6],
                    [3, 11, 1, 9],
                    [15, 7, 13, 5]], dtype=np.float32) + 0.5) / 16.0 - 0.5


class RenderError(Exception):
    """Carries a protocol error code. Picklable across processes."""

    def __init__(self, code, text):
        super().__init__(code, text)
        self.code = code
        self.text = text


@dataclass
class Params:
    max_width: int = 0
    max_height: int = 0
    max_planar_bytes: int = 0
    max_deep_bytes: int = 0
    path: int = proto.PATH_AUTO
    depth: int = 8
    dither: int = proto.DITHER_FS
    palette_mode: int = proto.PALETTE_FREE
    flags: int = 0
    background: int = 0
    screen_depth: int = 8
    max_raw_band: int = 0
    locked: bytes = b''     # R, G, B per colour

    @classmethod
    def unpack(cls, data):
        if len(data) < proto.PARAMS.size:
            raise RenderError(proto.ERR_PROTOCOL, 'parameter block too short')
        (max_w, max_h, max_planar, max_deep, path, depth, dither,
         palette_mode, flags, ncolors, background, screen_depth,
         max_raw_band) = proto.PARAMS.unpack_from(data)
        locked = b''
        if palette_mode == proto.PALETTE_LOCKED:
            locked = bytes(data[proto.PARAMS.size:][:ncolors * 3])
            if not 1 <= ncolors <= 256 or len(locked) != ncolors * 3:
                raise RenderError(proto.ERR_PROTOCOL, 'bad locked palette')
        if (path > proto.PATH_ARGB or not 1 <= depth <= 8
                or dither > proto.DITHER_FS
                or palette_mode > proto.PALETTE_LOCKED):
            raise RenderError(proto.ERR_PROTOCOL, 'bad decode parameters')
        return cls(max_w, max_h, max_planar, max_deep, path, depth, dither,
                   palette_mode, flags, background, screen_depth, max_raw_band,
                   locked)

    def pack(self):
        return proto.PARAMS.pack(
            self.max_width, self.max_height, self.max_planar_bytes,
            self.max_deep_bytes, self.path, self.depth, self.dither,
            self.palette_mode, self.flags, len(self.locked) // 3,
            self.background, self.screen_depth,
            self.max_raw_band) + self.locked


@dataclass
class Result:
    original_width: int
    original_height: int
    width: int
    height: int
    path: int
    depth: int
    row_bytes: int
    pixels: bytes           # planar: the planes one after another
    palette: bytes = b''    # R, G, B per colour
    transparent: int = proto.NO_TRANSPARENT
    nframes: int = 1
    ham: bool = False
    # Animations only. pixels is then empty, and frames holds one array of
    # colour indices per frame.
    durations: tuple = ()
    frames: tuple = ()

    @property
    def animated(self):
        return bool(self.frames)

    @property
    def total_ms(self):
        return sum(self.durations)

    @property
    def ncolors(self):
        return len(self.palette) // 3

    @property
    def planes(self):
        return self.depth if self.path == proto.PATH_PLANAR else 1

    @property
    def scaled(self):
        return (self.width, self.height) != (self.original_width,
                                             self.original_height)


def planar_row_bytes(width):
    return ((width + 15) // 16) * 2


def stored_bytes(path, width, height, depth):
    """Memory the picture takes on the Amiga."""
    if path == proto.PATH_PLANAR:
        return planar_row_bytes(width) * height * depth
    per_pixel = {proto.PATH_CHUNKY: 1, proto.PATH_ARGB: 4}.get(path, 3)
    return width * height * per_pixel


def fit_size(width, height, path, params):
    """The true size, or the largest same-aspect size within the limits."""
    max_w = min(params.max_width or MAX_DIMENSION, MAX_DIMENSION)
    max_h = min(params.max_height or MAX_DIMENSION, MAX_DIMENSION)
    budget = (params.max_planar_bytes if path == proto.PATH_PLANAR
              else params.max_deep_bytes)

    def size_at(scale):
        return (max(1, int(width * scale + 1e-6)),
                max(1, int(height * scale + 1e-6)))

    def fits(w, h):
        return (w <= max_w and h <= max_h and
                (not budget
                 or stored_bytes(path, w, h, params.depth) <= budget))

    if fits(width, height):
        return width, height

    scale = min(1.0, max_w / width, max_h / height)
    if budget:
        need = stored_bytes(path, width, height, params.depth)
        scale = min(scale, math.sqrt(budget / need))
    # Row padding and the one pixel minimum can leave it slightly too big.
    for _ in range(200):
        w, h = size_at(scale)
        if fits(w, h):
            return w, h
        if (w, h) == (1, 1):
            break
        scale *= 0.98
    raise RenderError(proto.ERR_TOO_LARGE, 'cannot fit in the memory limit')


def choose_path(params, indexed, transparency, partial_alpha):
    v43 = params.flags & proto.P_V43
    if not v43:
        return proto.PATH_PLANAR
    if params.path != proto.PATH_AUTO:
        return params.path
    if not params.flags & proto.P_RTG:
        return proto.PATH_PLANAR
    if params.screen_depth <= 8:
        return proto.PATH_CHUNKY
    use_alpha = transparency and params.flags & proto.P_ALPHA
    if use_alpha and (partial_alpha or not indexed):
        return proto.PATH_ARGB
    if indexed and not partial_alpha:
        return proto.PATH_CHUNKY
    if params.flags & proto.P_FULL_QUALITY:
        return proto.PATH_RGB24
    return proto.PATH_RGB565


# --- Decoding ---------------------------------------------------------------

def _open(data):
    # Pillow's own bomb check would reject JPEGs that draft() can reduce.
    Image.MAX_IMAGE_PIXELS = None
    try:
        return Image.open(io.BytesIO(data), formats=FORMATS)
    except Image.UnidentifiedImageError:
        raise RenderError(proto.ERR_UNSUPPORTED,
                          'not a JPEG, PNG, GIF or WebP image') from None


def _normalize(img):
    """To RGB, or RGBA if the image has any transparency."""
    if img.mode.startswith('I'):
        # Pillow would clip 16 bit grey rather than scale it.
        grey = np.asarray(img, dtype=np.int64) >> 8
        img = Image.fromarray(np.clip(grey, 0, 255).astype(np.uint8))
    has_alpha = 'A' in img.getbands() or 'transparency' in img.info
    img = img.convert('RGBA' if has_alpha else 'RGB')
    if has_alpha and img.getchannel('A').getextrema()[0] == 255:
        img = img.convert('RGB')
    return img


def decode(data, params):
    """Returns (RGB or RGBA image at output size, original size, path,
    indexed, nframes)."""
    img = _open(data)
    fmt = img.format
    nframes = getattr(img, 'n_frames', 1)
    indexed = img.mode in ('1', 'L', 'P')
    width, height = img.size
    if width < 1 or height < 1:
        raise RenderError(proto.ERR_CORRUPT, 'empty image')

    orientation = img.getexif().get(EXIF_ORIENTATION, 1)
    transposed = orientation in TRANSPOSED_ORIENTATIONS
    original = (height, width) if transposed else (width, height)

    limit = MAX_JPEG_PIXELS if fmt == 'JPEG' else MAX_DECODED_PIXELS
    if width * height > limit:
        raise RenderError(proto.ERR_TOO_LARGE,
                          f'{width}x{height} is too large to decode')

    if fmt == 'JPEG':
        # Known before decoding, so the decoder can reduce as it goes.
        path = choose_path(params, indexed, False, False)
        out_w, out_h = fit_size(*original, path, params)
        wanted = (out_h, out_w) if transposed else (out_w, out_h)
        if width * height > MAX_DECODED_PIXELS:
            while (wanted[0] * wanted[1] * 4 > MAX_DECODED_PIXELS
                   and min(wanted) > 1):
                wanted = (wanted[0] // 2 or 1, wanted[1] // 2 or 1)
        img.draft(None, wanted)
        if img.size[0] * img.size[1] > MAX_DECODED_PIXELS:
            raise RenderError(proto.ERR_TOO_LARGE,
                              f'{width}x{height} is too large to decode')

    img.load()
    if orientation != 1:
        img = ImageOps.exif_transpose(img)
    img = _normalize(img)

    partial = False
    if img.mode == 'RGBA':
        histogram = img.getchannel('A').histogram()
        partial = sum(histogram[1:255]) > 0
    if fmt != 'JPEG':
        path = choose_path(params, indexed, img.mode == 'RGBA', partial)
        out_w, out_h = fit_size(*original, path, params)

    # A large JPEG may have been drafted below the requested size.
    if img.size != (out_w, out_h):
        img = img.resize((out_w, out_h), Image.LANCZOS, reducing_gap=3.0)
    return img, original, path, indexed, nframes


def _composite(img, background):
    if img.mode != 'RGBA':
        return img
    rgb = ((background >> 16) & 255, (background >> 8) & 255, background & 255)
    base = Image.new('RGB', img.size, rgb)
    base.paste(img, mask=img.getchannel('A'))
    return base


# --- Palette ----------------------------------------------------------------

def _exact_palette(rgb, ncolors):
    """(indices, palette) if the image already has few enough colours."""
    counted = rgb.getcolors(ncolors)
    if counted is None:
        return None
    colors = np.array(sorted(c for _, c in counted), dtype=np.uint8)
    keys = _color_keys(colors)
    indices = np.searchsorted(keys, _color_keys(np.asarray(rgb)))
    return indices.astype(np.uint8), colors


def _color_keys(a):
    a = a.astype(np.uint32)
    return (a[..., 0] << 16) | (a[..., 1] << 8) | a[..., 2]


def _choose_palette(rgb, ncolors):
    """A palette of at most ncolors for an image that has more colours."""
    q = None
    if features.check('libimagequant'):
        q = rgb.quantize(colors=ncolors,
                         method=Image.Quantize.LIBIMAGEQUANT,
                         dither=Image.Dither.NONE)
        # Pillow's binding can give up on large smooth pictures and return
        # a single colour.
        if len(q.getcolors(256)) < max(2, ncolors // 2):
            q = None
    if q is None:
        q = rgb.quantize(colors=ncolors, method=Image.Quantize.MEDIANCUT,
                         dither=Image.Dither.NONE)
    used = max(c for _, c in q.getcolors(256)) + 1
    pal = np.array(q.getpalette()[:used * 3], dtype=np.uint8)
    return pal.reshape(-1, 3)


def _nearest_lut(palette):
    """Nearest palette index for every 5:5:5 colour."""
    levels = np.arange(32, dtype=np.int32) * 255 // 31
    grid = np.stack(np.meshgrid(levels, levels, levels, indexing='ij'),
                    axis=-1).reshape(-1, 3)
    pal = palette.astype(np.int32)
    lut = np.empty(len(grid), dtype=np.uint8)
    weights = np.array([2, 4, 3], dtype=np.int32)
    for start in range(0, len(grid), 4096):
        d = grid[start:start + 4096, None, :] - pal[None, :, :]
        lut[start:start + 4096] = np.argmin((d * d * weights).sum(-1), axis=1)
    return lut


# Rows dithered at a time; a multiple of the 4 rows of the pattern.
ORDERED_STRIP = 64


def _bayer(height, width):
    return np.tile(BAYER4, (height // 4 + 1, width // 4 + 1))[:height, :width]


def _map_to_palette(rgb, palette, dither):
    n = len(palette)
    if dither == proto.DITHER_ORDERED:
        # About the distance between neighbouring palette colours.
        spread = 255.0 / max(1.0, n ** (1.0 / 3.0))
        lut = _nearest_lut(palette)
        source = np.asarray(rgb)
        out = np.empty(source.shape[:2], dtype=np.uint8)
        # In strips: as floats the whole of a large picture takes twelve
        # times its size, more than a small Pi has.
        for top in range(0, rgb.height, ORDERED_STRIP):
            pixels = source[top:top + ORDERED_STRIP].astype(np.float32)
            noise = _bayer(len(pixels), rgb.width)[:, :, None] * spread
            c = np.clip(pixels + noise, 0, 255).astype(np.uint16) >> 3
            keys = (c[..., 0] << 10) | (c[..., 1] << 5) | c[..., 2]
            out[top:top + len(pixels)] = lut[keys]
        return out
    # Pillow wants 256 entries; repeats of colour 0 are folded back onto it.
    full = np.concatenate([palette, np.repeat(palette[:1], 256 - n, axis=0)])
    pal_img = Image.new('P', (1, 1))
    pal_img.putpalette(full.tobytes())
    mode = (Image.Dither.FLOYDSTEINBERG if dither == proto.DITHER_FS
            else Image.Dither.NONE)
    indices = np.array(rgb.quantize(palette=pal_img, dither=mode))
    indices[indices >= n] = 0
    return indices


def _indexed(img, params, path):
    """(indices, palette, transparent index)."""
    max_colors = 1 << params.depth

    if params.palette_mode == proto.PALETTE_LOCKED:
        palette = np.frombuffer(params.locked, dtype=np.uint8).reshape(-1, 3)
        palette = palette[:max_colors]
        rgb = _composite(img, params.background)
        return (_map_to_palette(rgb, palette, params.dither), palette,
                proto.NO_TRANSPARENT)

    mask = None
    if img.mode == 'RGBA' and params.flags & proto.P_KEEP_TRANSP:
        alpha = np.asarray(img.getchannel('A'))
        if np.all((alpha == 0) | (alpha == 255)):
            mask = alpha == 0
    if mask is None:
        rgb = _composite(img, params.background)
    else:
        # Give the invisible pixels a visible colour, so that they take no
        # palette entry of their own.
        arr = np.array(img.convert('RGB'))
        arr[mask] = arr[~mask][0] if (~mask).any() else 0
        rgb = Image.fromarray(arr)
        max_colors -= 1

    exact = _exact_palette(rgb, max_colors)
    if exact is not None:
        indices, palette = exact
    else:
        palette = _choose_palette(rgb, max(2, max_colors))[:max_colors]
        indices = _map_to_palette(rgb, palette, params.dither)

    transparent = proto.NO_TRANSPARENT
    if mask is not None:
        transparent = len(palette)
        indices = indices.copy()
        indices[mask] = transparent
        palette = np.concatenate(
            [palette, np.zeros((1, 3), dtype=np.uint8)])
    return indices, palette, transparent


# --- Packing ----------------------------------------------------------------

def chunky_to_planar(indices, depth):
    """The planes one after another, each row padded to 16 pixels."""
    height, width = indices.shape
    padded = np.zeros((height, planar_row_bytes(width) * 8), dtype=np.uint8)
    padded[:, :width] = indices
    return b''.join(
        np.packbits((padded >> plane) & 1, axis=1).tobytes()
        for plane in range(depth))


def pack_rgb565(rgb, dither):
    a = np.asarray(rgb, dtype=np.float32)
    if dither != proto.DITHER_NONE:
        # Ordered for both kinds: one step of the 5 or 6 bit channel.
        noise = _bayer(rgb.height, rgb.width)[:, :, None]
        a = a + noise * np.array([8.0, 4.0, 8.0], dtype=np.float32)
    # The Amiga expands by replicating the top bits, so round to that.
    levels = np.array([31.0, 63.0, 31.0], dtype=np.float32)
    q = np.clip(a * levels / 255.0 + 0.5, 0, levels).astype(np.uint16)
    return ((q[..., 0] << 11) | (q[..., 1] << 5)
            | q[..., 2]).astype('>u2').tobytes()


# --- HAM --------------------------------------------------------------------

HAM_BLUE, HAM_RED, HAM_GREEN = 1, 2, 3
# (channel, control code)
HAM_CHANNELS = ((0, HAM_RED), (1, HAM_GREEN), (2, HAM_BLUE))


def encode_ham(rgb, depth, dither):
    """(pixel values, base palette) for HAM6 (depth 6) or HAM8 (depth 8).

    Greedy, one column at a time for all rows at once: each pixel takes the
    base colour or the single channel change that gets closest.
    """
    data_bits = depth - 2
    ncolors = 1 << data_bits
    palette = _choose_palette(rgb, ncolors)
    if len(palette) < ncolors:
        palette = np.concatenate(
            [palette, np.zeros((ncolors - len(palette), 3), dtype=np.uint8)])
    if depth == 6:
        # The chip set has four bits per channel.
        palette = ((palette.astype(np.uint16) + 8) // 17 * 17).astype(np.uint8)

    target = np.array(rgb, dtype=np.float32)
    height, width = target.shape[:2]
    if dither != proto.DITHER_NONE:
        step = 17.0 if depth == 6 else 4.0
        target = np.clip(target + _bayer(height, width)[:, :, None] * step,
                         0, 255)
    target = target.astype(np.int32)

    lut = _nearest_lut(palette)
    pal = palette.astype(np.int32)
    weights = np.array([2, 4, 3], dtype=np.int32)
    held = np.repeat(pal[:1], height, axis=0)       # a line starts as colour 0
    values = np.zeros((height, width), dtype=np.uint8)
    rows = np.arange(height)
    colors = np.empty((4, height, 3), dtype=np.int32)
    codes = np.empty((4, height), dtype=np.int32)

    for x in range(width):
        want = target[:, x]
        c = want >> 3
        index = lut[(c[:, 0] << 10) | (c[:, 1] << 5) | c[:, 2]]
        colors[0] = pal[index]
        codes[0] = index                            # control code 0
        for n, (channel, control) in enumerate(HAM_CHANNELS, 1):
            colors[n] = held
            if depth == 6:
                level = (want[:, channel] + 8) // 17
                colors[n][:, channel] = level * 17
                codes[n] = (control << 4) | level
            else:
                # The two low bits stay as they were.
                low = held[:, channel] & 3
                level = np.clip((want[:, channel] - low + 2) >> 2, 0, 63)
                colors[n][:, channel] = (level << 2) | low
                codes[n] = (level << 2) | control
        if depth == 8:
            codes[0] = index.astype(np.int32) << 2
        diff = colors - want[None]
        best = np.argmin((diff * diff * weights).sum(-1), axis=0)
        held = colors[best, rows]
        values[:, x] = codes[best, rows]
    return values, palette


# --- Animation --------------------------------------------------------------

# One byte per pixel on the Pi, for all frames together.
MAX_ANIMATION_PIXELS = 48 * 1000 * 1000
DEFAULT_FRAME_MS = 100
PALETTE_SAMPLE_PIXELS = 256 * 1024


def _frame_duration(img):
    ms = int(img.info.get('duration') or 0)
    # As browsers do: very short delays mean "unspecified".
    if ms <= 10:
        ms = DEFAULT_FRAME_MS
    return min(ms, 0xffff)


def render_animation(data, params):
    img = _open(data)
    nframes = getattr(img, 'n_frames', 1)
    if nframes > proto.MAX_FRAMES:
        raise RenderError(proto.ERR_TOO_LARGE, f'{nframes} frames')
    width, height = img.size
    if width * height > MAX_DECODED_PIXELS:
        raise RenderError(proto.ERR_TOO_LARGE,
                          f'{width}x{height} is too large to decode')
    path = proto.PATH_PLANAR
    out_w, out_h = fit_size(width, height, path, params)
    if out_w * out_h * nframes > MAX_ANIMATION_PIXELS:
        scale = math.sqrt(MAX_ANIMATION_PIXELS / (width * height * nframes))
        out_w = min(out_w, max(1, int(width * scale)))
        out_h = min(out_h, max(1, int(height * scale)))
    # For an animation the deep budget covers the planes of all frames.
    budget = params.max_deep_bytes
    while budget and (stored_bytes(path, out_w, out_h, params.depth)
                      * nframes > budget):
        if (out_w, out_h) == (1, 1):
            raise RenderError(proto.ERR_TOO_LARGE,
                              'cannot fit in the memory limit')
        scale = min(0.98, math.sqrt(budget / (stored_bytes(
            path, out_w, out_h, params.depth) * nframes)))
        out_w = max(1, int(out_w * scale))
        out_h = max(1, int(out_h * scale))

    # First pass: sample the colours of every frame.
    durations = []
    samples = []
    colors = set()
    per_frame = max(256, PALETTE_SAMPLE_PIXELS // nframes)

    def frame_rgb(n):
        img.seek(n)
        img.load()
        frame = _composite(_normalize(img.copy()), params.background)
        if frame.size != (out_w, out_h):
            frame = frame.resize((out_w, out_h), Image.LANCZOS,
                                 reducing_gap=3.0)
        return frame

    locked = params.palette_mode == proto.PALETTE_LOCKED
    max_colors = 1 << params.depth
    for n in range(nframes):
        frame = frame_rgb(n)
        durations.append(_frame_duration(img))
        if locked:
            continue
        if colors is not None:
            counted = frame.getcolors(max_colors)
            if counted is None:
                colors = None
            else:
                colors.update(c for _, c in counted)
                if len(colors) > max_colors:
                    colors = None
        flat = np.asarray(frame).reshape(-1, 3)
        step = max(1, len(flat) // per_frame) | 1
        samples.append(flat[::step])

    if locked:
        palette = np.frombuffer(params.locked, dtype=np.uint8).reshape(-1, 3)
        palette = palette[:max_colors]
    elif colors is not None:
        palette = np.array(sorted(colors), dtype=np.uint8)
    else:
        mosaic = np.concatenate(samples)[None, :, :]
        palette = _choose_palette(Image.fromarray(mosaic), max_colors)

    # Second pass. Ordered dithering: error diffusion would make still areas
    # shimmer, and every frame would differ everywhere.
    dither = params.dither
    if dither == proto.DITHER_FS:
        dither = proto.DITHER_ORDERED
    exact = not locked and colors is not None
    keys = _color_keys(palette) if exact else None
    frames = []
    for n in range(nframes):
        frame = frame_rgb(n)
        if exact:
            indices = np.searchsorted(keys, _color_keys(np.asarray(frame)))
            indices = indices.astype(np.uint8)
        else:
            indices = _map_to_palette(frame, palette, dither)
        frames.append(np.asarray(indices, dtype=np.uint8))

    depth = max(1, (len(palette) - 1).bit_length())
    return Result(width, height, out_w, out_h, path, depth,
                  planar_row_bytes(out_w), b'', palette=palette.tobytes(),
                  nframes=nframes, durations=tuple(durations),
                  frames=tuple(frames))


def _render_still(data, params):
    img, original, path, _, nframes = decode(data, params)
    width, height = img.size

    def result(depth, row_bytes, pixels, **extra):
        return Result(original[0], original[1], width, height, path,
                      depth, row_bytes, pixels, nframes=nframes, **extra)

    if path == proto.PATH_PLANAR and params.flags & proto.P_HAM \
            and params.depth in (6, 8):
        rgb = _composite(img, params.background)
        values, palette = encode_ham(rgb, params.depth, params.dither)
        return result(params.depth, planar_row_bytes(width),
                      chunky_to_planar(values, params.depth),
                      palette=palette.tobytes(), ham=True)

    if path in (proto.PATH_PLANAR, proto.PATH_CHUNKY):
        indices, palette, transparent = _indexed(img, params, path)
        extra = dict(palette=palette.tobytes(), transparent=transparent)
        if path == proto.PATH_CHUNKY:
            return result(8, width, indices.tobytes(), **extra)
        # No more planes than the colours need: less to send.
        depth = max(1, (len(palette) - 1).bit_length())
        return result(depth, planar_row_bytes(width),
                      chunky_to_planar(indices, depth), **extra)

    if path == proto.PATH_ARGB:
        a = np.asarray(img.convert('RGBA'))
        return result(32, width * 4, a[..., [3, 0, 1, 2]].tobytes())

    rgb = _composite(img, params.background)
    if path == proto.PATH_RGB24:
        return result(24, width * 3, rgb.tobytes())
    return result(16, width * 2, pack_rgb565(rgb, params.dither))


def render(data, params):
    try:
        if params.flags & proto.P_ANIM:
            return render_animation(data, params)
        return _render_still(data, params)
    except RenderError:
        raise
    except MemoryError:
        raise RenderError(proto.ERR_NO_MEMORY,
                          'the Pi ran out of memory') from None
    except (OSError, SyntaxError, ValueError, EOFError) as e:
        # What Pillow raises for damaged files.
        raise RenderError(proto.ERR_CORRUPT, f'cannot decode: {e}') from None

"""Test pictures, made on the fly."""

import io

import numpy as np
from PIL import Image


def encode(img, fmt, **options):
    out = io.BytesIO()
    img.save(out, fmt, **options)
    return out.getvalue()


def gradient(width=97, height=61):
    """Smooth truecolour, with an odd width."""
    y, x = np.mgrid[0:height, 0:width]
    rgb = np.stack([x * 255 // max(1, width - 1),
                    y * 255 // max(1, height - 1),
                    (x + y) * 255 // max(1, width + height - 2)], -1)
    return Image.fromarray(rgb.astype(np.uint8))


def blocks(width=70, height=45, ncolors=12, seed=3):
    """Few flat colours."""
    rng = np.random.default_rng(seed)
    colors = rng.integers(0, 256, (ncolors, 3), dtype=np.uint8)
    y, x = np.mgrid[0:height, 0:width]
    return Image.fromarray(colors[(x // 7 + y // 5) % ncolors])


def noise(width=64, height=48, seed=5):
    rng = np.random.default_rng(seed)
    return Image.fromarray(
        rng.integers(0, 256, (height, width, 3), dtype=np.uint8))


def holes(width=40, height=30):
    """RGBA with a fully transparent square."""
    img = blocks(width, height, 5).convert('RGBA')
    img.paste((0, 0, 0, 0), (10, 5, 20, 15))
    return img


def animation_frames(count=6, width=80, height=50):
    """A square moving over a flat background."""
    frames = []
    for n in range(count):
        a = np.full((height, width, 3), (20, 40, 60), np.uint8)
        a[10:20, 5 + n * 9:15 + n * 9] = (250, 200, 0)
        a[40:44, 60:70] = (0, 200, 90)
        frames.append(Image.fromarray(a))
    return frames


def animation(fmt='GIF', **options):
    frames = animation_frames()
    durations = [40, 80, 40, 120, 40, 200]
    extra = {'lossless': True} if fmt == 'WEBP' else {}
    extra.update(options)
    return encode(frames[0], fmt, save_all=True, append_images=frames[1:],
                  duration=durations, loop=0, **extra), frames, durations

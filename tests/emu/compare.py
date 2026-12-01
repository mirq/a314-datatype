#!/usr/bin/env python3
"""Compares what dttest dumped from the datatype objects with the sources.

usage: compare.py testdir outdir

testdir holds the files dttest was given, outdir its .raw dumps and its text
output as dt.txt.
"""

import os
import re
import struct
import sys

import numpy as np
from PIL import Image, ImageSequence


def load_raw(path):
    with open(path, 'rb') as f:
        data = f.read()
    width, height, depth, row, ncolors = struct.unpack_from('>5I', data)
    palette = np.frombuffer(data, np.uint8, ncolors * 3, 20).reshape(-1, 3)
    planes = data[20 + ncolors * 3:]
    assert len(planes) == row * height * depth, path
    values = np.zeros((height, row * 8), np.uint8)
    for n in range(depth):
        part = np.frombuffer(planes, np.uint8, row * height, n * row * height)
        values |= np.unpackbits(part).reshape(values.shape) << n
    values = values[:, :width]
    assert values.max() < ncolors, f'{path}: colour out of range'
    return palette[values]


def frames_of(path):
    img = Image.open(path)
    frames, durations = [], []
    for frame in ImageSequence.Iterator(img):
        frames.append(np.asarray(frame.convert('RGB')).copy())
        durations.append(frame.info.get('duration') or 100)
    return frames, durations


def difference(a, b):
    return float(np.mean(np.abs(a.astype(int) - b.astype(int))))


def main():
    tests, out = sys.argv[1:]
    with open(os.path.join(out, 'dt.txt')) as f:
        text = f.read()
    names = dict((int(n), name) for n, name in
                 re.findall(r'^(\d+) (\S+)$', text, re.M))
    failures = 0

    def report(label, value, limit):
        nonlocal failures
        ok = value <= limit
        failures += not ok
        print(f'{"ok  " if ok else "FAIL"} {label}: mean difference '
              f'{value:.2f} (limit {limit})')

    for n, name in sorted(names.items()):
        source_path = os.path.join(tests, name)
        still = os.path.join(out, f'{n}.raw')
        ticks = sorted(int(m.group(1)) for m in
                       (re.match(rf'{n}\.(\d+)\.raw$', f)
                        for f in os.listdir(out)) if m)
        if os.path.exists(still):
            got = load_raw(still)
            img = Image.open(source_path)
            if img.mode == 'RGBA' or 'transparency' in img.info:
                rgba = np.asarray(img.convert('RGBA'))
                seen = rgba[:, :, 3] == 255
                report(f'{name} (opaque pixels)',
                       difference(got[seen], rgba[:, :, :3][seen]), 0)
                continue
            img = img.convert('RGB')
            if img.size != (got.shape[1], got.shape[0]):
                img = img.resize((got.shape[1], got.shape[0]), Image.LANCZOS)
            # Exact for few colours; dithered to 256 otherwise.
            exact = img.getcolors(256) is not None and 'jpg' not in name
            report(f'{name} {got.shape[1]}x{got.shape[0]}',
                   difference(got, np.asarray(img)), 0 if exact else 6)
        elif ticks:
            frames, durations = frames_of(source_path)
            fps = int(re.search(r'(\d+) ticks at (\d+) fps',
                                text.split(f'{n} {name}')[1]).group(2))
            expected = []
            elapsed = 0
            for i, ms in enumerate(durations):
                elapsed += ms
                while len(expected) < round(elapsed * fps / 1000):
                    expected.append(i)
            assert len(ticks) == len(expected), (name, len(ticks), expected)
            worst = max(difference(
                load_raw(os.path.join(out, f'{n}.{t}.raw')),
                frames[expected[t]]) for t in ticks)
            report(f'{name}, {len(ticks)} ticks showing {len(frames)} frames '
                   '(worst)', worst, 0)
        else:
            print(f'--   {name}: no picture (see dt.txt)')
    sys.exit(1 if failures else 0)


if __name__ == '__main__':
    main()

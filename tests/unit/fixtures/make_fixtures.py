#!/usr/bin/env python3
"""Writes the PNG fixtures test_image.c decodes. Standard library only (zlib); run from anywhere.

Each image's pixel values follow a formula that test_image.c repeats, so the test checks every
sample: 16-bit RGB, 2-bit gray, interlaced (Adam7) RGBA, a palette image (for `key:`), and gray
with a tRNS colour key."""
import os, struct, zlib

HERE = os.path.dirname(os.path.abspath(__file__))

def chunk(t, d):
    return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)

def pack_row(samples, depth):
    if depth == 16:
        return b''.join(struct.pack('>H', s) for s in samples)
    if depth == 8:
        return bytes(samples)
    out, acc, nb = bytearray(), 0, 0
    for s in samples:
        acc = (acc << depth) | s
        nb += depth
        if nb == 8:
            out.append(acc); acc = nb = 0
    if nb:
        out.append(acc << (8 - nb))
    return bytes(out)

def png(name, w, h, ctype, depth, pixel, interlace=0, extra=b''):
    """pixel(x, y) -> list of samples for the color type."""
    if interlace:
        passes = [(0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4), (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2)]
    else:
        passes = [(0, 0, 1, 1)]
    raw = bytearray()
    for x0, y0, dx, dy in passes:
        xs = list(range(x0, w, dx)); ys = list(range(y0, h, dy))
        if not xs or not ys:
            continue
        for y in ys:
            raw.append(0)  # filter: none
            raw += pack_row([s for x in xs for s in pixel(x, y)], depth)
    data = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, depth, ctype, 0, 0, interlace))
    data += extra + chunk(b'IDAT', zlib.compress(bytes(raw), 9)) + chunk(b'IEND', b'')
    open(os.path.join(HERE, name), 'wb').write(data)

png('rgb16.png', 4, 3, 2, 16, lambda x, y: [(x * 4000 + y * 700 + c * 13) & 0xffff for c in range(3)])
png('gray2.png', 5, 2, 0, 2, lambda x, y: [(x + y) % 4])
png('adam7.png', 9, 7, 6, 8, lambda x, y: [x * 25, y * 30, (x * y * 7) % 256, 200 + x], interlace=1)
palette = bytes([255, 255, 0, 200, 10, 20, 30, 40, 50])
png('palette.png', 4, 1, 3, 8, lambda x, y: [x % 3], extra=chunk(b'PLTE', palette))
png('graykey.png', 3, 1, 0, 8, lambda x, y: [x * 100], extra=chunk(b'tRNS', struct.pack('>H', 100)))

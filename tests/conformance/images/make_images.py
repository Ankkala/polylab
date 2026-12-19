#!/usr/bin/env python3
"""Writes the images filebake.plob bakes from (standard library only): a 16-bit RGB gradient and an
interlaced 8-bit gray pattern. Their bytes are pinned through the bake hashes in bakes.txt."""
import os, struct, zlib

HERE = os.path.dirname(os.path.abspath(__file__))

def chunk(t, d):
    return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)

def png(name, w, h, ctype, depth, pixel, interlace=0):
    passes = [(0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4), (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2)] if interlace else [(0, 0, 1, 1)]
    raw = bytearray()
    for x0, y0, dx, dy in passes:
        xs, ys = list(range(x0, w, dx)), list(range(y0, h, dy))
        if not xs or not ys:
            continue
        for y in ys:
            raw.append(0)
            for x in xs:
                for s in pixel(x, y):
                    raw += struct.pack('>H', s) if depth == 16 else bytes([s])
    data = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, depth, ctype, 0, 0, interlace))
    data += chunk(b'IDAT', zlib.compress(bytes(raw), 9)) + chunk(b'IEND', b'')
    open(os.path.join(HERE, name), 'wb').write(data)

png('colors16.png', 16, 16, 2, 16, lambda x, y: [x * 4369, y * 4369, ((x * 7 + y * 3) % 16) * 4369])
png('rough.png', 16, 16, 0, 8, lambda x, y: [((x // 4 + y // 4) % 2) * 160 + x * 5], interlace=1)

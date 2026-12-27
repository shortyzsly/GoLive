#!/usr/bin/env python3
"""Draw the home screen icon: a live dot sending out a signal."""
import math
import struct
import sys
import zlib

SIZE, BACK, DOT, WAVE = 512, (14, 18, 24), (255, 93, 85), (255, 181, 71)


def cover(distance):
    """How much of a pixel a shape fills, for smooth edges."""
    return max(0.0, min(1.0, 0.5 - distance))


rows = []
for y in range(SIZE):
    row = bytearray(b"\0")
    for x in range(SIZE):
        dx, dy = x + 0.5 - SIZE / 2, y + 0.5 - SIZE / 2
        r = math.hypot(dx, dy)
        color = BACK
        shapes = [(cover(r - 58), DOT)]
        for ring in (118, 178):
            # Arcs to the left and right, with round ends 50 degrees from level.
            angle = min(math.atan2(abs(dy), abs(dx)), math.radians(50))
            ex, ey = ring * math.cos(angle), ring * math.sin(angle)
            shapes.append((cover(math.hypot(abs(dx) - ex, abs(dy) - ey) - 15), WAVE))
        for a, c in shapes:
            color = tuple(round(o + (n - o) * a) for o, n in zip(color, c))
        row += bytes(color)
    rows.append(bytes(row))


def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


with open(sys.argv[1], "wb") as f:
    f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", SIZE, SIZE, 8, 2, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(b"".join(rows), 9)) + chunk(b"IEND", b""))

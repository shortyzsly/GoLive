#!/usr/bin/env python3
"""Make the still frames as PNGs inside a C header. Sizes are for a 1920x1080 picture."""
import struct
import sys
import zlib

AMBER, CLEAR = (255, 181, 71, 255), (0, 0, 0, 0)
EDGE = 10                                  # thickness of every frame
CAM_W, CAM_H, CAM_X, CAM_Y = 480, 270, 40, 770  # the webcam picture; its frame goes around it


def png(w, h, pixel):
    rows = b"".join(b"\0" + b"".join(bytes(pixel(x, y)) for x in range(w)) for y in range(h))
    chunk = lambda kind, data: struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">2I5B", w, h, 8, 6, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b"")


def around(x, y):
    return CLEAR if EDGE <= x < EDGE + CAM_W and EDGE <= y < EDGE + CAM_H else AMBER


solid = lambda x, y: AMBER
frames = [("top.png", 0, 0, 1920, EDGE, solid), ("bottom.png", 0, 1080 - EDGE, 1920, EDGE, solid),
          ("left.png", 0, EDGE, EDGE, 1080 - 2 * EDGE, solid), ("right.png", 1920 - EDGE, EDGE, EDGE, 1080 - 2 * EDGE, solid),
          ("webcam.png", CAM_X - EDGE, CAM_Y - EDGE, CAM_W + 2 * EDGE, CAM_H + 2 * EDGE, around)]
with open(sys.argv[1], "w") as out:
    table = []
    for i, (name, x, y, w, h, pixel) in enumerate(frames):
        data = png(w, h, pixel)
        if len(sys.argv) > 2:
            open(f"{sys.argv[2]}/{name}", "wb").write(data)
        out.write(f"static const unsigned char frame_{i}[] = {{{','.join(map(str, data))}}};\n")
        table.append(f'{{"{name}", frame_{i}, sizeof(frame_{i}), {x}, {y}, {w}, {h}}}')
    out.write("static const struct { const char *file; const unsigned char *data; unsigned size; float x, y, w, h; } "
              f"frame_pngs[] = {{{', '.join(table)}}};\n#define FRAME_PNG_COUNT {len(frames)}\n#define FRAME_CAMERA {len(frames) - 1}\n#define CAMERA_X {CAM_X}\n#define CAMERA_Y {CAM_Y}\n")

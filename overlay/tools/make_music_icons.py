#!/usr/bin/env python3
"""Render the Vintendo Music card icons as white-on-transparent PNGs.

Pure standard library (no PIL on the build host). Shapes are supersampled 4x4
per pixel for smooth edges. The card tints them at runtime with set_tint, so
every icon is drawn in white. Output: source/assets/music/icon-<name>.png,
staged on console at /user/data/vintendo-native-ui/music/assets/.
"""
import math
import struct
import sys
import zlib
from pathlib import Path

SIZE = 128
SS = 4


def tri(a, b, c):
    def inside(x, y):
        def side(p, q):
            return (q[0] - p[0]) * (y - p[1]) - (q[1] - p[1]) * (x - p[0])
        d1, d2, d3 = side(a, b), side(b, c), side(c, a)
        return not ((d1 < 0 or d2 < 0 or d3 < 0) and (d1 > 0 or d2 > 0 or d3 > 0))
    return inside


def poly(points):
    def inside(x, y):
        hit = False
        j = len(points) - 1
        for i, (xi, yi) in enumerate(points):
            xj, yj = points[j]
            if (yi > y) != (yj > y) and x < (xj - xi) * (y - yi) / (yj - yi) + xi:
                hit = not hit
            j = i
        return hit
    return inside


def rect(x, y, w, h, r=0.0):
    def inside(px, py):
        if not (x <= px <= x + w and y <= py <= y + h):
            return False
        if r <= 0:
            return True
        cx = min(max(px, x + r), x + w - r)
        cy = min(max(py, y + r), y + h - r)
        return (px - cx) ** 2 + (py - cy) ** 2 <= r * r
    return inside


def circle(cx, cy, r):
    return lambda x, y: (x - cx) ** 2 + (y - cy) ** 2 <= r * r


def arc(cx, cy, r0, r1, a0, a1):
    def inside(x, y):
        d = math.hypot(x - cx, y - cy)
        if not (r0 <= d <= r1):
            return False
        a = math.degrees(math.atan2(y - cy, x - cx))
        return a0 <= a <= a1
    return inside


def line(x0, y0, x1, y1, width):
    half = width / 2
    dx, dy = x1 - x0, y1 - y0
    length2 = dx * dx + dy * dy

    def inside(x, y):
        t = max(0.0, min(1.0, ((x - x0) * dx + (y - y0) * dy) / length2))
        return (x - x0 - t * dx) ** 2 + (y - y0 - t * dy) ** 2 <= half * half
    return inside


def outline_rect(x, y, w, h, r, stroke):
    outer = rect(x, y, w, h, r)
    inner = rect(x + stroke, y + stroke, w - 2 * stroke, h - 2 * stroke, max(0.0, r - stroke))
    return lambda px, py: outer(px, py) and not inner(px, py)


ICONS = {
    "play": [tri((42, 26), (42, 102), (104, 64))],
    "pause": [rect(34, 28, 22, 72, 4), rect(72, 28, 22, 72, 4)],
    "prev": [rect(26, 30, 12, 68, 3), tri((102, 30), (102, 98), (42, 64))],
    "next": [rect(90, 30, 12, 68, 3), tri((26, 30), (26, 98), (86, 64))],
    "volume": [rect(18, 48, 20, 32, 3), poly([(36, 48), (64, 26), (64, 102), (36, 80)]),
               arc(64, 64, 18, 27, -50, 50), arc(64, 64, 35, 44, -50, 50)],
    "shuffle": [line(18, 40, 86, 92, 11), line(18, 92, 86, 40, 11),
                tri((80, 24), (110, 38), (84, 54)), tri((84, 78), (110, 94), (80, 108))],
    "repeat": [outline_rect(20, 38, 88, 56, 18, 11), tri((70, 24), (92, 43), (70, 60))],
    "folder": [poly([(14, 32), (50, 32), (60, 42), (114, 42), (114, 100), (14, 100)])],
    "library": [rect(18, 26, 16, 76, 3), rect(42, 26, 16, 76, 3),
                poly([(66, 32), (82, 28), (104, 98), (88, 102)])],
    "track": [circle(44, 92, 16), rect(52, 24, 10, 70, 2), poly([(52, 24), (96, 36), (96, 54), (62, 44)])],
    "up": [tri((64, 18), (104, 62), (24, 62)), rect(54, 58, 20, 52, 3)],
    "pages": [rect(20, 28, 88, 14, 4), rect(20, 57, 88, 14, 4), rect(20, 86, 88, 14, 4)],
    "letters": [circle(32 + 32 * c, 32 + 32 * r, 9) for r in range(3) for c in range(3)],
    "now": [rect(18, 60, 16, 46, 3), rect(44, 30, 16, 76, 3), rect(70, 48, 16, 58, 3), rect(96, 22, 16, 84, 3)],
    "note": [circle(40, 94, 18), circle(92, 82, 18), rect(48, 22, 10, 74, 2), rect(100, 12, 10, 72, 2),
             poly([(48, 22), (110, 12), (110, 30), (48, 40)])],
    "lyrics": [outline_rect(12, 18, 104, 74, 16, 9), tri((30, 86), (30, 114), (58, 86)),
               rect(32, 38, 64, 9, 4), rect(32, 59, 44, 9, 4)],
    "phone": [outline_rect(34, 8, 60, 112, 14, 9), rect(54, 98, 20, 8, 4)],
    "settings": [arc(64, 64, 18, 40, -180, 180)] + [line(64 + 36 * math.cos(a), 64 + 36 * math.sin(a), 64 + 54 * math.cos(a), 64 + 54 * math.sin(a), 18)
                 for a in (math.pi * k / 4 for k in range(8))],
    "artist": [circle(64, 42, 24), rect(22, 76, 84, 44, 26)],
    "album": [arc(64, 64, 16, 52, -180, 180), circle(64, 64, 6)],
    "playlist": [rect(12, 24, 72, 11, 5), rect(12, 50, 72, 11, 5), rect(12, 76, 46, 11, 5),
                 circle(84, 98, 14), rect(92, 44, 10, 56, 2), poly([(92, 44), (118, 52), (118, 66), (102, 60)])],
    "refresh": [arc(64, 64, 30, 44, -150, 150), tri((14, 72), (54, 72), (34, 100))],
}


# Chevrons for the settings rows.
ICONS["chevron-left"] = [line(80, 22, 40, 64, 14), line(40, 64, 80, 106, 14)]
ICONS["chevron-right"] = [line(48, 22, 88, 64, 14), line(88, 64, 48, 106, 14)]


def ring_rect(w, h, r, stroke):
    return outline_rect(0, 0, w, h, r, stroke)


# Rounded backgrounds, drawn at their display size (or half size for the card,
# shown 2x) so the corners are not distorted when the image is stretched.
# name: (width, height, supersampling, shapes)
SHAPES = {
    "card": (590, 410, 2, [rect(0, 0, 590, 410, 22)]),
    "card-ring": (590, 410, 2, [ring_rect(590, 410, 22, 2)]),
    "modal": (560, 570, 2, [rect(0, 0, 560, 570, 24)]),
    "modal-ring": (560, 570, 2, [ring_rect(560, 570, 24, 2)]),
    "disc": (128, 128, 4, [circle(64, 64, 63)]),
    "disc-ring": (128, 128, 4, [arc(64, 64, 57, 63.5, -180, 180)]),
    "row": (1100, 56, 2, [rect(0, 0, 1100, 56, 14)]),
    "row-ring": (1100, 56, 2, [ring_rect(1100, 56, 14, 3)]),
    "panel": (550, 160, 2, [rect(0, 0, 550, 160, 12)]),
    "panel-ring": (550, 160, 2, [ring_rect(550, 160, 12, 1.5)]),
    "art-ring": (268, 260, 4, [ring_rect(268, 260, 14, 3)]),
    "art-mask": (268, 260, 4, [rect(0, 0, 268, 260, 14)]),
}

# Pills are drawn at twice their exact on-screen size: stretching one picture
# to another aspect turns the round ends into ellipses.
for _w, _h in ((340, 40), (196, 40), (126, 42), (110, 50), (120, 54), (62, 30)):
    SHAPES[f"pill-{_w}"] = (_w * 2, _h * 2, 4, [rect(0, 0, _w * 2, _h * 2, _h)])
    SHAPES[f"pill-{_w}-ring"] = (_w * 2, _h * 2, 4, [ring_rect(_w * 2, _h * 2, _h, 4)])


def render(shapes, width=None, height=None, ss=SS):
    width = width or SIZE
    height = height or SIZE
    rows = []
    step = 1.0 / ss
    for py in range(height):
        row = bytearray([0])
        for px in range(width):
            hits = 0
            for sy in range(ss):
                y = py + (sy + 0.5) * step
                for sx in range(ss):
                    x = px + (sx + 0.5) * step
                    if any(shape(x, y) for shape in shapes):
                        hits += 1
            alpha = round(255 * hits / (ss * ss))
            row += bytes((255, 255, 255, alpha))
        rows.append(bytes(row))
    return b"".join(rows)


def png(raw, width=None, height=None):
    width = width or SIZE
    height = height or SIZE

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
    header = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b"")


def main():
    out = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[1] / "assets" / "music"
    out.mkdir(parents=True, exist_ok=True)
    for name, shapes in ICONS.items():
        (out / f"icon-{name}.png").write_bytes(png(render(shapes)))
        print(f"icon-{name}.png")
    for name, (width, height, ss, shapes) in SHAPES.items():
        (out / f"shape-{name}.png").write_bytes(png(render(shapes, width, height, ss), width, height))
        print(f"shape-{name}.png")


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Generate the 1024x1024 app icon with no third-party dependencies.

Motif: a teal shield split by a diagonal gap (record splitting) on a deep
navy gradient. Deterministic output, checked into the repo.
"""
import math
import os
import struct
import zlib

W = H = 1024
OUT = os.path.join(os.path.dirname(__file__), "..", "ios", "App",
                   "Assets.xcassets", "AppIcon.appiconset", "AppIcon-1024.png")


def lerp(a, b, t):
    return a + (b - a) * t


def shield_halfwidth(y):
    """Shield in normalized coords: y in [-0.82, 0.92], x in [-0.66, 0.66]."""
    top, shoulder, bottom = -0.82, 0.12, 0.92
    if y < top or y > bottom:
        return None
    if y <= shoulder:
        return 0.66
    t = (y - shoulder) / (bottom - shoulder)
    return 0.66 * math.pow(max(0.0, 1.0 - t * t), 0.62)


def pixel(x, y):
    # Background: vertical navy gradient with a soft radial glow.
    ny = y / (H - 1)
    r = int(lerp(9, 18, ny))
    g = int(lerp(16, 43, ny))
    b = int(lerp(30, 62, ny))
    cx, cy = x - W * 0.5, y - H * 0.42
    glow = max(0.0, 1.0 - math.hypot(cx, cy) / (W * 0.72))
    r = min(255, int(r + 10 * glow))
    g = min(255, int(g + 26 * glow))
    b = min(255, int(b + 30 * glow))

    # Shield in normalized coordinates.
    nx = (x - W * 0.5) / (W * 0.5)
    nyv = (y - H * 0.5) / (H * 0.5)
    half = shield_halfwidth(nyv)
    if half is not None and abs(nx) <= half:
        edge = half - abs(nx)
        # Slightly lighter rim, teal body.
        if edge < 0.035:
            r, g, b = 126, 240, 226
        else:
            shade = 0.82 + 0.18 * (1.0 - (nyv + 0.82) / 1.74)
            r = int(46 * shade)
            g = int(196 * shade)
            b = int(182 * shade)

        # Diagonal split gap: two halves, on-brand with record splitting.
        # Distance from the line y = x - 0.08 (normalized).
        d = abs(nyv - (nx - 0.08)) / math.sqrt(2.0)
        if d < 0.028:
            r, g, b = 9, 16, 30

    return r, g, b, 255


def main():
    raw = bytearray()
    for y in range(H):
        raw.append(0)  # PNG filter: none
        for x in range(W):
            raw.extend(pixel(x, y))

    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data +
                struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 6, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(raw), 9))
    png += chunk(b"IEND", b"")

    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    with open(OUT, "wb") as fh:
        fh.write(png)
    print("wrote %s (%d bytes)" % (os.path.normpath(OUT), len(png)))


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 wahke
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# make-logos.py - regenerate the VanguardMod UI logo TGAs from the master.
#
# Why this script exists: the in-game logos under
# etmain/ui/assets/vanguardmod/ were once produced by hand with an image
# editor, and nobody could reproduce them. The pause-menu logo was even
# made by keeping only the top 80 % of the master, which sliced through
# the "VANGUARDMOD" ribbon (fixed in v0.13.1). With this script every
# asset is a documented, repeatable function of
# assets-source/branding/logo_master.png.
#
# Why pure stdlib: the dev box and the CI runners have no PIL,
# ImageMagick or ffmpeg, and the repo's other helper scripts
# (scripts/testserver/xwd2png.py, tests/hitbox/compare_skeleton.py) are
# stdlib-only too. A PNG decoder and a box-filter resampler are short
# enough to carry here instead of adding a pip dependency. The price is
# speed: the 2048x2048 master takes roughly a minute to decode and
# resample in pure Python. That is fine for an asset that changes once
# in a blue moon.
#
# Usage (from the repo root):
#   python3 scripts/branding/make-logos.py            # all assets
#   python3 scripts/branding/make-logos.py pause      # only logo_pause
#
# Output format: uncompressed 32-bit BGRA TGA (type 2), top-left origin
# (descriptor 0x28), the same format the engine already loads for these
# files.

import os
import struct
import sys
import zlib

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
MASTER = os.path.join(ROOT, "assets-source", "branding", "logo_master.png")
OUTDIR = os.path.join(ROOT, "etmain", "ui", "assets", "vanguardmod")

# name -> (output size in px, framing)
#
# framing "master": the whole 2048x2048 master canvas, just scaled
#   down. logo_main/logo_small/logo_tiny have always been made this
#   way; the master already carries ~11 % transparent border on each
#   side, which those menus' layouts were tuned around.
# framing "tight": the alpha bounding box of the emblem (eagle wings
#   to ribbon bottom), centred in a square with MARGIN of the box's
#   longer side as border. Used for logo_pause, which is drawn small
#   (80x80 virtual px in ingame_main.menu) and needs every pixel for
#   the ribbon text to stay legible. Never crop inside the box: the
#   bottom 20 % is the ribbon, and cutting it was exactly the v0.13.0
#   bug.
ASSETS = {
    "main":  (1024, "master"),
    "small": (256,  "master"),
    "tiny":  (64,   "master"),
    "pause": (256,  "tight"),
}
MARGIN = 0.03  # 3 % per side: keeps bilinear filtering off the edge texels


def read_png_rgba(path):
    """Decode an 8-bit, non-interlaced RGBA (colour type 6) or RGB
    (type 2) PNG into (width, height, bytearray of RGBA rows)."""
    with open(path, "rb") as f:
        data = f.read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise SystemExit(f"{path}: not a PNG")
    pos, idat = 8, []
    width = height = ctype = None
    while pos < len(data):
        length, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if kind == b"IHDR":
            width, height, depth, ctype, _comp, _filt, interlace = struct.unpack(">IIBBBBB", body)
            if depth != 8 or ctype not in (2, 6) or interlace:
                raise SystemExit(f"{path}: only 8-bit RGB/RGBA non-interlaced PNGs are supported")
        elif kind == b"IDAT":
            idat.append(body)
        elif kind == b"IEND":
            break
    raw = zlib.decompress(b"".join(idat))
    bpp = 4 if ctype == 6 else 3
    stride = width * bpp
    out = bytearray(width * height * 4)
    prev = bytearray(stride)
    p = 0
    for y in range(height):
        ftype = raw[p]
        line = bytearray(raw[p + 1:p + 1 + stride])
        p += 1 + stride
        # Undo the per-scanline PNG filter (RFC 2083 section 6).
        if ftype == 1:
            for i in range(bpp, stride):
                line[i] = (line[i] + line[i - bpp]) & 255
        elif ftype == 2:
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 255
        elif ftype == 3:
            for i in range(stride):
                left = line[i - bpp] if i >= bpp else 0
                line[i] = (line[i] + ((left + prev[i]) >> 1)) & 255
        elif ftype == 4:
            for i in range(stride):
                a = line[i - bpp] if i >= bpp else 0
                b = prev[i]
                c = prev[i - bpp] if i >= bpp else 0
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                pred = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
                line[i] = (line[i] + pred) & 255
        elif ftype != 0:
            raise SystemExit(f"{path}: bad filter type {ftype} in row {y}")
        if bpp == 4:
            out[y * width * 4:(y + 1) * width * 4] = line
        else:
            row = y * width * 4
            for x in range(width):
                out[row + 4 * x:row + 4 * x + 3] = line[3 * x:3 * x + 3]
                out[row + 4 * x + 3] = 255
        prev = line
    return width, height, out


def alpha_bbox(w, h, px):
    """Smallest (x0, y0, x1, y1) (x1/y1 exclusive) holding every
    pixel with alpha > 0."""
    x0, y0, x1, y1 = w, h, 0, 0
    for y in range(h):
        alphas = px[y * w * 4 + 3:(y + 1) * w * 4:4]
        if not any(alphas):
            continue
        xs = [i for i, a in enumerate(alphas) if a]
        x0, x1 = min(x0, xs[0]), max(x1, xs[-1] + 1)
        y0, y1 = min(y0, y), y + 1
    return x0, y0, x1, y1


def resample_axis(src, n_in, n_out, lines, step_line, step_px):
    """Box-filter (area-average) one axis of a premultiplied float
    image stored flat, 4 floats per pixel. Exact area weights, so
    downscaling by a non-integer factor stays sharp and alias-free."""
    scale = n_in / n_out
    # Precompute (start index, [weights]) per output sample.
    taps = []
    for o in range(n_out):
        a, b = o * scale, (o + 1) * scale
        i0, i1 = int(a), min(n_in, int(b + 0.999999))
        ws = []
        for i in range(i0, i1):
            ws.append((min(b, i + 1) - max(a, i)) / scale)
        taps.append((i0, ws))
    dst = [0.0] * (lines * n_out * 4)
    for ln in range(lines):
        base_in = ln * step_line[0]
        base_out = ln * step_line[1]
        for o, (i0, ws) in enumerate(taps):
            r = g = b_ = a_ = 0.0
            for k, wgt in enumerate(ws):
                s = base_in + (i0 + k) * step_px[0]
                r += src[s] * wgt
                g += src[s + 1] * wgt
                b_ += src[s + 2] * wgt
                a_ += src[s + 3] * wgt
            d = base_out + o * step_px[1]
            dst[d], dst[d + 1], dst[d + 2], dst[d + 3] = r, g, b_, a_
    return dst


def make(name, size, framing, w, h, px):
    if framing == "master":
        x0, y0, side = 0, 0, max(w, h)
    else:
        bx0, by0, bx1, by1 = alpha_bbox(w, h, px)
        side = max(bx1 - bx0, by1 - by0)
        side = int(round(side * (1 + 2 * MARGIN)))
        # Centre the emblem box in a square canvas of that side.
        x0 = (bx0 + bx1 - side) // 2
        y0 = (by0 + by1 - side) // 2
    # Cut the square window out of the master (transparent where it
    # reaches past the master's edge) as premultiplied floats, so the
    # resampler does not bleed the black RGB of transparent texels
    # into the emblem's anti-aliased outline.
    win = [0.0] * (side * side * 4)
    for y in range(side):
        sy = y0 + y
        if not 0 <= sy < h:
            continue
        for x in range(side):
            sx = x0 + x
            if not 0 <= sx < w:
                continue
            s = (sy * w + sx) * 4
            a = px[s + 3]
            d = (y * side + x) * 4
            f = a / 255.0
            win[d], win[d + 1], win[d + 2], win[d + 3] = px[s] * f, px[s + 1] * f, px[s + 2] * f, float(a)
    # Horizontal pass: side rows of side px -> side rows of size px.
    tmp = resample_axis(win, side, size, side, (side * 4, size * 4), (4, 4))
    # Vertical pass: size columns of side px -> size columns of size px.
    out = resample_axis(tmp, side, size, size, (4, 4), (size * 4, size * 4))
    # Un-premultiply and write BGRA, top-left origin.
    body = bytearray(size * size * 4)
    for i in range(size * size):
        r, g, b, a = out[4 * i:4 * i + 4]
        if a > 0.5:
            f = 255.0 / a
            body[4 * i] = min(255, int(b * f + 0.5))
            body[4 * i + 1] = min(255, int(g * f + 0.5))
            body[4 * i + 2] = min(255, int(r * f + 0.5))
            body[4 * i + 3] = min(255, int(a + 0.5))
    header = struct.pack("<BBBHHBHHHHBB", 0, 0, 2, 0, 0, 0, 0, 0, size, size, 32, 0x28)
    path = os.path.join(OUTDIR, f"logo_{name}.tga")
    with open(path, "wb") as f:
        f.write(header + body)
    print(f"wrote {os.path.relpath(path, ROOT)} ({size}x{size}, {framing})")


def main(argv):
    names = argv or list(ASSETS)
    for n in names:
        if n not in ASSETS:
            raise SystemExit(f"unknown asset '{n}' (known: {', '.join(ASSETS)})")
    w, h, px = read_png_rgba(MASTER)
    for n in names:
        make(n, *ASSETS[n], w, h, px)


if __name__ == "__main__":
    main(sys.argv[1:])

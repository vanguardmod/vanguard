#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# xwd2png.py <in.xwd> <out.png> — convert an `xwd -root` dump (32 bits
# per pixel, ZPixmap, the format of a 24/32-bit X display) to an RGB PNG
# using only the Python stdlib (struct + zlib): the rig box has no PIL
# and no ImageMagick. Used by shot.sh. Prints the image size.
#
# XWD layout: a 100-byte big-endian header of 25 uint32 (header size,
# width, height, byte order, bits per pixel, bytes per line, number of
# colormap entries, ...), the window name, the colormap (12 bytes per
# entry), then the pixel rows.
import struct
import sys
import zlib
d = open(sys.argv[1], 'rb').read()
h = struct.unpack('>25I', d[:100])
hsize, w, ht, bpp, bpl, ncolors = h[0], h[4], h[5], h[11], h[12], h[19]
off = hsize + ncolors * 12
# Only 4-byte pixels are handled (true-colour displays).
assert bpl // w == 4, (bpp, bpl, w)
le = h[7] == 0  # byte_order LSBFirst
rows = []
for y in range(ht):
    r = d[off + y*bpl : off + y*bpl + w*4]
    px = bytearray(w*3)
    if le:  # BGRX
        px[0::3] = r[2::4]; px[1::3] = r[1::4]; px[2::3] = r[0::4]
    else:   # XRGB
        px[0::3] = r[1::4]; px[1::3] = r[2::4]; px[2::3] = r[3::4]
    rows.append(b'\x00' + bytes(px))


# A PNG chunk: length, type, data, CRC over type + data.
def chunk(t, b): return struct.pack('>I', len(b)) + t + b + struct.pack('>I', zlib.crc32(t + b))
png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, ht, 8, 2, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(b''.join(rows), 6)) + chunk(b'IEND', b'')
open(sys.argv[2], 'wb').write(png)
print(w, ht)

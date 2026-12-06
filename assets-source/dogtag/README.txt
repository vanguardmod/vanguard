VANGUARD / Feature #20 / Dog Tags

Two static MD3 v15 models, 384 triangles and 384 vertices each.
Bounds (X Y Z): [7.5    6.375  1.4375] game units. Origin centered.
Each model references its own 128x128 TGA directly. No skins or shader scripts required (standard image shader fallback).
Two oval plates with modeled holes, four stylized low-poly chain links.

INSTALL: place vanguard_dogtags.pk3 in the mod folder, or copy models/ into your asset source tree. Do not copy the whole ZIP as a PK3.
Reference models/vanguard/dogtag/dogtag_axis.md3 and models/vanguard/dogtag/dogtag_allies.md3 in your item registration. Item gameplay, pickup behavior and icons are not included.

Source: source/ contains OBJ + MTL + TGA for each variant (Blender import). Preview is a software render of the actual mesh and textures.
Validated binary signature/version, offsets, index ranges, nondegenerate faces, winding, texture links and dimensions. Not tested in an actual ET renderer.
Format reference: https://github.com/id-Software/Enemy-Territory/blob/master/src/qcommon/qfiles.h

UPDATE 2026-12-06 (wahke): allies/dogtag_allies.tga and the shipped copy
etmain/models/vanguard/dogtag/dogtag_allies.tga are the brightened version
for visibility in shadow: +15% encoded luma and 15% less chroma on the
original olive colour families of the plate face (x 0..95) and edge
(x 96..111) only. The blue ALLIED sign, non-olive glyph and antialias pixels
and the chain (x 112..127) are unchanged; no shader or glow. The axis
texture and both MD3 files are unchanged.
Reproduce with brighten_allies_dogtag.py (wahke's script, kept here as
documentation; it needs Pillow and NumPy, which the build and CI do not
use or install):
  python brighten_allies_dogtag.py ORIGINAL.tga OUTPUT.tga
The original texture stays recoverable from git history:
  git show 75b7b2f:etmain/models/vanguard/dogtag/dogtag_allies.tga

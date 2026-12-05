#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
"""compare_skeleton.py - offline measurement behind the v0.11.1 hitbox fix.

Re-implements, in plain Python, the engine renderer's skeleton math
(src/renderer/tr_animation_mdm.c R_CalcBone/R_CalcBoneLerp + tag lookup)
and the pre-v0.11.1 server approximation (src/game/g_mdx.c
mdx_calculate_bone_lerp + mdx_bone_orientation, `_vg_head` = Bip01 Head +
bone-local (6.5,0,0)), runs both over the stock WET skeleton and prints how
far the old HEAD sphere centre sat from the skull centre the engine itself
uses (tag_head + 0.5 forward + 6.5 up, mdx_head_position). Since v0.11.1
the server uses the renderer formulas (bg_vg_skel.c) and anchors _vg_head
on tag_head, i.e. the "renderer" column below IS the new server.

Not run in CI: needs the non-free WET pak0.pk3.
Usage: python3 -I tests/hitbox/compare_skeleton.py /path/to/etmain/pak0.pk3
Pure standard library, no numpy.
"""
import io, sys, zipfile
import struct, math


def S2A(s): return s * (360.0 / 65536.0)

def angles_to_axis(a):
    p, y, r = [math.radians(v) for v in a]
    sp, cp = math.sin(p), math.cos(p); sy, cy = math.sin(y), math.cos(y); sr, cr = math.sin(r), math.cos(r)
    fwd = [cp*cy, cp*sy, -sp]
    right = [(-1*sr*sp*cy + -1*cr*-sy), (-1*sr*sp*sy + -1*cr*cy), -1*sr*cp]
    up = [(cr*sp*cy + -sr*-sy), (cr*sp*sy + -sr*cy), cr*cp]
    return [fwd, [-x for x in right], up]

def angvec(p, y):
    p, y = math.radians(p), math.radians(y)
    return [math.cos(p)*math.cos(y), math.cos(p)*math.sin(y), -math.sin(p)]

def mv(M, v):  # LocalMatrixTransformVector: out[i] = dot(M[i], v)
    return [sum(M[i][k]*v[k] for k in range(3)) for i in range(3)]
def vrot(v, M):  # vec3_rotate: out = sum v[i]*M[i]
    return [sum(v[i]*M[i][k] for i in range(3)) for k in range(3)]
def mm(A, B):  # MatrixMultiply (q_math): out[i][j] = sum_k A[i][k]*B[k][j]
    return [[sum(A[i][k]*B[k][j] for k in range(3)) for j in range(3)] for i in range(3)]
def T(A): return [[A[j][i] for j in range(3)] for i in range(3)]
def add(a, b): return [a[i]+b[i] for i in range(3)]
def sub(a, b): return [a[i]-b[i] for i in range(3)]
def sc(a, s): return [x*s for x in a]
def norm(a):
    l = math.sqrt(sum(x*x for x in a)); return [x/l for x in a] if l else a
def an180(a):
    a = a % 360.0
    return a - 360.0 if a > 180 else a

class MDX:
    def __init__(self, d):
        (ident, ver) = struct.unpack_from('<4si', d, 0)
        nf, nb, ofsF, ofsB, tp, ofsE = struct.unpack_from('<6i', d, 72)
        self.nf, self.nb, self.tp = nf, nb, tp
        self.bones = []
        for i in range(nb):
            o = ofsB + i*80
            name = d[o:o+64].split(b'\0')[0].decode()
            parent, tw, pd, fl = struct.unpack_from('<iffi', d, o+64)
            self.bones.append(dict(name=name, parent=parent, tw=tw, pd=pd))
        self.frames = []
        fs = 52 + 12*nb
        for f in range(nf):
            o = ofsF + f*fs
            po = struct.unpack_from('<3f', d, o+40)
            bl = []
            for b in range(nb):
                a = struct.unpack_from('<6h', d, o+52+b*12)
                bl.append((a[0:3], a[4:6]))
            self.frames.append((po, bl))
    def idx(self, name):
        for i, b in enumerate(self.bones):
            if b['name'] == name: return i
        raise KeyError(name)

class MDM:
    def __init__(self, d):
        ntags, ofsT = struct.unpack_from('<ii', d, 88)
        self.tags = {}
        o = ofsT
        for i in range(ntags):
            name = d[o:o+64].split(b'\0')[0].decode()
            ax = struct.unpack_from('<9f', d, o+64)
            bi, = struct.unpack_from('<i', d, o+100)
            off = struct.unpack_from('<3f', d, o+104)
            nref, ofsref, ofsend = struct.unpack_from('<3i', d, o+116)
            self.tags[name] = dict(axis=[list(ax[0:3]), list(ax[3:6]), list(ax[6:9])], bone=bi, offset=list(off))
            o += ofsend

IDENT = [[1,0,0],[0,1,0],[0,0,1]]

def renderer_bones(m, frame, oldframe, backlerp, tframe, toldframe, tbacklerp, torsoAxis=IDENT):
    """R_CalcBoneLerp + torso adjust (YD_INGLES undefined path)."""
    po, bl = m.frames[frame]; opo, obl = m.frames[oldframe]
    _, tbl = m.frames[tframe]; _, otbl = m.frames[toldframe]
    fl, tfl = 1-backlerp, 1-tbacklerp
    trans, mats = [None]*m.nb, [None]*m.nb
    tpo = None
    def lerp_ang(a, b, bk):  # a=new, b=old
        out = []
        for j in range(3):
            a1, a2 = S2A(a[j]), S2A(b[j]); diff = an180(a1-a2); out.append(a1 - bk*diff)
        return out
    for i, b in enumerate(m.bones):
        tw = b['tw']; isT = tw != 0; full = tw == 1.0
        if full:
            ang = lerp_ang(tbl[i][0], otbl[i][0], tbacklerp)
        else:
            ang = lerp_ang(bl[i][0], obl[i][0], backlerp)
            if isT:
                tang = lerp_ang(tbl[i][0], otbl[i][0], tbacklerp)
                for j in range(3):
                    diff = tang[j]-ang[j]
                    if abs(diff) > 180: diff = an180(diff)
                    ang[j] += tw*diff
        mats[i] = angles_to_axis(ang)
        if b['parent'] >= 0:
            src_n, src_o = (tbl, otbl) if full else (bl, obl)
            v2 = angvec(S2A(src_n[i][1][0]), S2A(src_n[i][1][1]))
            vv = angvec(S2A(src_o[i][1][0]), S2A(src_o[i][1][1]))
            d = slerp_normal(vv, v2, tfl if full else fl)
            if (not full) and isT:
                v2 = angvec(S2A(tbl[i][1][0]), S2A(tbl[i][1][1]))
                vv = angvec(S2A(otbl[i][1][0]), S2A(otbl[i][1][1]))
                v2 = slerp_normal(vv, v2, tfl)
                d = slerp_normal(d, v2, tw)
            trans[i] = add(trans[b['parent']], sc(d, b['pd']))
        else:
            trans[i] = [fl*po[k] + backlerp*opo[k] for k in range(3)]
        if i == m.tp: tpo = trans[i]
    tA = T(torsoAxis)
    for i, b in enumerate(m.bones):
        w = b['tw']
        if w > 0:
            S = [[w*tA[r][c] + ((1-w) if r == c else 0) for c in range(3)] for r in range(3)]
            mats[i] = mm(S, mats[i])
            trans[i] = add(mv(S, sub(trans[i], tpo)), tpo)
    return trans, mats

def slerp_normal(frm, to, tt):  # SLerp_Normal in q_math: simple nlerp
    return norm([frm[k]*(1-tt) + to[k]*tt for k in range(3)])

def renderer_tag(m, mdm, tagname, rb):
    trans, mats = rb
    t = mdm.tags[tagname]
    o = add(mv(mats[t['bone']], t['offset']), trans[t['bone']])
    ax = [mv(mats[t['bone']], t['axis'][j]) for j in range(3)]
    return o, ax

def server_bone(m, idx, frame, oldframe, backlerp, tframe, toldframe, tbacklerp, torsoAxis=IDENT, fixlerp=False):
    """mdx_calculate_bones_single (recursive) + mdx_bone_orientation."""
    bones = {}
    def calc(i):
        b = m.bones[i]
        if b['tw'] != 0: f, of, bk = tframe, toldframe, tbacklerp
        else: f, of, bk = frame, oldframe, backlerp
        if i == 0:
            s = 1-bk
            bones[0] = [s*m.frames[f][0][k] + bk*m.frames[of][0][k] for k in range(3)]
            return
        calc(b['parent'])
        def cb(fr):
            oa = m.frames[fr][1][i][1]
            # AnglesToAxisBroken matrix[0] ~ angvec (LUT rounding ignored)
            return sc(angvec(S2A(oa[0]), S2A(oa[1])), b['pd'])
        p = cb(f); op = cb(of)
        bones[i] = add(bones[b['parent']], p)
        bones[i] = add(bones[i], sc(sub(op, p), bk))
    # mdx_calculate_bones_single recomputes the chain recursively each call; the
    # recursive call only fires on the requested bone (recursive=qtrue), parents
    # use recursive too.
    calc(idx)
    b = m.bones[idx]
    if b['tw'] != 0: f, of, bk = tframe, toldframe, tbacklerp
    else: f, of, bk = frame, oldframe, backlerp
    origin = bones[idx]
    if b['tw'] != 0:
        tpi = m.tp
        if tpi not in bones:
            calc(tpi)
        tmp = sub(origin, bones[tpi])
        to = add(vrot(tmp, torsoAxis), bones[tpi])
        origin = add(origin, sc(sub(to, origin), b['tw']))
    na = [S2A(x) for x in m.frames[f][1][idx][0]]
    oa = [S2A(x) for x in m.frames[of][1][idx][0]]
    if fixlerp:
        ang = [na[j] - bk*an180(na[j]-oa[j]) for j in range(3)]
    else:
        ang = [oa[j]*bk + na[j]*(1-bk) for j in range(3)]
    axis1 = T(angles_to_axis(ang))
    w = b['tw']
    W = [[torsoAxis[r][c]*w + ((1-w) if r == c else 0) for c in range(3)] for r in range(3)]
    axis = mm(axis1, W)
    return origin, axis

def server_head(m, frame, oldframe, backlerp, tframe, toldframe, tbacklerp, torsoAxis=IDENT, fixlerp=False, off=(6.5, 0, 0)):
    hi = m.idx('Bip01 Head')
    o, ax = server_bone(m, hi, frame, oldframe, backlerp, tframe, toldframe, tbacklerp, torsoAxis, fixlerp)
    return add(o, vrot(list(off), ax)), o, ax


def _anims(text):
    out = []
    for line in text.splitlines():
        p = line.split()
        if len(p) >= 3 and not p[0].startswith('//'):
            try:
                out.append((p[0], int(p[1]), int(p[2])))
            except ValueError:
                pass
    return out


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    z = zipfile.ZipFile(sys.argv[1])
    m = MDX(z.read('animations/human/base/body.mdx'))
    mdm = MDM(z.read('models/players/temperate/axis/medic/body.mdm'))
    anims = _anims(z.read('animations/human/base/body.aninc').decode('latin-1'))
    an = {a[0]: (a[1], a[2]) for a in anims}

    def dist(a, b):
        return math.sqrt(sum((a[i] - b[i]) ** 2 for i in range(3)))

    def skull(rb):  # engine skull centre: tag_head + 0.5 fwd + 6.5 up
        o, ax = renderer_tag(m, mdm, 'tag_head', rb)
        return add(add(o, sc(ax[2], 6.5)), sc(ax[0], 0.5))

    print('1) single frames, legs = torso frame, no lerp')
    worst = 0
    for f in range(m.nf):
        worst = max(worst, dist(server_head(m, f, f, 0, f, f, 0)[0], skull(renderer_bones(m, f, f, 0, f, f, 0))))
    print('   old _vg_head vs engine skull centre: max %.2f u (bone-anchor offset only)' % worst)

    print('2) frame lerp inside each animation (backlerp 0.5), old server formula')
    for name, s, n in anims:
        mx = 0
        for f in range(s + 1, s + n):
            rb = renderer_bones(m, f, f - 1, .5, f, f - 1, .5)
            mx = max(mx, dist(server_head(m, f, f - 1, .5, f, f - 1, .5)[0], skull(rb)))
        if mx > 2:
            print('   %-22s max %.2f u  (+-180 seam lerped the long way)' % (name, mx))

    print('3) legs and torso playing different animations, old server formula')
    for L in ('alert_crch_2h', 'alert_crbk_2h', 'firing_strafe_2h_R', 'relaxed_idle_2h_1'):
        for T in ('stand_machinegun', 'reload_machinegun_cr', 'firing_crch_2h'):
            lf = an[L][0] + an[L][1] // 2
            tf = an[T][0] + an[T][1] // 2
            e = dist(server_head(m, lf, lf, 0, tf, tf, 0)[0], skull(renderer_bones(m, lf, lf, 0, tf, tf, 0)))
            print('   legs %-20s torso %-22s %.2f u' % (L, T, e))

    print('4) pre-v0.11.1 cgame overlay (torso rotation of bone ORIGINS missing)')
    for ta in ((30, 0, 0), (-30, 0, 0), (0, 25, 0), (0, 0, 15)):
        TA = angles_to_axis(ta)
        f = an['alert_idle_2h'][0]
        rb = renderer_bones(m, f, f, 0, f, f, 0, TA)
        _, so0, _ = server_head(m, f, f, 0, f, f, 0, IDENT)
        _, _, axT = server_head(m, f, f, 0, f, f, 0, TA)
        cg = add(so0, vrot([6.5, 0, 0], axT))
        print('   torso angles %-12s overlay HEAD off by %.2f u' % (str(ta), dist(cg, skull(rb))))
    return 0


if __name__ == '__main__':
    sys.exit(main())

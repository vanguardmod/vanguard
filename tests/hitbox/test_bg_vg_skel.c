/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * test_bg_vg_skel.c — pins the renderer-exact skeleton helpers
 * (src/game/bg_vg_skel.c) that the multi-region hitbox uses on the server
 * (g_mdx.c) and in the cgame dev overlay (cg_vanguard_mdx.c).
 *
 * The regression case is real data: the Bip01 Head bone of the stock
 * pain_head animation (WET body.mdx, frames 573 -> 574) crosses the
 * +-180 yaw seam. The pre-v0.11.1 linear lerp spun the head bone the long
 * way round there and moved the HEAD sphere ~12.8 units off the skull for
 * that frame, while the hit target was playing its pain animation.
 *
 * Exit code 0 = all passed.
 */

#include <math.h>
#include <stdio.h>

#include "bg_vg_skel.h"

static int s_failed, s_passed;

static void check(int ok, const char *what)
{
	if (ok)
	{
		s_passed++;
	}
	else
	{
		s_failed++;
		printf("FAIL: %s\n", what);
	}
}

static int near(double a, double b, double eps)
{
	return fabs(a - b) <= eps;
}

/* Same as the engine's AnglesToAxis (q_math.c): rows forward, left, up. */
static void anglesToAxis(const float a[3], double axis[3][3])
{
	double p = a[0] * 0.017453292519943295, y = a[1] * 0.017453292519943295, r = a[2] * 0.017453292519943295;
	double sp = sin(p), cp = cos(p), sy = sin(y), cy = cos(y), sr = sin(r), cr = cos(r);

	axis[0][0] = cp * cy; axis[0][1] = cp * sy; axis[0][2] = -sp;
	axis[1][0] = -(-sr * sp * cy + cr * sy);
	axis[1][1] = -(-sr * sp * sy - cr * cy);
	axis[1][2] = -(-sr * cp);
	axis[2][0] = cr * sp * cy + sr * sy;
	axis[2][1] = cr * sp * sy - sr * cy;
	axis[2][2] = cr * cp;
}

/* Model-space direction of a bone-local +X offset: column 0 of the
 * renderer bone matrix (LocalMatrixTransformVector of (1,0,0)) - the
 * direction the old `_vg_head ... offset 6.5 0 0` moved the sphere. */
static void boneX(const float a[3], double out[3])
{
	double m[3][3];

	anglesToAxis(a, m);
	out[0] = m[0][0];
	out[1] = m[1][0];
	out[2] = m[2][0];
}

static double angleBetween(const double u[3], const double v[3])
{
	double d = u[0] * v[0] + u[1] * v[1] + u[2] * v[2];

	if (d > 1.0)
	{
		d = 1.0;
	}
	if (d < -1.0)
	{
		d = -1.0;
	}
	return acos(d) * 57.29577951308232;
}

static void test_normalize(void)
{
	check(near(BG_VgSkelNormalize180(190.0f), -170.0, 1e-4), "normalize 190 -> -170");
	check(near(BG_VgSkelNormalize180(-190.0f), 170.0, 1e-4), "normalize -190 -> 170");
	check(near(BG_VgSkelNormalize180(180.0f), 180.0, 1e-4), "normalize 180 stays 180");
	check(near(BG_VgSkelNormalize180(-180.0f), 180.0, 1e-4), "normalize -180 -> 180");
	check(near(BG_VgSkelNormalize180(725.0f), 5.0, 1e-3), "normalize 725 -> 5");
	check(near(BG_VgSkelNormalize180(0.0f), 0.0, 1e-6), "normalize 0");
}

static void test_lerp_simple(void)
{
	float n[3] = { 10.0f, 20.0f, -30.0f };
	float o[3] = { 0.0f, 10.0f, -10.0f };
	float out[3];

	/* Away from the seam the exact lerp equals the plain linear lerp. */
	BG_VgSkelLerpAngles(n, o, 0.25f, out);
	check(near(out[0], 7.5, 1e-4) && near(out[1], 17.5, 1e-4) && near(out[2], -25.0, 1e-4),
	      "lerp away from the seam equals linear lerp");

	BG_VgSkelLerpAngles(n, o, 0.0f, out);
	check(near(out[0], 10.0, 1e-5) && near(out[1], 20.0, 1e-5) && near(out[2], -30.0, 1e-5),
	      "backlerp 0 returns the current frame");

	BG_VgSkelLerpAngles(n, o, 1.0f, out);
	check(near(out[0], 0.0, 1e-5) && near(out[1], 10.0, 1e-5) && near(out[2], -10.0, 1e-5),
	      "backlerp 1 returns the previous frame");
}

static void test_lerp_seam(void)
{
	float n[3] = { 0.0f, 179.0f, -170.0f };
	float o[3] = { 0.0f, -179.0f, 170.0f };
	float out[3];

	BG_VgSkelLerpAngles(n, o, 0.5f, out);
	/* Shortest route passes 180, the linear lerp would give 0. */
	check(near(fabs(BG_VgSkelNormalize180(out[1])), 180.0, 1e-3), "yaw 179 / -179 lerps through 180, not 0");
	check(near(fabs(BG_VgSkelNormalize180(out[2])), 180.0, 1e-3), "roll -170 / 170 lerps through 180, not 0");
}

/* Real data: Bip01 Head, pain_head, WET body.mdx frame 574 (current) and
 * 573 (previous), SHORT2ANGLE-decoded. */
static void test_pain_head_regression(void)
{
	float  cur[3]  = { -45.906f, -179.484f, -26.202f };
	float  prev[3] = { -53.948f, 153.122f, -4.362f };
	float  exact[3], linear[3];
	double xc[3], xp[3], xe[3], xl[3];
	double span, offE, offL;
	int    j;

	BG_VgSkelLerpAngles(cur, prev, 0.5f, exact);
	for (j = 0; j < 3; j++)
	{
		linear[j] = 0.5f * prev[j] + 0.5f * cur[j]; /* the pre-v0.11.1 formula */
	}

	boneX(cur, xc);
	boneX(prev, xp);
	boneX(exact, xe);
	boneX(linear, xl);

	span = angleBetween(xc, xp);
	offE = angleBetween(xe, xc) > angleBetween(xe, xp) ? angleBetween(xe, xc) : angleBetween(xe, xp);
	offL = angleBetween(xl, xc) < angleBetween(xl, xp) ? angleBetween(xl, xc) : angleBetween(xl, xp);

	/* The mid-lerp head axis must stay between its two key frames ... */
	check(offE <= span + 0.5, "pain_head: exact mid-lerp head axis lies between frames 573 and 574");
	/* ... and the old linear lerp demonstrably did not (this is the bug:
	 * 6.5 units * 2*sin(angle/2) of HEAD sphere displacement). */
	check(offL > 60.0, "pain_head: the old linear lerp throws the head axis far off both frames");
	if (s_failed)
	{
		printf("  span %.2f deg, exact max off %.2f deg, linear min off %.2f deg\n", span, offE, offL);
	}
}

static void test_blend_torso(void)
{
	float a[3] = { 10.0f, 170.0f, 0.0f };
	float t[3] = { 30.0f, -170.0f, 0.0f };

	BG_VgSkelBlendTorsoAngles(a, t, 0.5f);
	check(near(a[0], 20.0, 1e-4), "torso blend: plain halfway");
	check(near(fabs(BG_VgSkelNormalize180(a[1])), 180.0, 1e-3), "torso blend: wraps across the seam");

	{
		float b[3] = { 1.0f, 2.0f, 3.0f };
		float u[3] = { 5.0f, 6.0f, 7.0f };

		BG_VgSkelBlendTorsoAngles(b, u, 0.0f);
		check(near(b[0], 1.0, 1e-6) && near(b[2], 3.0, 1e-6), "torso weight 0 keeps the legs angles");
		BG_VgSkelBlendTorsoAngles(b, u, 1.0f);
		check(near(b[0], 5.0, 1e-5) && near(b[2], 7.0, 1e-5), "torso weight 1 takes the torso angles");
	}
}

static void test_dir_and_slerp(void)
{
	float  d[3], e[3], m[3];
	double len;

	BG_VgSkelDir(0.0f, 0.0f, d);
	check(near(d[0], 1, 1e-6) && near(d[1], 0, 1e-6) && near(d[2], 0, 1e-6), "dir pitch 0 yaw 0 = +X");
	BG_VgSkelDir(0.0f, 90.0f, d);
	check(near(d[0], 0, 1e-6) && near(d[1], 1, 1e-6), "dir yaw 90 = +Y");
	BG_VgSkelDir(90.0f, 0.0f, d);
	check(near(d[2], -1, 1e-6), "dir pitch 90 = -Z (Quake pitch down)");

	/* Two directions 90 degrees apart: the renderer keeps the bone at its
	 * full length (unit vector), the old chord lerp shrank it to 0.707. */
	BG_VgSkelDir(0.0f, 0.0f, d);
	BG_VgSkelDir(0.0f, 90.0f, e);
	BG_VgSkelSlerpNormal(d, e, 0.5f, m);
	len = sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
	check(near(len, 1.0, 1e-5), "slerp_normal keeps unit length (bone keeps its parent distance)");
	check(near(m[0], m[1], 1e-5), "slerp_normal halfway is the bisector");

	BG_VgSkelSlerpNormal(d, e, 0.0f, m);
	check(near(m[0], 1, 1e-6) && near(m[1], 0, 1e-6), "slerp_normal tt 0 = from");
	BG_VgSkelSlerpNormal(d, e, 1.0f, d); /* aliasing out == from */
	check(near(d[0], 0, 1e-6) && near(d[1], 1, 1e-6), "slerp_normal tt 1 = to, aliasing allowed");
}

int main(void)
{
	test_normalize();
	test_lerp_simple();
	test_lerp_seam();
	test_pain_head_regression();
	test_blend_torso();
	test_dir_and_slerp();

	printf("bg_vg_skel: %d passed, %d failed\n", s_passed, s_failed);
	return s_failed ? 1 : 0;
}

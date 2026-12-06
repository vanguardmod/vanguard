/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * test_vg_fun_explosives.c — unit test of the SDK-free maths behind the
 * fun-mode explosives & projectiles group
 * (src/game/g_vg_fun_explosives_core.c).
 *
 * Why it matters: these functions decide where party-panzer rockets fly,
 * which way a guided rocket turns, whether a bullet hit a rocket and
 * which grenade a +activate kick grabs. A sign error would not crash
 * anything, it would just play wrong — exactly the kind of bug only a
 * pinned test catches. Every rule in the header has a case below.
 *
 * Build and run (tests/funexplosives/run_tests.sh, CI job build-linux):
 *   cc -std=c90 -Wall -Wextra -pedantic -Werror -Isrc/game \
 *      tests/funexplosives/test_vg_fun_explosives.c \
 *      src/game/g_vg_fun_explosives_core.c -lm
 * Exit code 0 = all passed.
 */

#include <math.h>
#include <stdio.h>

#include "g_vg_fun_explosives_core.h"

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

static int near(float a, float b)
{
	return fabs((double)(a - b)) < 1e-3 ? 1 : 0;
}

#define DEG2RAD(d) ((float)((d) * 3.14159265358979323846 / 180.0))

static void testPattern(void)
{
	vg_fbc_cell_t c[VG_FBC_PATTERN_MAX_CELLS];
	int           n, dropped;

	/* The default X of 9 rockets. */
	n = vg_FBC_ParsePattern("10001/01010/00100/01010/10001", c, 25, &dropped);
	check(n == 9 && dropped == 0, "default X has 9 rockets");
	/* Top-left cell: two rows up (pitch -2 = aim higher), two columns
	 * left (yaw +2). */
	check(near(c[0].pitchSteps, -2.0f) && near(c[0].yawSteps, 2.0f), "top-left cell offset");
	/* Second cell of row 0 is the top-right one. */
	check(near(c[1].pitchSteps, -2.0f) && near(c[1].yawSteps, -2.0f), "top-right cell offset");
	/* Centre cell (5th rocket) is the crosshair itself. */
	check(near(c[4].pitchSteps, 0.0f) && near(c[4].yawSteps, 0.0f), "centre cell on crosshair");

	/* Single rocket. */
	n = vg_FBC_ParsePattern("1", c, 25, NULL);
	check(n == 1 && near(c[0].pitchSteps, 0.0f) && near(c[0].yawSteps, 0.0f), "single rocket");

	/* Even width: half steps either side. */
	n = vg_FBC_ParsePattern("11", c, 25, NULL);
	check(n == 2 && near(c[0].yawSteps, 0.5f) && near(c[1].yawSteps, -0.5f), "even row centred");

	/* Ragged rows: each row centred on its own width (plus sign). */
	n = vg_FBC_ParsePattern("1/111/1", c, 25, NULL);
	check(n == 5, "plus has 5");
	check(near(c[0].pitchSteps, -1.0f) && near(c[0].yawSteps, 0.0f), "plus top centred");
	check(near(c[4].pitchSteps, 1.0f) && near(c[4].yawSteps, 0.0f), "plus bottom centred");

	/* Alternative characters and separators (map settings use '+'). */
	n = vg_FBC_ParsePattern("x.x+.X.+o-o", c, 25, NULL);
	check(n == 5, "alternative chars and + separator");
	n = vg_FBC_ParsePattern("  1 , 1 ;1  ", c, 25, NULL);
	check(n == 3 && near(c[0].pitchSteps, -1.0f) && near(c[2].pitchSteps, 1.0f), "spaces commas semicolons");
	/* Doubled / trailing separators make no empty rows. */
	n = vg_FBC_ParsePattern("1//1/", c, 25, NULL);
	check(n == 2 && near(c[0].pitchSteps, -0.5f) && near(c[1].pitchSteps, 0.5f), "no empty rows");

	/* Invalid patterns: fall back to one rocket in the caller. */
	check(vg_FBC_ParsePattern("", c, 25, NULL) == 0, "empty invalid");
	check(vg_FBC_ParsePattern(NULL, c, 25, NULL) == 0, "NULL invalid");
	check(vg_FBC_ParsePattern("000/000", c, 25, NULL) == 0, "no rocket invalid");
	check(vg_FBC_ParsePattern("10a01", c, 25, NULL) == 0, "typo invalid");
	check(vg_FBC_ParsePattern("111111", c, 25, NULL) == 0, "6 columns invalid");
	check(vg_FBC_ParsePattern("1/1/1/1/1/1", c, 25, NULL) == 0, "6 rows invalid");
	check(vg_FBC_ParsePattern("1", c, 0, NULL) == 0, "no capacity invalid");

	/* Cap: the full 5x5 grid with maxCells 9 keeps the first 9 rockets
	 * (row-major) and reports the rest as dropped. */
	n = vg_FBC_ParsePattern("11111/11111/11111/11111/11111", c, 9, &dropped);
	check(n == 9 && dropped == 16, "cap 9 of 25");
	n = vg_FBC_ParsePattern("11111/11111/11111/11111/11111", c, 25, &dropped);
	check(n == 25 && dropped == 0, "full 25");
}

static void testSteer(void)
{
	float cur[3] = { 1.0f, 0.0f, 0.0f };
	float want[3], out[3];
	float t;

	/* Within the limit: exactly the wanted direction. */
	want[0] = 1.0f;
	want[1] = 0.1f;
	want[2] = 0.0f;
	t       = vg_FBC_Steer(cur, want, DEG2RAD(30), out);
	check(near(out[0], 0.99504f) && near(out[1], 0.09950f) && near(out[2], 0.0f), "small turn reaches target");
	check(t < DEG2RAD(30), "small turn angle below limit");

	/* 90 degrees to the left (+y), limit 10: turns exactly 10 degrees
	 * towards +y and stays in the xy plane. */
	want[0] = 0.0f;
	want[1] = 1.0f;
	want[2] = 0.0f;
	t       = vg_FBC_Steer(cur, want, DEG2RAD(10), out);
	check(near(t, DEG2RAD(10)), "limited turn angle");
	check(near(out[0], (float)cos(DEG2RAD(10))) && near(out[1], (float)sin(DEG2RAD(10))) && near(out[2], 0.0f), "limited turn direction");

	/* Upwards. */
	want[0] = 0.0f;
	want[1] = 0.0f;
	want[2] = 5.0f;   /* not normalised on purpose */
	vg_FBC_Steer(cur, want, DEG2RAD(45), out);
	check(near(out[0], (float)cos(DEG2RAD(45))) && near(out[2], (float)sin(DEG2RAD(45))), "turn up, unnormalised want");

	/* Exactly opposite: still turns by the limit (no NaN, unit length). */
	want[0] = -1.0f;
	want[1] = 0.0f;
	want[2] = 0.0f;
	t       = vg_FBC_Steer(cur, want, DEG2RAD(20), out);
	check(near(t, DEG2RAD(20)), "opposite turns by limit");
	check(near((float)sqrt((double)(out[0] * out[0] + out[1] * out[1] + out[2] * out[2])), 1.0f), "opposite stays unit");
	check(near(out[0], (float)cos(DEG2RAD(20))), "opposite turned 20 degrees");

	/* Vertical rocket turning around (fallback axis branch). */
	{
		float up[3]   = { 0.0f, 0.0f, 1.0f };
		float down[3] = { 0.0f, 0.0f, -1.0f };

		vg_FBC_Steer(up, down, DEG2RAD(30), out);
		check(near(out[2], (float)cos(DEG2RAD(30))), "vertical opposite turns");
	}

	/* Zero limit / zero want: keep flying straight. */
	want[0] = 0.0f;
	want[1] = 1.0f;
	want[2] = 0.0f;
	vg_FBC_Steer(cur, want, 0.0f, out);
	check(near(out[0], 1.0f) && near(out[1], 0.0f), "zero limit keeps course");
	want[1] = 0.0f;
	vg_FBC_Steer(cur, want, DEG2RAD(30), out);
	check(near(out[0], 1.0f), "zero want keeps course");

	/* Output may alias the input. */
	{
		float d[3] = { 1.0f, 0.0f, 0.0f };

		want[0] = 0.0f;
		want[1] = 1.0f;
		want[2] = 0.0f;
		vg_FBC_Steer(d, want, DEG2RAD(90), d);
		check(near(d[0], 0.0f) && near(d[1], 1.0f), "aliasing ok");
	}
}

static void testHits(void)
{
	float s[3]   = { 0.0f, 0.0f, 0.0f };
	float e[3]   = { 100.0f, 0.0f, 0.0f };
	float ctr[3] = { 50.0f, 5.0f, 0.0f };
	float frac   = -1.0f;
	float dist   = -1.0f;
	float eye[3] = { 0.0f, 0.0f, 0.0f };
	float fwd[3] = { 1.0f, 0.0f, 0.0f };
	float p[3];

	check(vg_FBC_SegmentHitsSphere(s, e, ctr, 8.0f, &frac) == 1 && near(frac, 0.5f), "bullet passes rocket");
	check(vg_FBC_SegmentHitsSphere(s, e, ctr, 4.0f, NULL) == 0, "bullet misses small rocket");
	ctr[0] = -10.0f;
	ctr[1] = 0.0f;
	check(vg_FBC_SegmentHitsSphere(s, e, ctr, 8.0f, NULL) == 0, "behind muzzle not hit");
	ctr[0] = 150.0f;
	check(vg_FBC_SegmentHitsSphere(s, e, ctr, 8.0f, NULL) == 0, "beyond wall not hit");
	ctr[0] = 104.0f;
	check(vg_FBC_SegmentHitsSphere(s, e, ctr, 8.0f, &frac) == 1 && near(frac, 1.0f), "touching the end counts");
	check(vg_FBC_SegmentHitsSphere(s, s, s, 1.0f, NULL) == 1, "zero segment inside");

	/* Cone. */
	p[0] = 50.0f;
	p[1] = 10.0f;
	p[2] = 0.0f;
	check(vg_FBC_InViewCone(eye, fwd, p, 30.0f, 80.0f, &dist) == 1 && near(dist, (float)sqrt(2600.0)), "in cone");
	check(vg_FBC_InViewCone(eye, fwd, p, 5.0f, 80.0f, NULL) == 0, "outside narrow cone");
	check(vg_FBC_InViewCone(eye, fwd, p, 30.0f, 40.0f, NULL) == 0, "out of range");
	p[0] = -20.0f;
	p[1] = 0.0f;
	check(vg_FBC_InViewCone(eye, fwd, p, 89.0f, 80.0f, NULL) == 0, "behind is outside");
	check(vg_FBC_InViewCone(eye, fwd, eye, 10.0f, 80.0f, NULL) == 1, "on top counts");
	{
		float big[3] = { 10.0f, 0.0f, 0.0f };

		p[0] = 50.0f;
		p[1] = 10.0f;
		check(vg_FBC_InViewCone(eye, big, p, 30.0f, 80.0f, NULL) == 1, "unnormalised dir");
	}

	/* Fall-off. */
	check(near(vg_FBC_SplashFalloff(100.0f, 200.0f, 0.0f), 100.0f), "full at centre");
	check(near(vg_FBC_SplashFalloff(100.0f, 200.0f, 100.0f), 50.0f), "half way half damage");
	check(near(vg_FBC_SplashFalloff(100.0f, 200.0f, 200.0f), 0.0f), "zero at radius");
	check(near(vg_FBC_SplashFalloff(100.0f, 200.0f, 500.0f), 0.0f), "zero outside");
	check(near(vg_FBC_SplashFalloff(100.0f, 0.0f, 0.0f), 0.0f), "zero radius");
}

/* Re-parse decision of the party-panzer pattern (QA soak v0.13.0: an
 * empty pattern used to be re-parsed and warned about every frame). */
static void testPatternNeedsParse(void)
{
	check(vg_FBC_PatternNeedsParse(0, "", "") == 1, "first frame parses even an empty text");
	check(vg_FBC_PatternNeedsParse(1, "", "") == 0, "empty text parsed once, not again");
	check(vg_FBC_PatternNeedsParse(1, "", NULL) == 0, "NULL counts as empty");
	check(vg_FBC_PatternNeedsParse(1, "10001/01010", "10001/01010") == 0, "unchanged text kept");
	check(vg_FBC_PatternNeedsParse(1, "10001/01010", "010+111+010") == 1, "changed text re-parsed");
	check(vg_FBC_PatternNeedsParse(1, "abc", "ABC") == 0, "case-insensitive like Q_stricmp");
	check(vg_FBC_PatternNeedsParse(1, "111", "") == 1, "text cleared -> parse (and warn) once");
	check(vg_FBC_PatternNeedsParse(1, "11", "111") == 1, "prefix is a change");
	check(vg_FBC_PatternNeedsParse(0, "111", "111") == 1, "new map parses again");
}

/* v0.13.0 QA fix: armed dynamite needs its own kick bit (64), and a
 * kick of a planted one must undo the planted state. */
static void testDynamiteKick(void)
{
	check(vg_FBC_DynamiteKickBit(0) == 16, "unarmed dynamite keeps bit 16");
	check(vg_FBC_DynamiteKickBit(1) == 64, "armed dynamite needs bit 64");
	check((vg_FBC_DynamiteKickBit(1) & 63) == 0, "old 'kick everything' 63 does not cover armed dynamite");
	check((vg_FBC_DynamiteKickBit(1) & 127) != 0, "127 covers armed dynamite");
	check(vg_FBC_KickUnplants(1, 1) == 1, "planted armed dynamite: send defused, clear flag");
	check(vg_FBC_KickUnplants(1, 0) == 0, "armed but not planted: nothing to undo");
	check(vg_FBC_KickUnplants(0, 1) == 0, "stale flag on unarmed dynamite ignored");
	check(vg_FBC_KickUnplants(0, 0) == 0, "unarmed: nothing to undo");
}

int main(void)
{
	testPattern();
	testPatternNeedsParse();
	testDynamiteKick();
	testSteer();
	testHits();

	printf("fun explosives core: %d passed, %d failed\n", s_passed, s_failed);
	return s_failed ? 1 : 0;
}

/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * test_vg_fun_a.c — unit test of the SDK-free core of fun-mode group A
 * (src/game/g_vg_fun_a_core.c).
 *
 * Why these cases: the live uniform steal is only fair if "behind" is
 * really behind (wrap-around of the yaw, the cone edge, height ignored);
 * the pack throw must stay bit-for-bit stock with the stock knobs; the
 * adrenaline command must spend the charge bar exactly like a syringe
 * shot (else it becomes a free extra dose); the class masks follow the
 * vg_fun_doublejump_classes convention (0 = all).
 *
 * Build and run (tests/fun_a/run_tests.sh, CI job build-linux):
 *   cc -std=c90 -Wall -Wextra -pedantic -Werror -Isrc/game \
 *      tests/fun_a/test_vg_fun_a.c src/game/g_vg_fun_a_core.c -lm
 * Exit code 0 = all passed.
 */

#include <stdio.h>
#include <math.h>

#include "g_vg_fun_a_core.h"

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
	return fabs((double)a - (double)b) < 0.01 ? 1 : 0;
}

static void test_clamps(void)
{
	float nanv;
	float zero = 0.0f;

	check(vg_FunACore_ClampInt(5, 1, 3) == 3, "clamp int high");
	check(vg_FunACore_ClampInt(-5, 1, 3) == 1, "clamp int low");
	check(vg_FunACore_ClampInt(2, 1, 3) == 2, "clamp int inside");
	check(near(vg_FunACore_ClampFloat(20.0f, 0.5f, 10.0f), 10.0f), "clamp float high");
	check(near(vg_FunACore_ClampFloat(0.1f, 0.5f, 10.0f), 0.5f), "clamp float low");
	/* A NaN from a garbage float cvar must not slip through. */
	nanv = zero / zero;
	check(near(vg_FunACore_ClampFloat(nanv, 0.5f, 10.0f), 0.5f), "clamp float NaN -> low");
}

static void test_classes(void)
{
	int c;

	for (c = 0; c < VG_FUNA_NUM_CLASSES; c++)
	{
		check(vg_FunACore_ClassAllowed(0, c) == 1, "mask 0 allows every class");
	}
	check(vg_FunACore_ClassAllowed(0, 5) == 0, "class 5 never allowed");
	check(vg_FunACore_ClassAllowed(0, -1) == 0, "class -1 never allowed");
	check(vg_FunACore_ClassAllowed(31, 7) == 0, "full mask, bad class");
	check(vg_FunACore_ClassAllowed(2, 1) == 1, "medic bit allows medic");
	check(vg_FunACore_ClassAllowed(2, 0) == 0, "medic bit refuses soldier");
	check(vg_FunACore_ClassAllowed(16, 4) == 1, "covert bit allows covert ops");
	check(vg_FunACore_ClassAllowed(1 | 8, 3) == 1, "soldier+fieldops mask, fieldops");
	check(vg_FunACore_ClassAllowed(1 | 8, 2) == 0, "soldier+fieldops mask, engineer");
}

static void test_behind(void)
{
	float v[3] = { 0, 0, 0 };
	float t[3];

	/* Victim looks along +x (yaw 0), so his back points along -x. */
	t[0] = -50; t[1] = 0; t[2] = 0;
	check(vg_FunACore_IsBehind(0, v, t, 90) == 1, "straight behind");
	t[0] = 50;
	check(vg_FunACore_IsBehind(0, v, t, 90) == 0, "in front is not behind");
	t[0] = 0; t[1] = 50;
	check(vg_FunACore_IsBehind(0, v, t, 90) == 0, "side, narrow cone");
	check(vg_FunACore_IsBehind(0, v, t, 180) == 1, "side, 180 cone");
	/* 45 degrees off the back = exactly on the edge of a 90 cone. */
	t[0] = -50; t[1] = 49.9f;
	check(vg_FunACore_IsBehind(0, v, t, 90) == 1, "just inside the cone edge");
	t[1] = 52;
	check(vg_FunACore_IsBehind(0, v, t, 90) == 0, "just outside the cone edge");
	/* Yaw wrap-around: 450 = 90 (looks +y, back -y), -90 looks -y. */
	t[0] = 0; t[1] = -50;
	check(vg_FunACore_IsBehind(450, v, t, 90) == 1, "yaw 450 wraps to 90");
	t[1] = 50;
	check(vg_FunACore_IsBehind(-90, v, t, 90) == 1, "negative yaw");
	/* Back at yaw 180 + 179 = across the -180/180 seam. */
	t[0] = 50; t[1] = 0;
	check(vg_FunACore_IsBehind(179, v, t, 30) == 1, "seam at +-180");
	/* Height does not matter (thief on a step / crouching). */
	t[0] = -50; t[1] = 0; t[2] = 100;
	check(vg_FunACore_IsBehind(0, v, t, 90) == 1, "height ignored");
	/* Same spot: no direction, never "behind". */
	t[0] = 0; t[1] = 0; t[2] = 0;
	check(vg_FunACore_IsBehind(0, v, t, 180) == 0, "same spot is not behind");
}

static void test_pack(void)
{
	float out[3];

	/* Stock knobs: 75 along the view, +50 up (random add 0 here). */
	vg_FunACore_PackVelocity(0, 0, 30, 1, 0, 0, out);
	check(near(out[0], 75) && near(out[1], 0) && near(out[2], 50), "stock flat throw");
	/* Looking up 60 degrees, stock clamp 30. */
	vg_FunACore_PackVelocity(-60, 0, 30, 1, 0, 0, out);
	check(near(out[0], 64.95f) && near(out[2], 87.5f), "stock pitch clamp 30");
	/* Same look with the clamp opened to 89: a real lob. */
	vg_FunACore_PackVelocity(-60, 0, 89, 1, 0, 0, out);
	check(near(out[0], 37.5f) && near(out[2], 114.95f), "pitch 60 with clamp 89");
	/* Looking down: the pack drops short. */
	vg_FunACore_PackVelocity(60, 0, 89, 1, 0, 0, out);
	check(near(out[0], 37.5f) && near(out[2], -14.95f), "looking down");
	/* Multiplier scales the view part, not the stock hop. */
	vg_FunACore_PackVelocity(0, 90, 30, 2, 0, 0, out);
	check(near(out[0], 0) && near(out[1], 150) && near(out[2], 50), "scale 2, yaw 90");
	/* Extra lift and the random hop just add. */
	vg_FunACore_PackVelocity(0, 0, 30, 1, 100, -10, out);
	check(near(out[2], 140), "up 100, random -10");
}

static void test_charge(void)
{
	int t = -1;

	/* Full cost (coeff 1): needs a full bar, then the bar restarts. */
	check(vg_FunACore_ChargeSpend(10000, 0, 15000, 1.0f, &t) == 0 && t == -1, "full cost, bar not full");
	check(vg_FunACore_ChargeSpend(20000, 0, 15000, 1.0f, &t) == 1 && t == 20000, "full cost spent");
	/* Half cost (coeff 0.5): two shots from a full bar, no third. */
	check(vg_FunACore_ChargeSpend(20000, 0, 10000, 0.5f, &t) == 1 && t == 15000, "half cost, first shot");
	check(vg_FunACore_ChargeSpend(20000, 15000, 10000, 0.5f, &t) == 1 && t == 20000, "half cost, second shot");
	t = -1;
	check(vg_FunACore_ChargeSpend(20000, 20000, 10000, 0.5f, &t) == 0 && t == -1, "half cost, bar empty");
}

static void test_hold(void)
{
	check(vg_FunACore_HoldPercent(1000, 1000, 3000) == 0, "hold start 0%");
	check(vg_FunACore_HoldPercent(1000, 2500, 3000) == 50, "hold half 50%");
	check(vg_FunACore_HoldPercent(1000, 4000, 3000) == 100, "hold done 100%");
	check(vg_FunACore_HoldPercent(1000, 9000, 3000) == 100, "hold over 100%");
	check(vg_FunACore_HoldPercent(1000, 500, 3000) == 0, "clock before start 0%");
	check(vg_FunACore_HoldPercent(1000, 1000, 0) == 100, "zero duration counts as done");
}

int main(void)
{
	test_clamps();
	test_classes();
	test_behind();
	test_pack();
	test_charge();
	test_hold();

	printf("fun_a core: %d passed, %d failed\n", s_passed, s_failed);
	return s_failed ? 1 : 0;
}

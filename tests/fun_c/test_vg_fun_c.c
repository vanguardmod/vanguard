/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * test_vg_fun_c.c — unit test of the SDK-free rules behind the group-C
 * fun features (src/game/g_vg_fun_c_core.c): spree tiers, multikill
 * chains, the "fear" window, crazy-gravity picks and the metre
 * conversion of the killer info.
 *
 * Why it matters: these rules decide what every player reads in the
 * chat (a wrong modulo announces every kill, a window that never
 * closes makes every kill a "multi kill", a gravity outside the range
 * launches players into the sky). A game test with bots sees them only
 * by chance; here every boundary has a case.
 *
 * Build and run (tests/fun_c/run_tests.sh, CI job build-linux):
 *   cc -std=c90 -Wall -Wextra -pedantic -Werror -Isrc/game \
 *      tests/fun_c/test_vg_fun_c.c src/game/g_vg_fun_c_core.c
 * Exit code 0 = all passed.
 */

#include <stdio.h>

#include "g_vg_fun_c_core.h"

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

static void test_spree(void)
{
	check(vg_FunC_SpreeTier(4, 5) == 0, "spree: below the first step");
	check(vg_FunC_SpreeTier(5, 5) == 1, "spree: first step = tier 1");
	check(vg_FunC_SpreeTier(6, 5) == 0, "spree: between steps silent");
	check(vg_FunC_SpreeTier(10, 5) == 2, "spree: second step = tier 2");
	check(vg_FunC_SpreeTier(30, 5) == 6, "spree: tier 6");
	check(vg_FunC_SpreeTier(35, 5) == VG_SPREE_TIERS, "spree: capped at the last tier");
	check(vg_FunC_SpreeTier(500, 5) == VG_SPREE_TIERS, "spree: capped far beyond");
	check(vg_FunC_SpreeTier(1, 1) == 0 && vg_FunC_SpreeTier(2, 1) == 1, "spree: step < 2 treated as 2");
	check(vg_FunC_SpreeTier(0, 5) == 0 && vg_FunC_SpreeTier(-5, 5) == 0, "spree: no kills no tier");
	check(vg_FunC_SpreeTier(3, 3) == 1 && vg_FunC_SpreeTier(9, 3) == 3, "spree: other step");
}

static void test_multikill(void)
{
	check(vg_FunC_MultikillNext(0, 0, 1000, 3000) == 1, "multi: first kill starts a chain");
	check(vg_FunC_MultikillNext(1, 1000, 2000, 3000) == 2, "multi: inside the window");
	check(vg_FunC_MultikillNext(1, 1000, 4000, 3000) == 2, "multi: exactly at the window end still counts");
	check(vg_FunC_MultikillNext(1, 1000, 4001, 3000) == 1, "multi: 1 ms late restarts");
	check(vg_FunC_MultikillNext(4, 1000, 1500, 3000) == 5, "multi: long chain grows");
	check(vg_FunC_MultikillNext(3, 5000, 100, 3000) == 1, "multi: clock reset restarts");
	check(vg_FunC_MultikillNext(3, 1000, 1001, 0) == 1, "multi: window 0 never chains");
	check(vg_FunC_MultikillName(1) == -1 && vg_FunC_MultikillName(0) == -1, "multi name: single kill has none");
	check(vg_FunC_MultikillName(2) == 0, "multi name: double");
	check(vg_FunC_MultikillName(6) == VG_MULTIKILL_NAMES - 1, "multi name: biggest at 6");
	check(vg_FunC_MultikillName(60) == VG_MULTIKILL_NAMES - 1, "multi name: capped");
}

static void test_fear(void)
{
	check(vg_FunC_FearCounts(10000, 9000, 2000) == 1, "fear: inside the window");
	check(vg_FunC_FearCounts(10000, 8000, 2000) == 1, "fear: window end inclusive");
	check(vg_FunC_FearCounts(10000, 7999, 2000) == 0, "fear: too late");
	check(vg_FunC_FearCounts(10000, 9000, 0) == 0, "fear: off");
	check(vg_FunC_FearCounts(10000, 0, 2000) == 0, "fear: never hurt");
	check(vg_FunC_FearCounts(10000, 12000, 2000) == 0, "fear: future hurt time (clock reset)");
	check(vg_FunC_FearCounts(10000, 10000, 2000) == 1, "fear: same frame");
}

static void test_gravity(void)
{
	int i, v, ok = 1;

	/* Every pick stays in range, for many random inputs and ranges. */
	for (i = 0; i < 20000; i++)
	{
		v = vg_FunC_CrazyGravityPick(100, 1600, (i % 7) * 200, 200, 50, i * 7919, i * 104729);
		if (v < 100 || v > 1600 || v % 50 != 0)
		{
			ok = 0;
		}
	}
	check(ok, "gravity: always in range and rounded");

	ok = 1;
	for (i = 0; i < 5000; i++)
	{
		v = vg_FunC_CrazyGravityPick(105, 395, 0, 0, 50, i, i);
		if (v < 105 || v > 395)
		{
			ok = 0;
		}
	}
	check(ok, "gravity: rounding steps back into an odd range");

	/* Narrower than one rounding step: no rounding, still in range. */
	v = vg_FunC_CrazyGravityPick(410, 430, 0, 0, 50, 7, 7);
	check(v >= 410 && v <= 430, "gravity: range below one step");

	/* Min delta: both picks close to prev -> far end. */
	v = vg_FunC_CrazyGravityPick(100, 1600, 800, 300, 1, 700, 700);
	check(v == 100 || v == 1600, "gravity: too close twice jumps to the far end");
	check(vg_FunC_CrazyGravityPick(100, 1600, 1500, 300, 1, 1400, 1400) == 100, "gravity: far end is the lower one");
	check(vg_FunC_CrazyGravityPick(100, 1600, 200, 300, 1, 0, 0) == 1600, "gravity: far end is the upper one");
	/* Second pick used when it is far enough. */
	check(vg_FunC_CrazyGravityPick(100, 1600, 800, 300, 1, 700, 0) == 100, "gravity: second pick used");
	/* Swapped bounds and negative random numbers. */
	v = vg_FunC_CrazyGravityPick(900, 300, 0, 0, 1, -5, -6);
	check(v >= 300 && v <= 900, "gravity: swapped bounds, negative rnd");
	check(vg_FunC_CrazyGravityPick(500, 500, 500, 100, 50, 3, 4) == 500, "gravity: single-value range");
}

static void test_metres(void)
{
	check(vg_FunC_Metres(400.0f, 40.0f) == 10, "metres: exact");
	check(vg_FunC_Metres(419.0f, 40.0f) == 10 && vg_FunC_Metres(420.0f, 40.0f) == 11, "metres: rounding");
	check(vg_FunC_Metres(-400.0f, 40.0f) == 10, "metres: negative input");
	check(vg_FunC_Metres(12.0f, 0.0f) == 12, "metres: bad scale counts as 1");
}

int main(void)
{
	test_spree();
	test_multikill();
	test_fear();
	test_gravity();
	test_metres();
	printf("fun_c core: %d passed, %d failed\n", s_passed, s_failed);
	return s_failed ? 1 : 0;
}

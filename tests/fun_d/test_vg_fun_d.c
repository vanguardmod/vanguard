/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * test_vg_fun_d.c — unit test of the SDK-free rules of the fun-mode
 * group D (src/game/g_vg_fun_d_core.c): play dead, poison syringes,
 * dog tags, hurt speed.
 *
 * Why it matters: these numbers decide fights ("he got up too early",
 * "the poison killed me at 1 HP", "my tag did not count"). Every rule
 * documented in g_vg_fun_d_core.h has a case here, including the
 * clamps that protect against odd admin values.
 *
 * Build and run (tests/fun_d/run_tests.sh, CI job build-linux):
 *   cc -std=c90 -Wall -Wextra -pedantic -Werror -Isrc/game \
 *      tests/fun_d/test_vg_fun_d.c src/game/g_vg_fun_d_core.c
 * Exit code 0 = all passed.
 */

#include <stdio.h>
#include <math.h>

#include "g_vg_fun_d_core.h"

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
	return fabs((double)a - (double)b) < 0.0005;
}

static void test_class_mask(void)
{
	check(vg_FunDCore_ClassAllowed(0, 3) == 1, "mask 0 allows every class");
	check(vg_FunDCore_ClassAllowed(0, -1) == 1, "mask 0 allows even a bad class");
	check(vg_FunDCore_ClassAllowed(1, 0) == 1, "bit 1 = soldier (class 0)");
	check(vg_FunDCore_ClassAllowed(1, 1) == 0, "bit 1 does not allow medic");
	check(vg_FunDCore_ClassAllowed(2 | 16, 4) == 1, "medic+covert allows covert ops");
	check(vg_FunDCore_ClassAllowed(2 | 16, 2) == 0, "medic+covert refuses engineer");
	check(vg_FunDCore_ClassAllowed(31, -1) == 0, "negative class refused by a mask");
	check(vg_FunDCore_ClassAllowed(-1, 31) == 0, "class 31 refused (no undefined shift)");
	check(vg_FunDCore_ClassAllowed(-1, 40) == 0, "class 40 refused");
}

static void test_hurtspeed(void)
{
	/* defaults: start 50 %, floor 0.6, 100 HP */
	check(near(vg_FunDCore_HurtSpeedScale(100, 100, 50, 0.6f), 1.0f), "full health = 1.0");
	check(near(vg_FunDCore_HurtSpeedScale(50, 100, 50, 0.6f), 1.0f), "exactly at start = 1.0");
	check(near(vg_FunDCore_HurtSpeedScale(25, 100, 50, 0.6f), 0.8f), "half way = 0.8");
	check(near(vg_FunDCore_HurtSpeedScale(0, 100, 50, 0.6f), 0.6f), "0 HP = floor");
	check(near(vg_FunDCore_HurtSpeedScale(-30, 100, 50, 0.6f), 0.6f), "negative HP = floor");
	check(near(vg_FunDCore_HurtSpeedScale(1, 100, 50, 0.6f), 0.608f), "1 HP just above floor");
	/* medic with 140 max: threshold 70 */
	check(near(vg_FunDCore_HurtSpeedScale(70, 140, 50, 0.6f), 1.0f), "140 max: 70 = start");
	check(near(vg_FunDCore_HurtSpeedScale(35, 140, 50, 0.6f), 0.8f), "140 max: 35 = 0.8");
	/* clamps */
	check(near(vg_FunDCore_HurtSpeedScale(0, 100, 50, 0.0f), 0.1f), "floor clamped to 0.1");
	check(near(vg_FunDCore_HurtSpeedScale(0, 100, 50, 5.0f), 1.0f), "floor clamped to 1.0 = off");
	check(near(vg_FunDCore_HurtSpeedScale(99, 100, 500, 0.5f), 0.995f), "start clamped to 100 %");
	check(near(vg_FunDCore_HurtSpeedScale(0, 100, 0, 0.5f), 0.5f), "start clamped to 1 %: 0 HP = floor");
	check(near(vg_FunDCore_HurtSpeedScale(1, 100, 0, 0.5f), 1.0f), "start 1 %: 1 HP = full speed");
	check(near(vg_FunDCore_HurtSpeedScale(10, 0, 50, 0.5f), 1.0f), "max 0 = no slowdown");
	check(near(vg_FunDCore_HurtSpeedScale(150, 100, 50, 0.5f), 1.0f), "overhealed = 1.0");
}

static void test_poison(void)
{
	check(vg_FunDCore_PoisonTickDamage(100, 5, 1) == 5, "lethal: full tick");
	check(vg_FunDCore_PoisonTickDamage(3, 5, 1) == 5, "lethal: tick may kill");
	check(vg_FunDCore_PoisonTickDamage(100, 5, 0) == 5, "non-lethal high HP: full tick");
	check(vg_FunDCore_PoisonTickDamage(4, 5, 0) == 3, "non-lethal: stops at 1 HP");
	check(vg_FunDCore_PoisonTickDamage(6, 5, 0) == 5, "non-lethal: 6 -> 1");
	check(vg_FunDCore_PoisonTickDamage(1, 5, 0) == 0, "non-lethal at 1 HP: no tick");
	check(vg_FunDCore_PoisonTickDamage(0, 5, 0) == 0, "non-lethal at 0 HP: no tick");
	check(vg_FunDCore_PoisonTickDamage(50, 0, 1) == 0, "0 damage = no tick");
	check(vg_FunDCore_PoisonTickDamage(50, -3, 1) == 0, "negative damage = no tick");

	check(vg_FunDCore_PoisonExpired(5000, 0) == 0, "end 0 = never expires");
	check(vg_FunDCore_PoisonExpired(999999, 0) == 0, "end 0 = never expires (late)");
	check(vg_FunDCore_PoisonExpired(4999, 5000) == 0, "before end");
	check(vg_FunDCore_PoisonExpired(5000, 5000) == 1, "at end");
	check(vg_FunDCore_PoisonExpired(6000, 5000) == 1, "after end");
	/* credit of the poisoning medic (QA review v0.13.0) */
	check(vg_FunDCore_PoisonCredit(1, 1200, 1200, 1, 1) == 1, "same medic, same team: credited");
	check(vg_FunDCore_PoisonCredit(0, 1200, 1200, 1, 1) == 0, "medic gone: world");
	check(vg_FunDCore_PoisonCredit(1, 9000, 1200, 1, 1) == 0, "slot taken over by a newcomer: world");
	check(vg_FunDCore_PoisonCredit(1, 1200, 1200, 2, 1) == 0, "medic switched team: world (no teamkill)");
	check(vg_FunDCore_PoisonCredit(1, 1200, 1200, 3, 1) == 0, "medic went spectator: world");
}

static void test_playdead(void)
{
	/* min 1000 ms, max 30 s, lay down at t=10000 */
	check(vg_FunDCore_PlaydeadState(10000, 10000, 1000, 30) == VG_PD_STAY, "just lay down: stay");
	check(vg_FunDCore_PlaydeadState(10999, 10000, 1000, 30) == VG_PD_STAY, "999 ms: stay");
	check(vg_FunDCore_PlaydeadState(11000, 10000, 1000, 30) == VG_PD_MAY_GET_UP, "1000 ms: may get up");
	check(vg_FunDCore_PlaydeadState(39999, 10000, 1000, 30) == VG_PD_MAY_GET_UP, "29.999 s: may get up");
	check(vg_FunDCore_PlaydeadState(40000, 10000, 1000, 30) == VG_PD_FORCE_GET_UP, "30 s: forced");
	check(vg_FunDCore_PlaydeadState(99999, 10000, 1000, 0) == VG_PD_MAY_GET_UP, "max 0: never forced");
	check(vg_FunDCore_PlaydeadState(10000, 10000, 0, 30) == VG_PD_MAY_GET_UP, "min 0: up at once");
	/* admin sets max (1 s) below min (5 s): never stuck */
	check(vg_FunDCore_PlaydeadState(11000, 10000, 5000, 1) == VG_PD_FORCE_GET_UP, "max < min: max wins");
	check(vg_FunDCore_PlaydeadState(10500, 10000, 5000, 1) == VG_PD_STAY, "max < min: stay before max");
}

static void test_tags(void)
{
	/* teams as in the game: 1 axis, 2 allies, 3 spectator, 0 free */
	check(vg_FunDCore_TagOutcome(2, 1, 0, 1) == VG_TAG_CONFIRM, "allied picks axis tag: confirm");
	check(vg_FunDCore_TagOutcome(1, 2, 0, 0) == VG_TAG_CONFIRM, "axis picks allied tag: confirm (deny off)");
	check(vg_FunDCore_TagOutcome(1, 1, 0, 1) == VG_TAG_DENY, "team mate: deny");
	check(vg_FunDCore_TagOutcome(1, 1, 0, 0) == VG_TAG_IGNORE, "team mate, deny off: ignore");
	/* v0.13.0 decision: the victim himself counts like a team mate (his
	 * team equals the tag team), so he denies his own tag after respawn. */
	check(vg_FunDCore_TagOutcome(2, 2, 1, 1) == VG_TAG_DENY, "victim himself (same team): deny");
	/* Bug fix (v0.13.x): the victim switched team after his death (a bot
	 * rebalanced to the other side, or /team). The identity is checked
	 * before the team, so his own tag is still a deny, never a confirm. */
	check(vg_FunDCore_TagOutcome(1, 2, 1, 1) == VG_TAG_DENY, "own tag after team switch: deny");
	check(vg_FunDCore_TagOutcome(2, 1, 1, 1) == VG_TAG_DENY, "own tag after team switch (other way): deny");
	/* ... and with deny off he just walks over it like any team mate. */
	check(vg_FunDCore_TagOutcome(1, 2, 1, 0) == VG_TAG_IGNORE, "own tag after team switch, deny off: ignore");
	/* Identity does not override "no team" (spectators never pick up). */
	check(vg_FunDCore_TagOutcome(0, 2, 1, 1) == VG_TAG_IGNORE, "own tag, collector without team: ignore");
	check(vg_FunDCore_TagOutcome(0, 1, 0, 1) == VG_TAG_IGNORE, "no team: ignore");
	check(vg_FunDCore_TagOutcome(1, 0, 0, 1) == VG_TAG_IGNORE, "tag without team: ignore");
	check(vg_FunDCore_TagOutcome(-1, 2, 0, 1) == VG_TAG_IGNORE, "negative team: ignore");
}

static void test_rank(void)
{
	int counts[6] = { 2, 5, 0, 5, 1, -1 };
	int order[6];

	vg_FunDCore_RankDescending(counts, 6, order);
	check(order[0] == 1 && order[1] == 3, "5,5 first, lower index first (stable)");
	check(order[2] == 0 && order[3] == 4, "then 2, then 1");
	check(order[4] == 2 && order[5] == 5, "then 0, then -1 (not connected) last");

	vg_FunDCore_RankDescending(counts, 0, order);
	check(order[0] == 1, "n 0 touches nothing");
}

static void test_clamps(void)
{
	check(vg_FunDCore_ClampInt(5, 1, 10) == 5, "int inside");
	check(vg_FunDCore_ClampInt(-5, 1, 10) == 1, "int low");
	check(vg_FunDCore_ClampInt(50, 1, 10) == 10, "int high");
	check(near(vg_FunDCore_ClampFloat(0.05f, 0.1f, 1.0f), 0.1f), "float low");
	check(near(vg_FunDCore_ClampFloat(2.0f, 0.1f, 1.0f), 1.0f), "float high");
}

int main(void)
{
	test_class_mask();
	test_hurtspeed();
	test_poison();
	test_playdead();
	test_tags();
	test_rank();
	test_clamps();

	printf("fun_d core: %d passed, %d failed\n", s_passed, s_failed);
	return s_failed ? 1 : 0;
}

/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * test_cg_vg_poison.c — unit test of the poison screen vignette rules
 * (src/cgame/cg_vg_poison_core.c): gate, fade timing, alpha.
 *
 * Why it matters: the gate is the cup lock of a client-side overlay (a
 * cup player must never see a fun effect), and the fade/alpha decide
 * whether the overlay pops, flickers or covers the screen. Every rule in
 * cg_vg_poison_core.h has a case here.
 *
 * Build and run (tests/fun_d/run_tests.sh, CI job build-linux):
 *   cc -std=c90 -Wall -Wextra -pedantic -Werror -Isrc/cgame \
 *      tests/fun_d/test_cg_vg_poison.c src/cgame/cg_vg_poison_core.c -lm
 * Exit code 0 = all passed.
 */

#include <stdio.h>
#include <string.h>
#include <math.h>

#include "cg_vg_poison_core.h"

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

/* A poisoned, living, normally moving player on a fun server with the
 * feature on, no menu: the one state that shows the vignette. */
static cg_vgpo_gate_t base_gate(void)
{
	cg_vgpo_gate_t g;

	memset(&g, 0, sizeof(g));
	g.vgFun         = 1;
	g.poisonFeature = 1;
	g.poisonedBit   = 1;
	g.alive         = 1;
	g.pmNormal      = 1;
	return g;
}

static void test_gate(void)
{
	cg_vgpo_gate_t g;

	g = base_gate();
	check(CG_VGPoisonCore_Wanted(&g) == 1, "poisoned player on a fun server: wanted");
	check(CG_VGPoisonCore_Wanted(NULL) == 0, "NULL gate: off");

	/* cup lock */
	g = base_gate(); g.vgFun = 0;
	check(CG_VGPoisonCore_Wanted(&g) == 0, "cup mode (vg_fun 0): off even with the bit");
	g = base_gate(); g.poisonFeature = 0;
	check(CG_VGPoisonCore_Wanted(&g) == 0, "vg_fun_poison 0: off even with the bit");
	g = base_gate(); g.vgFun = 0; g.poisonFeature = 0;
	check(CG_VGPoisonCore_Wanted(&g) == 0, "both off: off");

	/* viewed player */
	g = base_gate(); g.poisonedBit = 0;
	check(CG_VGPoisonCore_Wanted(&g) == 0, "not poisoned: off");
	g = base_gate(); g.alive = 0;
	check(CG_VGPoisonCore_Wanted(&g) == 0, "dead: off");
	g = base_gate(); g.pmNormal = 0;
	check(CG_VGPoisonCore_Wanted(&g) == 0, "not PM_NORMAL (dead / spectator move): off");

	/* screens */
	g = base_gate(); g.intermission = 1;
	check(CG_VGPoisonCore_Wanted(&g) == 0, "intermission: off");
	g = base_gate(); g.limboMenu = 1;
	check(CG_VGPoisonCore_Wanted(&g) == 0, "limbo menu open: off");
	g = base_gate(); g.demoFreeCam = 1;
	check(CG_VGPoisonCore_Wanted(&g) == 0, "demo free cam: off");

	/* spectating */
	g = base_gate(); g.following = 1;
	check(CG_VGPoisonCore_Wanted(&g) == 1, "spectator following a poisoned player: wanted");
	g = base_gate(); g.limbo = 1; g.following = 1;
	check(CG_VGPoisonCore_Wanted(&g) == 1, "limbo follow of a poisoned team mate: wanted");
	g = base_gate(); g.limbo = 1; g.following = 0;
	check(CG_VGPoisonCore_Wanted(&g) == 0, "limbo without follow (stale copied bit): off");
	g = base_gate(); g.limbo = 1; g.following = 1; g.limboMenu = 1;
	check(CG_VGPoisonCore_Wanted(&g) == 0, "limbo follow but limbo menu open: off");
}

static void test_fade(void)
{
	float f;
	int   i;

	/* exact timing: 200 ms from 0 to 1 and back */
	check(near(CG_VGPoisonCore_Fade(0.0f, 1, 100), 0.5f), "100 ms in: half");
	check(near(CG_VGPoisonCore_Fade(0.0f, 1, CG_VGPO_FADE_MS), 1.0f), "200 ms in: full");
	check(near(CG_VGPoisonCore_Fade(1.0f, 0, 50), 0.75f), "50 ms out: three quarters");
	check(near(CG_VGPoisonCore_Fade(1.0f, 0, CG_VGPO_FADE_MS), 0.0f), "200 ms out: gone");

	/* frame by frame at 125 fps (8 ms): full after 25 frames, not before */
	f = 0.0f;
	for (i = 0; i < 24; i++)
	{
		f = CG_VGPoisonCore_Fade(f, 1, 8);
	}
	check(f < 1.0f && f > 0.9f, "24 frames of 8 ms: almost full");
	f = CG_VGPoisonCore_Fade(f, 1, 8);
	check(near(f, 1.0f), "25 frames of 8 ms = 200 ms: full");

	/* clamps */
	check(near(CG_VGPoisonCore_Fade(0.9f, 1, 5000), 1.0f), "hitch: clamped to 1");
	check(near(CG_VGPoisonCore_Fade(0.1f, 0, 5000), 0.0f), "hitch out: clamped to 0");
	check(near(CG_VGPoisonCore_Fade(0.4f, 1, -30), 0.4f), "negative frame time counts as 0");
	check(near(CG_VGPoisonCore_Fade(1.0f, 1, 16), 1.0f), "stays full while wanted");
	check(near(CG_VGPoisonCore_Fade(0.0f, 0, 16), 0.0f), "stays off while not wanted");
	check(near(CG_VGPoisonCore_Fade(7.0f, 1, 0), 1.0f), "out-of-range level clamped high");
	check(near(CG_VGPoisonCore_Fade(-3.0f, 0, 0), 0.0f), "out-of-range level clamped low");

	/* a poison that ends half way fades back from where it was */
	f = CG_VGPoisonCore_Fade(0.0f, 1, 60);
	f = CG_VGPoisonCore_Fade(f, 0, 30);
	check(near(f, 0.15f), "fade reverses from the current level");
}

static void test_alpha(void)
{
	int   t;
	float a, lo = 2.0f, hi = -1.0f;

	check(CG_VGPoisonCore_Alpha(0.0f, 1.0f, 0) == 0.0f, "fade 0: nothing drawn");
	check(CG_VGPoisonCore_Alpha(1.0f, 0.0f, 0) == 0.0f, "cvar 0: nothing drawn");
	check(CG_VGPoisonCore_Alpha(1.0f, -1.0f, 0) == 0.0f, "negative cvar: nothing drawn");

	/* pulse peak at phase 0, trough at half period */
	check(near(CG_VGPoisonCore_Alpha(1.0f, 1.0f, 0), 1.0f), "peak = full");
	check(near(CG_VGPoisonCore_Alpha(1.0f, 1.0f, CG_VGPO_PULSE_MS / 2), 1.0f - CG_VGPO_PULSE_DEPTH),
	      "trough = 1 - depth");
	check(near(CG_VGPoisonCore_Alpha(1.0f, 1.0f, CG_VGPO_PULSE_MS), 1.0f), "period repeats");

	/* strength scales, and is clamped to 1 (a typo cannot make it opaque) */
	check(near(CG_VGPoisonCore_Alpha(1.0f, 0.5f, 0), 0.5f), "cvar 0.5 halves it");
	check(near(CG_VGPoisonCore_Alpha(1.0f, 5.0f, 0), 1.0f), "cvar 5 clamped to 1");
	check(near(CG_VGPoisonCore_Alpha(0.5f, 1.0f, 0), 0.5f), "fade scales it");
	check(near(CG_VGPoisonCore_Alpha(3.0f, 1.0f, 0), 1.0f), "fade above 1 clamped");

	/* over a whole period the pulse stays inside [1 - depth, 1] */
	for (t = 0; t < CG_VGPO_PULSE_MS; t += 7)
	{
		a = CG_VGPoisonCore_Alpha(1.0f, 1.0f, t);
		if (a < lo)
		{
			lo = a;
		}
		if (a > hi)
		{
			hi = a;
		}
	}
	check(lo >= 1.0f - CG_VGPO_PULSE_DEPTH - 0.0005f && hi <= 1.0f, "pulse stays in range");

	/* long matches and odd times */
	check(near(CG_VGPoisonCore_Alpha(1.0f, 1.0f, 3600000), 1.0f), "one hour in: still a valid peak");
	a = CG_VGPoisonCore_Alpha(1.0f, 1.0f, -400);
	check(a >= 1.0f - CG_VGPO_PULSE_DEPTH - 0.0005f && a <= 1.0f, "negative time stays in range");
}

int main(void)
{
	test_gate();
	test_fade();
	test_alpha();

	printf("cg_vg_poison: %d passed, %d failed\n", s_passed, s_failed);
	return s_failed ? 1 : 0;
}

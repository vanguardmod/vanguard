/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 *
 * VanguardMod is built on ETLegacy (https://www.etlegacy.com),
 * which is licensed under GPL-3.0-or-later.
 */

/*
 * cg_vg_poison_core.c — SDK-free rules of the poison screen vignette.
 * Contracts: cg_vg_poison_core.h. Unit test: tests/fun_d/test_cg_vg_poison.c.
 */

#include <math.h>

#include "cg_vg_poison_core.h"

int CG_VGPoisonCore_Wanted(const cg_vgpo_gate_t *g)
{
	if (!g)
	{
		return 0;
	}
	/* Cup lock first: whatever the playerState carries, a server that
	 * does not announce fun mode + poison never gets the overlay. */
	if (!g->vgFun || !g->poisonFeature)
	{
		return 0;
	}
	/* Screens the overlay must stay off (the task list of the feature:
	 * not in the limbo menu, intermission or demo free cam). */
	if (g->intermission || g->limboMenu || g->demoFreeCam)
	{
		return 0;
	}
	/* Limbo without follow: the playerState may still hold a bit copied
	 * from the last followed player (g_active.c copies the whole ps and
	 * StopFollowing in limbo does not rebuild it), so do not trust it. */
	if (g->limbo && !g->following)
	{
		return 0;
	}
	/* The viewed player must be a living, normally moving victim. The
	 * server clears the bit on death anyway; these guard the frames in
	 * between and any stale copy. */
	if (!g->poisonedBit || !g->alive || !g->pmNormal)
	{
		return 0;
	}
	return 1;
}

float CG_VGPoisonCore_Fade(float level, int wanted, int frameMs)
{
	float step;

	if (frameMs < 0)
	{
		frameMs = 0;
	}
	step = (float)frameMs / (float)CG_VGPO_FADE_MS;

	if (wanted)
	{
		level += step;
	}
	else
	{
		level -= step;
	}
	if (level < 0.0f)
	{
		level = 0.0f;
	}
	else if (level > 1.0f)
	{
		level = 1.0f;
	}
	return level;
}

float CG_VGPoisonCore_Alpha(float fade, float strength, int timeMs)
{
	double phase;
	float  pulse, a;

	if (fade <= 0.0f || strength <= 0.0f)
	{
		return 0.0f;
	}
	if (fade > 1.0f)
	{
		fade = 1.0f;
	}
	if (strength > 1.0f)
	{
		strength = 1.0f;
	}

	/* Pulse: 1 at phase 0, (1 - depth) at half period, smooth cosine in
	 * between. The modulo keeps the double small for long matches;
	 * negative times (should not happen) are folded the same way. */
	phase = (double)(timeMs % CG_VGPO_PULSE_MS) / (double)CG_VGPO_PULSE_MS;
	pulse = 1.0f - CG_VGPO_PULSE_DEPTH * (float)(0.5 - 0.5 * cos(phase * 6.283185307179586));

	a = fade * strength * pulse;
	if (a < 0.0f)
	{
		a = 0.0f;
	}
	else if (a > 1.0f)
	{
		a = 1.0f;
	}
	return a;
}

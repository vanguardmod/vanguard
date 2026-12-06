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
 * cg_vg_poison_core.h — the SDK-free rules of the poison screen
 * vignette (fun mode "poison syringes", cg_vg_poison.c): when may it be
 * drawn, how fast does it fade, how strong is it.
 *
 * Why a separate core: the gate decides whether a cup player can ever
 * see a fun-mode overlay, and the fade decides whether it flickers. Both
 * are pure functions pinned by a unit test
 * (tests/fun_d/test_cg_vg_poison.c, C90 -pedantic -Werror), the same
 * split as src/game/g_vg_fun_d_core.c. Nothing here includes an SDK
 * header; cg_vg_poison.c passes plain numbers in.
 */

#ifndef VANGUARD_CGAME_CG_VG_POISON_CORE_H
#define VANGUARD_CGAME_CG_VG_POISON_CORE_H

/** Fade-in and fade-out time in ms (0 -> full or full -> 0). */
#define CG_VGPO_FADE_MS      200

/** Period of the gentle pulse in ms (one "breath" of the vignette). */
#define CG_VGPO_PULSE_MS     1600

/** Pulse depth: the alpha swings between (1 - depth) and 1 of the faded value. */
#define CG_VGPO_PULSE_DEPTH  0.2f

/**
 * @brief Everything the gate needs, as plain numbers. 1 = yes, 0 = no.
 */
typedef struct
{
	int vgFun;           /* CS_VG_FUN "vg_fun" != 0 (0 = cup mode) */
	int poisonFeature;   /* CS_VG_FUN "vg_fun_poison" != 0 */
	int poisonedBit;     /* snapshot playerState has STAT_VG_POISONED */
	int alive;           /* snapshot playerState health > 0 */
	int pmNormal;        /* snapshot pm_type == PM_NORMAL */
	int limbo;           /* PMF_LIMBO set */
	int following;       /* PMF_FOLLOW set (spectator / limbo follow) */
	int intermission;    /* pm_type == PM_INTERMISSION */
	int limboMenu;       /* the limbo menu is open (cg.showGameView) */
	int demoFreeCam;     /* demo free cam or weapon cam is rendering */
} cg_vgpo_gate_t;

/**
 * @brief Should the vignette be heading towards full strength right now?
 *
 * Yes only when: fun mode and the poison feature are on (from the
 * server's CS_VG_FUN, so a cup server never shows it, whatever the
 * playerState says); the viewed player (own or followed) carries the
 * poison bit, is alive and in normal movement; and no screen is up that
 * the overlay must not cover (limbo menu, intermission, demo free cam).
 * A limbo player who is not following anybody is refused as well: after
 * a limbo follow ends, his playerState can still hold the copied bit of
 * the player he watched until he respawns.
 *
 * @return 1 = fade in / stay, 0 = fade out / stay off
 */
int CG_VGPoisonCore_Wanted(const cg_vgpo_gate_t *g);

/**
 * @brief Move the fade level (0..1) towards the target by one frame.
 *
 * Linear, CG_VGPO_FADE_MS from 0 to 1 and back, so a poison that starts
 * or ends shows within a fifth of a second and never pops. frameMs is
 * cgame's frame time; negative values (time going backwards after a
 * demo seek or a map change) count as 0 and huge values (hitch, map
 * load) simply finish the fade. The result is always clamped to 0..1.
 *
 * @param level   current fade level
 * @param wanted  1 = towards 1, 0 = towards 0 (CG_VGPoisonCore_Wanted)
 * @param frameMs elapsed ms since the last frame
 * @return new fade level
 */
float CG_VGPoisonCore_Fade(float level, int wanted, int frameMs);

/**
 * @brief Final alpha multiplier for the vignette picture.
 *
 * fade (0..1) times the player's strength cvar (cg_vg_poisonVignette,
 * clamped to 0..1, so a typo like 5 can not make it opaque) times a
 * gentle pulse that breathes between 1 - CG_VGPO_PULSE_DEPTH and 1 every
 * CG_VGPO_PULSE_MS (from timeMs). The picture's own alpha (about 100/255
 * at the edges, 0 in the centre) is then multiplied by this, so even at
 * full strength the centre stays clear.
 *
 * @return 0..1; 0 means "do not draw at all"
 */
float CG_VGPoisonCore_Alpha(float fade, float strength, int timeMs);

#endif /* VANGUARD_CGAME_CG_VG_POISON_CORE_H */

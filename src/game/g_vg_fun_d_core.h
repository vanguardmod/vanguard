/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * g_vg_fun_d_core.h — the SDK-free rules of four fun-mode features:
 * play dead, poison syringes, dog tags and the health-based slowdown
 * ("hurt speed").
 *
 * Why a separate core: these are the decisions that players will argue
 * about ("why could I not get up?", "why did the poison not kill
 * him?", "why did my tag not count?"), so they are pure functions
 * pinned by unit tests (tests/fun_d/test_vg_fun_d.c, C90, -pedantic
 * -Werror), the same split as g_vg_funmap_core.c / g_vg_link_core.c.
 * Nothing here may include an SDK header; the game glue in
 * g_vg_fun_d.c and the four feature files pass plain numbers in.
 *
 * Clean-room note: the features exist in other ET mods (play dead in
 * Jaymod/ETPub/N!tmod, poison in ETPub/Jaymod, dog tags in NoQuarter,
 * health speed in ETPub). Only their public behaviour descriptions
 * were used (vanguard-dev research/fun-feature-catalogue.md); the
 * formulas below are our own.
 */

#ifndef VANGUARD_GAME_G_VG_FUN_D_CORE_H
#define VANGUARD_GAME_G_VG_FUN_D_CORE_H

/* ------------------------------------------------------------------ */
/* Shared                                                             */
/* ------------------------------------------------------------------ */

/**
 * @brief Class bitmask test, same convention as vg_fun_doublejump_classes:
 *        mask 0 = every class, otherwise bit (1 << playerClass) must be
 *        set (1 soldier, 2 medic, 4 engineer, 8 field ops, 16 covert ops).
 *        Out-of-range classes (negative / >= 31) are never allowed by a
 *        non-zero mask, so a garbage class can not slip through.
 * @return 1 allowed, 0 not allowed
 */
int vg_FunDCore_ClassAllowed(int mask, int playerClass);

/** @brief Integer clamp (lo <= hi assumed). */
int vg_FunDCore_ClampInt(int v, int lo, int hi);

/** @brief Float clamp (lo <= hi assumed). */
float vg_FunDCore_ClampFloat(float v, float lo, float hi);

/* ------------------------------------------------------------------ */
/* Hurt speed (health-based slowdown)                                 */
/* ------------------------------------------------------------------ */

/**
 * @brief Speed factor for a player with health hp of maxHp.
 *
 * Linear ramp: at or above startPct % of maxHp the factor is 1.0 (no
 * slowdown); below it the factor falls linearly to floorScale at 0 HP.
 * So with startPct 50 and floorScale 0.6 a 100-HP soldier runs at full
 * speed down to 50 HP, at 0.8 at 25 HP and at 0.6 at 0 HP.
 *
 * Why linear and why health, not damage taken: it is the simplest rule
 * a player can feel and predict ("the lower my HP bar, the slower"),
 * and health is a networked stat, so the result never depends on
 * hidden server state.
 *
 * Inputs are clamped: startPct to 1..100, floorScale to 0.1..1.0,
 * maxHp <= 0 or hp > maxHp give 1.0, hp < 0 counts as 0.
 */
float vg_FunDCore_HurtSpeedScale(int hp, int maxHp, int startPct, float floorScale);

/* ------------------------------------------------------------------ */
/* Poison                                                             */
/* ------------------------------------------------------------------ */

/**
 * @brief Damage one poison tick may deal to a player with hp health.
 *
 * lethal != 0: the full tickDamage (the tick can kill).
 * lethal == 0: never takes the victim below 1 HP; returns 0 when the
 *              victim already has 1 HP or less, so the caller can skip
 *              G_Damage entirely (no pain sound for a 0-damage tick).
 * tickDamage <= 0 returns 0.
 */
int vg_FunDCore_PoisonTickDamage(int hp, int tickDamage, int lethal);

/**
 * @brief Is the poison over at time now?
 *
 * endTime 0 means "no time limit" (vg_fun_poison_duration 0: the poison
 * lasts until it is cured or the victim dies). Otherwise over once
 * now >= endTime.
 * @return 1 over, 0 still active
 */
int vg_FunDCore_PoisonExpired(int now, int endTime);

/**
 * @brief May the poisoning medic still be credited for a poison tick?
 *        Only if he is connected, still the same person in that slot
 *        (connect time unchanged) and still on the team he poisoned
 *        from. Else the tick credits the world: a newcomer in the slot
 *        must not get the kill, and a medic who switched to the victim's
 *        team must not turn the poison death into a teamkill.
 * @return 1 = credit the medic, 0 = credit the world
 */
int vg_FunDCore_PoisonCredit(int connected, int connectTimeNow, int connectTimeAtInject, int teamNow, int teamAtInject);

/* ------------------------------------------------------------------ */
/* Play dead                                                          */
/* ------------------------------------------------------------------ */

/** Result of vg_FunDCore_PlaydeadState. */
typedef enum
{
	VG_PD_STAY = 0,     /* keep lying: the minimum time has not passed yet */
	VG_PD_MAY_GET_UP,   /* the player may get up (jump / fire / command)   */
	VG_PD_FORCE_GET_UP  /* the maximum time is over: get up automatically  */
} vg_pd_state_t;

/**
 * @brief Where a play-dead player stands at time now.
 *
 * startTime: level.time when he lay down.
 * minMs:     minimum lying time before getting up is allowed (anti
 *            spam: no "drop and pop" peeking), 0 = at once.
 * maxSec:    automatic get-up after this many seconds, 0 = no limit.
 * The maximum wins over the minimum if an admin sets max < min.
 */
vg_pd_state_t vg_FunDCore_PlaydeadState(int now, int startTime, int minMs, int maxSec);

/* ------------------------------------------------------------------ */
/* Dog tags                                                           */
/* ------------------------------------------------------------------ */

/** Result of vg_FunDCore_TagOutcome. */
typedef enum
{
	VG_TAG_IGNORE = 0,  /* walk over it, nothing happens                    */
	VG_TAG_CONFIRM,     /* enemy of the victim: "kill confirmed", +1 tag    */
	VG_TAG_DENY         /* team mate of the victim: tag removed ("denied")  */
} vg_tag_outcome_t;

/**
 * @brief What happens when a living player of team collectorTeam
 *        touches a tag dropped by a player of team victimTeam.
 *
 * Teams are plain numbers (TEAM_AXIS / TEAM_ALLIES in the game); a
 * value <= 0 (no team / spectator) is always IGNORE. collectorIsVictim
 * (non-zero when the collector is the player who dropped the tag: same
 * client number AND same connect time, see g_vg_fun_dogtags.c) is
 * checked before the teams: the victim counts like a team mate of his
 * own tag even after a team switch, so his own tag is DENY (IGNORE with
 * deny off), never CONFIRM. Otherwise same team: DENY when denyAllowed,
 * else IGNORE. Different team: CONFIRM.
 */
vg_tag_outcome_t vg_FunDCore_TagOutcome(int collectorTeam, int victimTeam, int collectorIsVictim, int denyAllowed);

/**
 * @brief Sort helper for the end-of-map dog tag ranking.
 *
 * Fills order[0..n-1] with the indices 0..n-1 of counts[] sorted by
 * count descending; equal counts keep the lower index first (stable,
 * so the order does not flicker between two prints). n <= 0 does
 * nothing. Simple insertion sort: n is at most MAX_CLIENTS (64).
 */
void vg_FunDCore_RankDescending(const int *counts, int n, int *order);

#endif /* VANGUARD_GAME_G_VG_FUN_D_CORE_H */

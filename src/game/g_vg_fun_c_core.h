/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * g_vg_fun_c_core.h — the SDK-free decisions behind the fun-mode
 * features of group "C" (v0.13.0):
 *
 *   killing sprees / multikills / first blood / revenge   (vg_fun_sprees*)
 *   killer's health and distance on death                 (vg_fun_killerhp*)
 *   credit for forced suicides ("fear")                   (vg_fun_fear*)
 *   crazy gravity                                         (vg_fun_crazygravity*)
 *   insanity toggles, damage XP, skill carry-over         (no core logic)
 *
 * Why a separate core: the rules "when is a spree announced", "is
 * this still a multikill", "does the /kill still count as fear" and
 * "which gravity comes next" are easy to get subtly wrong (off by one,
 * a window that never closes, a random value outside the range) and
 * hard to see in a game test with bots. So they are plain functions
 * without any game type, pinned by tests/fun_c/test_vg_fun_c.c (C90,
 * -pedantic -Werror), like the funmap and admin cores. The game glue
 * (g_vg_fun_sprees.c, g_vg_fun_insanity.c) only feeds them numbers.
 *
 * This file must not include any SDK header.
 */

#ifndef VANGUARD_GAME_G_VG_FUN_C_CORE_H
#define VANGUARD_GAME_G_VG_FUN_C_CORE_H

/* Bits of vg_fun_sprees: which announcement families are on. */
#define VG_SPREE_F_SPREE      1    /* "X is on a killing spree (5)"            */
#define VG_SPREE_F_MULTIKILL  2    /* "Double kill!" within the time window    */
#define VG_SPREE_F_FIRSTBLOOD 4    /* first enemy kill of the round            */
#define VG_SPREE_F_REVENGE    8    /* you kill the player who killed you last  */
#define VG_SPREE_F_ENDED     16    /* "Y ended X's killing spree"              */
#define VG_SPREE_F_REVIVES   32    /* medic revive sprees                      */
#define VG_SPREE_F_ALL       63

/* Number of named spree tiers (see vg_FunC_SpreeTier). Spree tier n is
 * reached at n * step kills; past the last tier the name stays the
 * last one and only the number grows. */
#define VG_SPREE_TIERS        6

/* Number of named multikill sizes: 2 = double ... 6+ = "monster". */
#define VG_MULTIKILL_NAMES    5

/**
 * @brief Is a kill count a spree announcement point?
 *
 * Announcements come every `step` kills (5, 10, 15, ... for step 5),
 * so a long spree does not spam one line per kill.
 *
 * @param kills kills in this life, after counting the new one
 * @param step  vg_fun_sprees_step (clamped by the caller, >= 2)
 * @return the tier 1..VG_SPREE_TIERS (capped) when kills is a multiple
 *         of step, otherwise 0 (no announcement)
 */
int vg_FunC_SpreeTier(int kills, int step);

/**
 * @brief Advance a multikill counter.
 *
 * A multikill is a chain of kills where each kill follows the previous
 * one within windowMs (the window restarts with every kill, like the
 * classic "double kill ... triple kill" announcers).
 *
 * @param count     kills in the current chain before this kill (0 = none)
 * @param lastKill  time of the previous kill in ms (ignored for count 0)
 * @param now       time of this kill in ms
 * @param windowMs  vg_fun_sprees_multikill_ms
 * @return the chain length including this kill (1 = chain restarted)
 */
int vg_FunC_MultikillNext(int count, int lastKill, int now, int windowMs);

/**
 * @brief Index into the multikill names for a chain length.
 * @return 0 for "double" (2) ... VG_MULTIKILL_NAMES - 1 for the
 *         biggest name (6 and more); -1 for chains shorter than 2
 */
int vg_FunC_MultikillName(int chain);

/**
 * @brief Does a self-kill still count as "killed by fear"?
 *
 * @param now       time of the /kill in ms
 * @param lastHurt  time of the last damage from an enemy in ms
 * @param windowMs  vg_fun_fear (0 = feature off)
 * @return 1 when lastHurt lies within [now - windowMs, now], else 0.
 *         A lastHurt in the future (clock reset by a map restart) or
 *         a window of 0 never counts.
 */
int vg_FunC_FearCounts(int now, int lastHurt, int windowMs);

/**
 * @brief Next crazy-gravity value.
 *
 * Picks a value in [lo, hi], rounded to `round` units (a clean "450"
 * reads better in the announcement than "447"), and different from
 * `prev` by at least minDelta where the range allows it, so a change
 * is always noticeable. The random input makes the function testable:
 * the glue passes rand() output.
 *
 * @param lo, hi    range after clamping (lo <= hi expected; swapped if not)
 * @param prev      current value (0 = none yet)
 * @param minDelta  wanted minimum difference to prev (0 = any)
 * @param round     rounding step (<= 1 = none)
 * @param rnd1      first random number (any int >= 0)
 * @param rnd2      second random number, used when the first pick was
 *                  too close to prev
 * @return the new value, always within [lo, hi]
 */
int vg_FunC_CrazyGravityPick(int lo, int hi, int prev, int minDelta, int round, int rnd1, int rnd2);

/**
 * @brief Distance for the killer info in whole metres (rounded).
 * @param units          distance in game units
 * @param unitsPerMetre  vg_fun_killerhp_unitspermetre (<= 0 = 1)
 */
int vg_FunC_Metres(float units, float unitsPerMetre);

#endif /* VANGUARD_GAME_G_VG_FUN_C_CORE_H */

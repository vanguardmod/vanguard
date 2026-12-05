/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * g_vg_fun_a_core.h — the SDK-free math and rule helpers of fun-mode
 * feature group A ("items & classes": drop/give items, pick up any
 * weapon, pack throwing, adrenaline sharing, class stealing, live
 * uniform stealing).
 *
 * Why a separate core: the decisions that are easy to get subtly wrong
 * (is the thief really *behind* the victim, does the charge bar allow
 * a shot, which class bits are set, the throw velocity of a pack) are
 * pure arithmetic. Keeping them free of every SDK header lets
 * tests/fun_a/test_vg_fun_a.c pin them as C90 with -pedantic -Werror,
 * the same way tests/funmap/ pins the map-settings core. The game glue
 * (g_vg_fun_*.c) only feeds them numbers from the entities.
 *
 * Conventions: angles in degrees, positions/velocities as float[3],
 * times in milliseconds (level.time), class numbers as in the SDK's
 * STAT_PLAYER_CLASS (0 soldier, 1 medic, 2 engineer, 3 field ops,
 * 4 covert ops) — the same bit layout vg_fun_doublejump_classes uses.
 */

#ifndef VANGUARD_G_VG_FUN_A_CORE_H
#define VANGUARD_G_VG_FUN_A_CORE_H

/* Number of player classes the bitmasks cover (soldier..covert ops). */
#define VG_FUNA_NUM_CLASSES 5

/**
 * @brief Integer clamp (the SDK's Com_Clamp works on floats only).
 */
int vg_FunACore_ClampInt(int v, int lo, int hi);

/**
 * @brief Float clamp, same contract as vg_FunACore_ClampInt.
 */
float vg_FunACore_ClampFloat(float v, float lo, float hi);

/**
 * @brief Class bitmask test with the fun-mode convention "0 = every
 *        class" (like vg_fun_doublejump_classes). Out-of-range class
 *        numbers are never allowed, whatever the mask says.
 */
int vg_FunACore_ClassAllowed(int mask, int cls);

/**
 * @brief Is the thief behind the victim?
 *
 *        victimYaw  the victim's view yaw in degrees (any range);
 *        victimPos  the victim's origin, thiefPos the thief's origin;
 *        coneDeg    full opening angle of the "behind" cone, centred on
 *                   the direction straight out of the victim's back
 *                   (e.g. 90 = up to 45 degrees left or right of it).
 *
 *        Only the horizontal plane counts (a thief on a step behind the
 *        victim is still behind him). Returns 0 when both stand on the
 *        same spot (no direction to judge).
 */
int vg_FunACore_IsBehind(float victimYaw, const float *victimPos, const float *thiefPos, float coneDeg);

/**
 * @brief Throw velocity of a med/ammo pack.
 *
 *        Stock ET throws packs with the view pitch clamped to +-30
 *        degrees, 75 units/s along the view and +50 (+ a random add)
 *        upwards. This helper computes the same, generalised:
 *          pitchDeg  view pitch (negative = looking up, as in ET);
 *          yawDeg    view yaw;
 *          pitchMax  clamp for the pitch (30 = stock);
 *          scale     multiplier on the 75 u/s forward speed (1 = stock);
 *          upAdd     extra upward speed on top of the stock +50;
 *          randomUp  the stock random add (crandom() * 25), passed in so
 *                    the result is deterministic for the tests.
 *        out receives the velocity.
 */
void vg_FunACore_PackVelocity(float pitchDeg, float yawDeg, float pitchMax, float scale,
                              float upAdd, float randomUp, float *out);

/**
 * @brief Charge-bar check, mirroring bg_pmove.c's rule for class
 *        weapons (WEAPON_ATTRIBUT_CHARGE_TIME).
 *
 *        now             current time (level.time);
 *        classWeaponTime ps.classWeaponTime (start of the current charge);
 *        chargeTime      the class charge time of the player's team
 *                        (e.g. level.medicChargeTime[team - 1]);
 *        coeff           the weapon's chargeTimeCoeff for his skill.
 *
 *        Returns 1 when there is enough charge to "fire" and writes the
 *        new classWeaponTime to *newTime (exactly pmove's update, so a
 *        command spends the bar like the weapon would); 0 otherwise
 *        (*newTime untouched).
 */
int vg_FunACore_ChargeSpend(int now, int classWeaponTime, int chargeTime, float coeff, int *newTime);

/**
 * @brief Progress of a hold-to-use action in percent (0..100), for the
 *        "stealing uniform 40%" style messages. Values outside the
 *        window are clamped; a non-positive duration counts as done.
 */
int vg_FunACore_HoldPercent(int startTime, int now, int durationMs);

#endif /* VANGUARD_G_VG_FUN_A_CORE_H */

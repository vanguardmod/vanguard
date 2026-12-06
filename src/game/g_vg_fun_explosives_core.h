/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * g_vg_fun_explosives_core.h — the SDK-free maths of the fun-mode
 * "explosives & projectiles" group (g_vg_fun_explosives.c):
 *
 *   - party-panzer pattern parser (vg_fun_partypanzer_pattern),
 *   - turn-rate limited steering of guided / homing rockets,
 *   - ray-vs-sphere test for bullets that hit a projectile in flight,
 *   - view-cone test for kicking a grenade with +activate,
 *   - linear splash fall-off for explosions that hit projectiles.
 *
 * Why split from the game glue: these are the parts where an off-by-one
 * or a sign error silently changes gameplay (rockets turning the wrong
 * way, a pattern shifted by one cell, bullets hitting projectiles
 * behind the shooter). They are pinned by unit tests
 * (tests/funexplosives/, C90 -pedantic -Werror) the same way
 * tests/funmap/ pins g_vg_funmap_core.c, so this file must not include
 * any SDK header: plain float[3] vectors, no vec3_t, no qboolean.
 */

#ifndef VANGUARD_GAME_G_VG_FUN_EXPLOSIVES_CORE_H
#define VANGUARD_GAME_G_VG_FUN_EXPLOSIVES_CORE_H

/* Largest party-panzer grid: 5 x 5 = 25 rockets, which is also the hard
 * upper clamp of vg_fun_partypanzer_max (entity / bandwidth budget). */
#define VG_FBC_PATTERN_MAX_ROWS 5
#define VG_FBC_PATTERN_MAX_COLS 5
#define VG_FBC_PATTERN_MAX_CELLS (VG_FBC_PATTERN_MAX_ROWS * VG_FBC_PATTERN_MAX_COLS)

/**
 * @brief One rocket of a parsed party-panzer pattern: its angular offset
 *        from the shooter's aim, in "grid steps" (multiply by
 *        vg_fun_partypanzer_spread degrees). pitchSteps > 0 = below the
 *        crosshair (Quake pitch grows downwards), yawSteps > 0 = to the
 *        LEFT (Quake yaw grows counter-clockwise seen from above).
 */
typedef struct
{
	float pitchSteps;
	float yawSteps;
} vg_fbc_cell_t;

/**
 * @brief Parse a party-panzer pattern.
 *
 * Format: rows of cells, top row first. A row separator is any of
 * '/', '+', ',', ';' or white space ('+' exists because map settings
 * only allow [A-Za-z0-9.+-] in values, see g_vg_funmap_core.h). A cell
 * is a rocket when it is '1', 'x', 'X', 'o', 'O' or '*', empty when it
 * is '0', '.' or '-'. Every other character makes the pattern invalid.
 * Rows may have different lengths; each row is centred on its own
 * width so "1/111/1" is a plus sign. The grid is centred on the
 * crosshair: for an odd count the middle cell has offset 0, for an even
 * count the two middle cells sit half a step left/right of it.
 *
 * @param pattern  the cvar text (NULL or empty = invalid)
 * @param out      receives up to maxCells cells, row-major
 * @param maxCells capacity of out and the cap on rockets; cells beyond
 *                 it are dropped (counted in *dropped)
 * @param dropped  optional: number of rocket cells beyond maxCells
 * @return number of rockets written (>= 1), or 0 when the pattern is
 *         invalid (bad character, more than 5 rows or 5 columns, no
 *         rocket at all) — the caller then fires a single rocket.
 */
int vg_FBC_ParsePattern(const char *pattern, vg_fbc_cell_t *out, int maxCells, int *dropped);

/**
 * @brief Does the party-panzer pattern text have to be parsed (again)?
 *        The game re-reads the cvar every frame but parses (and warns
 *        about an invalid text) only when the text changed.
 *
 * Why a helper: the first version used "same text and text not empty"
 * as "already parsed", so an EMPTY pattern was parsed and warned about
 * on every server frame (log flood found by the v0.13.0 QA soak). The
 * parsed state is now an explicit flag; empty is an ordinary (invalid)
 * text that is parsed once.
 *
 * @param parsed nonzero once any text was parsed on this map
 * @param cached the text parsed last (may be empty, never NULL)
 * @param text   the current cvar text (NULL counts as empty)
 * @return 1 = parse now, 0 = keep the cached result
 */
int vg_FBC_PatternNeedsParse(int parsed, const char *cached, const char *text);

/* vg_fun_kick bits for dynamite (same values as VG_KICK_DYNAMITE /
 * VG_KICK_DYNARMED in g_vg_fun_explosives.c; repeated here so the unit
 * test needs no game headers). */
#define VG_FBC_KICK_DYNAMITE  16
#define VG_FBC_KICK_DYNARMED  64

/**
 * @brief Which vg_fun_kick bit a dynamite needs to be kickable.
 *
 * Why two bits (v0.13.0 QA): kicking an ARMED dynamite let a player
 * move it into or out of an objective's field after the planted /
 * defused flow had run - an objective could blow without its "planted"
 * announcement, and a dynamite kicked away left the objective's script
 * thinking it was still planted. Unarmed dynamite keeps the old bit 16;
 * armed dynamite needs the separate opt-in bit 64, which is not part of
 * the old "kick everything" value 63, so existing configs stay safe.
 *
 * @param armed nonzero = the dynamite is armed (its fuse is ticking)
 * @return VG_FBC_KICK_DYNARMED for armed, VG_FBC_KICK_DYNAMITE otherwise
 */
int vg_FBC_DynamiteKickBit(int armed);

/**
 * @brief Does kicking this dynamite have to undo its "planted" state?
 *
 * An armed dynamite that was armed on an objective carries the stock
 * "planted" flag (etpro_misc_1 bit 1): only such a dynamite can destroy
 * the objective, and the map script has seen its "dynamited" event.
 * When it is kicked (only possible with bit 64), the kick sends the
 * matching "defused" events and clears the flag, so the script stays
 * consistent and the kicked dynamite can no longer destroy any
 * objective (wherever it lands) - it still hurts players.
 *
 * @param armed   nonzero = armed
 * @param planted nonzero = carries the stock planted flag
 * @return 1 = send "defused" and clear the flag, 0 = nothing to undo
 */
int vg_FBC_KickUnplants(int armed, int planted);

/**
 * @brief Turn a unit direction towards another by at most maxAngle
 *        radians (a rotation in the plane of both vectors). When the
 *        angle between them is smaller, the result is exactly want.
 *        Handles the degenerate cases: zero-length want keeps cur;
 *        want opposite to cur turns around an arbitrary perpendicular
 *        axis (so a rocket that overshot still comes back).
 *
 * @param cur      current flight direction (need not be normalised)
 * @param want     desired direction (need not be normalised)
 * @param maxAngle largest turn in radians for this step (>= 0)
 * @param out      receives the new unit direction (may alias cur)
 * @return the angle actually turned, in radians
 */
float vg_FBC_Steer(const float cur[3], const float want[3], float maxAngle, float out[3]);

/**
 * @brief Does the segment start->end pass within radius of center?
 *
 * @param fraction optional: where along the segment (0..1) the closest
 *                 approach lies, for picking the nearest of several hits
 * @return 1 when it does, 0 otherwise (also for a zero-length segment
 *         whose start is outside the sphere)
 */
int vg_FBC_SegmentHitsSphere(const float start[3], const float end[3], const float center[3], float radius, float *fraction);

/**
 * @brief Is point inside the cone of half-angle maxAngleDeg around the
 *        unit view direction dir starting at eye, and at most range
 *        away? Used by the grenade kick so it only grabs what the
 *        player looks at.
 *
 * @param dist optional: receives the distance eye->point
 * @return 1 inside, 0 outside (behind the eye always counts as outside)
 */
int vg_FBC_InViewCone(const float eye[3], const float dir[3], const float point[3], float maxAngleDeg, float range, float *dist);

/**
 * @brief Splash damage that reaches a projectile dist units from an
 *        explosion: linear fall-off from full damage at the centre to 0
 *        at radius, like the stock G_RadiusDamage. 0 outside.
 */
float vg_FBC_SplashFalloff(float damage, float radius, float dist);

#endif /* VANGUARD_GAME_G_VG_FUN_EXPLOSIVES_CORE_H */

/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * bg_vg_skel.h — SDK-free, renderer-exact helpers for the skeleton math
 * behind the multi-region hitbox (v0.11.1).
 *
 * Why this file exists
 * --------------------
 * The multi-region hitbox places its capsules on the skeleton bones. The
 * server (src/game/g_mdx.c, Zinx's port) and the cgame dev overlay
 * (src/cgame/cg_vanguard_mdx.c, a port of the server code) used to
 * APPROXIMATE three steps that the engine renderer
 * (src/renderer/tr_animation_mdm.c, R_CalcBone / R_CalcBoneLerp) does
 * differently, so capsules could leave the mesh the shooter sees:
 *
 *   1. bone Euler angles were lerped linearly. SHORT2ANGLE gives
 *      [-180,180), so an angle crossing the +-180 seam between two frames
 *      was lerped the long way round and the bone axis spun through ~180
 *      degrees for that frame (HEAD sphere up to 12.8 units off the skull
 *      in pain_head, pain_cr_head, pain_cr_shoulderL, death sets ...);
 *   2. partially torso-weighted bones (Bip01 Spine1/2/3, weights
 *      0.30/0.55/0.85) used only the torso frame, not the renderer's
 *      legs/torso blend (1-4 units off above the spine whenever legs and
 *      torso play different animations);
 *   3. bone positions were lerped as chords between the two frames'
 *      points instead of lerping + renormalising the parent->child
 *      direction (chain shrinks during animation transitions).
 *
 * The functions below are the renderer's formulas, shared by qagame and
 * cgame (bg_*.c is compiled into both) so the server and the overlay can
 * never drift apart again, and pinned by tests/hitbox/test_bg_vg_skel.c
 * (C90, -pedantic -Werror). Like the other *_core files this one must
 * not include any SDK header; vectors are plain float[3] (vec_t is float
 * in this code base).
 */

#ifndef BG_VG_SKEL_H
#define BG_VG_SKEL_H

/**
 * @brief Normalise an angle to (-180, 180] (same result as the engine's
 *        AngleNormalize180 for the values that occur here).
 */
float BG_VgSkelNormalize180(float angle);

/**
 * @brief Renderer-exact lerp of one bone's Euler angles between two frames
 *        (R_CalcBoneLerp: a1 - backlerp * AngleNormalize180(a1 - a2)), i.e.
 *        always the SHORT way round across the +-180 seam.
 * @param[in]  newAngles angles of the current frame (degrees)
 * @param[in]  oldAngles angles of the previous frame (degrees)
 * @param[in]  backlerp  0 = current frame, 1 = previous frame
 * @param[out] out       may alias neither input
 */
void BG_VgSkelLerpAngles(const float newAngles[3], const float oldAngles[3], float backlerp, float out[3]);

/**
 * @brief Renderer blend of a partially torso-weighted bone's angles:
 *        move torsoWeight of the way from the legs-frame angles towards the
 *        torso-frame angles, wrapping a difference beyond 180 degrees.
 * @param[in,out] angles      legs-frame angles in, blended angles out
 * @param[in]     tangles     torso-frame angles
 * @param[in]     torsoWeight bone torso weight (0..1)
 */
void BG_VgSkelBlendTorsoAngles(float angles[3], const float tangles[3], float torsoWeight);

/**
 * @brief Unit parent->child direction of a bone from its PITCH/YAW offset
 *        angles (renderer LocalAngleVector, roll ignored).
 */
void BG_VgSkelDir(float pitch, float yaw, float dir[3]);

/**
 * @brief Renderer SLerp_Normal: linear blend of two unit vectors, then
 *        renormalise (keeps a lerped bone at its full parent distance).
 * @param[in]  from
 * @param[in]  to
 * @param[in]  tt  0 = from, 1 = to
 * @param[out] out may alias from or to
 */
void BG_VgSkelSlerpNormal(const float from[3], const float to[3], float tt, float out[3]);

#endif /* BG_VG_SKEL_H */

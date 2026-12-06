/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * cg_vg_funcams.h — client half of the fun-mode cameras (v0.14.0):
 * missile cam (rocket / mortar) and killer cam. See cg_vg_funcams.c.
 * Server permissions come through CS_VG_FUN (vg_fun_missilecam,
 * vg_fun_killercam, vg_fun_killercam_time); the player's own opt-out
 * cvars are cg_vgMissileCam and cg_vgKillerCam (cg_cvars.c).
 */

#ifndef VANGUARD_CGAME_CG_VG_FUNCAMS_H
#define VANGUARD_CGAME_CG_VG_FUNCAMS_H

/**
 * @brief Should the stock missile camera follow this own projectile?
 *        Called from CG_Missile (cg_ents.c) next to the stock
 *        sv_cheats / demo condition.
 */
qboolean CG_VG_MissileCamFor(const centity_t *cent);

/**
 * @brief EV_OBITUARY seen (CG_Obituary): start the killer cam when it
 *        is our own death by another player.
 */
void CG_VG_FunCams_Obituary(int target, int attacker);

/**
 * @brief Replace the view with the killer chase camera while it runs.
 *        Called at the end of CG_CalcViewValues, before the view axis
 *        is built from cg.refdefViewAngles.
 */
void CG_VG_KillerCam_View(void);

/** @brief Draw the killer-cam banner (CG_Draw2D). */
void CG_VG_FunCams_Draw2D(void);

/** @brief Forget the killer cam (map start, CG_Init). */
void CG_VG_FunCams_Reset(void);

/**
 * @brief /vg_killercam [on|off] and /vg_missilecam [on|off] (v0.15.0):
 *        bindable switches for the player's own camera cvars
 *        (cg_vgKillerCam, cg_vgMissileCam) with a translated
 *        confirmation; no argument toggles. Listed in the key bindings
 *        menu (etmain/ui/options_controls_vanguard.menu).
 */
void CG_VG_KillerCam_f(void);
void CG_VG_MissileCam_f(void);

#endif /* VANGUARD_CGAME_CG_VG_FUNCAMS_H */

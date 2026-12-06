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
 * cg_vg_tripmine.h — cgame side of the fun-mode trip mine (v0.15.0):
 * media with per-piece fallback to stock files, drawing the mine and
 * its wire, the client-side sounds and the `vg_tripmine` command.
 * Rules: src/game/bg_vg_tripmine.h; server: g_vg_fun_tripmine.c.
 */

#ifndef VANGUARD_CGAME_CG_VG_TRIPMINE_H
#define VANGUARD_CGAME_CG_VG_TRIPMINE_H

/**
 * @brief After weapons/tripmine.weap (stock pieces) was parsed: replace
 *        each piece with the owner's file when it is installed, and
 *        register the wire shader and sounds. Called from
 *        CG_RegisterWeapon for WP_VG_TRIPMINE.
 */
void vg_CG_TripmineRegister(weaponInfo_t *weaponInfo);

/**
 * @brief Draw a placed trip mine (an ET_MISSILE with s.weapon
 *        WP_VG_TRIPMINE) and its wire, and play its sounds. Replaces the
 *        stock missile drawing for it (CG_Missile).
 */
void vg_CG_TripmineDraw(centity_t *cent);

/**
 * @brief Console command `vg_tripmine`: select the trip mine, or switch
 *        back when it is already in hand; without one, ask the server,
 *        which answers with the (translated) reason.
 */
void vg_CG_Tripmine_f(void);

/**
 * @brief Does the limbo panel list the trip mine in the loadout it
 *        shows (the panel's selected team and class)? Same rule as the
 *        server's give (vg_TM_Gate via vg_TM_LimboShows), fed from
 *        CS_VG_FUN: vg_fun, vg_fun_tripmines and vg_fun_weaponwar. A
 *        cup server or one without the key answers qfalse, so the
 *        panel looks exactly like stock there.
 */
qboolean vg_CG_TripmineInLimboLoadout(void);

/**
 * @brief Draw the "+ TRIP MINE" equipment tag (selection icon + name)
 *        on the limbo weapon card `card` (640x480 virtual coordinates)
 *        when vg_CG_TripmineInLimboLoadout says so; nothing otherwise.
 *        Called by CG_LimboPanel_WeaponPanel after the card is drawn.
 */
void vg_CG_TripmineLimboDraw(const rectDef_t *card);

#endif /* VANGUARD_CGAME_CG_VG_TRIPMINE_H */

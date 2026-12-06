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
 * cg_vg_venom.h — cgame side of the fun-mode Venom (v0.14.0): asset
 * gate for the weapon registration, barrel spin, the spin-up -> firing
 * loop -> spin-down sound machine. Rules: src/game/bg_vg_venom.h.
 *
 * Hooks (one call each in stock files):
 *   vg_CG_VenomCanRegister / vg_CG_VenomRegisterExtras
 *                          CG_RegisterWeapon (cg_weapon_io.c)
 *   vg_CG_VenomPlayerFrame CG_Player (cg_players.c)
 *   vg_CG_VenomAddBarrel   CG_AddPlayerWeapon (cg_weapons.c)
 */

#ifndef VANGUARD_CGAME_CG_VG_VENOM_H
#define VANGUARD_CGAME_CG_VG_VENOM_H

#include "cg_local.h"

/**
 * @brief May CG_RegisterWeapon parse weapons/venom.weap? qfalse while a
 *        REQUIRED asset is missing: then the weapon stays unregistered
 *        and nothing tries to load a model, sound or icon that is not
 *        there. Checks the files once per cgame start (cached).
 */
qboolean vg_CG_VenomCanRegister(void);

/**
 * @brief After venom.weap was parsed: load the OPTIONAL files that
 *        exist (barrel models, distant firing loop, own empty click)
 *        and the required sound-machine sounds.
 */
void vg_CG_VenomRegisterExtras(weaponInfo_t *wi);

/**
 * @brief Once per player entity and frame (CG_Player): advance the
 *        barrel spin (own player: the predicted STAT_VG_VENOM_SPIN;
 *        others: simulated from EF_FIRING with the server's rules) and
 *        run the sound machine. Cheap no-op for players without the
 *        Venom in hand.
 */
void vg_CG_VenomPlayerFrame(centity_t *cent);

/**
 * @brief Draw the rotating barrels on tag_barrel of the gun model just
 *        added (first person when ps != NULL). No-op without a barrel
 *        model (optional asset) or for other weapons.
 */
void vg_CG_VenomAddBarrel(const refEntity_t *gun, centity_t *cent, playerState_t *ps);

#endif /* VANGUARD_CGAME_CG_VG_VENOM_H */

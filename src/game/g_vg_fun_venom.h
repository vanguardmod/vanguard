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
 * g_vg_fun_venom.h — qagame side of the fun-mode Venom (v0.14.0):
 * cvars, the asset check at map start, the gate every hand-out path
 * asks, the vg_fun_venom spawn hook, the safety net and the CS_VG_FUN /
 * vg_funinfo glue. Rules: bg_vg_venom.h, docs: docs/VG_FUN_MODE.md.
 *
 * Hooks into stock files are one call each (the fun-agent convention):
 *   vg_FunVenom_RegisterCvars  vg_Fun_Init (g_vanguard.c)
 *   vg_FunVenom_Init           vg_Fun_Init, after the registrations
 *   vg_FunVenom_SpawnWeapons   end of SetWolfSpawnWeapons (g_client.c)
 *   vg_FunVenom_ClientThink    ClientThink_real (g_active.c)
 *   vg_FunVenom_AppendConfigstring  vg_Fun_UpdateConfigstring
 *   vg_FunVenom_AddInfo        vg_FM_BuildActiveList (g_vg_funmods.c)
 */

#ifndef VANGUARD_GAME_G_VG_FUN_VENOM_H
#define VANGUARD_GAME_G_VG_FUN_VENOM_H

#include "g_local.h"

/** @brief Register vg_fun_venom* and the read-only vg_fun_venom_available. */
void vg_FunVenom_RegisterCvars(void);

/**
 * @brief Map start: check the asset contract once (trap_FS_FOpenFile)
 *        and publish the result in vg_fun_venom_available. Logs one
 *        line when the assets are missing (not per frame, not per
 *        request).
 */
void vg_FunVenom_Init(void);

/** @brief qtrue when the asset contract was met at map start. */
qboolean vg_FunVenom_Available(void);

/**
 * @brief qtrue when the server may hand out the Venom now: fun mode on
 *        AND assets installed (vg_Venom_Gate). Every hand-out path asks
 *        this: the weapon war, the vg_fun_venom spawn hook, !war venom,
 *        !insanity venom.
 */
qboolean vg_FunVenom_Allowed(void);

/**
 * @brief The refusal text for an admin who asked for the Venom while it
 *        is not allowed, as a translatable vg_Tr segment ("Venom assets
 *        not installed" / cup mode), or NULL when allowed. For !war and
 *        !insanity (the weapon-war agent's g_vg_fun_warcmds.c).
 */
const char *vg_FunVenom_RefuseText(void);

/**
 * @brief The current vg_fun_venom mode (0..2), 0 when not allowed.
 */
int vg_FunVenom_Mode(void);

/**
 * @brief End of SetWolfSpawnWeapons (no weapon war running): apply
 *        vg_fun_venom - replace the soldier's mobile MG with the Venom
 *        (1) or give it to everyone (2). No-op in cup mode, without the
 *        assets or with vg_fun_venom 0.
 *
 * @param client        the spawning client
 * @param weaponPrimary the primary SetWolfSpawnWeapons just gave
 */
void vg_FunVenom_SpawnWeapons(gclient_t *client, weapon_t weaponPrimary);

/**
 * @brief Give the Venom (weapon war "venom"): one belt in the gun plus
 *        the configured reserve; selected as current weapon when
 *        setCurrent. Returns qfalse (and gives nothing) when not allowed.
 */
qboolean vg_FunVenom_Give(gclient_t *client, qboolean setCurrent);

/**
 * @brief Safety net, every client frame: whoever holds the Venom while
 *        it is not allowed (cup mode after a vg_fun change, assets gone
 *        after a map change) loses it at once. Cheap: one bit test for
 *        everyone else.
 */
void vg_FunVenom_ClientThink(gentity_t *ent);

/**
 * @brief Add the packed settings key "vgv" to the CS_VG_FUN info string
 *        (prediction of spin, fire rate, heat, clip on the client).
 */
void vg_FunVenom_AppendConfigstring(char *info, int size);

/**
 * @brief Append the "venom" entry to the vg_funinfo / join-line list
 *        (", "-separated vg_Tr segments, like the other fun groups).
 */
void vg_FunVenom_AddInfo(char *buf, int size);

#endif /* VANGUARD_GAME_G_VG_FUN_VENOM_H */

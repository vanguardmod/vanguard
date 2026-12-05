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
 * cg_vg_admin.h — client side of the admin system (phase 2): receives
 * vgadm_perms / vgadm_list from the server (protocol:
 * src/game/bg_vg_admin_proto.h), registers the allowed "!commands" for
 * console tab completion, completes player names after them, and
 * forwards the (validated) data to the UI module, which draws the
 * in-game admin menu (src/ui/ui_vg_admin.c, etmain/ui/vg_admin.menu).
 * Design: docs/ADMIN.md "In-game admin menu".
 */

#ifndef VANGUARD_CGAME_CG_VG_ADMIN_H
#define VANGUARD_CGAME_CG_VG_ADMIN_H

#include "../qcommon/q_shared.h"

/**
 * @brief Handle a server command if it belongs to the admin system.
 *        Call from CG_ServerCommand before the hash switch.
 * @return qtrue if cmd was vgadm_perms / vgadm_list (consumed)
 */
qboolean CG_VgAdmin_ServerCommand(const char *cmd);

/**
 * @brief Reset the UI's admin state for the new map / server (the UI
 *        module outlives cgame). Call once from CG_Init.
 */
void CG_VgAdmin_Init(void);

/**
 * @brief Unregister the "!command" completions this cgame registered
 *        (the engine keeps console commands across cgame reloads).
 *        Call from CG_Shutdown.
 */
void CG_VgAdmin_Shutdown(void);

/**
 * @brief Argument completion for "!command <tab>": offers the clean
 *        names of the connected players. baseCmd without '/' or '\\'.
 * @return qtrue if baseCmd is a registered admin command (handled)
 */
qboolean CG_VgAdmin_CompleteArgument(const char *baseCmd);

#endif /* VANGUARD_CGAME_CG_VG_ADMIN_H */

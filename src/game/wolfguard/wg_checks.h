/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_checks.h — WolfGuard usercmd plausibility checks (DESIGN.md P1.5).
 *
 * Cheap per-command checks on what human clients send. LOG ONLY: a
 * finding writes one "WolfGuard: check=..." line to the console and
 * games.log (and a "flag" record into telemetry when that is on). Never
 * kicks, never changes the command — judging belongs to the WolfGuard
 * agent/backend (owner decision D1), and every threshold here is a
 * first guess that phase-1 data still has to confirm.
 *
 * Controlled by wg_checks (default 1). Bots are never checked: their
 * commands are generated inside the server (Omni-bot even steers through
 * delta_angles and leaves the raw command angles at 0, verified on the
 * rig).
 *
 * Requires g_local.h first. Main game thread only.
 */

#ifndef VANGUARD_GAME_WOLFGUARD_WG_CHECKS_H
#define VANGUARD_GAME_WOLFGUARD_WG_CHECKS_H

#include "wg_interface.h"

/* G_InitGame / G_ShutdownGame via the host. */
void WG_Chk_Init(void);
void WG_Chk_Shutdown(void);

/* Once per frame: re-reads wg_checks once per second. */
void WG_Chk_Frame(int levelTime);

/* qtrue while wg_checks is on (the host then builds usercmd payloads). */
qboolean WG_Chk_Active(void);

/* Every received usercmd (host builds the payload). */
void WG_Chk_Usercmd(const wg_usercmd_t *cmd);

/* Slot freed: forget all per-client state. */
void WG_Chk_ClientDisconnect(int clientNum);

/* Lines for wg_status. */
void WG_Chk_PrintStatus(void);

#endif /* VANGUARD_GAME_WOLFGUARD_WG_CHECKS_H */

/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_integrity.h — server configuration assertions (DESIGN.md P1.6).
 *
 * Checks the engine/game settings that matter for fair play and
 * publishes the result in the serverinfo key wg_integrity, so server
 * browsers, trackers and the website can see it:
 *
 *   sv_pure 1, sv_cheats 0, g_antiwarp 1, sv_wh_active 1
 *
 * Value: "ok" when all hold, else "weak:" plus the failing cvar names,
 * comma separated (e.g. "weak:sv_cheats,sv_wh_active").
 *
 * This is a self-report of the server and therefore informational only:
 * an operator who modifies the open mod can make it say anything. It is
 * NOT a "WolfGuard protected" claim — that status comes from the
 * backend's server-trust check (DESIGN.md §6.9).
 *
 * Requires g_local.h first. Main game thread only.
 */

#ifndef VANGUARD_GAME_WOLFGUARD_WG_INTEGRITY_H
#define VANGUARD_GAME_WOLFGUARD_WG_INTEGRITY_H

/* G_InitGame (via WG_Host_Init): register the key; the first evaluation
 * happens in the first frame. */
void WG_Int_Init(void);

/* Every frame; re-evaluates every few seconds and logs changes. */
void WG_Int_Frame(int levelTime);

/* Lines for wg_status. */
void WG_Int_PrintStatus(void);

#endif /* VANGUARD_GAME_WOLFGUARD_WG_INTEGRITY_H */

/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_host.h — the game-side end of the WolfGuard interface.
 *
 * qagame code never calls a provider hook directly. It calls the
 * WG_Host_* functions below at the documented sites; the host then
 *   1. validates the provider once per map (API version, table size),
 *   2. forwards the event to the provider, if any hook is set, and
 *   3. feeds the open signal collectors that run in every build
 *      (added in later phases: telemetry, usercmd plausibility checks).
 * Keeping the call sites one-liners keeps the diff against upstream
 * ETLegacy small and makes "where does WolfGuard see X" greppable.
 *
 * Requires g_local.h to be included first (gentity_t, usercmd_t, ...).
 * All functions run on the main game thread.
 */

#ifndef VANGUARD_GAME_WOLFGUARD_WG_HOST_H
#define VANGUARD_GAME_WOLFGUARD_WG_HOST_H

#include "wg_interface.h"

/* G_InitGame, right after the startup banner. Validates and starts the
 * provider; a provider with the wrong API version or a too-short table
 * is rejected loudly and the map runs without one (fail-open). */
void WG_Host_Init(int levelTime, int restart);

/* G_ShutdownGame. Stops the provider. Idempotent. */
void WG_Host_Shutdown(int restart);

/* End of ClientConnect. Returns NULL to accept, or the rejection text
 * the engine shows the client (char *, not const, because ClientConnect
 * returns char *). */
char *WG_Host_ClientConnect(int clientNum, const char *userinfo, qboolean firstTime,
                            qboolean isBot);

/* Start of ClientDisconnect. */
void WG_Host_ClientDisconnect(int clientNum);

/* G_RunFrame, after level.time was advanced. */
void WG_Host_Frame(int levelTime);

/* Provider identity for the startup banner and wg_status. Valid at any
 * time (before WG_Host_Init they describe the linked provider as is). */
qboolean WG_Host_ProviderActive(void);
const char *WG_Host_ProviderVersion(void);

#endif /* VANGUARD_GAME_WOLFGUARD_WG_HOST_H */

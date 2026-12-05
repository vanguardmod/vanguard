/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_banlist_game.h — game glue of the signed global WolfGuard ban
 * list: cvars, the synchronous load at map start, the fetch schedule,
 * the connect-time lookup, kicking newly listed players, the serverinfo
 * key wg_bl, the status lines and the console commands
 * wg_banlist_status / wg_banlist_refresh.
 *
 * WHY IN THE HOST AND NOT IN THE BRIDGE: the list must be enforced on
 * every VanguardMod server out of the box, with no WolfGuard agent and
 * no operator setup (owner requirement: "it must be in the code"). The
 * bridge provider is inert unless wg_bridge is configured, so the list
 * lives next to wg_host.c, which runs in every build. The deny cache
 * (agent-fed, wg_denycache.c) is unchanged; WG_Host_ClientConnect asks
 * this module first and the provider's deny cache second, and both
 * refuse through the same host action (wg_HostActEx), so a player sees
 * the same message templates (wg_messages.c) whichever source banned
 * them — one enforcement path, two sources.
 *
 * Called only from wg_host.c (lifecycle, connect, status), wg_banner.c
 * (banner line), wg_players.c (/wg_status line) and g_svcmds.c (the
 * console command).
 */

#ifndef VANGUARD_GAME_WOLFGUARD_WG_BANLIST_GAME_H
#define VANGUARD_GAME_WOLFGUARD_WG_BANLIST_GAME_H

#include <stddef.h>

#include "wg_banlist.h"

/* Register cvars, load the stored list (synchronously, at map start:
 * no frames run yet, so the ~4 MiB signature check costs nothing
 * visible) and set the serverinfo key. Idempotent per module load: the
 * banner calls it before WG_Host_Init so its line shows the real state. */
void WG_BlG_Init(void);

/* Stop a running download (waits for the worker, see wg_banlist_io.h)
 * and release the list. Called from WG_Host_Shutdown. */
void WG_BlG_Shutdown(void);

/* Per server frame: picks up a finished download (install, log, kick)
 * and starts the next one when due. Cheap when nothing is due. */
void WG_BlG_Frame(void);

/* Connect-time lookup: 1 when cl_guid is on the enforced list right
 * now (out filled), 0 otherwise — also when the list is off, absent or
 * expired, or the GUID is empty. */
int WG_BlG_Lookup(const char *clGuid, wg_bl_entry_t *out);

/* Map a list entry to the WolfGuard tier (WG_TIER_GLOBAL_BAN for 'G',
 * WG_TIER_TEMP_BAN for 'T'). */
int WG_BlG_Tier(const wg_bl_entry_t *e);

/* Short state for the banner and /wg_status, e.g. "serial 42 (1234
 * entries)", "not loaded", "off (wg_banlist 0)", "expired (serial 41)". */
void WG_BlG_ShortText(char *out, size_t size);

/* The wg_status block (server console / rcon). */
void WG_BlG_PrintStatus(void);

/* Console / rcon commands: wg_banlist_status prints the state,
 * wg_banlist_refresh downloads now. (A command named wg_banlist is
 * impossible next to the cvar wg_banlist — the engine resolves the cvar
 * first; "wg_banlist refresh" is still honoured through the cvar, see
 * wg_banlist_game.c.) */
void WG_BlG_StatusCmd(void);
void WG_BlG_RefreshCmd(void);

#endif /* VANGUARD_GAME_WOLFGUARD_WG_BANLIST_GAME_H */

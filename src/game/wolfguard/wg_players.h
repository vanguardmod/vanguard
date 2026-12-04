/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_players.h — per-player WolfGuard state and the wg_players view
 * (DESIGN.md §6.12, decision D26, PHASE2.md MOD-15, v0.9.0).
 *
 * WHAT: the WolfGuard host keeps, per slot and per session, the highest
 * tier assigned (OBSERVED/FLAGGED), where it came from, and counters of
 * the five usercmd checks and of cvar violations; plus the enforced
 * actions (KICK and above, deny-cache rejections) of the current map.
 * Shown by:
 *   - server command  wg_players [anon]   (rcon / server console)
 *   - client command  /wg_players [anon]  (logged-in referees only)
 *   - client command  /wg_status          (everyone; server level only,
 *                                          never per-player)
 *
 * PRIVACY (D9, D26): the name column exists only in these live views.
 * Nothing here is ever written with G_LogPrintf (games.log) or to a
 * file; `anon` drops the name column for local consoles with logfile
 * on, stream overlays and screenshots.
 *
 * PERSISTENCE: qagame is unloaded on every map change and map_restart,
 * so the per-slot state lives in one hidden cvar per slot, "wg_pl<n>"
 * (CVAR_ROM | CVAR_TEMP: not settable from the console, never archived,
 * never on disk). It is rebuilt from those cvars in WG_Pl_Init, reset
 * when a slot connects for the first time and cleared on disconnect.
 * The recent-actions list is per map by definition and stays in memory.
 *
 * Works without an agent: all mod-side columns are filled by the mod;
 * the agent fields (agent/judge state, agent tiers) show "-" until a
 * bridge provider reports them.
 *
 * Requires g_local.h first. Main game thread only.
 */

#ifndef VANGUARD_GAME_WOLFGUARD_WG_PLAYERS_H
#define VANGUARD_GAME_WOLFGUARD_WG_PLAYERS_H

#include "wg_interface.h"

/* G_InitGame via WG_Host_Init: reload the per-slot state of this
 * session from the wg_pl<n> cvars, clear the recent-actions list. */
void WG_Pl_Init(void);

/* ClientConnect via WG_Host_ClientSessionStart (before its userinfo
 * evaluation). firstTime = a real (re)connect:
 * new session (new session id, counters zero). firstTime = 0 is the
 * same player carried over a map change: state kept. */
void WG_Pl_ClientConnect(int clientNum, qboolean firstTime, qboolean isBot);

/* Start of ClientDisconnect via the host: forget the slot. */
void WG_Pl_ClientDisconnect(int clientNum);

/* A check= line was written (wg_checks.c) reporting n findings
 * (1 + suppressed). Check index = wg_chk_id_t order: 0 clock_ahead,
 * 1 clock_drift, 2 msec_spikes, 3 turn_rate, 4 fire_periodic. Counting
 * at log time keeps the view equal to what games.log shows.
 * Raises the display tier to OBSERVED (src "mod") at most. */
void WG_Pl_NoteCheck(int clientNum, int checkIndex, int n);

/* A cvar_violation line was written reporting n new findings
 * (wg_cvarrules.c, later the client report MOD-13). */
void WG_Pl_NoteCvar(int clientNum, int n);

/* A tier decision that took effect (host act service; bridge/enforcement
 * code). src: "agent:local", "agent:backend", "agent:banlist", "rcon",
 * "mod", or "agent" when the provider does not say. OBSERVED/FLAGGED
 * raise the slot's tier; KICK and above are listed under recent actions
 * (the player leaves the server). banId may be NULL or "". */
void WG_Pl_NoteAct(int clientNum, wg_ban_tier_t tier, const char *banId, const char *src);

/* A connection refused at connect (deny cache, MOD-5; no slot yet):
 * listed under recent actions with src "denycache". guidHash = the
 * 16-hex pseudonym or NULL; tier = the entry's TEMP_BAN/GLOBAL_BAN. */
void WG_Pl_NoteDenyCache(const char *guidHash, wg_ban_tier_t tier, const char *banId);

/* Agent link state for the views, set by the bridge provider when it
 * changes, e.g. ("connected", "both"). NULL or "" -> "-". */
void WG_Pl_SetAgentState(const char *agent, const char *judge);

/* Per-session id of a slot (8 hex), "" when the slot is free. Stable
 * across map changes, new on every real connect. */
const char *WG_Pl_SessionId(int clientNum);

/* Server command wg_players [anon]. */
void WG_Pl_ServerCmd(void);

/* Client commands: /wg_players [anon] (referees) and /wg_status. */
void WG_Pl_ClientCmdPlayers(gentity_t *ent);
void WG_Pl_ClientCmdStatus(gentity_t *ent);

/* One line for wg_status (agent state, actions this map). */
void WG_Pl_PrintStatus(void);

#endif /* VANGUARD_GAME_WOLFGUARD_WG_PLAYERS_H */

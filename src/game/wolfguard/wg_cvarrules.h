/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_cvarrules.h — named client cvar rule sets (DESIGN.md §6.11.4,
 * PHASE2.md MOD-12, v0.9.0).
 *
 * WHAT: the server cvar wg_cvarrules names a rule set; at every map
 * start (and map_restart) the mod execs
 * configs/vanguard_cvarrules_<name>.cfg (a file of ETLegacy sv_cvar
 * lines), measures the resulting CS_SVCVAR configstring, logs
 *   WolfGuard: cvarrules=<name> rules=<n> bytes=<b>
 * and refuses a set above 960 bytes (the rules from before the exec stay
 * in force). It also checks the two network cvars the server sees
 * itself — rate and snaps in the client's userinfo — against the active
 * rules and logs a cvar_violation line with src=userinfo.
 *
 * WHY: sv_cvar rules live in level state and vanish on every map load
 * (gap G6), and the 1024-byte configstring limit is easy to hit when
 * sets are combined (G7). The userinfo check is the one cvar signal the
 * client cannot hide (G2, server-side part).
 *
 * Precedence with the v0.8.1 switch (see docs/CVAR_RULES.md):
 *   wg_cvarrules "<name>"        -> that set, on every profile
 *   wg_cvarrules "off" / "none"  -> no set, even on the cup profile
 *   wg_cvarrules ""   (default)  -> v0.8.1 behaviour: "cup" when
 *                                   vanguard_netcode_profile is cup and
 *                                   vanguard_cup_cvarrules is 1, else none
 * Exactly one place execs a set (this module), so a cup server never
 * applies the cup file twice.
 *
 * Requires g_local.h first. Main game thread only.
 */

#ifndef VANGUARD_GAME_WOLFGUARD_WG_CVARRULES_H
#define VANGUARD_GAME_WOLFGUARD_WG_CVARRULES_H

/* G_InitGame via WG_Host_Init: register the cvar, reset per-map state.
 * The set is NOT applied here (see WG_Cvr_Frame). */
void WG_Cvr_Init(void);

/* Every frame via the host. The first call of a map decides which set
 * applies and queues its exec; later calls only watch the cvar so an
 * admin who changes it mid-map is told it applies at the next map. */
void WG_Cvr_Frame(int levelTime);

/* Server command "wg_cvarrules_apply begin|end <name>", queued by this
 * module around the exec. Internal; typed by hand it is harmless (an
 * "end" without a matching "begin" is ignored). */
void WG_Cvr_ApplyCmd(void);

/* ClientUserinfoChanged via the host: server-side rate/snaps check.
 * Ignored until the client's grace period after ClientBegin is over
 * (see WG_Cvr_ClientBegin). */
void WG_Cvr_ClientUserinfo(int clientNum, const char *userinfo);

/* ClientBegin via the host (v0.9.0, fixed after rc1): starts the grace
 * period (WG_CVR_GRACE_MS) of a client entering the map. Its end, in
 * WG_Cvr_Frame, checks the userinfo the client has THEN; every change
 * after that is checked at once. Repeated ClientBegin calls of the same
 * map (team change) do not restart it. */
void WG_Cvr_ClientBegin(int clientNum);

/* Slot freed: forget the per-client violation state. */
void WG_Cvr_ClientDisconnect(int clientNum);

/* Active set for wg_status / wg_players / client /wg_status.
 * name: the applied set ("-" when none was applied this map);
 * rules / bytes: what CS_SVCVAR holds right now (any source). */
void WG_Cvr_Summary(const char **name, int *rules, int *bytes);

/* Lines for wg_status. */
void WG_Cvr_PrintStatus(void);

#endif /* VANGUARD_GAME_WOLFGUARD_WG_CVARRULES_H */

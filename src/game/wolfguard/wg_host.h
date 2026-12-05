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
 *      (wg_telemetry.c, wg_checks.c) and the config assertions
 *      (wg_integrity.c).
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

/* ClientConnect, right after WG_Host_ClientSessionStart (v0.9.0: moved
 * from the very end of ClientConnect to before any visible effect, so a
 * rejected client never produced a "connected" line, a configstring or
 * an Omni-bot event). Returns NULL to accept, or the rejection text the
 * engine shows the client: the formatted ban message when the provider
 * rejected through act_ex (connect-time ban, MOD-5), else a generic
 * text. On rejection the host has already ended the WolfGuard session it
 * started for the slot; the caller only resets the slot's connection
 * state. char *, not const, because ClientConnect returns char *. */
char *WG_Host_ClientConnect(int clientNum, const char *userinfo, qboolean firstTime,
                            qboolean isBot);

/* ClientConnect, after every engine/mod rejection test (v0.9.0).
 * Starts or keeps the per-player WolfGuard session (wg_players);
 * firstTime as in ClientConnect. Not forwarded to the provider (it gets
 * client_connect through WG_Host_ClientConnect right after). */
void WG_Host_ClientSessionStart(int clientNum, qboolean firstTime, qboolean isBot);

/* End of ClientBegin (also re-entered on team and map changes). */
void WG_Host_ClientBegin(int clientNum);

/* ClientUserinfoChanged, after validation, before the configstring is
 * written. userinfo is the validated string (contains the IP; the
 * provider is trusted with it, telemetry never records it). */
void WG_Host_ClientUserinfoChanged(int clientNum, const char *userinfo);

/* Start of ClientDisconnect. */
void WG_Host_ClientDisconnect(int clientNum);

/* ClientCommand, argv[0] only, before the mod dispatches the command.
 * Observational: cannot block it. */
void WG_Host_ClientCommand(int clientNum, const char *cmd);

/* ClientThink, for every received usercmd, before antiwarp queueing,
 * the serverTime clamp and Pmove — i.e. exactly what the client sent.
 * Hot path. Near zero (one store + a few flag tests) only with
 * wg_checks 0, wg_telemetry 0 and the null provider; with the default
 * wg_checks 1 a human command also runs the plausibility checks (a few
 * dozen ops, no I/O). */
void WG_Host_Usercmd(gentity_t *ent, const usercmd_t *ucmd);

/* FireWeapon, right before the weapon's fire function runs. muzzle is
 * the trace start computed by CalcMuzzlePoints. */
void WG_Host_WeaponFire(gentity_t *ent, const vec3_t muzzle);

/* G_DamageExt, after hit-region classification and before antilag
 * restores the target position. hr is HR_NUM_HITREGIONS when the hit
 * was not classified (splash, world damage, ...). */
void WG_Host_Damage(gentity_t *targ, gentity_t *attacker, meansOfDeath_t mod, int damage,
                    hitRegion_t hr);

/* ConsoleCommand, after the mod's own command table found nothing.
 * qtrue if the provider handled the command. */
qboolean WG_Host_ConsoleCommand(const char *cmd);

/* G_SnapshotCallbackExt. qfalse = do not send entityNum to clientNum.
 * Always qtrue unless a provider sets the phase-3 snapshot_filter. */
qboolean WG_Host_SnapshotFilter(int entityNum, int clientNum);

/* A usercmd plausibility finding, called by wg_checks.c exactly when
 * it writes its rate-limited "WolfGuard: check=..." line. Forwarded to
 * the provider's optional check hook (the bridge sends it to the
 * agent). */
void WG_Host_CheckFinding(int clientNum, const char *check, int value, int limit);

/* G_RunFrame, after level.time was advanced. */
void WG_Host_Frame(int levelTime);

/* BeginIntermission: the round is over (telemetry marks it and flushes).
 * Host-internal event, not forwarded to the provider. */
void WG_Host_RoundEnd(void);

/* wg_status: provider state and collector status lines (printed below
 * the fixed-format startup banner). */
void WG_Host_PrintStatus(void);

/* Carry out a ban that does not come from the provider (the signed
 * global ban list, wg_banlist_game.c): tier WG_TIER_TEMP_BAN or
 * WG_TIER_GLOBAL_BAN, public ban id, end time (0 = none), source tag
 * for the log line. Drops the client with the standard ban message
 * (wg_messages.c). Returns 0 when carried out, 1 when refused (bot,
 * slot empty, bad id/time — logged by the host). */
int WG_Host_EnforceBan(int clientNum, int tier, const char *banId, unsigned long untilUnix,
                       const char *source);

/* Line of sight between two clients (see wg_host_t.trace_visible):
 * 1 visible, 0 blocked, -1 invalid. For the host-side collectors. */
int WG_Host_TraceVisible(int viewer, int target);

/* Provider identity for the startup banner and wg_status. Valid at any
 * time (before WG_Host_Init they describe the linked provider as is). */
qboolean WG_Host_ProviderActive(void);
const char *WG_Host_ProviderVersion(void);

/* Short provider state for the banner's Provider line (<= 40 chars):
 * "bridge off", "agent not connected", "agent handshake", "agent
 * connected"; "null" for a provider without a state_text hook. */
const char *WG_Host_ProviderState(void);

/* What the provider state means for enforcement (v0.9.0), appended to
 * the banner's Provider line and shown by /wg_status:
 * "no enforcement" (bridge off or no provider), "deny cache only"
 * (bridge configured, agent not connected: known bans from the
 * persisted deny cache are still refused at connect) or "enforcing"
 * (agent connected: verdicts are carried out). */
const char *WG_Host_EnforcementText(void);

#endif /* VANGUARD_GAME_WOLFGUARD_WG_HOST_H */

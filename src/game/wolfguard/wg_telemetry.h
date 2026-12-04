/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_telemetry.h — WolfGuard telemetry collector (DESIGN.md P1.3).
 *
 * Open, host-side signal collection: records what players do (aim
 * movement, shots, hits, sessions) into a ring buffer and writes it as
 * JSON Lines to fs_homepath/<fs_game>/wolfguard/telemetry/. The files
 * are the input for the offline analysis tool (P1.4) and later for the
 * WolfGuard agent. Nothing here judges anything.
 *
 * Controlled by the cvar wg_telemetry (default 0 = off). With 0 every
 * entry point returns after one integer test and no file is opened. (The
 * separate plausibility checks, wg_checks, are on by default and have
 * their own small per-command cost.)
 *
 * The file format is documented in docs/WG_TELEMETRY.md — keep both in
 * sync (and bump WG_TEL_FORMAT for incompatible changes).
 *
 * Privacy (owner decision D9): no IP addresses and no player names are
 * written, and cl_guid only as a salted HMAC pseudonym ("guid_hash",
 * key = the secret, auto-generated cvar wg_telemetry_salt). Analysis can
 * still follow one player across sessions on the same server.
 *
 * Requires g_local.h first. Main game thread only.
 */

#ifndef VANGUARD_GAME_WOLFGUARD_WG_TELEMETRY_H
#define VANGUARD_GAME_WOLFGUARD_WG_TELEMETRY_H

#include "wg_interface.h"

/* G_InitGame / G_ShutdownGame (via WG_Host_Init / WG_Host_Shutdown).
 * Shutdown flushes and closes the file of the current map. */
void WG_Tel_Init(void);
void WG_Tel_Shutdown(void);

/* Every server frame: re-reads wg_telemetry once per second, opens or
 * closes the output accordingly and flushes the ring buffer. */
void WG_Tel_Frame(int levelTime);

/* Intermission started: write a round_end line and flush. */
void WG_Tel_RoundEnd(void);

/* qtrue while wg_telemetry >= 1. Cheap; the host uses it to decide
 * whether it needs to build the event payloads at all. */
qboolean WG_Tel_Active(void);

/* Event inputs (called by wg_host.c only). */
void WG_Tel_ClientBegin(int clientNum);
void WG_Tel_ClientUserinfo(int clientNum, const char *userinfo);
void WG_Tel_ClientDisconnect(int clientNum);
void WG_Tel_Usercmd(const wg_usercmd_t *cmd);
void WG_Tel_Fire(const wg_fire_t *fire);
void WG_Tel_Damage(const wg_damage_t *dmg);

/* A plausibility-check finding (wg_checks.c) as a "flag" record. check
 * is a fixed identifier (no escaping needed). */
void WG_Tel_Flag(int clientNum, const char *check, int value, int limit);

/* Salted GUID pseudonym of a client (16 lowercase hex chars, the same
 * value telemetry writes as "guid_hash"), or "" when the slot has no
 * cl_guid. Works with wg_telemetry 0 as well: the salt is registered
 * and generated in WG_Tel_Init regardless of the level. Used by
 * wg_checks.c so its games.log lines identify a player the same
 * privacy-preserving way as telemetry (owner decision D9).
 * size must be at least 17. */
void WG_Tel_ClientGuidHash(int clientNum, char *out, int size);

/* Lines for wg_status. */
void WG_Tel_PrintStatus(void);

#endif /* VANGUARD_GAME_WOLFGUARD_WG_TELEMETRY_H */

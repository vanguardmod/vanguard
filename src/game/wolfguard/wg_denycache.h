/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_denycache.h — the WolfGuard deny cache (v0.9.0, task MOD-6).
 *
 * WHAT: a bounded table "who must not join this server", keyed by
 * SHA-256(cl_guid). Each entry carries the ban id, the tier (TEMP_BAN
 * or GLOBAL_BAN), the end time (Unix seconds, 0 = no end) and the
 * public reason. The bridge provider fills it from the agent's
 * deny_sync frames and from the bans it carries out itself, checks it
 * synchronously in client_connect (one hash, one table scan) and
 * persists it to fs_homepath/<fs_game>/wolfguard/denycache.
 *
 * WHY: the agent's online ban check is asynchronous and the agent may
 * be down or restarting. The cache makes a ban stick without the agent
 * (fail-open for gameplay, but a known ban keeps being enforced until
 * it expires — WolfGuard design §6.10.3/§6.10.5) and lets the banned
 * player see the ban message on the connect screen instead of after
 * loading the map.
 *
 * PRIVACY (decisions D9, D23): only the SHA-256 of the GUID is stored
 * — the same key as the WolfGuard ban list, never the raw GUID, a name
 * or an IP address. The design's optional IP entries for local temp
 * bans are NOT implemented: the bridge events carry no IP (see
 * docs/WG_BRIDGE.md, privacy), so IP-based local bans would first need
 * a protocol extension.
 *
 * FILE FORMAT (text, one entry per line, same entry syntax as the
 * protocol so there is one parser):
 *
 *   WGDC 1
 *   <guid_sha256>,<ban_id|->,<TEMP_BAN|GLOBAL_BAN>,<until>,<reason>
 *   ...
 *   sha256 <64 hex: SHA-256 of every byte above this line>
 *
 * The trailer detects a truncated or edited file: a file that fails
 * any check is ignored as a whole (one warning by the caller) instead
 * of being half-trusted. Written to "<path>.tmp" and renamed over the
 * old file (atomic on every platform, wg_bridge_io.c).
 *
 * SDK-free C89 (compiled into qagame and the standalone tests).
 */

#ifndef VANGUARD_GAME_WOLFGUARD_WG_DENYCACHE_H
#define VANGUARD_GAME_WOLFGUARD_WG_DENYCACHE_H

#include <stddef.h>

#include "wg_messages.h"   /* WG_MSG_REASON_MAX, WG_MSG_BANID_SIZE */

/* Bound of the table (design: "bounded, e.g. 4096 entries"). A full
 * table refuses new entries (counted, reported by the caller) rather
 * than evicting: silently forgetting a ban would be worse than a
 * visible "cache full" warning. */
#define WG_DC_MAX 4096

/* Longest valid line in the file / entry value (64 + 1 + 12 + 1 + 10 +
 * 1 + 10 + 1 + 48 = 148), with room to spare. */
#define WG_DC_LINE_MAX 200

typedef struct
{
	unsigned char hash[32];                   /* SHA-256(cl_guid), binary       */
	char          banId[WG_MSG_BANID_SIZE];   /* WG-XXXX-XXXX or "" (pending)  */
	int           tier;                       /* WG_TIER_TEMP_BAN / _GLOBAL_BAN */
	unsigned long until;                      /* Unix seconds, 0 = no end      */
	char          reason[WG_MSG_REASON_MAX + 1];
} wg_dc_entry_t;

typedef struct
{
	int           n;
	wg_dc_entry_t e[WG_DC_MAX];
} wg_dc_table_t;

void WG_Dc_Clear(wg_dc_table_t *t);

/* Add or replace (same hash) an entry. Returns 0, or -1 when the table
 * is full. */
int WG_Dc_Put(wg_dc_table_t *t, const wg_dc_entry_t *e);

/* Remove the entry with this hash. Returns 1 if one was removed. */
int WG_Dc_Remove(wg_dc_table_t *t, const unsigned char hash[32]);

/* Remove every entry with this ban id. Returns the number removed. */
int WG_Dc_RemoveBanId(wg_dc_table_t *t, const char *banId);

/* The live entry for hash at time now (expired entries never match),
 * or NULL. */
const wg_dc_entry_t *WG_Dc_Find(const wg_dc_table_t *t, const unsigned char hash[32],
                                unsigned long now);

/* Drop expired entries. Returns the number removed. */
int WG_Dc_Prune(wg_dc_table_t *t, unsigned long now);

/* Parse "hash,ban_id,tier,until,reason" (the deny_sync entry value and
 * the file line). Strict: 64 hex chars; ban id "-"/"" or canonical
 * WG-XXXX-XXXX; tier TEMP_BAN/GLOBAL_BAN (or 3/4); until decimal 0 ..
 * WG_MSG_TIME_MAX, and non-zero for TEMP_BAN (a temporary ban always
 * has an end); the reason is the rest of the line, sanitised. Returns
 * 0 on success, -1 for anything malformed (out undefined). */
int WG_Dc_ParseEntry(const char *s, wg_dc_entry_t *out);

/* Inverse of WG_Dc_ParseEntry (no newline). size >= WG_DC_LINE_MAX. */
void WG_Dc_FormatEntry(const wg_dc_entry_t *e, char *out, size_t size);

/* Write t (without the entries expired at now) to path atomically.
 * Returns 0, or -1 with err set. */
int WG_Dc_Save(const wg_dc_table_t *t, const char *path, unsigned long now, char *err,
               size_t errSize);

/* Load path into t (cleared first). Returns 0 (loaded; expired entries
 * already dropped), 1 (no file: a fresh cache, not an error) or -1
 * (unreadable, corrupt, wrong checksum: t is left empty, err says
 * why). */
int WG_Dc_Load(wg_dc_table_t *t, const char *path, unsigned long now, char *err,
               size_t errSize);

#endif /* VANGUARD_GAME_WOLFGUARD_WG_DENYCACHE_H */

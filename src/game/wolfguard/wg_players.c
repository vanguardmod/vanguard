/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_players.c — per-player WolfGuard state and the wg_players /
 * wg_status views (DESIGN.md §6.12, D26, PHASE2.md MOD-15, v0.9.0).
 * Contract, privacy and persistence rules: wg_players.h.
 *
 * Output format (server command; the client command prints the same):
 *
 *   WolfGuard players (agent: -, judge: -, cvarrules: cup 30/633B)
 *   slot guid_hash        tier     src            ca cd ms tr fp cv  name
 *      0 3f9a0c1d22b7e410 -        -               0  0  0  0  0  0  ^7Alice
 *     11 -                -        -               -  -  -  -  -  -  [bot] Dan
 *   recent actions this map: none
 *
 * Every line goes through wg_PlOut, which prints to the server console
 * (G_Printf — under rcon the engine redirects it to the requester and
 * does not write it to the console log) or collects it for one client.
 * There is deliberately no path from here to G_LogPrintf: the name
 * column must never reach games.log (D9).
 */

#include "../g_local.h"
#include "../../../etmain/ui/menudef.h"   /* RL_NONE (referee levels) */
#include "wg_telemetry.h"     /* WG_Tel_ClientGuidHash */
#include "wg_cvarrules.h"     /* WG_Cvr_Summary */
#include "wg_host.h"          /* WG_Host_ProviderActive */
#include "wg_players.h"
#include "wg_banlist_game.h"  /* WG_BlG_ShortText (ban list line of /wg_status) */
#include "../bg_vg_i18n.h"    /* vg_Tr: translatable lines (docs/I18N.md) */

/* Counter columns in display order. The first five are the usercmd
 * checks in wg_chk_id_t order (wg_checks.c), the last the cvar
 * violations. */
#define WG_PL_NCHECKS   5
#define WG_PL_CV        WG_PL_NCHECKS
#define WG_PL_NCOUNTERS (WG_PL_NCHECKS + 1)

/* Display tiers kept per slot. KICK and above are not slot state: the
 * player is removed, so they go to the recent-actions list instead. */
#define WG_PL_TIER_NONE (-1)

#define WG_PL_SRC_MAX   16
#define WG_PL_SID_LEN   8
#define WG_PL_ACTIONS   16          /* recent actions kept per map */
#define WG_PL_BAN_MAX   32

/* Client output is sent in "print" server commands. One command must
 * stay well below the 1022-byte command limit, and a full 64-slot table
 * must not flood the client's reliable-command buffer (64 entries), so
 * lines are packed into chunks of up to this many bytes (~10 rows). */
#define WG_PL_CHUNK     900

typedef struct
{
	int  used;                       /* slot holds a session */
	char sid[WG_PL_SID_LEN + 1];     /* per-session id (8 hex) */
	int  tier;                       /* WG_PL_TIER_NONE / OBSERVED / FLAGGED */
	char src[WG_PL_SRC_MAX];         /* where the tier came from */
	int  counters[WG_PL_NCOUNTERS];  /* ca cd ms tr fp cv, per session */
	int  regMap;                     /* wg_pl<n> registered on this map */
	vmCvar_t cvar;                   /* the hidden persistence cvar */
} wg_pl_slot_t;

typedef struct
{
	int           slot;              /* -1 = no slot (deny cache) */
	char          guidHash[24];
	wg_ban_tier_t tier;
	char          ban[WG_PL_BAN_MAX];
	char          src[WG_PL_SRC_MAX];
	int           utcMinute;         /* minute of the day, UTC */
	int           denycache;         /* rejected at connect */
} wg_pl_action_t;

typedef struct
{
	wg_pl_slot_t   slot[MAX_CLIENTS];
	wg_pl_action_t act[WG_PL_ACTIONS];
	int            nAct;             /* total this map (ring index = nAct % N) */
	char           agent[24];
	char           judge[24];
} wg_pl_state_t;

static wg_pl_state_t s_wg_pl;

/* ------------------------------------------------------------------ */
/* Output sink: server console or one client                          */
/* ------------------------------------------------------------------ */

typedef struct
{
	int  clientNum;                  /* -1 = server console */
	char buf[WG_PL_CHUNK + 128];
	int  len;
} wg_pl_out_t;

static void wg_PlFlush(wg_pl_out_t *o)
{
	if (o->clientNum >= 0 && o->len > 0)
	{
		trap_SendServerCommand(o->clientNum, va("print \"%s\"", o->buf));
	}
	o->len    = 0;
	o->buf[0] = '\0';
}

/* Append one line (without trailing newline). For a client, double
 * quotes (would end the print argument) and backslashes become '\''
 * and '/'; names are user-controlled. */
static void wg_PlOut(wg_pl_out_t *o, const char *line)
{
	char tmp[256];
	char *p;

	if (o->clientNum < 0)
	{
		/* i18n: lines may be vg_Tr segments; the console gets the
		 * plain English text, a client decodes them in its cgame. */
		G_Printf("%s\n", vg_TrEnglish(line));
		return;
	}
	Q_strncpyz(tmp, line, sizeof(tmp) - 1);
	for (p = tmp; *p; p++)
	{
		if (*p == '"')
		{
			*p = '\'';
		}
		else if (*p == '\\')
		{
			*p = '/';
		}
	}
	if (o->len + (int)strlen(tmp) + 1 > WG_PL_CHUNK)
	{
		wg_PlFlush(o);
	}
	Q_strcat(o->buf, sizeof(o->buf), tmp);
	Q_strcat(o->buf, sizeof(o->buf), "\n");
	o->len = (int)strlen(o->buf);
}

/* ------------------------------------------------------------------ */
/* Persistence (hidden wg_pl<n> cvars)                                */
/* ------------------------------------------------------------------ */

static void wg_PlSave(int n)
{
	wg_pl_slot_t *s = &s_wg_pl.slot[n];
	char         name[16];

	Com_sprintf(name, sizeof(name), "wg_pl%d", n);
	/* Registered lazily, once per map and only for slots that are
	 * actually used, so cvarlist does not grow by 64 entries on an
	 * empty server. CVAR_ROM: the console cannot fake a slot's state;
	 * CVAR_TEMP: never written to etconfig. The game module itself may
	 * still set a ROM cvar. */
	if (!s->regMap)
	{
		trap_Cvar_Register(&s->cvar, name, "", CVAR_ROM | CVAR_TEMP);
		s->regMap = 1;
	}
	if (!s->used)
	{
		trap_Cvar_Set(name, "");
		return;
	}
	trap_Cvar_Set(name, va("%s %d %s %d %d %d %d %d %d", s->sid, s->tier,
	                       s->src[0] ? s->src : "-",
	                       s->counters[0], s->counters[1], s->counters[2],
	                       s->counters[3], s->counters[4], s->counters[5]));
}

static void wg_PlLoad(int n)
{
	wg_pl_slot_t *s = &s_wg_pl.slot[n];
	char         val[MAX_CVAR_VALUE_STRING];
	char         sid[16], src[WG_PL_SRC_MAX + 8];
	int          c[WG_PL_NCOUNTERS], tier;

	memset(s, 0, sizeof(*s));
	trap_Cvar_VariableStringBuffer(va("wg_pl%d", n), val, sizeof(val));
	if (!val[0])
	{
		return;
	}
	/* Field widths bound every string read; anything malformed is
	 * dropped (the slot simply starts empty). */
	if (sscanf(val, "%8s %d %15s %d %d %d %d %d %d", sid, &tier, src,
	           &c[0], &c[1], &c[2], &c[3], &c[4], &c[5]) != 9)
	{
		return;
	}
	s->used = 1;
	Q_strncpyz(s->sid, sid, sizeof(s->sid));
	s->tier = (tier == WG_TIER_OBSERVED || tier == WG_TIER_FLAGGED) ? tier : WG_PL_TIER_NONE;
	Q_strncpyz(s->src, Q_stricmp(src, "-") ? src : "", sizeof(s->src));
	memcpy(s->counters, c, sizeof(s->counters));
}

/* ------------------------------------------------------------------ */
/* Recording                                                          */
/* ------------------------------------------------------------------ */

static qboolean wg_PlValid(int n)
{
	return (n >= 0 && n < MAX_CLIENTS && n < level.maxclients) ? qtrue : qfalse;
}

/* Raise the display tier (never lower it within a session). */
static void wg_PlRaise(int n, int tier, const char *src)
{
	wg_pl_slot_t *s = &s_wg_pl.slot[n];
	char         *p;

	if (s->tier != WG_PL_TIER_NONE && tier <= s->tier)
	{
		return;
	}
	s->tier = tier;
	Q_strncpyz(s->src, (src && *src) ? src : "agent", sizeof(s->src));
	/* Single token for the persisted cvar. */
	for (p = s->src; *p; p++)
	{
		if (*p <= ' ' || *p == '"' || *p == '\\')
		{
			*p = '_';
		}
	}
}

/* Make sure the slot has a session (a finding can arrive for a client
 * whose connect predates this module, e.g. right after an upgrade). */
static wg_pl_slot_t *wg_PlSlot(int n)
{
	wg_pl_slot_t *s = &s_wg_pl.slot[n];

	if (!s->used)
	{
		WG_Pl_ClientConnect(n, qtrue, qfalse);
	}
	return s;
}

static int wg_PlUtcMinute(void)
{
	/* Wall clock straight from the C library (Unix seconds are UTC by
	 * definition). v0.9.0 fix: this used the return value of
	 * trap_RealTime, which is a success flag (1), not the time — every
	 * action was listed at "00:00 UTC". trap_RealTime would also give
	 * the server's local time, not UTC. */
	time_t t = time(NULL);

	return t > 0 ? (int)((unsigned long)t / 60UL % 1440UL) : 0;
}

static void wg_PlAddAction(int slot, const char *guidHash, wg_ban_tier_t tier, const char *banId,
                           const char *src, int denycache)
{
	wg_pl_action_t *a = &s_wg_pl.act[s_wg_pl.nAct % WG_PL_ACTIONS];
	char           *p;

	memset(a, 0, sizeof(*a));
	a->slot      = slot;
	a->tier      = tier;
	a->denycache = denycache;
	a->utcMinute = wg_PlUtcMinute();
	Q_strncpyz(a->guidHash, (guidHash && *guidHash) ? guidHash : "-", sizeof(a->guidHash));
	Q_strncpyz(a->ban, (banId && *banId) ? banId : "-", sizeof(a->ban));
	Q_strncpyz(a->src, (src && *src) ? src : "agent", sizeof(a->src));
	for (p = a->ban; *p; p++)
	{
		if (*p <= ' ' || *p == '"' || *p == '\\')
		{
			*p = '_';
		}
	}
	s_wg_pl.nAct++;
}

void WG_Pl_Init(void)
{
	int i;

	memset(&s_wg_pl, 0, sizeof(s_wg_pl));
	Q_strncpyz(s_wg_pl.agent, "-", sizeof(s_wg_pl.agent));
	Q_strncpyz(s_wg_pl.judge, "-", sizeof(s_wg_pl.judge));
	for (i = 0; i < MAX_CLIENTS && i < level.maxclients; i++)
	{
		wg_PlLoad(i);
	}
}

void WG_Pl_ClientConnect(int clientNum, qboolean firstTime, qboolean isBot)
{
	wg_pl_slot_t *s;
	unsigned int h;

	(void)isBot;    /* bots get a session too; the view prints "-" for them */
	if (!wg_PlValid(clientNum))
	{
		return;
	}
	s = &s_wg_pl.slot[clientNum];

	/* Carried over a map change and state present: keep it. */
	if (!firstTime && s->used)
	{
		return;
	}

	memset(s->counters, 0, sizeof(s->counters));
	s->tier   = WG_PL_TIER_NONE;
	s->src[0] = '\0';
	s->used   = 1;

	/* Session id: not a secret, only has to differ between sessions of
	 * the same slot. Mix of engine uptime, level time, slot and rand(). */
	h = (unsigned int)trap_Milliseconds() * 2654435761u;
	h ^= (unsigned int)level.time * 40503u;
	h ^= (unsigned int)(clientNum + 1) << 24;
	h ^= (unsigned int)rand() * 69069u;
	Com_sprintf(s->sid, sizeof(s->sid), "%08x", h);

	wg_PlSave(clientNum);
}

void WG_Pl_ClientDisconnect(int clientNum)
{
	if (!wg_PlValid(clientNum))
	{
		return;
	}
	{
		wg_pl_slot_t *s = &s_wg_pl.slot[clientNum];

		/* Clear the session but keep regMap/cvar: the cvar handle stays
		 * registered for the rest of the map. Saving an unused slot
		 * empties wg_pl<n>, so the next map does not resurrect it. */
		s->used = 0;
		memset(s->sid, 0, sizeof(s->sid));
		memset(s->counters, 0, sizeof(s->counters));
		s->tier   = WG_PL_TIER_NONE;
		s->src[0] = '\0';
		wg_PlSave(clientNum);
	}
}

void WG_Pl_NoteCheck(int clientNum, int checkIndex, int n)
{
	wg_pl_slot_t *s;

	if (!wg_PlValid(clientNum) || checkIndex < 0 || checkIndex >= WG_PL_NCHECKS || n <= 0)
	{
		return;
	}
	s = wg_PlSlot(clientNum);
	s->counters[checkIndex] += n;
	/* Mod findings raise the display state to OBSERVED only (§6.12):
	 * the mod reports, it does not judge (D1). */
	wg_PlRaise(clientNum, WG_TIER_OBSERVED, "mod");
	wg_PlSave(clientNum);
}

void WG_Pl_NoteCvar(int clientNum, int n)
{
	wg_pl_slot_t *s;

	if (!wg_PlValid(clientNum) || n <= 0)
	{
		return;
	}
	s = wg_PlSlot(clientNum);
	s->counters[WG_PL_CV] += n;
	wg_PlRaise(clientNum, WG_TIER_OBSERVED, "mod");
	wg_PlSave(clientNum);
}

void WG_Pl_NoteAct(int clientNum, wg_ban_tier_t tier, const char *banId, const char *src)
{
	if (!wg_PlValid(clientNum))
	{
		return;
	}
	if (tier == WG_TIER_OBSERVED || tier == WG_TIER_FLAGGED)
	{
		wg_PlSlot(clientNum);
		wg_PlRaise(clientNum, (int)tier, src);
		wg_PlSave(clientNum);
		return;
	}
	if (tier >= WG_TIER_KICK && tier <= WG_TIER_GLOBAL_BAN)
	{
		char gh[24];

		WG_Tel_ClientGuidHash(clientNum, gh, sizeof(gh));
		wg_PlAddAction(clientNum, gh, tier, banId, src, 0);
	}
}

void WG_Pl_NoteDenyCache(const char *guidHash, wg_ban_tier_t tier, const char *banId)
{
	/* v0.9.0: the tier of the cache entry (TEMP_BAN or GLOBAL_BAN) is
	 * passed in by the host's connect-time rejection; before, TEMP_BAN
	 * was assumed for every entry. */
	wg_PlAddAction(-1, guidHash, tier, banId, "denycache", 1);
}

void WG_Pl_SetAgentState(const char *agent, const char *judge)
{
	Q_strncpyz(s_wg_pl.agent, (agent && *agent) ? agent : "-", sizeof(s_wg_pl.agent));
	Q_strncpyz(s_wg_pl.judge, (judge && *judge) ? judge : "-", sizeof(s_wg_pl.judge));
}

const char *WG_Pl_SessionId(int clientNum)
{
	if (!wg_PlValid(clientNum) || !s_wg_pl.slot[clientNum].used)
	{
		return "";
	}
	return s_wg_pl.slot[clientNum].sid;
}

/* ------------------------------------------------------------------ */
/* Views                                                              */
/* ------------------------------------------------------------------ */

static const char *wg_PlTierName(int tier)
{
	switch (tier)
	{
	case WG_TIER_OBSERVED:   return "OBSERVED";
	case WG_TIER_FLAGGED:    return "FLAGGED";
	case WG_TIER_KICK:       return "KICK";
	case WG_TIER_TEMP_BAN:   return "TEMP_BAN";
	case WG_TIER_GLOBAL_BAN: return "GLOBAL_BAN";
	default:                 return "-";
	}
}

static void wg_PlTable(wg_pl_out_t *o, qboolean anon)
{
	const char *set;
	int        rules, bytes, i, shown = 0;
	char       line[256];

	WG_Cvr_Summary(&set, &rules, &bytes);
	/* i18n: prose lines are vg_Tr sentences; the column header and
	 * the rows are technical (column keys, values) and stay plain. */
	Q_strncpyz(line, vg_Tr("WolfGuard players (agent: %s, judge: %s, cvarrules: %s %d/%dB)",
	                       s_wg_pl.agent, s_wg_pl.judge, set, rules, bytes), sizeof(line));
	wg_PlOut(o, line);
	wg_PlOut(o, anon ? "slot guid_hash        tier     src            ca cd ms tr fp cv"
	                 : "slot guid_hash        tier     src            ca cd ms tr fp cv  name");

	for (i = 0; i < level.maxclients && i < MAX_CLIENTS; i++)
	{
		gclient_t    *cl = &level.clients[i];
		wg_pl_slot_t *s  = &s_wg_pl.slot[i];
		char         row[160];

		if (cl->pers.connected == CON_DISCONNECTED)
		{
			continue;
		}
		shown++;

		if (g_entities[i].r.svFlags & SVF_BOT)
		{
			/* Bots are never checked (wg_checks skips them) and have no
			 * GUID: every column is "-", so nobody reads a 0 as "clean". */
			Com_sprintf(row, sizeof(row), "%4d %-16s %-8s %-14s %2s %2s %2s %2s %2s %2s",
			            i, "-", "-", "-", "-", "-", "-", "-", "-", "-");
		}
		else
		{
			char gh[24];

			WG_Tel_ClientGuidHash(i, gh, sizeof(gh));
			Com_sprintf(row, sizeof(row), "%4d %-16s %-8s %-14s %2d %2d %2d %2d %2d %2d",
			            i, gh[0] ? gh : "-", wg_PlTierName(s->used ? s->tier : WG_PL_TIER_NONE),
			            (s->used && s->src[0]) ? s->src : "-",
			            s->counters[0], s->counters[1], s->counters[2],
			            s->counters[3], s->counters[4], s->counters[5]);
		}
		if (anon)
		{
			wg_PlOut(o, row);
		}
		else
		{
			/* Name: display only, live view only (D26). */
			Com_sprintf(line, sizeof(line), "%s  %s", row, cl->pers.netname);
			wg_PlOut(o, line);
		}
	}
	if (!shown)
	{
		wg_PlOut(o, vg_Tr("(no players connected)"));
	}

	if (!s_wg_pl.nAct)
	{
		wg_PlOut(o, vg_Tr("recent actions this map: none"));
		return;
	}
	wg_PlOut(o, vg_Tr("recent actions this map:"));
	i = s_wg_pl.nAct > WG_PL_ACTIONS ? s_wg_pl.nAct - WG_PL_ACTIONS : 0;
	for (; i < s_wg_pl.nAct; i++)
	{
		const wg_pl_action_t *a = &s_wg_pl.act[i % WG_PL_ACTIONS];
		char                 slotTxt[8];

		/* Names are never kept for actions: the player is gone, and the
		 * list identifies them by slot and pseudonym only. */
		if (a->slot >= 0)
		{
			Com_sprintf(slotTxt, sizeof(slotTxt), "%d", a->slot);
		}
		else
		{
			Q_strncpyz(slotTxt, "-", sizeof(slotTxt));
		}
		Com_sprintf(line, sizeof(line), "  %s %s %s %s %s %02d:%02d UTC", slotTxt, a->guidHash,
		            wg_PlTierName(a->tier), a->ban, a->src, a->utcMinute / 60, a->utcMinute % 60);
		wg_PlOut(o, line);
	}
}

/* "anon" as the first argument (any case) drops the name column. */
static qboolean wg_PlAnonArg(int argIndex)
{
	char arg[16];

	if (trap_Argc() <= argIndex)
	{
		return qfalse;
	}
	trap_Argv(argIndex, arg, sizeof(arg));
	return !Q_stricmp(arg, "anon") ? qtrue : qfalse;
}

void WG_Pl_ServerCmd(void)
{
	wg_pl_out_t o;

	o.clientNum = -1;
	o.len       = 0;
	o.buf[0]    = '\0';
	wg_PlTable(&o, wg_PlAnonArg(1));
}

void WG_Pl_ClientCmdPlayers(gentity_t *ent)
{
	wg_pl_out_t o;

	if (!ent || !ent->client)
	{
		return;
	}
	o.clientNum = (int)(ent - g_entities);
	o.len       = 0;
	o.buf[0]    = '\0';

	/* D26: per-player state only for logged-in referees (and rcon-level
	 * referees). Everyone else gets the public, server-level view. */
	if (ent->client->sess.referee == RL_NONE)
	{
		wg_PlOut(&o, vg_Tr("wg_players: not allowed (referees only) - try /wg_status"));  /* i18n */
		wg_PlFlush(&o);
		return;
	}
	wg_PlTable(&o, wg_PlAnonArg(1));
	wg_PlFlush(&o);
}

/* Number of enforced actions this map (KICK and above, deny cache).
 * OBSERVED/FLAGGED are not counted: that would publish unreviewed
 * suspicion; enforced outcomes are public anyway (wg_announce). */
static int wg_PlEnforcedCount(void)
{
	return s_wg_pl.nAct;
}

void WG_Pl_ClientCmdStatus(gentity_t *ent)
{
	wg_pl_out_t o;
	const char  *set;
	int         rules, bytes;
	char        integ[64];
	char        line[256];

	if (!ent || !ent->client)
	{
		return;
	}
	o.clientNum = (int)(ent - g_entities);
	o.len       = 0;
	o.buf[0]    = '\0';

	WG_Cvr_Summary(&set, &rules, &bytes);
	trap_Cvar_VariableStringBuffer("wg_integrity", integ, sizeof(integ));

	/* Server-level state only — nothing about any player (D26). */
	/* i18n: labels are vg_Tr sentences; the state values (agent,
	 * provider, ban list words) are technical and stay English. */
	wg_PlOut(&o, vg_Tr("WolfGuard status (server)"));
	/* v0.9.0: bridge/agent state plus what it means for enforcement
	 * (same words as the startup banner). Server level only. */
	Q_strncpyz(line, vg_Tr("  provider:   %s (%s)", WG_Host_ProviderState(),
	                       WG_Host_EnforcementText()), sizeof(line));
	wg_PlOut(&o, line);
	Q_strncpyz(line, vg_Tr("  agent:      %s (judge: %s)", s_wg_pl.agent, s_wg_pl.judge), sizeof(line));
	wg_PlOut(&o, line);
	Q_strncpyz(line, vg_Tr("  integrity:  %s", integ[0] ? integ : "-"), sizeof(line));
	wg_PlOut(&o, line);
	Q_strncpyz(line, vg_Tr("  cvar rules: %s (%d rules, %d bytes)", set, rules, bytes), sizeof(line));
	wg_PlOut(&o, line);
	{
		/* Global ban list state (server level, public: the serial is
		 * in serverinfo as wg_bl anyway). */
		char bl[64];

		WG_BlG_ShortText(bl, sizeof(bl));
		Q_strncpyz(line, vg_Tr("  ban list:   %s", bl), sizeof(line));
		wg_PlOut(&o, line);
	}
	Q_strncpyz(line, vg_Tr("  actions this map: %d", wg_PlEnforcedCount()), sizeof(line));
	wg_PlOut(&o, line);
	wg_PlFlush(&o);
}

void WG_Pl_PrintStatus(void)
{
	G_Printf("^7  Players:      agent=%s judge=%s actions this map=%d (wg_players for details)\n",
	         s_wg_pl.agent, s_wg_pl.judge, wg_PlEnforcedCount());
}

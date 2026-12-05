/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_host.c — host side of the WolfGuard interface (API v2).
 *
 * Owns the per-map provider pointer, the host-services table handed to
 * the provider, and the WG_Host_* dispatch functions called from
 * qagame. See wg_host.h for the contract of each call site and
 * wg_interface.h for the provider ABI.
 *
 * Fail-open by design (DESIGN.md D10): any problem with the provider
 * (wrong API version, short table, init failure) is logged loudly and
 * the map continues WITHOUT a provider. A broken anti-cheat module must
 * never take a game server down or block players from joining.
 */

#include <stddef.h>               /* offsetof */

#include "../g_local.h"
#include "../g_vanguard.h"        /* vg_Fun_ModeString, vg_Netcode_ProfileName */
#include "version_generated.h"    /* ETL_BUILD_VERSION */
#include "wg_host.h"
#include "wg_telemetry.h"
#include "wg_checks.h"
#include "wg_integrity.h"
#include "wg_cvarrules.h"     /* v0.9.0 MOD-12: wg_cvarrules + rate/snaps check */
#include "wg_players.h"       /* v0.9.0 MOD-15: per-player state, wg_players */
#include "wg_messages.h"      /* v0.9.0 MOD-4: player-visible texts (one place, D21) */
#include "wg_banlist_game.h"  /* signed global ban list (works without the bridge) */

/* Smallest provider table this host accepts: everything up to and
 * including snapshot_filter, i.e. the complete API-v2 table. When a
 * member is appended in a later version, keep this constant at the v2
 * size and test struct_size before reading the new member, so v2
 * providers keep loading. */
#define WG_HOST_MIN_IFACE_SIZE ((int)sizeof(wg_interface_t))

/* Longest line the log service accepts (G_LogPrintf formats into a
 * 1024-byte buffer that also holds the timestamp and the prefix). */
#define WG_HOST_LOG_MAX 900

/* Does the provider table p contain member m? Members appended after
 * API v2 (check, print_status, state_text) are read only when the
 * provider's struct_size covers them, so a provider compiled against
 * the shorter v0.8 table keeps loading (append-only ABI rule of
 * wg_interface.h). */
#define WG_HOST_IFACE_HAS(p, m) \
	((p)->struct_size >= (int)(offsetof(wg_interface_t, m) + sizeof(((wg_interface_t *)0)->m)))

typedef struct
{
	/* Provider for the current map, or NULL when none is linked, it was
	 * rejected, or its init() failed. Every dispatch tests this first. */
	const wg_interface_t *provider;

	/* What WG_GetProvider() returned, even if rejected — used only for
	 * the banner/status text, never called through. */
	const wg_interface_t *linked;

	/* serverTime of the previous usercmd per client, to derive the
	 * per-command msec independent of the game's own commandTime (which
	 * antiwarp rewrites). 0 = no command seen since connect. */
	int lastServerTime[MAX_CLIENTS];

	/* Last provider state text handed to wg_players (pointer compare:
	 * state_text returns static strings), see WG_Host_Frame. */
	const char *lastAgentState;

	/* v0.9.0 connect-time rejection (MOD-5): the slot whose
	 * client_connect hook is running right now (-1 outside), and the
	 * formatted message of an act_ex the provider issued for it. Static
	 * storage: ClientConnect returns the pointer to the engine, which
	 * copies the text before the next game call. */
	int  connectSlot;
	int  haveReject;
	char rejectText[WG_MSG_TEXT_MAX];

	/* Appeal URL base for ban messages, validated once per map from the
	 * cvar wg_appeal_url (falls back to the compiled-in default). */
	char appealBase[WG_MSG_APPEAL_MAX + 1];
} wg_host_state_t;

static wg_host_state_t s_wg_host;

/* ------------------------------------------------------------------ */
/* Host services (wg_host_t)                                          */
/* ------------------------------------------------------------------ */

/* "lvl", not "level": a parameter named level would shadow the global
 * level_locals_t level of g_local.h inside this function. */
static void wg_HostLog(wg_log_level_t lvl, const char *text)
{
	char        line[WG_HOST_LOG_MAX];
	const char  *tag;
	char        *p;

	if (!text)
	{
		return;
	}

	/* Copy and cut at the first newline: one call = one log line, so a
	 * provider cannot forge extra lines (e.g. a fake "Kill:" line that
	 * log parsers would pick up). */
	Q_strncpyz(line, text, sizeof(line));
	for (p = line; *p; p++)
	{
		if (*p == '\n' || *p == '\r')
		{
			*p = '\0';
			break;
		}
	}

	switch (lvl)
	{
	case WG_LOG_DEBUG:
		/* Debug noise only with developer 1; not in games.log. */
		G_DPrintf("WolfGuard: [debug] %s\n", line);
		return;
	case WG_LOG_WARN:
		tag = "[warn] ";
		break;
	case WG_LOG_ALERT:
		tag = "[ALERT] ";
		break;
	case WG_LOG_INFO:
	default:
		tag = "";
		break;
	}
	G_LogPrintf("WolfGuard: %s%s\n", tag, line);
}

static const char *wg_HostTierName(wg_ban_tier_t tier)
{
	switch (tier)
	{
	case WG_TIER_OBSERVED:   return "OBSERVED";
	case WG_TIER_FLAGGED:    return "FLAGGED";
	case WG_TIER_KICK:       return "KICK";
	case WG_TIER_TEMP_BAN:   return "TEMP_BAN";
	case WG_TIER_GLOBAL_BAN: return "GLOBAL_BAN";
	default:                 return "UNKNOWN";
	}
}

/* Copy provider text into buf for a single quoted log field: newlines
 * (would forge extra log lines) and double quotes (would break the
 * quoting) are replaced. */
static void wg_HostLogField(const char *in, char *buf, int size)
{
	char *p;

	Q_strncpyz(buf, in ? in : "", size);
	for (p = buf; *p; p++)
	{
		if (*p == '\n' || *p == '\r')
		{
			*p = ' ';
		}
		else if (*p == '"')
		{
			*p = '\'';
		}
	}
}

/* Source token for the log line and wg_players: lower-case letters,
 * digits and ":_-" only, at most 24 characters, "agent" when absent or
 * empty after cleaning. Keeps a provider from smuggling spaces, quotes
 * or colour codes into a log field that parsers split on blanks. */
static void wg_HostSource(const char *in, char *out, int size)
{
	int o = 0;

	if (in)
	{
		for (; *in && o < size - 1 && o < 24; in++)
		{
			char c = *in;

			if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == ':' || c == '_' || c == '-')
			{
				out[o++] = c;
			}
		}
	}
	out[o] = '\0';
	if (!o)
	{
		Q_strncpyz(out, "agent", size);
	}
}

/* Should this action produce the chat line for the other players?
 * wg_announce: 0 = never, 1 = default (TEMP_BAN/GLOBAL_BAN yes, KICK
 * no; DESIGN §6.10.5 "default on for TEMP_BAN/GLOBAL_BAN"), 2 = also
 * KICK. The provider's per-action flags override the default but never
 * an admin's 0 — the server owner decides whether WolfGuard talks in
 * the chat at all. */
static qboolean wg_HostAnnounce(wg_ban_tier_t tier, int flags)
{
	int mode = trap_Cvar_VariableIntegerValue("wg_announce");

	if (mode <= 0 || tier < WG_TIER_KICK)
	{
		return qfalse;
	}
	if (flags & WG_ACT_F_NO_ANNOUNCE)
	{
		return qfalse;
	}
	if (flags & WG_ACT_F_ANNOUNCE)
	{
		return qtrue;
	}
	return (tier >= WG_TIER_TEMP_BAN || mode >= 2) ? qtrue : qfalse;
}

/* Enforcement path (v0.9.0, PHASE2 MOD-4/MOD-5). The host — not the
 * provider — formats and executes every action: the provider only names
 * tier, ban id, reason and end time, so the message format lives in one
 * place (wg_messages.c) and a provider cannot make the game send
 * arbitrary text to players (trust boundary, docs/WOLFGUARD.md).
 *
 * Everything is validated again here even though the bridge already
 * checked it: the host contract holds for any provider.
 *
 * One log line per request, the existing "WolfGuard: act ..." format
 * plus end time, source and outcome:
 *   WolfGuard: act client=3 tier=TEMP_BAN ban=WG-7K2M-Q9XD reason="cheat detection"
 *              until=2026-12-06T14:00Z src=agent:local result=done
 * The player's name is never part of it (privacy D9: games.log keeps
 * the slot; the name is only in the engine's own disconnect line). */
static int wg_HostActEx(int clientNum, wg_ban_tier_t tier, const char *banId,
                        const char *publicReason, unsigned long untilUnix, int flags,
                        const char *source)
{
	gclient_t     *cl;
	char          idLog[64];
	char          id[WG_MSG_BANID_SIZE];
	char          reason[WG_MSG_REASON_MAX + 1];
	char          src[32];
	char          when[20];
	char          msg[WG_MSG_TEXT_MAX];
	char          name[MAX_NETNAME];
	char          chat[WG_MSG_TEXT_MAX];
	const char    *refuse = NULL;
	qboolean      inConnect;
	unsigned long now = (unsigned long)time(NULL);
	char          *p;

	if (clientNum < 0 || clientNum >= level.maxclients)
	{
		return 1;
	}
	cl        = &level.clients[clientNum];
	inConnect = (s_wg_host.connectSlot == clientNum) ? qtrue : qfalse;

	WG_Msg_SanitiseReason(publicReason, reason, sizeof(reason));
	wg_HostSource(source, src, sizeof(src));
	wg_HostLogField((banId && *banId) ? banId : "-", idLog, sizeof(idLog));
	id[0] = '\0';
	if (banId && *banId)
	{
		if (WG_Msg_ValidBanId(banId))
		{
			Q_strncpyz(id, banId, sizeof(id));
		}
		else
		{
			refuse = "ban id not in WG-XXXX-XXXX form";
		}
	}
	/* Log form of the end time: ISO 8601 without blanks
	 * ("2026-12-06T14:00Z"), so tools splitting the line on blanks keep
	 * one field; "-" for no end. Rounded up to the minute exactly like
	 * the player message (same helper), so log and message always
	 * agree. */
	if (WG_Msg_FormatUtcCeil(untilUnix, when, sizeof(when)) == 0)
	{
		when[10] = 'T';
		Q_strcat(when, sizeof(when), "Z");
	}

	/* The order of these tests decides the reason the agent learns. */
	if (refuse)
	{
		/* already set: malformed ban id */
	}
	else if ((int)tier < WG_TIER_OBSERVED || tier > WG_TIER_GLOBAL_BAN)
	{
		refuse = "unknown tier";
	}
	else if (cl->pers.connected == CON_DISCONNECTED)
	{
		refuse = "slot not connected";
	}
	else if (g_entities[clientNum].r.svFlags & SVF_BOT)
	{
		/* DESIGN §6.10.5: bots are never acted on (kicking an Omni-bot
		 * would only make the bot manager re-add it). */
		refuse = "bots are never acted on";
	}
	else if (tier == WG_TIER_TEMP_BAN && (untilUnix == 0 || untilUnix <= now))
	{
		/* A temp ban without a future end would be a permanent ban by
		 * accident, or one that is over before it started. */
		refuse = "temp ban needs a future end time";
	}
	else if (tier == WG_TIER_GLOBAL_BAN && untilUnix != 0 && untilUnix <= now)
	{
		refuse = "ban end lies in the past";
	}

	if (refuse)
	{
		G_LogPrintf("WolfGuard: act client=%d tier=%s ban=%s reason=\"%s\" until=%s src=%s "
		            "result=refused (%s)\n", clientNum, wg_HostTierName(tier), idLog, reason,
		            when, src, refuse);
		return 1;
	}

	/* OBSERVED/FLAGGED: a log line and the wg_players tier, nothing the
	 * player notices (unchanged since v0.8.0). */
	if (tier < WG_TIER_KICK)
	{
		G_LogPrintf("WolfGuard: act client=%d tier=%s ban=%s reason=\"%s\" until=%s src=%s "
		            "result=done\n", clientNum, wg_HostTierName(tier), idLog, reason, when, src);
		WG_Pl_NoteAct(clientNum, tier, id, src);
		return 0;
	}

	WG_Msg_Player((int)tier, id, reason, untilUnix, s_wg_host.appealBase, msg, sizeof(msg));

	if (inConnect)
	{
		/* MOD-5: the client is still inside ClientConnect. Dropping it
		 * is impossible (the engine has not accepted it yet); instead the
		 * message becomes the rejection text the engine sends back, which
		 * the client shows on its connect screen. No chat line: the
		 * others never saw this player join. */
		char gh[24];

		Q_strncpyz(s_wg_host.rejectText, msg, sizeof(s_wg_host.rejectText));
		s_wg_host.haveReject = 1;
		WG_Tel_ClientGuidHash(clientNum, gh, sizeof(gh));
		G_LogPrintf("WolfGuard: act client=%d tier=%s ban=%s reason=\"%s\" until=%s src=%s "
		            "result=rejected at connect guid_hash=%s\n", clientNum, wg_HostTierName(tier),
		            idLog, reason, when, src, gh[0] ? gh : "-");
		WG_Pl_NoteDenyCache(gh[0] ? gh : NULL, tier, id);
		return 0;
	}

	G_LogPrintf("WolfGuard: act client=%d tier=%s ban=%s reason=\"%s\" until=%s src=%s "
	            "result=done\n", clientNum, wg_HostTierName(tier), idLog, reason, when, src);

	/* Everything that needs the player's state happens BEFORE the drop:
	 * trap_DropClient runs ClientDisconnect synchronously, which ends
	 * the wg_players session and lets the slot be reused. */
	WG_Pl_NoteAct(clientNum, tier, id, src);
	Q_strncpyz(name, cl->pers.netname, sizeof(name));
	for (p = name; *p; p++)
	{
		/* The chat line travels inside a quoted server command. */
		if (*p == '"' || *p == '\\' || *p == '%')
		{
			*p = '\'';
		}
	}

	/* The engine sends the reason as "disconnect \"<msg>\"" (the client
	 * shows "Server Disconnected - <msg>") and prints "<name> <msg>" to
	 * everyone else as a console line. length 0: no engine-side IP temp
	 * ban — bans are the deny cache's job (keyed by GUID hash, D23). */
	trap_DropClient(clientNum, msg, 0);

	if (wg_HostAnnounce(tier, flags)
	    && WG_Msg_Announce((int)tier, name, id, chat, sizeof(chat)) == 0)
	{
		trap_SendServerCommand(-1, va("chat \"%s\"", chat));
		/* Echo to the server console like the game's own chat lines, so
		 * an admin sees what the players were told. Console only, not
		 * games.log: the line carries the player's name (D9). */
		G_Printf("WolfGuard: chat: %s\n", chat);
	}
	return 0;
}

/* The original act service (API v2): act_ex without end time, with the
 * default announcement and source "agent". */
static int wg_HostAct(int clientNum, wg_ban_tier_t tier, const char *banId,
                      const char *publicReason)
{
	return wg_HostActEx(clientNum, tier, banId, publicReason, 0, 0, NULL);
}

/* Host-side bans that do not come from the provider (the global ban
 * list, wg_banlist_game.c). Same action as a provider verdict — same
 * checks, message templates, log line, wg_players note and wg_announce
 * chat line — so the two sources can never drift apart. No public
 * reason: the list carries none (privacy), and the TEMP_BAN /
 * GLOBAL_BAN templates do not show one. */
int WG_Host_EnforceBan(int clientNum, int tier, const char *banId, unsigned long untilUnix,
                       const char *source)
{
	return wg_HostActEx(clientNum, (wg_ban_tier_t)tier, banId, NULL, untilUnix, 0, source);
}

/* serverinfo_set service (v0.9.0, MOD-7). Exactly two keys, both
 * registered by the host as CVAR_ROM | CVAR_SERVERINFO in WG_Host_Init:
 * trap_Cvar_Set from the module may write a ROM cvar, `set` from the
 * console or rcon may not ("wg_agent is read only"). Values are short
 * tokens: serverinfo is size-limited (MAX_INFO_STRING) and parsed by
 * every server browser, so no blanks, quotes, backslashes or colour
 * codes. */
static int wg_HostServerinfoSet(const char *key, const char *value)
{
	const char *v;
	int        n = 0;

	if (!key || (strcmp(key, "wg_agent") != 0 && strcmp(key, "wg_proof") != 0))
	{
		return 1;
	}
	if (!value)
	{
		value = "";
	}
	for (v = value; *v; v++, n++)
	{
		char c = *v;

		if (n >= 32 || !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
		                 || c == '.' || c == '_' || c == ':' || c == '+' || c == '-'))
		{
			return 1;
		}
	}
	trap_Cvar_Set(key, value);
	return 0;
}

static int wg_HostCvarGet(const char *name, char *buf, int bufSize)
{
	if (!buf || bufSize <= 0)
	{
		return 0;
	}
	buf[0] = '\0';
	if (!name || !*name)
	{
		return 0;
	}
	trap_Cvar_VariableStringBuffer(name, buf, bufSize);
	return (int)strlen(buf);
}

static int wg_HostClientInfo(int clientNum, wg_client_info_t *out)
{
	gclient_t *cl;

	if (!out)
	{
		return 1;
	}
	memset(out, 0, sizeof(*out));
	if (clientNum < 0 || clientNum >= level.maxclients)
	{
		return 1;
	}

	cl             = &level.clients[clientNum];
	out->connected = (int)cl->pers.connected;
	if (cl->pers.connected == CON_DISCONNECTED)
	{
		return 0;
	}
	out->isBot = (g_entities[clientNum].r.svFlags & SVF_BOT) ? 1 : 0;
	out->team  = (int)cl->sess.sessionTeam;
	out->ping  = cl->ps.ping;
	Q_strncpyz(out->name, cl->pers.netname, sizeof(out->name));
	Q_strncpyz(out->guid, cl->pers.cl_guid, sizeof(out->guid));
	Q_strncpyz(out->ip, cl->pers.client_ip, sizeof(out->ip));
	return 0;
}

/* Also exported as WG_Host_TraceVisible for the host-side collectors
 * (telemetry records the same "could the attacker see the target"). */
static int wg_HostTraceVisible(int viewer, int target)
{
	gentity_t *v, *t;
	vec3_t    eye, dest;
	trace_t   tr;

	if (viewer < 0 || viewer >= level.maxclients || target < 0 || target >= level.maxclients)
	{
		return -1;
	}
	v = &g_entities[viewer];
	t = &g_entities[target];
	if (!v->inuse || !t->inuse || !v->client || !t->client)
	{
		return -1;
	}

	VectorCopy(v->client->ps.origin, eye);
	eye[2] += v->client->ps.viewheight;

	/* Target eyes first (the usual aim point), then the origin (body
	 * centre) — either being in line of sight counts as visible.
	 * MASK_SOLID: world brushes only, so other players never block. */
	VectorCopy(t->client->ps.origin, dest);
	dest[2] += t->client->ps.viewheight;
	trap_Trace(&tr, eye, NULL, NULL, dest, viewer, MASK_SOLID);
	if (tr.fraction >= 1.0f)
	{
		return 1;
	}
	trap_Trace(&tr, eye, NULL, NULL, t->client->ps.origin, viewer, MASK_SOLID);
	return tr.fraction >= 1.0f ? 1 : 0;
}

int WG_Host_TraceVisible(int viewer, int target)
{
	return wg_HostTraceVisible(viewer, target);
}

static int wg_HostLevelTime(void)
{
	return level.time;
}

static int wg_HostRealTime(void)
{
	return trap_Milliseconds();
}

/* console_print service: console only, never games.log — wg_status
 * output and agent console replies are answers to an admin, not events
 * a log parser should see. Cut at the first newline like log(). */
static void wg_HostConsolePrint(const char *text)
{
	char line[WG_HOST_LOG_MAX];
	char *p;

	if (!text)
	{
		return;
	}
	Q_strncpyz(line, text, sizeof(line));
	for (p = line; *p; p++)
	{
		if (*p == '\n' || *p == '\r')
		{
			*p = '\0';
			break;
		}
	}
	G_Printf("%s\n", line);
}

/* cmd_args service: the whole command line being dispatched (argv[0]
 * plus arguments). Used by the bridge to forward unknown wg_* console
 * commands to the agent. */
static int wg_HostCmdArgs(char *buf, int bufSize)
{
	if (!buf || bufSize <= 0)
	{
		return 0;
	}
	Q_strncpyz(buf, ConcatArgs(0), bufSize);
	return (int)strlen(buf);
}

/* session_id service. The id itself is owned by wg_players.c (one id
 * source for the wg_players view and the agent): created in
 * WG_Host_ClientSessionStart on a real connect, kept across map changes
 * in wg_players' hidden per-slot cvar (qagame is reloaded on every map
 * change), cleared on disconnect. */
static int wg_HostSessionId(int clientNum, char *buf, int bufSize)
{
	if (!buf || bufSize <= 0)
	{
		return 0;
	}
	buf[0] = '\0';
	if (clientNum < 0 || clientNum >= level.maxclients
	    || level.clients[clientNum].pers.connected == CON_DISCONNECTED)
	{
		return 0;
	}
	Q_strncpyz(buf, WG_Pl_SessionId(clientNum), bufSize);
	return (int)strlen(buf);
}

/* The services table. Static and const: the provider gets a pointer that
 * stays valid for the whole module lifetime and cannot modify it.
 * Positional initialiser — order must match wg_host_t. */
static const wg_host_t s_wg_host_services =
{
	WG_API_VERSION,
	sizeof(wg_host_t),
	wg_HostLog,
	wg_HostAct,
	wg_HostCvarGet,
	wg_HostClientInfo,
	wg_HostTraceVisible,
	wg_HostLevelTime,
	wg_HostRealTime,
	/* appended in v0.9.0 */
	wg_HostConsolePrint,
	wg_HostCmdArgs,
	wg_HostSessionId,
	/* appended in v0.9.0, enforcement path (MOD-4/5/7) */
	wg_HostActEx,
	wg_HostServerinfoSet
};

/* ------------------------------------------------------------------ */
/* Provider validation                                                */
/* ------------------------------------------------------------------ */

/* Returns NULL if the table is usable, else a short reason for the log. */
static const char *wg_HostRejectReason(const wg_interface_t *p)
{
	if (!p)
	{
		return "WG_GetProvider() returned NULL";
	}
	if (p->api_version != WG_API_VERSION)
	{
		return va("API version %d, host expects %d", p->api_version, WG_API_VERSION);
	}
	if (p->struct_size < WG_HOST_MIN_IFACE_SIZE)
	{
		return va("table size %d, host needs at least %d", p->struct_size,
		          WG_HOST_MIN_IFACE_SIZE);
	}
	/* Mandatory hooks. The hot-path and phase-2/3 hooks are optional
	 * and tested at each call. */
	if (!p->init || !p->shutdown || !p->client_connect || !p->client_begin
	    || !p->client_userinfo_changed || !p->client_disconnect || !p->client_command
	    || !p->frame)
	{
		return "a mandatory hook is NULL";
	}
	return NULL;
}

/* ------------------------------------------------------------------ */
/* Lifecycle                                                          */
/* ------------------------------------------------------------------ */

void WG_Host_Init(int levelTime, int restart)
{
	const wg_interface_t *p;
	const char           *reason;
	wg_init_info_t       info;
	char                 mapname[MAX_QPATH];

	memset(&s_wg_host, 0, sizeof(s_wg_host));

	/* Bridge configuration (v0.9.0). Registered here, by the host, with
	 * CVAR_INIT: settable on the server command line (or in a config
	 * executed before the first map), never via rcon afterwards — an
	 * rcon user must not be able to point the bridge at a fake agent.
	 * The bridge provider only reads them through cvar_get. Empty
	 * wg_bridge (default) = bridge off. wg_bridge_secret empty = the
	 * file bridge.secret next to the socket (Windows: under
	 * %ProgramData%\WolfGuard\bridge). Both hold PATHS; the secret
	 * value itself never goes into a cvar. */
	trap_Cvar_Register(NULL, "wg_bridge", "", CVAR_INIT);
	trap_Cvar_Register(NULL, "wg_bridge_secret", "", CVAR_INIT);

	/* Enforcement path (v0.9.0, MOD-4/MOD-7):
	 *  - wg_announce: chat line when WolfGuard kicks/bans someone. 0 off,
	 *    1 TEMP_BAN/GLOBAL_BAN (default, DESIGN §6.10.5), 2 also KICK.
	 *    Archived: a server owner's choice, settable at any time.
	 *  - wg_appeal_url: base of the appeal link in ban messages; the ban
	 *    id is appended. CVAR_INIT like wg_bridge: a remote rcon user
	 *    must not be able to send banned players to another site. The
	 *    design lets the signed policy (via the agent) change it later;
	 *    until then only the operator's command line can.
	 *  - wg_agent / wg_proof: the two WolfGuard serverinfo keys, written
	 *    only through the serverinfo_set service. ROM: `set` from the
	 *    console or rcon fails, so nobody can fake "agent up" or a
	 *    backend address proof. Empty = not in serverinfo at all. */
	trap_Cvar_Register(NULL, "wg_announce", "1", CVAR_ARCHIVE);
	trap_Cvar_Register(NULL, "wg_appeal_url", WG_MSG_APPEAL_DEFAULT, CVAR_INIT);
	trap_Cvar_Register(NULL, "wg_agent", "", CVAR_SERVERINFO | CVAR_ROM);
	trap_Cvar_Register(NULL, "wg_proof", "", CVAR_SERVERINFO | CVAR_ROM);
	s_wg_host.connectSlot = -1;
	trap_Cvar_VariableStringBuffer("wg_appeal_url", s_wg_host.appealBase,
	                               sizeof(s_wg_host.appealBase));
	if (!WG_Msg_ValidAppealBase(s_wg_host.appealBase))
	{
		/* A broken URL would end up in every ban message; fall back to
		 * the default and say so once per map. */
		G_LogPrintf("WolfGuard: [warn] wg_appeal_url is not a usable http(s) URL of at most %d "
		            "characters - using %s\n", WG_MSG_APPEAL_MAX, WG_MSG_APPEAL_DEFAULT);
		Q_strncpyz(s_wg_host.appealBase, WG_MSG_APPEAL_DEFAULT, sizeof(s_wg_host.appealBase));
	}

	/* Open collectors first: they run in every build and must not
	 * depend on whether a provider is accepted below. */
	WG_Tel_Init();
	WG_Chk_Init();
	WG_Int_Init();
	/* v0.9.0: cvar rule sets (the set itself is applied from the first
	 * frame, see wg_cvarrules.c) and the per-player state, which is
	 * reloaded from its hidden cvars because qagame was just reloaded. */
	WG_Cvr_Init();
	WG_Pl_Init();
	/* Signed global ban list: before the provider and independent of
	 * it, so it is enforced even when no provider is accepted or the
	 * bridge is off (the default). Usually already initialised by the
	 * banner a moment earlier; the call is idempotent. */
	WG_BlG_Init();

	p                = WG_GetProvider();
	s_wg_host.linked = p;

	reason = wg_HostRejectReason(p);
	if (reason)
	{
		G_LogPrintf("WolfGuard: [ALERT] provider rejected (%s) - running without "
		            "WolfGuard on this map\n", reason);
		return;
	}

	trap_Cvar_VariableStringBuffer("mapname", mapname, sizeof(mapname));

	memset(&info, 0, sizeof(info));
	info.levelTime  = levelTime;
	info.restart    = restart;
	info.mapname    = mapname;
	info.modVersion = ETL_BUILD_VERSION;
	info.mode       = vg_Fun_ModeString();
	info.netcode    = vg_Netcode_ProfileName();

	if (p->init(&s_wg_host_services, &info) != 0)
	{
		G_LogPrintf("WolfGuard: [ALERT] provider \"%s\" failed to start - running "
		            "without WolfGuard on this map\n", p->name ? p->name : "?");
		return;
	}

	s_wg_host.provider = p;
}

void WG_Host_Shutdown(int restart)
{
	if (s_wg_host.provider)
	{
		s_wg_host.provider->shutdown(restart);
	}
	/* Drop the pointer so a late call during teardown cannot reach a
	 * provider that already released its state. linked stays for the
	 * banner (wg_status may still be typed between maps). */
	s_wg_host.provider = NULL;

	/* Waits for a running ban-list download: its thread must be gone
	 * before the engine unloads this module (wg_banlist_io.h). */
	WG_BlG_Shutdown();
	WG_Chk_Shutdown();
	WG_Tel_Shutdown();
}

void WG_Host_RoundEnd(void)
{
	WG_Tel_RoundEnd();
}

void WG_Host_PrintStatus(void)
{
	G_Printf("^7  Provider:     ^5%s^7 (%s)\n",
	         s_wg_host.linked && s_wg_host.linked->name ? s_wg_host.linked->name : "?",
	         s_wg_host.provider ? "running" : "not running");
	{
		char agent[40], proof[40];

		/* v0.9.0: what the host does with verdicts, and the two public
		 * serverinfo keys exactly as server browsers see them. */
		trap_Cvar_VariableStringBuffer("wg_agent", agent, sizeof(agent));
		trap_Cvar_VariableStringBuffer("wg_proof", proof, sizeof(proof));
		G_Printf("^7  Enforcement:  %s; wg_announce %d; appeal %s\n", WG_Host_EnforcementText(),
		         trap_Cvar_VariableIntegerValue("wg_announce"), s_wg_host.appealBase);
		G_Printf("^7  Serverinfo:   wg_agent=%s wg_proof=%s\n", agent[0] ? agent : "-",
		         proof[0] ? proof : "-");
	}
	/* The global ban list is enforced by the host itself, whatever the
	 * Provider line says about agent verdicts. */
	WG_BlG_PrintStatus();
	WG_Tel_PrintStatus();
	WG_Chk_PrintStatus();
	WG_Int_PrintStatus();
	WG_Cvr_PrintStatus();
	WG_Pl_PrintStatus();
	/* The provider's own lines last (bridge: connection, agent, I/O and
	 * drop counters). */
	if (s_wg_host.provider && WG_HOST_IFACE_HAS(s_wg_host.provider, print_status)
	    && s_wg_host.provider->print_status)
	{
		s_wg_host.provider->print_status();
	}
}

/* ------------------------------------------------------------------ */
/* Event dispatch                                                     */
/* ------------------------------------------------------------------ */

/* End of a connect-time rejection, shared by both ban sources. The
 * engine will not call ClientDisconnect for a client it never accepted
 * (on a map-change reconnect it drops the client, which does call it —
 * a second end of the session is harmless), so end the WolfGuard
 * session started for this slot here and hand back the ban message. */
static char *wg_HostRejected(int clientNum)
{
	WG_Pl_ClientDisconnect(clientNum);
	if (clientNum >= 0 && clientNum < MAX_CLIENTS)
	{
		s_wg_host.lastServerTime[clientNum] = 0;
	}
	if (s_wg_host.haveReject)
	{
		s_wg_host.haveReject = 0;
		return s_wg_host.rejectText;
	}
	/* Refused without a message (a provider without act_ex, or an
	 * action the host refused): the generic text of v0.6.0. */
	return "WolfGuard: connection rejected";
}

/* The single connect-time WolfGuard gate. Two ban sources, asked in
 * this order, one enforcement path:
 *   1. the signed global ban list (wg_banlist_game.c) — host-side, so
 *      it works on every server without an agent or a bridge;
 *   2. the provider (bridge: its deny cache, wgb_DenyCheck).
 * Both refuse through wg_HostActEx with connectSlot set, i.e. with the
 * same message templates, log line and wg_players note; a player on
 * both is refused once, by the list. */
char *WG_Host_ClientConnect(int clientNum, const char *userinfo, qboolean firstTime,
                            qboolean isBot)
{
	int rc;

	if (!isBot && clientNum >= 0 && clientNum < level.maxclients
	    && !(g_entities[clientNum].r.svFlags & SVF_BOT))
	{
		wg_bl_entry_t e;

		if (WG_BlG_Lookup(level.clients[clientNum].pers.cl_guid, &e))
		{
			s_wg_host.connectSlot = clientNum;
			s_wg_host.haveReject  = 0;
			wg_HostActEx(clientNum, (wg_ban_tier_t)WG_BlG_Tier(&e), e.banId, NULL, e.until,
			             WG_ACT_F_NO_ANNOUNCE, "banlist");
			s_wg_host.connectSlot = -1;
			return wg_HostRejected(clientNum);
		}
	}

	if (!s_wg_host.provider)
	{
		return NULL;
	}

	/* The session id already exists here: WG_Host_ClientSessionStart
	 * ran just before, so the bridge can send it with its client_connect
	 * event. connectSlot marks "inside client_connect for this slot":
	 * an act_ex for it now means "reject with this message" (MOD-5)
	 * instead of "drop". */
	s_wg_host.connectSlot = clientNum;
	s_wg_host.haveReject  = 0;
	rc                    = s_wg_host.provider->client_connect(clientNum, userinfo,
	                                                           firstTime ? 1 : 0, isBot ? 1 : 0);
	s_wg_host.connectSlot = -1;
	if (rc == 0)
	{
		return NULL;
	}
	return wg_HostRejected(clientNum);
}

void WG_Host_ClientSessionStart(int clientNum, qboolean firstTime, qboolean isBot)
{
	/* v0.9.0: open (firstTime) or keep (map change) the per-player
	 * session BEFORE ClientConnect runs ClientUserinfoChanged, so any
	 * finding of the new player counts in the new session, not be wiped
	 * by a reset that came later. (Since the rc1 fix the rate/snaps
	 * check itself waits for the grace period after ClientBegin, but
	 * the order stays the safe one.) */
	WG_Pl_ClientConnect(clientNum, firstTime, isBot);
	if (firstTime)
	{
		/* A real (re)connect starts the violation history from zero,
		 * even if the engine re-ran ClientConnect for a slot whose
		 * disconnect the game never saw. */
		WG_Cvr_ClientDisconnect(clientNum);
	}
}

void WG_Host_ClientBegin(int clientNum)
{
	if (s_wg_host.provider)
	{
		s_wg_host.provider->client_begin(clientNum);
	}
	WG_Tel_ClientBegin(clientNum);
	/* v0.9.0 (rc1 fix): start the rate/snaps grace period — the
	 * userinfo is judged only once cgame has had time to apply the
	 * sv_cvar rules (wg_cvarrules.c, WG_CVR_GRACE_MS). */
	WG_Cvr_ClientBegin(clientNum);
}

void WG_Host_ClientUserinfoChanged(int clientNum, const char *userinfo)
{
	if (s_wg_host.provider)
	{
		s_wg_host.provider->client_userinfo_changed(clientNum, userinfo);
	}
	WG_Tel_ClientUserinfo(clientNum, userinfo);
	/* v0.9.0: server-side rate/snaps check against the active rules. */
	WG_Cvr_ClientUserinfo(clientNum, userinfo);
}

void WG_Host_ClientDisconnect(int clientNum)
{
	if (s_wg_host.provider)
	{
		s_wg_host.provider->client_disconnect(clientNum);
	}
	WG_Tel_ClientDisconnect(clientNum);
	WG_Chk_ClientDisconnect(clientNum);
	WG_Cvr_ClientDisconnect(clientNum);
	WG_Pl_ClientDisconnect(clientNum);
	if (clientNum >= 0 && clientNum < MAX_CLIENTS)
	{
		/* The slot may be reused by another player: forget the clock.
		 * (The session id is ended by WG_Pl_ClientDisconnect above,
		 * after the provider has sent its client_disconnect with it.) */
		s_wg_host.lastServerTime[clientNum] = 0;
	}
}

void WG_Host_ClientCommand(int clientNum, const char *cmd)
{
	if (s_wg_host.provider)
	{
		s_wg_host.provider->client_command(clientNum, cmd);
	}
}

void WG_Host_Usercmd(gentity_t *ent, const usercmd_t *ucmd)
{
	wg_usercmd_t c;
	gclient_t    *cl;
	int          num, prev, i;

	if (!ent || !ent->client || !ucmd)
	{
		return;
	}
	num  = ent->s.number;
	cl   = ent->client;
	prev = s_wg_host.lastServerTime[num];
	s_wg_host.lastServerTime[num] = ucmd->serverTime;

	/* Fast path: nobody consumes usercmds (null provider leaves the hook
	 * NULL, telemetry and checks off). A few tests per command. */
	if (!(s_wg_host.provider && s_wg_host.provider->usercmd) && !WG_Tel_Active()
	    && !WG_Chk_Active())
	{
		return;
	}

	/* Build a copy so the consumer can never modify the command the
	 * game is about to execute. */
	memset(&c, 0, sizeof(c));
	c.clientNum  = num;
	c.levelTime  = level.time;
	c.serverTime = ucmd->serverTime;
	c.msec       = prev ? ucmd->serverTime - prev : 0;
	for (i = 0; i < 3; i++)
	{
		c.angles[i]     = ucmd->angles[i];
		/* Same formula as PM_UpdateViewAngles: raw angle plus the
		 * server-side delta (spawn/teleport offsets), in degrees,
		 * normalised to -180..180 so consumers never see 0..360. */
		c.viewangles[i] = AngleNormalize180(SHORT2ANGLE(ucmd->angles[i] + cl->ps.delta_angles[i]));
	}
	c.buttons     = ucmd->buttons;
	c.wbuttons    = ucmd->wbuttons;
	c.weapon      = ucmd->weapon;
	c.forwardmove = ucmd->forwardmove;
	c.rightmove   = ucmd->rightmove;
	c.upmove      = ucmd->upmove;
	c.isBot       = (ent->r.svFlags & SVF_BOT) ? 1 : 0;

	if (s_wg_host.provider && s_wg_host.provider->usercmd)
	{
		s_wg_host.provider->usercmd(&c);
	}
	WG_Tel_Usercmd(&c);
	WG_Chk_Usercmd(&c);
}

void WG_Host_WeaponFire(gentity_t *ent, const vec3_t muzzle)
{
	wg_fire_t f;
	int       i;

	if (!ent || !ent->client
	    || (!(s_wg_host.provider && s_wg_host.provider->weapon_fire) && !WG_Tel_Active()))
	{
		return;
	}

	memset(&f, 0, sizeof(f));
	f.clientNum = ent->s.number;
	f.levelTime = level.time;
	f.weapon    = ent->s.weapon;
	for (i = 0; i < 3; i++)
	{
		f.muzzle[i]     = muzzle[i];
		f.viewangles[i] = AngleNormalize180(ent->client->ps.viewangles[i]);
	}
	if (s_wg_host.provider && s_wg_host.provider->weapon_fire)
	{
		s_wg_host.provider->weapon_fire(&f);
	}
	WG_Tel_Fire(&f);
}

void WG_Host_Damage(gentity_t *targ, gentity_t *attacker, meansOfDeath_t mod, int damage,
                    hitRegion_t hr)
{
	wg_damage_t d;

	if (!targ || (!(s_wg_host.provider && s_wg_host.provider->damage) && !WG_Tel_Active()))
	{
		return;
	}

	memset(&d, 0, sizeof(d));
	d.target    = targ->s.number;
	d.attacker  = attacker ? attacker->s.number : -1;
	d.levelTime = level.time;
	d.mod       = (int)mod;
	d.damage    = damage;
	d.hitRegion = (int)hr;
	d.distance  = -1.0f;
	if (attacker && attacker->client)
	{
		/* Called before antilag restores the target, so this is the
		 * distance at the moment the shot was evaluated. */
		d.distance = VectorDistance(attacker->r.currentOrigin, targ->r.currentOrigin);
	}
	if (s_wg_host.provider && s_wg_host.provider->damage)
	{
		s_wg_host.provider->damage(&d);
	}
	WG_Tel_Damage(&d);
}

void WG_Host_CheckFinding(int clientNum, const char *check, int value, int limit)
{
	if (s_wg_host.provider && WG_HOST_IFACE_HAS(s_wg_host.provider, check)
	    && s_wg_host.provider->check)
	{
		s_wg_host.provider->check(clientNum, check, value, limit);
	}
}

qboolean WG_Host_ConsoleCommand(const char *cmd)
{
	if (s_wg_host.provider && s_wg_host.provider->console_command
	    && s_wg_host.provider->console_command(cmd) != 0)
	{
		return qtrue;
	}
	return qfalse;
}

qboolean WG_Host_SnapshotFilter(int entityNum, int clientNum)
{
	if (s_wg_host.provider && s_wg_host.provider->snapshot_filter
	    && s_wg_host.provider->snapshot_filter(entityNum, clientNum) == 0)
	{
		return qfalse;
	}
	return qtrue;
}

void WG_Host_Frame(int levelTime)
{
	if (s_wg_host.provider)
	{
		s_wg_host.provider->frame(levelTime);

		/* Keep the agent state of the wg_players view and the public
		 * /wg_status in step with the bridge. state_text returns static
		 * strings, so a pointer compare per frame detects a change; the
		 * provider itself cannot call wg_players (it only talks to the
		 * game through wg_host_t). Bridge off maps to "-" (no agent). */
		if (WG_HOST_IFACE_HAS(s_wg_host.provider, state_text) && s_wg_host.provider->state_text)
		{
			const char *st = s_wg_host.provider->state_text();

			if (st != s_wg_host.lastAgentState)
			{
				s_wg_host.lastAgentState = st;
				if (!st || !Q_stricmp(st, "bridge off"))
				{
					WG_Pl_SetAgentState("-", "-");
				}
				else if (!Q_stricmp(st, "agent connected"))
				{
					WG_Pl_SetAgentState("connected", "-");
				}
				else if (!Q_stricmp(st, "agent handshake"))
				{
					WG_Pl_SetAgentState("handshake", "-");
				}
				else
				{
					WG_Pl_SetAgentState("not connected", "-");
				}
			}
		}
	}
	WG_Tel_Frame(levelTime);
	WG_Chk_Frame(levelTime);
	WG_Int_Frame(levelTime);
	WG_Cvr_Frame(levelTime);
	WG_BlG_Frame();
}

/* ------------------------------------------------------------------ */
/* Provider identity                                                  */
/* ------------------------------------------------------------------ */

/* Reads the linked table directly (not s_wg_host) so the banner, which
 * is printed BEFORE WG_Host_Init, already shows the right variant. */
qboolean WG_Host_ProviderActive(void)
{
	const wg_interface_t *p = WG_GetProvider();

	return (p && p->api_version == WG_API_VERSION && (p->flags & WG_PROVIDER_ACTIVE))
	       ? qtrue : qfalse;
}

const char *WG_Host_ProviderState(void)
{
	const wg_interface_t *p = WG_GetProvider();
	const char           *st;
	char                 bridge[8];

	if (!p || p->api_version != WG_API_VERSION || !WG_HOST_IFACE_HAS(p, state_text)
	    || !p->state_text)
	{
		return "null";
	}
	st = p->state_text();
	/* The banner of a new map is printed before WG_Host_Init, i.e.
	 * before the bridge read its configuration: it then reports "bridge
	 * off" even when wg_bridge is set. Correct that here — a configured
	 * bridge that has not connected yet is "agent not connected". */
	if (!s_wg_host.provider && st && !Q_stricmp(st, "bridge off"))
	{
		trap_Cvar_VariableStringBuffer("wg_bridge", bridge, sizeof(bridge));
		if (bridge[0])
		{
			return "agent not connected";
		}
	}
	return st ? st : "?";
}

const char *WG_Host_EnforcementText(void)
{
	const char *st = WG_Host_ProviderState();

	/* Derived from the state text so banner, wg_status and /wg_status
	 * always agree with the Provider line next to them. */
	if (!Q_stricmp(st, "agent connected"))
	{
		return "enforcing";
	}
	if (!Q_stricmp(st, "agent not connected") || !Q_stricmp(st, "agent handshake"))
	{
		return "deny cache only";
	}
	return "no enforcement";
}

const char *WG_Host_ProviderVersion(void)
{
	const wg_interface_t *p = WG_GetProvider();

	return (p && p->version) ? p->version : "n/a";
}

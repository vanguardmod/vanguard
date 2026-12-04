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

/* Phase 1: the enforcement path (kick message with ban-id and appeal
 * URL, local temp-ban list) is DESIGN.md P1.9 and depends on the open
 * decision D4 (ban-id / message format). Until then the host records
 * every request and carries out only the tiers that have no effect on
 * the player. Refusing (instead of silently ignoring) tells a provider
 * that its decision did not take effect. */
static int wg_HostAct(int clientNum, wg_ban_tier_t tier, const char *banId,
                      const char *publicReason)
{
	char id[64];
	char reason[256];

	if (clientNum < 0 || clientNum >= level.maxclients)
	{
		return 1;
	}

	wg_HostLogField((banId && *banId) ? banId : "-", id, sizeof(id));
	wg_HostLogField(publicReason, reason, sizeof(reason));
	G_LogPrintf("WolfGuard: act client=%d tier=%s ban=%s reason=\"%s\"%s\n",
	            clientNum, wg_HostTierName(tier), id, reason,
	            tier >= WG_TIER_KICK ? " (refused: enforcement not implemented yet)" : "");

	/* v0.9.0 (MOD-15): only decisions that took effect reach the
	 * wg_players view — today OBSERVED/FLAGGED. When the enforcement
	 * path (MOD-4) carries out KICK and above, it records them here as
	 * well (they then appear under "recent actions this map"). The host
	 * service carries no source, hence the generic "agent". */
	if (tier < WG_TIER_KICK)
	{
		WG_Pl_NoteAct(clientNum, tier, id, "agent");
	}

	return tier >= WG_TIER_KICK ? 1 : 0;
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
	wg_HostSessionId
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

char *WG_Host_ClientConnect(int clientNum, const char *userinfo, qboolean firstTime,
                            qboolean isBot)
{
	/* The session id already exists here: WG_Host_ClientSessionStart
	 * ran earlier in ClientConnect, so the bridge can send it with its
	 * client_connect event. */
	if (s_wg_host.provider
	    && s_wg_host.provider->client_connect(clientNum, userinfo, firstTime ? 1 : 0,
	                                          isBot ? 1 : 0) != 0)
	{
		/* Same text as since v0.6.0; the structured message with ban-id
		 * and appeal URL comes with the enforcement path (P1.9). */
		return "WolfGuard: connection rejected";
	}
	return NULL;
}

void WG_Host_ClientSessionStart(int clientNum, qboolean firstTime, qboolean isBot)
{
	/* v0.9.0: open (firstTime) or keep (map change) the per-player
	 * session BEFORE ClientConnect runs ClientUserinfoChanged: the
	 * rate/snaps check there may already produce the first finding of
	 * the new player, which must count in the new session, not be wiped
	 * by a reset that came later. */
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

const char *WG_Host_ProviderVersion(void)
{
	const wg_interface_t *p = WG_GetProvider();

	return (p && p->version) ? p->version : "n/a";
}

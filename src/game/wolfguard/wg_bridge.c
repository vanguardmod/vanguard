/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_bridge.c — the WolfGuard bridge provider (v0.9.0).
 *
 * What it is: the one definition of WG_GetProvider() in qagame (it
 * replaced the null provider wg_stub.c). It connects qagame to a
 * separate WolfGuard agent process on the same host over a Unix domain
 * socket (Linux, macOS) or a named pipe (Windows), streams game events
 * to it and accepts verdicts back. The wire protocol is public and
 * generic (docs/WG_BRIDGE.md); any program that speaks it can be the
 * agent — the open test agent tools/wg_test_agent.py is one. Owner
 * decision D1: the closed judging logic stays in that separate process
 * and is never linked into this GPL module.
 *
 * Inert by default: with the cvar wg_bridge empty (the default) every
 * hook returns after one test, the hot-path hooks are not even
 * installed (NULL in the table, so the host skips them with a pointer
 * test), no socket is opened and nothing is logged. The banner and
 * wg_status say "bridge off".
 *
 * Trust boundary (docs/WOLFGUARD.md): like any provider this file talks
 * to the game only through the wg_host_t services (log, act, cvar_get,
 * client_info, session_id, ...). It includes no SDK header, so it
 * cannot reach game state directly; verdicts go through host->act,
 * which validates and formats every action.
 *
 * Never blocks the server frame:
 *   - all socket/pipe I/O is non-blocking (wg_bridge_io.c);
 *   - outgoing frames go into a bounded queue (WGB_QUEUE_CAP) that is
 *     drained at most WGB_DRAIN_BUDGET bytes per server frame;
 *   - incoming data is read and processed with a per-frame budget;
 *   - when the queue fills, hot events (raw usercmds first, then aim,
 *     fire, damage) are dropped and counted, lifecycle events and
 *     act results never are: if even those do not fit, the agent is
 *     not reading at all and the connection is closed and re-opened
 *     (the reconnect re-sends a full snapshot);
 *   - a lost or absent agent is retried with exponential backoff
 *     (1, 2, 4, ... 30 s). Gameplay never waits (fail-open, D10).
 *
 * One connection per map: ETLegacy unloads and reloads the qagame
 * library on every map change and map_restart, so the bridge connects
 * in init(), sends a "server" event plus a snapshot of the connected
 * clients, and says goodbye (map_end) in shutdown(). Session ids, which
 * the agent uses to tie verdicts to one player, survive the map change
 * through the host's session_id service.
 *
 * Authentication (DESIGN, docs/WG_BRIDGE.md "Authentication"):
 *   1. the OS check: the peer process must run as the owner of the
 *      bridge directory (SO_PEERCRED / getpeereid / pipe server SID);
 *   2. a mutual HMAC-SHA-256 challenge over both sides' fresh nonces
 *      with the 32-byte secret the agent writes at every start. The
 *      secret file is re-read on every connection attempt, so it
 *      rotates with each agent restart; it never appears in a cvar or
 *      a log line.
 *
 * Privacy (owner decision D9): no event carries a player name, an IP
 * address or the raw cl_guid. Players are identified by slot, session
 * id and SHA-256(cl_guid) (the key the WolfGuard ban list uses).
 *
 * C89 (qagame is compiled as C90). Main game thread only.
 */

#include <stddef.h>   /* NULL, size_t, offsetof */
#include <string.h>

#include "wg_interface.h"
#include "wg_bridge_proto.h"
#include "wg_bridge_io.h"
#include "wg_sha256.h"

/* ------------------------------------------------------------------ */
/* Limits and timings                                                 */
/* ------------------------------------------------------------------ */

#define WGB_MAX_CLIENTS     64        /* MAX_CLIENTS of the engine              */
#define WGB_PATH_MAX        256       /* wg_bridge / wg_bridge_secret length    */

/* Outgoing queue: 256 KiB holds several seconds of every event class for
 * a full server even before the drain catches up. */
#define WGB_QUEUE_CAP       (256 * 1024)
/* Fill levels above which hot events are dropped: raw usercmds go first
 * (half full), aim/fire/damage at three quarters. The remaining quarter
 * is reserved for lifecycle events, check findings and act results. */
#define WGB_QUEUE_CMD_MAX   (WGB_QUEUE_CAP / 2)
#define WGB_QUEUE_HOT_MAX   (WGB_QUEUE_CAP / 4 * 3)
/* Bytes written to the agent per server frame at most. 32 KiB at
 * sv_fps 20 is 640 KiB/s, far above what even a full server with every
 * class subscribed produces; the cap only bounds the syscall time. */
#define WGB_DRAIN_BUDGET    (32 * 1024)
/* Bytes read and frames processed per server frame at most, so a
 * flooding agent cannot stretch one frame. */
#define WGB_READ_BUDGET     (64 * 1024)
#define WGB_FRAMES_PER_TICK 64

#define WGB_HANDSHAKE_MS    5000      /* hello and auth_ok must arrive in time  */
#define WGB_BACKOFF_MIN     1000      /* first retry after 1 s ...              */
#define WGB_BACKOFF_MAX     30000     /* ... doubling up to 30 s                */
#define WGB_STATS_MS        10000     /* stats event interval                   */
#define WGB_AIM_MS          1000      /* aim summary window (as telemetry)      */
#define WGB_REASON_MAX      48        /* public reason, DESIGN §6.10.5          */

/* Labels that make the two MACs of the handshake different, so a MAC
 * seen in one direction can never be replayed in the other. */
#define WGB_LABEL_MOD   "WGB1 mod->agent"
#define WGB_LABEL_AGENT "WGB1 agent->mod"

/* Event classes the agent can subscribe to (bit mask). Lifecycle,
 * server, act_result, stats and console are always sent. */
#define WGB_C_CHECK   0x01
#define WGB_C_AIM     0x02
#define WGB_C_FIRE    0x04
#define WGB_C_DAMAGE  0x08
#define WGB_C_CMD     0x10
#define WGB_C_DEFAULT WGB_C_CHECK   /* before any subscribe: cheap ones only */

/* Drop counters per hot class (index into drops[]). */
enum { WGB_DROP_CMD = 0, WGB_DROP_AIM, WGB_DROP_FIRE, WGB_DROP_DAMAGE, WGB_DROP_NUM };

typedef enum
{
	WGB_ST_OFF = 0,     /* wg_bridge empty, or the bridge could not start    */
	WGB_ST_IDLE,        /* not connected; next attempt at nextAttempt        */
	WGB_ST_HELLO,       /* connected, peer checked, waiting for HELLO        */
	WGB_ST_AUTH,        /* AUTH sent, waiting for AUTH_OK                    */
	WGB_ST_READY        /* authenticated: events flow                        */
} wgb_state_t;

/* Per-player accumulator for the once-a-second aim summary. Same fields
 * and meaning as the telemetry "aim" record (docs/WG_TELEMETRY.md), so
 * analysis code can treat both sources alike. */
typedef struct
{
	int   start;              /* levelTime of the first cmd, 0 = empty      */
	int   n;                  /* commands in the window                     */
	int   msMin, msMax;       /* per-command msec                           */
	int   leadMin, leadMax;   /* serverTime - levelTime                     */
	float yawSum, pitchSum;   /* sum of |delta| in degrees                  */
	float turnMax;            /* largest per-command |dyaw| + |dpitch|      */
	float lastYaw, lastPitch;
	int   haveLast;
} wgb_aim_t;

typedef struct
{
	const wg_host_t *host;    /* valid between init and shutdown            */
	wgb_state_t     state;
	int             on;       /* wg_bridge non-empty and started            */

	char            path[WGB_PATH_MAX];
	char            secretPath[WGB_PATH_MAX];

	wgb_io_t        io;
	int             nextAttempt;  /* real_time of the next connect try      */
	int             backoff;      /* current retry delay, ms                */
	int             stateSince;   /* real_time the current state began      */

	unsigned char   key[32];      /* secret of the current attempt          */
	unsigned char   agentNonce[WGB_NONCE_BYTES];
	unsigned char   modNonce[WGB_NONCE_BYTES];
	char            agentName[64];
	int             proto;        /* negotiated protocol version            */

	/* From wg_init_info_t (copied: the strings are only valid during
	 * init). Sent in auth and in the server event. */
	char            modVersion[32];
	char            mode[24];
	char            netcode[24];

	/* Receive buffer: one maximum frame. */
	unsigned char   rbuf[WGB_MAX_FRAME];
	size_t          rlen;

	/* Outgoing queue: bytes q[qoff .. qoff+qlen). */
	unsigned char   q[WGB_QUEUE_CAP];
	size_t          qoff, qlen;

	/* Scratch buffer for building one frame. */
	unsigned char   fbuf[WGB_MAX_FRAME];

	/* Subscription. */
	int             subs;                         /* WGB_C_* mask           */
	int             cmdEvery;                     /* send every Nth usercmd */
	int             cmdAll;                       /* cmd for every slot     */
	unsigned char   cmdSlot[WGB_MAX_CLIENTS];     /* cmd for this slot      */
	int             cmdCount[WGB_MAX_CLIENTS];    /* sampling counters      */

	wgb_aim_t       aim[WGB_MAX_CLIENTS];
	char            sid[WGB_MAX_CLIENTS][24];     /* cached session ids     */

	/* Counters (wg_status, stats event). Survive reconnects within a
	 * map; reset with the module on map change. */
	unsigned long   framesSent, bytesSent;
	unsigned long   drops[WGB_DROP_NUM];
	unsigned long   connects, overflowCloses, authFailures;
	int             lastStats;    /* real_time of the last stats event      */

	/* Agent-reported values (status frame), shown in wg_status. The
	 * serverinfo keys wg_agent/wg_proof are MOD-7, not here. */
	char            agentStatus[64];
	char            agentProof[64];

	/* Last problem logged, so a persisting failure (agent absent, wrong
	 * secret) is logged once and not at every retry. */
	char            lastProblem[160];
	char            stateText[48];
} wgb_t;

static wgb_t s_wgb;

/* Forward declarations of the hot-path hooks (installed on demand). */
static void wgb_Usercmd(const wg_usercmd_t *cmd);
static void wgb_WeaponFire(const wg_fire_t *fire);
static void wgb_Damage(const wg_damage_t *dmg);
static wg_interface_t s_wgb_iface;

/* ------------------------------------------------------------------ */
/* Small string helpers (no SDK, no snprintf in C89)                  */
/* ------------------------------------------------------------------ */

static void wgb_Copy(char *dst, size_t size, const char *src)
{
	size_t n;

	if (!dst || !size)
	{
		return;
	}
	n = src ? strlen(src) : 0;
	if (n >= size)
	{
		n = size - 1;
	}
	if (n)
	{
		memcpy(dst, src, n);
	}
	dst[n] = '\0';
}

static void wgb_Cat(char *dst, size_t size, const char *src)
{
	size_t l = strlen(dst);

	if (l < size)
	{
		wgb_Copy(dst + l, size - l, src);
	}
}

static void wgb_CatLong(char *dst, size_t size, long v)
{
	char          tmp[24], out[24];
	int           n = 0, i = 0;
	unsigned long u;

	if (v < 0)
	{
		out[i++] = '-';
		u        = (unsigned long)(-(v + 1)) + 1UL;
	}
	else
	{
		u = (unsigned long)v;
	}
	do
	{
		tmp[n++] = (char)('0' + (int)(u % 10UL));
		u       /= 10UL;
	}
	while (u && n < 20);
	while (n > 0)
	{
		out[i++] = tmp[--n];
	}
	out[i] = '\0';
	wgb_Cat(dst, size, out);
}

/* ------------------------------------------------------------------ */
/* Logging                                                            */
/* ------------------------------------------------------------------ */

/* One "WolfGuard: bridge: ..." line via the host (console + games.log). */
static void wgb_Log(wg_log_level_t lvl, const char *text)
{
	char line[256];

	if (!s_wgb.host)
	{
		return;
	}
	wgb_Copy(line, sizeof(line), "bridge: ");
	wgb_Cat(line, sizeof(line), text);
	s_wgb.host->log(lvl, line);
}

/* Log a connection problem once: repeated identical problems (the agent
 * stays absent, the secret stays wrong) are not repeated at every
 * retry. A successful connection clears the memory. The memory lives
 * in module state, so it is per map load (qagame is reloaded on every
 * map change): a persistent problem is logged once per map, which is
 * deliberate — an admin reading one map's log still sees it. */
static void wgb_Problem(wg_log_level_t lvl, const char *text)
{
	if (strcmp(text, s_wgb.lastProblem) == 0)
	{
		return;
	}
	wgb_Copy(s_wgb.lastProblem, sizeof(s_wgb.lastProblem), text);
	wgb_Log(lvl, text);
}

/* ------------------------------------------------------------------ */
/* Hot hook installation                                              */
/* ------------------------------------------------------------------ */

/* Install exactly the hot-path hooks the current subscription needs, and
 * none while not connected. The host reads the table at every call, so
 * a NULL here means the host does not even build the payload for us
 * (beyond what its own collectors need). */
static void wgb_UpdateHooks(void)
{
	int ready = (s_wgb.state == WGB_ST_READY);

	s_wgb_iface.usercmd     = (ready && (s_wgb.subs & (WGB_C_AIM | WGB_C_CMD))) ? wgb_Usercmd : NULL;
	s_wgb_iface.weapon_fire = (ready && (s_wgb.subs & WGB_C_FIRE)) ? wgb_WeaponFire : NULL;
	s_wgb_iface.damage      = (ready && (s_wgb.subs & WGB_C_DAMAGE)) ? wgb_Damage : NULL;
}

/* ------------------------------------------------------------------ */
/* Queue                                                              */
/* ------------------------------------------------------------------ */

static void wgb_Disconnect(const char *why, int wasError);

/* Queue a finished frame. hotClass is WGB_DROP_* for droppable events,
 * -1 for events that must not be dropped. Returns 1 when queued. */
static int wgb_Enqueue(const unsigned char *data, size_t n, int hotClass)
{
	size_t limit;

	if (!s_wgb.io.open || n == 0)
	{
		return 0;
	}
	limit = WGB_QUEUE_CAP;
	if (hotClass == WGB_DROP_CMD)
	{
		limit = WGB_QUEUE_CMD_MAX;
	}
	else if (hotClass >= 0)
	{
		limit = WGB_QUEUE_HOT_MAX;
	}

	if (s_wgb.qlen + n > limit)
	{
		if (hotClass >= 0)
		{
			s_wgb.drops[hotClass]++;
			return 0;
		}
		/* Even the reserved quarter is full: the agent has stopped
		 * reading. Holding on would only grow the backlog; closing makes
		 * the agent (or its restart) start clean with a snapshot. */
		s_wgb.overflowCloses++;
		wgb_Disconnect("agent is not reading (queue full), reconnecting", 1);
		return 0;
	}

	/* Compact when the tail would run past the end. Bounded cost (at
	 * most the queue size) and only when the write position wraps. */
	if (s_wgb.qoff + s_wgb.qlen + n > WGB_QUEUE_CAP)
	{
		memmove(s_wgb.q, s_wgb.q + s_wgb.qoff, s_wgb.qlen);
		s_wgb.qoff = 0;
	}
	memcpy(s_wgb.q + s_wgb.qoff + s_wgb.qlen, data, n);
	s_wgb.qlen += n;
	s_wgb.framesSent++;
	return 1;
}

/* Finish the frame in fbuf and queue it. */
static int wgb_Send(wgb_frame_t *f, int type, int hotClass)
{
	size_t n = WGB_FrameFinish(f, type);

	if (!n)
	{
		/* Cannot happen with the fixed field sets built here; never send
		 * a truncated frame. */
		return 0;
	}
	return wgb_Enqueue(f->buf, n, hotClass);
}

/* Write queued bytes, at most budget. */
static void wgb_Drain(size_t budget)
{
	while (s_wgb.qlen > 0 && budget > 0)
	{
		size_t chunk = s_wgb.qlen < budget ? s_wgb.qlen : budget;
		long   w     = WGB_IO_Write(&s_wgb.io, s_wgb.q + s_wgb.qoff, chunk);

		if (w < 0)
		{
			wgb_Disconnect("agent closed the connection", 0);
			return;
		}
		if (w == 0)
		{
			return;   /* socket buffer full: continue next frame */
		}
		s_wgb.qoff      += (size_t)w;
		s_wgb.qlen      -= (size_t)w;
		s_wgb.bytesSent += (unsigned long)w;
		budget          -= (size_t)w;
		if (s_wgb.qlen == 0)
		{
			s_wgb.qoff = 0;
		}
	}
}

/* ------------------------------------------------------------------ */
/* Connection state                                                   */
/* ------------------------------------------------------------------ */

static int wgb_Now(void)
{
	return s_wgb.host ? s_wgb.host->real_time() : 0;
}

static void wgb_SetState(wgb_state_t st)
{
	s_wgb.state      = st;
	s_wgb.stateSince = wgb_Now();
	wgb_UpdateHooks();
}

/* Close the connection and schedule the next attempt. wasError selects
 * the longer backoff; a clean end of an authenticated session retries
 * after the minimum delay (the agent was just restarted, most likely). */
static void wgb_Disconnect(const char *why, int wasError)
{
	int wasReady = (s_wgb.state == WGB_ST_READY);

	WGB_IO_Close(&s_wgb.io);
	s_wgb.rlen = 0;
	s_wgb.qoff = 0;
	s_wgb.qlen = 0;
	memset(s_wgb.key, 0, sizeof(s_wgb.key));

	if (s_wgb.state == WGB_ST_OFF)
	{
		return;
	}
	if (wasReady)
	{
		/* A working session ended: say so once (it was "connected"
		 * before, so this is news even if the text repeats). */
		s_wgb.lastProblem[0] = '\0';
		s_wgb.backoff        = WGB_BACKOFF_MIN;
	}
	if (why)
	{
		wgb_Problem(wasError ? WG_LOG_WARN : WG_LOG_INFO, why);
	}
	s_wgb.nextAttempt = wgb_Now() + s_wgb.backoff;
	if (!wasReady)
	{
		s_wgb.backoff = s_wgb.backoff * 2 > WGB_BACKOFF_MAX ? WGB_BACKOFF_MAX : s_wgb.backoff * 2;
	}
	s_wgb.subs = WGB_C_DEFAULT;
	wgb_SetState(WGB_ST_IDLE);
}

/* Send an ERROR frame (best effort, before closing). */
static void wgb_SendError(const char *reason)
{
	wgb_frame_t f;

	WGB_FrameBegin(&f, s_wgb.fbuf, sizeof(s_wgb.fbuf));
	WGB_FrameStr(&f, "reason", reason);
	if (wgb_Send(&f, WGB_T_ERROR, -1))
	{
		wgb_Drain(WGB_MAX_FRAME);
	}
}

/* One connection attempt (state IDLE -> HELLO). */
static void wgb_TryConnect(void)
{
	char err[160];
	char msg[200];
	int  rc;

	rc = WGB_IO_Connect(&s_wgb.io, s_wgb.path, err, sizeof(err));
	if (rc != WGB_IO_OK)
	{
		wgb_Copy(msg, sizeof(msg), "agent not connected (");
		wgb_Cat(msg, sizeof(msg), err);
		wgb_Cat(msg, sizeof(msg), "), retrying with backoff");
		/* An absent agent is normal operation, not a warning. */
		wgb_Problem(rc == WGB_IO_ABSENT ? WG_LOG_INFO : WG_LOG_WARN, msg);
		s_wgb.nextAttempt = wgb_Now() + s_wgb.backoff;
		s_wgb.backoff     = s_wgb.backoff * 2 > WGB_BACKOFF_MAX ? WGB_BACKOFF_MAX : s_wgb.backoff * 2;
		return;
	}

	/* OS-level identity first: a process that is not the agent's
	 * account never gets to see our handshake. */
	if (WGB_IO_PeerCheck(&s_wgb.io, s_wgb.path, s_wgb.secretPath, err, sizeof(err)) != 0)
	{
		s_wgb.authFailures++;
		wgb_Copy(msg, sizeof(msg), "refused peer: ");
		wgb_Cat(msg, sizeof(msg), err);
		WGB_IO_Close(&s_wgb.io);
		wgb_Problem(WG_LOG_WARN, msg);
		s_wgb.nextAttempt = wgb_Now() + s_wgb.backoff;
		s_wgb.backoff     = s_wgb.backoff * 2 > WGB_BACKOFF_MAX ? WGB_BACKOFF_MAX : s_wgb.backoff * 2;
		return;
	}

	s_wgb.rlen = 0;
	s_wgb.qoff = 0;
	s_wgb.qlen = 0;
	wgb_SetState(WGB_ST_HELLO);
}

/* ------------------------------------------------------------------ */
/* Player identity helpers                                            */
/* ------------------------------------------------------------------ */

/* Refresh and return the cached session id of a slot ("" when free). */
static const char *wgb_Sid(int slot, int refresh)
{
	if (slot < 0 || slot >= WGB_MAX_CLIENTS)
	{
		return "";
	}
	if (refresh || !s_wgb.sid[slot][0])
	{
		s_wgb.sid[slot][0] = '\0';
		s_wgb.host->session_id(slot, s_wgb.sid[slot], (int)sizeof(s_wgb.sid[slot]));
	}
	return s_wgb.sid[slot];
}

/* SHA-256 of the client's cl_guid as 64 hex chars, "-" without a GUID.
 * The same value the WolfGuard ban list is keyed by (DESIGN D23); the
 * raw GUID itself never leaves the game process (D9). */
static void wgb_GuidHash(const wg_client_info_t *ci, char out[65])
{
	unsigned char d[WG_SHA256_DIGEST];
	size_t        n = strlen(ci->guid);

	if (n == 0)
	{
		wgb_Copy(out, 65, "-");
		return;
	}
	WG_Sha256(ci->guid, n, d);
	WG_HexEncode(d, sizeof(d), out);
}

/* ------------------------------------------------------------------ */
/* Events (mod -> agent)                                              */
/* ------------------------------------------------------------------ */

static void wgb_SendServer(void)
{
	wgb_frame_t f;
	char        v[WGB_PATH_MAX];
	const wg_host_t *h = s_wgb.host;

	WGB_FrameBegin(&f, s_wgb.fbuf, sizeof(s_wgb.fbuf));
	WGB_FrameInt(&f, "proto", s_wgb.proto);
	WGB_FrameInt(&f, "t", h->level_time());
	h->cvar_get("mapname", v, sizeof(v));
	WGB_FrameStr(&f, "map", v);
	h->cvar_get("net_port", v, sizeof(v));
	WGB_FrameStr(&f, "net_port", v);
	h->cvar_get("sv_maxclients", v, sizeof(v));
	WGB_FrameStr(&f, "maxclients", v);
	WGB_FrameStr(&f, "netcode", s_wgb.netcode);
	WGB_FrameStr(&f, "mode", s_wgb.mode);
	WGB_FrameStr(&f, "mod_version", s_wgb.modVersion);
	h->cvar_get("wg_integrity", v, sizeof(v));
	WGB_FrameStr(&f, "integrity", v);
	h->cvar_get("gamename", v, sizeof(v));
	WGB_FrameStr(&f, "game", v);
	/* Path of the loaded qagame library: lets the agent hash the exact
	 * binary that runs (trust checks, DESIGN §6.9). */
	WGB_IO_ModulePath(v, sizeof(v));
	WGB_FrameStr(&f, "module", v);
	wgb_Send(&f, WGB_T_SERVER, -1);
}

/* client_connect event. snapshot = 1 when sent as part of the state
 * snapshot after (re)connecting instead of live from the hook. */
static void wgb_SendConnect(int slot, int firstTime, int isBot, int snapshot)
{
	wgb_frame_t      f;
	wg_client_info_t ci;
	char             gh[65];

	if (s_wgb.host->client_info(slot, &ci) != 0)
	{
		return;
	}
	wgb_GuidHash(&ci, gh);
	WGB_FrameBegin(&f, s_wgb.fbuf, sizeof(s_wgb.fbuf));
	WGB_FrameInt(&f, "slot", slot);
	WGB_FrameStr(&f, "sid", wgb_Sid(slot, 1));
	WGB_FrameStr(&f, "guid_sha256", gh);
	WGB_FrameInt(&f, "first_time", firstTime);
	WGB_FrameInt(&f, "bot", isBot);
	WGB_FrameInt(&f, "snapshot", snapshot);
	WGB_FrameInt(&f, "t", s_wgb.host->level_time());
	wgb_Send(&f, WGB_T_CLIENT_CONNECT, -1);
}

static void wgb_SendBegin(int slot)
{
	wgb_frame_t      f;
	wg_client_info_t ci;

	if (s_wgb.host->client_info(slot, &ci) != 0)
	{
		return;
	}
	WGB_FrameBegin(&f, s_wgb.fbuf, sizeof(s_wgb.fbuf));
	WGB_FrameInt(&f, "slot", slot);
	WGB_FrameStr(&f, "sid", wgb_Sid(slot, 0));
	WGB_FrameInt(&f, "team", ci.team);
	WGB_FrameInt(&f, "t", s_wgb.host->level_time());
	wgb_Send(&f, WGB_T_CLIENT_BEGIN, -1);
}

/* After authentication: everything the agent needs to know about the
 * current map and the players already on it. */
static void wgb_SendSnapshot(void)
{
	wg_client_info_t ci;
	int              i;

	wgb_SendServer();
	for (i = 0; i < WGB_MAX_CLIENTS; i++)
	{
		if (s_wgb.host->client_info(i, &ci) != 0 || ci.connected == 0)
		{
			continue;
		}
		wgb_SendConnect(i, 0, ci.isBot, 1);
		if (ci.connected == 2)
		{
			wgb_SendBegin(i);
		}
	}
}

static void wgb_SendStats(void)
{
	wgb_frame_t f;

	WGB_FrameBegin(&f, s_wgb.fbuf, sizeof(s_wgb.fbuf));
	WGB_FrameInt(&f, "t", s_wgb.host->level_time());
	WGB_FrameInt(&f, "frames", (long)s_wgb.framesSent);
	WGB_FrameInt(&f, "bytes", (long)s_wgb.bytesSent);
	WGB_FrameInt(&f, "queued", (long)s_wgb.qlen);
	WGB_FrameInt(&f, "drop_cmd", (long)s_wgb.drops[WGB_DROP_CMD]);
	WGB_FrameInt(&f, "drop_aim", (long)s_wgb.drops[WGB_DROP_AIM]);
	WGB_FrameInt(&f, "drop_fire", (long)s_wgb.drops[WGB_DROP_FIRE]);
	WGB_FrameInt(&f, "drop_damage", (long)s_wgb.drops[WGB_DROP_DAMAGE]);
	WGB_FrameInt(&f, "connects", (long)s_wgb.connects);
	WGB_FrameInt(&f, "overflow_closes", (long)s_wgb.overflowCloses);
	wgb_Send(&f, WGB_T_STATS, -1);
}

/* Emit the aim summary of one slot if its window is due (or forced). */
static void wgb_AimEmit(int slot, int levelTime, int force)
{
	wgb_aim_t   *a = &s_wgb.aim[slot];
	wgb_frame_t f;

	if (!a->start || a->n == 0)
	{
		return;
	}
	if (!force && levelTime - a->start < WGB_AIM_MS)
	{
		return;
	}
	if (s_wgb.state == WGB_ST_READY && (s_wgb.subs & WGB_C_AIM))
	{
		WGB_FrameBegin(&f, s_wgb.fbuf, sizeof(s_wgb.fbuf));
		WGB_FrameInt(&f, "slot", slot);
		WGB_FrameStr(&f, "sid", wgb_Sid(slot, 0));
		WGB_FrameInt(&f, "t", levelTime);
		WGB_FrameInt(&f, "n", a->n);
		WGB_FrameInt(&f, "ms_min", a->msMin);
		WGB_FrameInt(&f, "ms_max", a->msMax);
		WGB_FrameInt(&f, "lead_min", a->leadMin);
		WGB_FrameInt(&f, "lead_max", a->leadMax);
		WGB_FrameFloat(&f, "yaw", a->yawSum, 2);
		WGB_FrameFloat(&f, "pitch", a->pitchSum, 2);
		WGB_FrameFloat(&f, "turn_max", a->turnMax, 2);
		wgb_Send(&f, WGB_T_AIM, WGB_DROP_AIM);
	}
	/* Keep the last angles so the next window's first delta is real. */
	a->start    = 0;
	a->n        = 0;
	a->yawSum   = 0.0f;
	a->pitchSum = 0.0f;
	a->turnMax  = 0.0f;
}

/* |a - b| in degrees on the circle (0..180); inputs are -180..180. */
static float wgb_AngleDelta(float a, float b)
{
	float d = a - b;

	if (d > 180.0f)
	{
		d -= 360.0f;
	}
	else if (d < -180.0f)
	{
		d += 360.0f;
	}
	return d < 0 ? -d : d;
}

/* ------------------------------------------------------------------ */
/* Agent -> mod messages                                              */
/* ------------------------------------------------------------------ */

/* Apply a subscribe frame (replaces the previous subscription). */
static void wgb_OnSubscribe(const unsigned char *p, size_t n)
{
	char   v[WGB_MAX_VALUE + 1];
	char   *tok, *s;
	size_t pos = 0;
	long   l;
	int    subs = 0;

	if (WGB_KvGet(p, n, "classes", v, sizeof(v)) >= 0)
	{
		/* Comma-separated class names; unknown ones are ignored so a
		 * newer agent can ask for classes an older mod lacks. */
		s = v;
		while (s && *s)
		{
			tok = s;
			s   = strchr(s, ',');
			if (s)
			{
				*s++ = '\0';
			}
			if (!strcmp(tok, "check"))
			{
				subs |= WGB_C_CHECK;
			}
			else if (!strcmp(tok, "aim"))
			{
				subs |= WGB_C_AIM;
			}
			else if (!strcmp(tok, "fire"))
			{
				subs |= WGB_C_FIRE;
			}
			else if (!strcmp(tok, "damage"))
			{
				subs |= WGB_C_DAMAGE;
			}
			else if (!strcmp(tok, "cmd"))
			{
				subs |= WGB_C_CMD;
			}
		}
		s_wgb.subs = subs;
	}

	if (WGB_KvGet(p, n, "cmd_every", v, sizeof(v)) >= 0 && WGB_ParseInt(v, 1, 1000, &l) == 0)
	{
		s_wgb.cmdEvery = (int)l;
	}

	/* cmd_slot=<n> (repeatable) or cmd_slot=all. Present at all = the
	 * raw-usercmd selection is replaced. */
	if (WGB_KvGet(p, n, "cmd_slot", v, sizeof(v)) >= 0)
	{
		s_wgb.cmdAll = 0;
		memset(s_wgb.cmdSlot, 0, sizeof(s_wgb.cmdSlot));
		while (WGB_KvNext(p, n, &pos, "cmd_slot", v, sizeof(v)) >= 0)
		{
			if (!strcmp(v, "all"))
			{
				s_wgb.cmdAll = 1;
			}
			else if (WGB_ParseInt(v, 0, WGB_MAX_CLIENTS - 1, &l) == 0)
			{
				s_wgb.cmdSlot[l] = 1;
			}
		}
	}
	wgb_UpdateHooks();
}

/* Canonical public ban id: WG-XXXX-XXXX in Crockford base32 upper case
 * (digits and letters without I, L, O, U), as the website issues them. */
static int wgb_ValidBanId(const char *s)
{
	int i;

	if (strlen(s) != 12 || s[0] != 'W' || s[1] != 'G' || s[2] != '-' || s[7] != '-')
	{
		return 0;
	}
	for (i = 3; i < 12; i++)
	{
		char c = s[i];

		if (i == 7)
		{
			continue;
		}
		if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z')) || c == 'I' || c == 'L'
		    || c == 'O' || c == 'U')
		{
			return 0;
		}
	}
	return 1;
}

/* Public reason: printable ASCII, colour codes (^X) removed, at most
 * WGB_REASON_MAX characters — a buggy or hostile agent cannot inject
 * formatting or newlines into a kick message (DESIGN §6.10.5). */
static void wgb_SanitiseReason(const char *in, char *out, size_t size)
{
	size_t o = 0;

	while (*in && o + 1 < size && o < WGB_REASON_MAX)
	{
		if (*in == '^' && in[1])
		{
			in += 2;
			continue;
		}
		if ((unsigned char)*in >= 0x20 && (unsigned char)*in <= 0x7e)
		{
			out[o++] = *in;
		}
		in++;
	}
	out[o] = '\0';
}

static int wgb_ParseTier(const char *v)
{
	long l;

	if (!strcmp(v, "OBSERVED"))
	{
		return WG_TIER_OBSERVED;
	}
	if (!strcmp(v, "FLAGGED"))
	{
		return WG_TIER_FLAGGED;
	}
	if (!strcmp(v, "KICK"))
	{
		return WG_TIER_KICK;
	}
	if (!strcmp(v, "TEMP_BAN"))
	{
		return WG_TIER_TEMP_BAN;
	}
	if (!strcmp(v, "GLOBAL_BAN"))
	{
		return WG_TIER_GLOBAL_BAN;
	}
	if (WGB_ParseInt(v, WG_TIER_OBSERVED, WG_TIER_GLOBAL_BAN, &l) == 0)
	{
		return (int)l;
	}
	return -1;
}

static void wgb_SendActResult(const char *id, int slot, const char *sid, int tier,
                              const char *result, const char *detail)
{
	wgb_frame_t f;

	WGB_FrameBegin(&f, s_wgb.fbuf, sizeof(s_wgb.fbuf));
	WGB_FrameStr(&f, "id", id);
	WGB_FrameInt(&f, "slot", slot);
	WGB_FrameStr(&f, "sid", sid);
	WGB_FrameInt(&f, "tier", tier);
	WGB_FrameStr(&f, "result", result);
	WGB_FrameStr(&f, "detail", detail);
	wgb_Send(&f, WGB_T_ACT_RESULT, -1);
}

/* An act (verdict) from the agent: validate everything, then hand it to
 * host->act, which decides what is carried out (since v0.8.0 OBSERVED
 * and FLAGGED are logged, KICK and above are refused until the
 * enforcement path exists). The outcome always goes back as act_result,
 * so the agent never assumes a verdict took effect when it did not. */
static void wgb_OnAct(const unsigned char *p, size_t n)
{
	char             id[40], slotS[16], sid[24], tierS[24], banId[24], reasonIn[256];
	char             reason[WGB_REASON_MAX + 1];
	wg_client_info_t ci;
	long             slot = -1;
	int              tier;

	if (WGB_KvGet(p, n, "id", id, sizeof(id)) < 0)
	{
		id[0] = '\0';
	}
	if (WGB_KvGet(p, n, "sid", sid, sizeof(sid)) < 0)
	{
		sid[0] = '\0';
	}
	if (WGB_KvGet(p, n, "slot", slotS, sizeof(slotS)) < 0
	    || WGB_ParseInt(slotS, 0, WGB_MAX_CLIENTS - 1, &slot) != 0)
	{
		wgb_SendActResult(id, -1, sid, -1, "invalid", "bad slot");
		return;
	}
	tier = (WGB_KvGet(p, n, "tier", tierS, sizeof(tierS)) >= 0) ? wgb_ParseTier(tierS) : -1;
	if (tier < 0)
	{
		wgb_SendActResult(id, (int)slot, sid, -1, "invalid", "bad tier");
		return;
	}
	/* Session check: a verdict for a player who left (and whose slot
	 * someone else may now use) must never hit the new occupant. */
	if (s_wgb.host->client_info((int)slot, &ci) != 0 || ci.connected == 0
	    || !sid[0] || strcmp(sid, wgb_Sid((int)slot, 0)) != 0)
	{
		wgb_SendActResult(id, (int)slot, sid, tier, "stale", "session id does not match the slot");
		return;
	}
	if (ci.isBot)
	{
		wgb_SendActResult(id, (int)slot, sid, tier, "refused", "bots are never acted on");
		return;
	}
	if (WGB_KvGet(p, n, "ban_id", banId, sizeof(banId)) < 0)
	{
		banId[0] = '\0';
	}
	if (banId[0] && !wgb_ValidBanId(banId))
	{
		wgb_SendActResult(id, (int)slot, sid, tier, "invalid", "ban_id not in WG-XXXX-XXXX form");
		return;
	}
	if ((tier == WG_TIER_TEMP_BAN || tier == WG_TIER_GLOBAL_BAN) && !banId[0])
	{
		wgb_SendActResult(id, (int)slot, sid, tier, "invalid", "ban tiers need a ban_id");
		return;
	}
	if (WGB_KvGet(p, n, "reason", reasonIn, sizeof(reasonIn)) < 0)
	{
		reasonIn[0] = '\0';
	}
	wgb_SanitiseReason(reasonIn, reason, sizeof(reason));

	if (s_wgb.host->act((int)slot, (wg_ban_tier_t)tier, banId[0] ? banId : NULL, reason) == 0)
	{
		wgb_SendActResult(id, (int)slot, sid, tier, "done", "");
	}
	else
	{
		wgb_SendActResult(id, (int)slot, sid, tier, "refused", "refused by the host");
	}
}

static void wgb_OnStatus(const unsigned char *p, size_t n)
{
	char v[64];

	if (WGB_KvGet(p, n, "agent", v, sizeof(v)) >= 0)
	{
		wgb_Copy(s_wgb.agentStatus, sizeof(s_wgb.agentStatus), v);
	}
	if (WGB_KvGet(p, n, "proof", v, sizeof(v)) >= 0)
	{
		wgb_Copy(s_wgb.agentProof, sizeof(s_wgb.agentProof), v);
	}
}

static void wgb_OnLog(const unsigned char *p, size_t n)
{
	char           v[WGB_MAX_VALUE + 1], lvl[16], line[WGB_MAX_VALUE + 16];
	wg_log_level_t l = WG_LOG_INFO;

	if (WGB_KvGet(p, n, "text", v, sizeof(v)) < 0)
	{
		return;
	}
	if (WGB_KvGet(p, n, "level", lvl, sizeof(lvl)) >= 0)
	{
		if (!strcmp(lvl, "warn"))
		{
			l = WG_LOG_WARN;
		}
		else if (!strcmp(lvl, "alert"))
		{
			l = WG_LOG_ALERT;
		}
		else if (!strcmp(lvl, "debug"))
		{
			l = WG_LOG_DEBUG;
		}
	}
	/* Marked as coming from the agent, so a reader of games.log can tell
	 * the mod's own lines from relayed ones. */
	wgb_Copy(line, sizeof(line), "agent: ");
	wgb_Cat(line, sizeof(line), v);
	wgb_Log(l, line);
}

static void wgb_OnConsoleReply(const unsigned char *p, size_t n)
{
	char   v[WGB_MAX_VALUE + 1];
	size_t pos = 0;

	if (!s_wgb.host->console_print)
	{
		return;
	}
	/* Every text= line is one console line. */
	while (WGB_KvNext(p, n, &pos, "text", v, sizeof(v)) >= 0)
	{
		s_wgb.host->console_print(v);
	}
}

/* deny_sync: the deny cache itself is task MOD-6 (not in this build).
 * The frame is accepted and acknowledged in the log once per map, so an
 * agent can already exercise the message. */
static void wgb_OnDenySync(const unsigned char *p, size_t n)
{
	static int logged;
	char       v[WGB_MAX_VALUE + 1];
	size_t     pos = 0;
	long       entries = 0;
	char       msg[160];

	while (WGB_KvNext(p, n, &pos, "entry", v, sizeof(v)) >= 0)
	{
		entries++;
	}
	if (!logged)
	{
		logged = 1;
		wgb_Copy(msg, sizeof(msg), "deny_sync received (");
		wgb_CatLong(msg, sizeof(msg), entries);
		wgb_Cat(msg, sizeof(msg), " entries) - no deny cache in this build yet, ignored");
		wgb_Log(WG_LOG_INFO, msg);
	}
}

/* ------------------------------------------------------------------ */
/* Handshake                                                          */
/* ------------------------------------------------------------------ */

static void wgb_OnHello(const unsigned char *p, size_t n)
{
	char          v[WGB_MAX_VALUE + 1];
	char          hex[WGB_NONCE_BYTES * 2 + 1];
	char          msg[200];
	unsigned char mac[WG_SHA256_DIGEST];
	wgb_frame_t   f;
	long          proto;
	int           loose = 0;

	/* Version negotiation: the agent offers the highest version it
	 * speaks; we use the lower of that and ours. Version 1 is the only
	 * one so far, so anything below is refused. */
	if (WGB_KvGet(p, n, "proto", v, sizeof(v)) < 0 || WGB_ParseInt(v, 1, 65535, &proto) != 0)
	{
		wgb_SendError("bad proto");
		wgb_Disconnect("agent sent no usable protocol version", 1);
		return;
	}
	s_wgb.proto = proto < WGB_PROTO_VERSION ? (int)proto : WGB_PROTO_VERSION;

	if (WGB_KvGet(p, n, "nonce", v, sizeof(v)) < 0
	    || WG_HexDecode(v, strlen(v), s_wgb.agentNonce, WGB_NONCE_BYTES) != 0)
	{
		wgb_SendError("bad nonce");
		wgb_Disconnect("agent sent a malformed nonce", 1);
		return;
	}
	if (WGB_KvGet(p, n, "agent", v, sizeof(v)) < 0)
	{
		v[0] = '\0';
	}
	wgb_Copy(s_wgb.agentName, sizeof(s_wgb.agentName), v);

	/* The secret is read fresh for every attempt: the agent writes a new
	 * one at each start, so a restarted agent is accepted without
	 * restarting the game server. */
	if (WGB_IO_ReadSecret(s_wgb.secretPath, s_wgb.key, &loose, v, sizeof(v)) != 0)
	{
		wgb_Copy(msg, sizeof(msg), "cannot use the bridge secret (");
		wgb_Cat(msg, sizeof(msg), v);
		wgb_Cat(msg, sizeof(msg), "): ");
		wgb_Cat(msg, sizeof(msg), s_wgb.secretPath);
		wgb_SendError("mod cannot read the secret");
		s_wgb.authFailures++;
		wgb_Disconnect(msg, 1);
		return;
	}
	if (loose)
	{
		/* Not fatal (the operator may know what they do), but anyone on
		 * the host could then authenticate as the agent. */
		wgb_Problem(WG_LOG_WARN, "the bridge secret file is readable by every local user - "
		            "restrict it to the agent and the game server accounts");
	}

	if (WGB_IO_Random(s_wgb.modNonce, WGB_NONCE_BYTES) != 0)
	{
		wgb_SendError("mod has no random source");
		wgb_Disconnect("no secure random source available, bridge cannot authenticate", 1);
		return;
	}

	WG_HmacSha256(s_wgb.key, sizeof(s_wgb.key),
	              WGB_LABEL_MOD, strlen(WGB_LABEL_MOD),
	              s_wgb.agentNonce, WGB_NONCE_BYTES,
	              s_wgb.modNonce, WGB_NONCE_BYTES, mac);

	WGB_FrameBegin(&f, s_wgb.fbuf, sizeof(s_wgb.fbuf));
	WGB_FrameInt(&f, "proto", s_wgb.proto);
	WG_HexEncode(s_wgb.modNonce, WGB_NONCE_BYTES, hex);
	WGB_FrameStr(&f, "nonce", hex);
	WG_HexEncode(mac, sizeof(mac), hex);
	WGB_FrameStr(&f, "mac", hex);
	WGB_FrameStr(&f, "mod", "vanguard");
	WGB_FrameStr(&f, "mod_version", s_wgb.modVersion);
	wgb_Send(&f, WGB_T_AUTH, -1);
	wgb_SetState(WGB_ST_AUTH);
}

static void wgb_OnAuthOk(const unsigned char *p, size_t n)
{
	char          v[WGB_MAX_VALUE + 1];
	char          msg[200];
	unsigned char want[WG_SHA256_DIGEST], got[WG_SHA256_DIGEST];

	WG_HmacSha256(s_wgb.key, sizeof(s_wgb.key),
	              WGB_LABEL_AGENT, strlen(WGB_LABEL_AGENT),
	              s_wgb.agentNonce, WGB_NONCE_BYTES,
	              s_wgb.modNonce, WGB_NONCE_BYTES, want);

	/* Constant-time compare: the result must not leak how many leading
	 * bytes of a guessed MAC were right. */
	if (WGB_KvGet(p, n, "mac", v, sizeof(v)) < 0
	    || WG_HexDecode(v, strlen(v), got, sizeof(got)) != 0
	    || !WG_ConstTimeEqual(want, got, sizeof(want)))
	{
		s_wgb.authFailures++;
		wgb_SendError("auth failed");
		wgb_Disconnect("agent failed authentication (wrong bridge secret?) - connection refused", 1);
		return;
	}

	memset(want, 0, sizeof(want));
	memset(s_wgb.key, 0, sizeof(s_wgb.key));   /* not needed after the handshake */

	s_wgb.connects++;
	s_wgb.backoff        = WGB_BACKOFF_MIN;
	s_wgb.lastProblem[0] = '\0';
	s_wgb.subs           = WGB_C_DEFAULT;
	s_wgb.agentStatus[0] = '\0';
	s_wgb.agentProof[0]  = '\0';
	wgb_SetState(WGB_ST_READY);

	wgb_Copy(msg, sizeof(msg), "agent connected (");
	wgb_Cat(msg, sizeof(msg), s_wgb.agentName[0] ? s_wgb.agentName : "unnamed");
	wgb_Cat(msg, sizeof(msg), ", protocol ");
	wgb_CatLong(msg, sizeof(msg), s_wgb.proto);
	wgb_Cat(msg, sizeof(msg), ")");
	wgb_Log(WG_LOG_INFO, msg);

	wgb_SendSnapshot();
	s_wgb.lastStats = wgb_Now();
}

/* Dispatch one complete frame. */
static void wgb_HandleFrame(int type, const unsigned char *p, size_t n)
{
	char reason[WGB_MAX_VALUE + 1];
	char msg[WGB_MAX_VALUE + 64];

	if (type == WGB_T_ERROR)
	{
		/* The agent refuses us (e.g. our MAC was wrong because its
		 * secret differs). Its reason is logged once. */
		if (WGB_KvGet(p, n, "reason", reason, sizeof(reason)) < 0)
		{
			wgb_Copy(reason, sizeof(reason), "no reason given");
		}
		if (s_wgb.state != WGB_ST_READY)
		{
			s_wgb.authFailures++;
		}
		wgb_Copy(msg, sizeof(msg), "agent refused the connection: ");
		wgb_Cat(msg, sizeof(msg), reason);
		wgb_Disconnect(msg, 1);
		return;
	}

	switch (s_wgb.state)
	{
	case WGB_ST_HELLO:
		if (type == WGB_T_HELLO)
		{
			wgb_OnHello(p, n);
		}
		else
		{
			wgb_SendError("expected hello");
			wgb_Disconnect("peer did not start with hello - not a WolfGuard agent?", 1);
		}
		return;
	case WGB_ST_AUTH:
		if (type == WGB_T_AUTH_OK)
		{
			wgb_OnAuthOk(p, n);
		}
		else
		{
			wgb_SendError("expected auth_ok");
			wgb_Disconnect("peer did not answer the handshake correctly", 1);
		}
		return;
	case WGB_ST_READY:
		break;
	default:
		return;
	}

	switch (type)
	{
	case WGB_T_SUBSCRIBE:
		wgb_OnSubscribe(p, n);
		break;
	case WGB_T_ACT:
		wgb_OnAct(p, n);
		break;
	case WGB_T_DENY_SYNC:
		wgb_OnDenySync(p, n);
		break;
	case WGB_T_STATUS:
		wgb_OnStatus(p, n);
		break;
	case WGB_T_LOG:
		wgb_OnLog(p, n);
		break;
	case WGB_T_CONSOLE_REPLY:
		wgb_OnConsoleReply(p, n);
		break;
	case WGB_T_PING:
	{
		wgb_frame_t f;

		WGB_FrameBegin(&f, s_wgb.fbuf, sizeof(s_wgb.fbuf));
		wgb_Send(&f, WGB_T_PONG, -1);
		break;
	}
	default:
		/* Unknown type from a newer agent: ignore (forward compatible). */
		break;
	}
}

/* Process complete frames from the receive buffer, then read more, until
 * the socket is empty or a budget is used up (bytes read and frames
 * handled per server frame are bounded so a flooding agent cannot
 * stretch one server frame). Frames left over because of the frame
 * budget are processed first in the next server frame. */
static void wgb_Receive(void)
{
	size_t readTotal = 0;
	int    frames    = 0;

	while (s_wgb.io.open)
	{
		long r;

		/* 1. Handle what is complete. */
		while (s_wgb.io.open && frames < WGB_FRAMES_PER_TICK)
		{
			int                 type, rc;
			const unsigned char *payload;
			size_t              plen, flen;

			rc = WGB_FramePeek(s_wgb.rbuf, s_wgb.rlen, &type, &payload, &plen, &flen);
			if (rc < 0)
			{
				wgb_Disconnect("agent sent an oversized frame - protocol violation", 1);
				return;
			}
			if (rc == 0)
			{
				break;
			}
			wgb_HandleFrame(type, payload, plen);
			frames++;
			if (!s_wgb.io.open)
			{
				return;   /* the frame caused a disconnect; buffers reset */
			}
			memmove(s_wgb.rbuf, s_wgb.rbuf + flen, s_wgb.rlen - flen);
			s_wgb.rlen -= flen;
		}
		if (frames >= WGB_FRAMES_PER_TICK || readTotal >= WGB_READ_BUDGET
		    || s_wgb.rlen >= sizeof(s_wgb.rbuf))
		{
			return;
		}

		/* 2. Read more. */
		r = WGB_IO_Read(&s_wgb.io, s_wgb.rbuf + s_wgb.rlen, sizeof(s_wgb.rbuf) - s_wgb.rlen);
		if (r < 0)
		{
			wgb_Disconnect(s_wgb.state == WGB_ST_READY ? "agent disconnected"
			               : "agent closed the connection during the handshake", 0);
			return;
		}
		if (r == 0)
		{
			return;
		}
		s_wgb.rlen += (size_t)r;
		readTotal  += (size_t)r;
	}
}

/* ------------------------------------------------------------------ */
/* Provider hooks                                                     */
/* ------------------------------------------------------------------ */

/* Does the host table contain member m? (Append-only ABI rule.) */
#define WGB_HOST_HAS(h, m) \
	((h)->struct_size >= (int)(offsetof(wg_host_t, m) + sizeof(((wg_host_t *)0)->m)))

static int wgb_Init(const wg_host_t *host, const wg_init_info_t *info)
{
	char tmp[WGB_PATH_MAX];

	memset(&s_wgb, 0, sizeof(s_wgb));
	if (info)
	{
		wgb_Copy(s_wgb.modVersion, sizeof(s_wgb.modVersion), info->modVersion);
		wgb_Copy(s_wgb.mode, sizeof(s_wgb.mode), info->mode);
		wgb_Copy(s_wgb.netcode, sizeof(s_wgb.netcode), info->netcode);
	}
	s_wgb.host     = host;
	s_wgb.state    = WGB_ST_OFF;
	s_wgb.backoff  = WGB_BACKOFF_MIN;
	s_wgb.cmdEvery = 8;
	s_wgb.subs     = WGB_C_DEFAULT;
	s_wgb.io.fd    = -1;
	wgb_UpdateHooks();

	/* wg_bridge / wg_bridge_secret are registered by the host with
	 * CVAR_INIT (command line only, not rcon or exec), so a remote
	 * admin cannot point the bridge at a fake agent. */
	host->cvar_get("wg_bridge", s_wgb.path, sizeof(s_wgb.path));
	if (!s_wgb.path[0])
	{
		return 0;   /* inert: the default */
	}
	if (!WGB_HOST_HAS(host, session_id))
	{
		/* Cannot happen with the in-tree host; guards a mismatched
		 * build. Fail-open: no bridge, game runs. */
		wgb_Log(WG_LOG_ALERT, "host lacks the v0.9.0 services - bridge disabled");
		return 0;
	}
	host->cvar_get("wg_bridge_secret", tmp, sizeof(tmp));
	if (tmp[0])
	{
		wgb_Copy(s_wgb.secretPath, sizeof(s_wgb.secretPath), tmp);
	}
	else
	{
		WGB_IO_DefaultSecretPath(s_wgb.path, s_wgb.secretPath, sizeof(s_wgb.secretPath));
	}

	s_wgb.on = 1;
	wgb_SetState(WGB_ST_IDLE);
	/* First attempt right away, so the agent is connected within the
	 * first frames of the map. */
	wgb_TryConnect();
	return 0;
}

static void wgb_Shutdown(int restart)
{
	(void)restart;
	if (s_wgb.state == WGB_ST_READY)
	{
		wgb_frame_t f;
		int         tries;

		/* Tell the agent the map ends (it will see a fresh connection
		 * from the next map's module) and push out what is queued.
		 * Bounded: a few non-blocking writes, never a wait. */
		WGB_FrameBegin(&f, s_wgb.fbuf, sizeof(s_wgb.fbuf));
		WGB_FrameInt(&f, "t", s_wgb.host->level_time());
		WGB_FrameInt(&f, "restart", restart);
		wgb_Send(&f, WGB_T_MAP_END, -1);
		for (tries = 0; tries < 8 && s_wgb.qlen > 0 && s_wgb.io.open; tries++)
		{
			wgb_Drain(WGB_QUEUE_CAP);
		}
	}
	WGB_IO_Close(&s_wgb.io);
	memset(s_wgb.key, 0, sizeof(s_wgb.key));
	s_wgb.state = WGB_ST_OFF;
	s_wgb.on    = 0;
	wgb_UpdateHooks();
	s_wgb.host = NULL;
}

static int wgb_ClientConnect(int clientNum, const char *userinfo, int firstTime, int isBot)
{
	(void)userinfo;
	if (!s_wgb.on || clientNum < 0 || clientNum >= WGB_MAX_CLIENTS)
	{
		return 0;
	}
	/* Fresh state for the slot (a new player may have taken it). */
	memset(&s_wgb.aim[clientNum], 0, sizeof(s_wgb.aim[clientNum]));
	s_wgb.cmdCount[clientNum] = 0;
	wgb_Sid(clientNum, 1);
	if (s_wgb.state == WGB_ST_READY)
	{
		wgb_SendConnect(clientNum, firstTime, isBot, 0);
	}
	/* Never rejects: connect-time rejection is task MOD-5. */
	return 0;
}

static void wgb_ClientBegin(int clientNum)
{
	if (!s_wgb.on || s_wgb.state != WGB_ST_READY || clientNum < 0 || clientNum >= WGB_MAX_CLIENTS)
	{
		return;
	}
	wgb_SendBegin(clientNum);
}

/* Integer value of key in an info string ("\key\value\..."), 0 when
 * absent. Small local parser: the SDK's Info_ValueForKey is off-limits
 * here (no SDK headers), and only two numeric keys are needed. */
static long wgb_InfoInt(const char *info, const char *key)
{
	size_t klen = strlen(key);
	const char *s = info;
	long v = 0;
	int  neg = 0;

	while (s && *s)
	{
		const char *k, *val;

		if (*s == '\\')
		{
			s++;
		}
		k = s;
		while (*s && *s != '\\')
		{
			s++;
		}
		if (!*s)
		{
			return 0;
		}
		val = ++s;
		while (*s && *s != '\\')
		{
			s++;
		}
		if ((size_t)(val - 1 - k) == klen && !strncmp(k, key, klen))
		{
			if (*val == '-')
			{
				neg = 1;
				val++;
			}
			while (*val >= '0' && *val <= '9' && v < 100000000L)
			{
				v = v * 10 + (*val++ - '0');
			}
			return neg ? -v : v;
		}
	}
	return 0;
}

static void wgb_ClientUserinfoChanged(int clientNum, const char *userinfo)
{
	wgb_frame_t f;

	if (!s_wgb.on || s_wgb.state != WGB_ST_READY || clientNum < 0
	    || clientNum >= WGB_MAX_CLIENTS || !userinfo)
	{
		return;
	}
	/* Network settings only. The userinfo also holds the IP, the name
	 * and the raw cl_guid; none of them is forwarded (D9). */
	WGB_FrameBegin(&f, s_wgb.fbuf, sizeof(s_wgb.fbuf));
	WGB_FrameInt(&f, "slot", clientNum);
	WGB_FrameStr(&f, "sid", wgb_Sid(clientNum, 0));
	WGB_FrameInt(&f, "rate", wgb_InfoInt(userinfo, "rate"));
	WGB_FrameInt(&f, "snaps", wgb_InfoInt(userinfo, "snaps"));
	WGB_FrameInt(&f, "t", s_wgb.host->level_time());
	wgb_Send(&f, WGB_T_CLIENT_USERINFO, -1);
}

static void wgb_ClientDisconnect(int clientNum)
{
	wgb_frame_t f;

	if (!s_wgb.on || clientNum < 0 || clientNum >= WGB_MAX_CLIENTS)
	{
		return;
	}
	if (s_wgb.state == WGB_ST_READY)
	{
		wgb_AimEmit(clientNum, s_wgb.host->level_time(), 1);
		WGB_FrameBegin(&f, s_wgb.fbuf, sizeof(s_wgb.fbuf));
		WGB_FrameInt(&f, "slot", clientNum);
		WGB_FrameStr(&f, "sid", wgb_Sid(clientNum, 0));
		WGB_FrameInt(&f, "t", s_wgb.host->level_time());
		wgb_Send(&f, WGB_T_CLIENT_DISCONNECT, -1);
	}
	/* The slot may be reused: never carry state over. */
	memset(&s_wgb.aim[clientNum], 0, sizeof(s_wgb.aim[clientNum]));
	s_wgb.sid[clientNum][0]   = '\0';
	s_wgb.cmdCount[clientNum] = 0;
	s_wgb.cmdSlot[clientNum]  = 0;
}

static void wgb_ClientCommand(int clientNum, const char *cmd)
{
	/* Not forwarded in protocol 1: client commands are chat and team
	 * traffic, not anti-cheat signals, and would only add volume. */
	(void)clientNum;
	(void)cmd;
}

/* Hot path: installed only while the agent subscribed to aim or cmd. */
static void wgb_Usercmd(const wg_usercmd_t *c)
{
	wgb_aim_t *a;
	int       lead, slot;

	if (s_wgb.state != WGB_ST_READY || !c || c->clientNum < 0 || c->clientNum >= WGB_MAX_CLIENTS)
	{
		return;
	}
	slot = c->clientNum;

	if ((s_wgb.subs & WGB_C_CMD) && (s_wgb.cmdAll || s_wgb.cmdSlot[slot])
	    && ++s_wgb.cmdCount[slot] >= s_wgb.cmdEvery)
	{
		wgb_frame_t f;

		s_wgb.cmdCount[slot] = 0;
		/* Cheap pre-check: skip building a frame that would be dropped. */
		if (s_wgb.qlen + 512 > WGB_QUEUE_CMD_MAX)
		{
			s_wgb.drops[WGB_DROP_CMD]++;
		}
		else
		{
			WGB_FrameBegin(&f, s_wgb.fbuf, sizeof(s_wgb.fbuf));
			WGB_FrameInt(&f, "slot", slot);
			WGB_FrameStr(&f, "sid", wgb_Sid(slot, 0));
			WGB_FrameInt(&f, "t", c->levelTime);
			WGB_FrameInt(&f, "server_time", c->serverTime);
			WGB_FrameInt(&f, "msec", c->msec);
			WGB_FrameInt(&f, "buttons", c->buttons);
			WGB_FrameInt(&f, "wbuttons", c->wbuttons);
			WGB_FrameInt(&f, "weapon", c->weapon);
			WGB_FrameInt(&f, "fwd", c->forwardmove);
			WGB_FrameInt(&f, "right", c->rightmove);
			WGB_FrameInt(&f, "up", c->upmove);
			WGB_FrameFloat(&f, "pitch", c->viewangles[0], 3);
			WGB_FrameFloat(&f, "yaw", c->viewangles[1], 3);
			wgb_Send(&f, WGB_T_CMD, WGB_DROP_CMD);
		}
	}

	if (!(s_wgb.subs & WGB_C_AIM))
	{
		return;
	}
	/* Aim accumulator (same arithmetic as wg_telemetry.c). */
	a    = &s_wgb.aim[slot];
	lead = c->serverTime - c->levelTime;
	if (!a->start)
	{
		a->start   = c->levelTime ? c->levelTime : 1;
		a->msMin   = c->msec;
		a->msMax   = c->msec;
		a->leadMin = lead;
		a->leadMax = lead;
	}
	a->n++;
	if (c->msec < a->msMin)
	{
		a->msMin = c->msec;
	}
	if (c->msec > a->msMax)
	{
		a->msMax = c->msec;
	}
	if (lead < a->leadMin)
	{
		a->leadMin = lead;
	}
	if (lead > a->leadMax)
	{
		a->leadMax = lead;
	}
	if (a->haveLast)
	{
		float dy = wgb_AngleDelta(c->viewangles[1], a->lastYaw);
		float dp = wgb_AngleDelta(c->viewangles[0], a->lastPitch);

		a->yawSum   += dy;
		a->pitchSum += dp;
		if (dy + dp > a->turnMax)
		{
			a->turnMax = dy + dp;
		}
	}
	a->lastYaw   = c->viewangles[1];
	a->lastPitch = c->viewangles[0];
	a->haveLast  = 1;
}

static void wgb_WeaponFire(const wg_fire_t *fi)
{
	wgb_frame_t f;

	if (s_wgb.state != WGB_ST_READY || !fi || fi->clientNum < 0 || fi->clientNum >= WGB_MAX_CLIENTS)
	{
		return;
	}
	WGB_FrameBegin(&f, s_wgb.fbuf, sizeof(s_wgb.fbuf));
	WGB_FrameInt(&f, "slot", fi->clientNum);
	WGB_FrameStr(&f, "sid", wgb_Sid(fi->clientNum, 0));
	WGB_FrameInt(&f, "t", fi->levelTime);
	WGB_FrameInt(&f, "weapon", fi->weapon);
	WGB_FrameFloat(&f, "pitch", fi->viewangles[0], 3);
	WGB_FrameFloat(&f, "yaw", fi->viewangles[1], 3);
	wgb_Send(&f, WGB_T_FIRE, WGB_DROP_FIRE);
}

static void wgb_Damage(const wg_damage_t *d)
{
	wgb_frame_t f;

	/* Player-on-player hits only, as in telemetry: world, self and
	 * object damage say nothing about aim. */
	if (s_wgb.state != WGB_ST_READY || !d || d->attacker < 0 || d->attacker >= WGB_MAX_CLIENTS
	    || d->target < 0 || d->target >= WGB_MAX_CLIENTS || d->attacker == d->target)
	{
		return;
	}
	WGB_FrameBegin(&f, s_wgb.fbuf, sizeof(s_wgb.fbuf));
	WGB_FrameInt(&f, "t", d->levelTime);
	WGB_FrameInt(&f, "attacker", d->attacker);
	WGB_FrameStr(&f, "attacker_sid", wgb_Sid(d->attacker, 0));
	WGB_FrameInt(&f, "target", d->target);
	WGB_FrameStr(&f, "target_sid", wgb_Sid(d->target, 0));
	WGB_FrameInt(&f, "mod", d->mod);
	WGB_FrameInt(&f, "damage", d->damage);
	WGB_FrameInt(&f, "region", d->hitRegion);
	WGB_FrameFloat(&f, "dist", d->distance, 1);
	wgb_Send(&f, WGB_T_DAMAGE, WGB_DROP_DAMAGE);
}

/* A server console / rcon command the mod does not know. wg_* commands
 * are the agent's namespace (DESIGN §6.10.5 "agent-handled wg_*
 * commands"): forwarded when connected; the agent answers with
 * console_reply. Everything else stays "unknown command". */
static int wgb_ConsoleCommand(const char *cmd)
{
	wgb_frame_t f;
	char        line[WGB_MAX_VALUE + 1];

	if (!s_wgb.on || !cmd || (cmd[0] != 'w' && cmd[0] != 'W') || (cmd[1] != 'g' && cmd[1] != 'G')
	    || cmd[2] != '_')
	{
		return 0;
	}
	if (s_wgb.state != WGB_ST_READY)
	{
		if (s_wgb.host->console_print)
		{
			s_wgb.host->console_print("WolfGuard: agent not connected - command not forwarded");
		}
		return 1;
	}
	s_wgb.host->cmd_args(line, sizeof(line));
	WGB_FrameBegin(&f, s_wgb.fbuf, sizeof(s_wgb.fbuf));
	WGB_FrameStr(&f, "line", line);
	WGB_FrameInt(&f, "t", s_wgb.host->level_time());
	wgb_Send(&f, WGB_T_CONSOLE, -1);
	return 1;
}

static void wgb_Frame(int levelTime)
{
	int now, i;

	if (!s_wgb.on)
	{
		return;
	}
	now = wgb_Now();

	switch (s_wgb.state)
	{
	case WGB_ST_IDLE:
		if (now - s_wgb.nextAttempt >= 0)
		{
			wgb_TryConnect();
		}
		break;
	case WGB_ST_HELLO:
	case WGB_ST_AUTH:
		wgb_Receive();
		if ((s_wgb.state == WGB_ST_HELLO || s_wgb.state == WGB_ST_AUTH)
		    && now - s_wgb.stateSince > WGB_HANDSHAKE_MS)
		{
			s_wgb.authFailures++;
			wgb_Disconnect("handshake timed out - peer is not answering like a WolfGuard agent", 1);
		}
		break;
	case WGB_ST_READY:
		wgb_Receive();
		if (s_wgb.state != WGB_ST_READY)
		{
			break;
		}
		if (s_wgb.subs & WGB_C_AIM)
		{
			for (i = 0; i < WGB_MAX_CLIENTS; i++)
			{
				wgb_AimEmit(i, levelTime, 0);
			}
		}
		if (now - s_wgb.lastStats >= WGB_STATS_MS)
		{
			s_wgb.lastStats = now;
			wgb_SendStats();
		}
		break;
	default:
		break;
	}

	/* Drain in every connected state (the handshake replies are queued
	 * too). */
	if (s_wgb.io.open && s_wgb.qlen > 0)
	{
		wgb_Drain(WGB_DRAIN_BUDGET);
	}
}

/* A check finding (host calls this when it writes the check= line). */
static void wgb_Check(int clientNum, const char *check, int value, int limit)
{
	wgb_frame_t f;

	if (!s_wgb.on || s_wgb.state != WGB_ST_READY || !(s_wgb.subs & WGB_C_CHECK) || !check)
	{
		return;
	}
	WGB_FrameBegin(&f, s_wgb.fbuf, sizeof(s_wgb.fbuf));
	WGB_FrameInt(&f, "slot", clientNum);
	WGB_FrameStr(&f, "sid", wgb_Sid(clientNum, 0));
	WGB_FrameStr(&f, "check", check);
	WGB_FrameInt(&f, "value", value);
	WGB_FrameInt(&f, "limit", limit);
	WGB_FrameInt(&f, "t", s_wgb.host->level_time());
	wgb_Send(&f, WGB_T_CHECK, -1);
}

static const char *wgb_StateText(void)
{
	switch (s_wgb.state)
	{
	case WGB_ST_READY:
		return "agent connected";
	case WGB_ST_HELLO:
	case WGB_ST_AUTH:
		return "agent handshake";
	case WGB_ST_IDLE:
		return "agent not connected";
	case WGB_ST_OFF:
	default:
		/* wg_bridge "" — or init() has not run yet: the banner is
		 * printed before WG_Host_Init, so the host itself turns this
		 * into "agent not connected" when wg_bridge is set. */
		return "bridge off";
	}
}

/* wg_status lines (through host->console_print). */
static void wgb_PrintStatus(void)
{
	char line[400];
	void (*pr)(const char *);

	if (!s_wgb.host || !s_wgb.host->console_print)
	{
		return;
	}
	pr = s_wgb.host->console_print;

	if (!s_wgb.on)
	{
		pr("^7  Bridge:       ^9off ^7(wg_bridge \"\") - agent not connected");
		return;
	}
	wgb_Copy(line, sizeof(line), "^7  Bridge:       ");
	wgb_Cat(line, sizeof(line), s_wgb.state == WGB_ST_READY ? "^2" : "^3");
	wgb_Cat(line, sizeof(line), wgb_StateText());
	wgb_Cat(line, sizeof(line), "^7 at ");
	wgb_Cat(line, sizeof(line), s_wgb.path);
	pr(line);

	if (s_wgb.state == WGB_ST_READY)
	{
		wgb_Copy(line, sizeof(line), "^7  Agent:        ");
		wgb_Cat(line, sizeof(line), s_wgb.agentName[0] ? s_wgb.agentName : "unnamed");
		wgb_Cat(line, sizeof(line), ", protocol ");
		wgb_CatLong(line, sizeof(line), s_wgb.proto);
		if (s_wgb.agentStatus[0])
		{
			wgb_Cat(line, sizeof(line), ", status ");
			wgb_Cat(line, sizeof(line), s_wgb.agentStatus);
		}
		if (s_wgb.agentProof[0])
		{
			wgb_Cat(line, sizeof(line), ", proof ");
			wgb_Cat(line, sizeof(line), s_wgb.agentProof);
		}
		pr(line);
	}
	else if (s_wgb.lastProblem[0])
	{
		wgb_Copy(line, sizeof(line), "^7  Last problem: ^3");
		wgb_Cat(line, sizeof(line), s_wgb.lastProblem);
		pr(line);
	}

	wgb_Copy(line, sizeof(line), "^7  Bridge I/O:   ");
	wgb_CatLong(line, sizeof(line), (long)s_wgb.framesSent);
	wgb_Cat(line, sizeof(line), " frames, ");
	wgb_CatLong(line, sizeof(line), (long)s_wgb.bytesSent);
	wgb_Cat(line, sizeof(line), " bytes sent, ");
	wgb_CatLong(line, sizeof(line), (long)s_wgb.qlen);
	wgb_Cat(line, sizeof(line), " queued, connects=");
	wgb_CatLong(line, sizeof(line), (long)s_wgb.connects);
	wgb_Cat(line, sizeof(line), " auth_failures=");
	wgb_CatLong(line, sizeof(line), (long)s_wgb.authFailures);
	wgb_Cat(line, sizeof(line), " overflow_closes=");
	wgb_CatLong(line, sizeof(line), (long)s_wgb.overflowCloses);
	pr(line);

	wgb_Copy(line, sizeof(line), "^7  Drops (hot):  cmd=");
	wgb_CatLong(line, sizeof(line), (long)s_wgb.drops[WGB_DROP_CMD]);
	wgb_Cat(line, sizeof(line), " aim=");
	wgb_CatLong(line, sizeof(line), (long)s_wgb.drops[WGB_DROP_AIM]);
	wgb_Cat(line, sizeof(line), " fire=");
	wgb_CatLong(line, sizeof(line), (long)s_wgb.drops[WGB_DROP_FIRE]);
	wgb_Cat(line, sizeof(line), " damage=");
	wgb_CatLong(line, sizeof(line), (long)s_wgb.drops[WGB_DROP_DAMAGE]);
	pr(line);
}

/* Positional initialiser (C89): order must match wg_interface_t. Not
 * const: the hot-path members are switched by wgb_UpdateHooks. */
static wg_interface_t s_wgb_iface =
{
	WG_API_VERSION,
	sizeof(wg_interface_t),
	"bridge",
	"proto1",
	0,                       /* flags: not WG_PROVIDER_ACTIVE, see wg_interface.h */
	wgb_Init,
	wgb_Shutdown,
	wgb_ClientConnect,
	wgb_ClientBegin,
	wgb_ClientUserinfoChanged,
	wgb_ClientDisconnect,
	wgb_ClientCommand,
	NULL,                    /* usercmd: installed on subscription      */
	NULL,                    /* weapon_fire: installed on subscription  */
	NULL,                    /* damage: installed on subscription       */
	wgb_ConsoleCommand,
	wgb_Frame,
	NULL,                    /* snapshot_filter (phase 3)               */
	wgb_Check,
	wgb_PrintStatus,
	wgb_StateText
};

const wg_interface_t *WG_GetProvider(void)
{
	return &s_wgb_iface;
}

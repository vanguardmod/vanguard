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
 * Enforcement (v0.9.0, PHASE2 MOD-4..7):
 *   - verdicts (act) of every tier are validated here and carried out by
 *     the host (host->act_ex), which formats the player message;
 *   - the deny cache (wg_denycache.c) holds the agent's ban list
 *     (deny_sync) plus the bans carried out on this server, is persisted
 *     to fs_homepath/<fs_game>/wolfguard/denycache and is checked in
 *     client_connect, so a banned GUID is refused at connect — also
 *     while the agent is down or after a server restart without it;
 *   - the serverinfo keys wg_agent / wg_proof follow the agent link
 *     (host->serverinfo_set, the host accepts no other key).
 * Bots are never acted on; a verdict with a stale session id is ignored.
 *
 * C89 (qagame is compiled as C90). Main game thread only.
 */

#include <stddef.h>   /* NULL, size_t, offsetof */
#include <string.h>
#include <time.h>     /* time(): ban end times are Unix seconds (UTC) */

#include "wg_interface.h"
#include "wg_bridge_proto.h"
#include "wg_bridge_io.h"
#include "wg_sha256.h"
#include "wg_messages.h"    /* v0.9.0: ban id / reason checks shared with the host */
#include "wg_denycache.h"   /* v0.9.0: MOD-6 deny cache */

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
#define WGB_REASON_MAX      WG_MSG_REASON_MAX /* public reason, DESIGN §6.10.5 */
/* Deny cache (MOD-6): a changed cache is written at most this often
 * (a burst of delta syncs costs one write), and expired entries are
 * pruned at this interval. Both are real-time based. */
#define WGB_DC_SAVE_MS      2000
#define WGB_DC_PRUNE_MS     60000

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

	/* Agent-reported values (status frame), shown in wg_status and
	 * published as the serverinfo keys wg_agent/wg_proof (MOD-7). */
	char            agentStatus[64];
	char            agentProof[64];
	/* What was last handed to host->serverinfo_set, so the cvars are
	 * only written when a value really changes. */
	char            pubAgent[40];
	char            pubProof[40];
	int             pubDone;

	/* Deny cache (MOD-6, wg_denycache.h). dc is the live table that
	 * client_connect checks; dcStage collects a full sync that spans
	 * several frames and replaces dc only when its last frame arrived,
	 * so a connect in between never sees a half-filled cache. */
	wg_dc_table_t   dc;
	wg_dc_table_t   dcStage;
	int             dcStaging;    /* a multi-frame full sync is running   */
	int             dcDirty;      /* changed since the last save          */
	int             dcLastSave;   /* real_time of the last save attempt   */
	int             dcLastPrune;  /* real_time of the last prune          */
	int             dcLoadState;  /* 0 loaded, 1 no file, -1 corrupt      */
	char            dcPath[WGB_PATH_MAX + 64];
	unsigned long   dcRejects;    /* connects refused this map            */
	unsigned long   dcFull;       /* sync/insert refusals (table full)    */
	char            dcLastErr[96];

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

/* Does the host table contain member m? (Append-only ABI rule.) */
#define WGB_HOST_HAS(h, m) \
	((h)->struct_size >= (int)(offsetof(wg_host_t, m) + sizeof(((wg_host_t *)0)->m)))

/* Reduce an agent-supplied status value to a serverinfo-safe token:
 * [A-Za-z0-9._:+-], at most 32 characters (the host's rule; anything
 * else would be refused there). */
static void wgb_InfoToken(const char *in, char *out, size_t size)
{
	size_t o = 0;

	for (; in && *in && o + 1 < size && o < 32; in++)
	{
		char c = *in;

		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.'
		    || c == '_' || c == ':' || c == '+' || c == '-')
		{
			out[o++] = c;
		}
	}
	out[o] = '\0';
}

/* MOD-7: keep the serverinfo keys in step with the bridge.
 *   wg_agent  "down" while the bridge is configured but no agent is
 *             authenticated (fail-open: the server plays on, only the
 *             persisted deny cache is enforced); when connected, the
 *             agent's own status word (status frame, e.g. "ok"), or
 *             "up" when it sent none.
 *   wg_proof  the agent's address-proof token while connected (the
 *             backend reads it with a getstatus query, design §6.10.2),
 *             otherwise empty = not in serverinfo.
 * With wg_bridge "" nothing is ever written (the bridge stays inert and
 * the keys stay absent). */
static void wgb_Publish(void)
{
	char agent[40], proof[40];

	if (!s_wgb.on || !s_wgb.host || !WGB_HOST_HAS(s_wgb.host, serverinfo_set))
	{
		return;
	}
	if (s_wgb.state == WGB_ST_READY)
	{
		wgb_InfoToken(s_wgb.agentStatus, agent, sizeof(agent));
		if (!agent[0])
		{
			wgb_Copy(agent, sizeof(agent), "up");
		}
		wgb_InfoToken(s_wgb.agentProof, proof, sizeof(proof));
	}
	else
	{
		wgb_Copy(agent, sizeof(agent), "down");
		proof[0] = '\0';
	}
	if (s_wgb.pubDone && !strcmp(agent, s_wgb.pubAgent) && !strcmp(proof, s_wgb.pubProof))
	{
		return;
	}
	s_wgb.host->serverinfo_set("wg_agent", agent);
	s_wgb.host->serverinfo_set("wg_proof", proof);
	wgb_Copy(s_wgb.pubAgent, sizeof(s_wgb.pubAgent), agent);
	wgb_Copy(s_wgb.pubProof, sizeof(s_wgb.pubProof), proof);
	s_wgb.pubDone = 1;
}

static void wgb_SetState(wgb_state_t st)
{
	s_wgb.state      = st;
	s_wgb.stateSince = wgb_Now();
	wgb_UpdateHooks();
	wgb_Publish();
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
	/* A multi-frame full deny sync that did not finish is discarded;
	 * the live cache stays as it was (the agent re-syncs after the
	 * reconnect). */
	s_wgb.dcStaging = 0;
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
	/* The hash itself lives in wg_sha256.c (WG_GuidSha256Hex) so that
	 * /vg_link (g_vg_link_core.c) publishes byte-for-byte the same
	 * guid_sha256 the website already knows from WolfGuard. */
	if (WG_GuidSha256Hex(ci->guid, out) != 0)
	{
		wgb_Copy(out, 65, "-");
	}
}

/* Binary SHA-256 of the slot's cl_guid, the deny-cache key. Returns 0,
 * or -1 when the client has no GUID (bots, broken clients): such a
 * client can neither be found in nor added to the cache. */
static int wgb_GuidHashBin(const wg_client_info_t *ci, unsigned char out[32])
{
	size_t n = strlen(ci->guid);

	if (n == 0)
	{
		return -1;
	}
	WG_Sha256(ci->guid, n, out);
	return 0;
}

/* ------------------------------------------------------------------ */
/* Deny cache (MOD-6)                                                 */
/* ------------------------------------------------------------------ */

/* Wall clock in Unix seconds (UTC). Ban end times are absolute (the
 * agent sends them as Unix seconds, the file stores them), unlike the
 * engine's millisecond clocks, which restart with the process. */
static unsigned long wgb_UnixNow(void)
{
	time_t t = time(NULL);

	return t > 0 ? (unsigned long)t : 0UL;
}

/* fs_homepath/<fs_game>/wolfguard/denycache — the mod's own directory
 * in the server's home path, next to its logs and configs; one cache per
 * game directory, so two servers sharing a homepath with different mods
 * never mix. '/' works as separator on Windows too. */
static void wgb_DcSetPath(void)
{
	char home[WGB_PATH_MAX], game[64];

	s_wgb.host->cvar_get("fs_homepath", home, sizeof(home));
	s_wgb.host->cvar_get("fs_game", game, sizeof(game));
	wgb_Copy(s_wgb.dcPath, sizeof(s_wgb.dcPath), home[0] ? home : ".");
	wgb_Cat(s_wgb.dcPath, sizeof(s_wgb.dcPath), "/");
	/* Empty fs_game = the base game directory (cannot happen for a mod
	 * loaded as fs_game vanguard, but keeps the path well-formed). */
	wgb_Cat(s_wgb.dcPath, sizeof(s_wgb.dcPath), game[0] ? game : "etmain");
	wgb_Cat(s_wgb.dcPath, sizeof(s_wgb.dcPath), "/wolfguard/denycache");
}

/* Map start: load the persisted cache. qagame is reloaded on every map
 * change, so this is also how the cache survives a map change, and it
 * is why a ban keeps working after a server restart without the agent
 * (PHASE2 MOD-6 acceptance). Missing file = empty cache, silently;
 * corrupt file = empty cache plus ONE warning (the agent's next full
 * sync rebuilds it; the file is overwritten at the next save). */
static void wgb_DcLoad(void)
{
	char err[96], msg[WGB_PATH_MAX + 200];
	int  rc;

	wgb_DcSetPath();
	rc                = WG_Dc_Load(&s_wgb.dc, s_wgb.dcPath, wgb_UnixNow(), err, sizeof(err));
	s_wgb.dcLoadState = rc;
	if (rc < 0)
	{
		wgb_Copy(msg, sizeof(msg), "deny cache ");
		wgb_Cat(msg, sizeof(msg), s_wgb.dcPath);
		wgb_Cat(msg, sizeof(msg), " ignored: ");
		wgb_Cat(msg, sizeof(msg), err);
		wgb_Log(WG_LOG_WARN, msg);
	}
	else if (rc == 0)
	{
		wgb_Copy(msg, sizeof(msg), "deny cache: ");
		wgb_CatLong(msg, sizeof(msg), s_wgb.dc.n);
		wgb_Cat(msg, sizeof(msg), " active entries loaded");
		wgb_Log(WG_LOG_INFO, msg);
	}
	s_wgb.dcLastPrune = wgb_Now();
}

/* Write the cache if it changed. Rate-limited by WGB_DC_SAVE_MS unless
 * force (shutdown). A failure is logged once per distinct error and
 * retried at the next interval; the in-memory cache keeps working. */
static void wgb_DcSave(int force)
{
	char err[96], msg[WGB_PATH_MAX + 200];

	if (!s_wgb.dcDirty || !s_wgb.dcPath[0])
	{
		return;
	}
	if (!force && wgb_Now() - s_wgb.dcLastSave < WGB_DC_SAVE_MS)
	{
		return;
	}
	s_wgb.dcLastSave = wgb_Now();
	if (WG_Dc_Save(&s_wgb.dc, s_wgb.dcPath, wgb_UnixNow(), err, sizeof(err)) != 0)
	{
		if (strcmp(err, s_wgb.dcLastErr) != 0)
		{
			wgb_Copy(s_wgb.dcLastErr, sizeof(s_wgb.dcLastErr), err);
			wgb_Copy(msg, sizeof(msg), "deny cache: cannot save ");
			wgb_Cat(msg, sizeof(msg), s_wgb.dcPath);
			wgb_Cat(msg, sizeof(msg), ": ");
			wgb_Cat(msg, sizeof(msg), err);
			wgb_Log(WG_LOG_WARN, msg);
		}
		return;
	}
	s_wgb.dcLastErr[0] = '\0';
	s_wgb.dcDirty      = 0;
	s_wgb.dcLoadState  = 0;
}

/* Insert into a table, counting and reporting a full table once per
 * map (silently forgetting a ban would be worse than refusing it with a
 * visible warning; the agent keeps its own list either way). */
static int wgb_DcPut(wg_dc_table_t *t, const wg_dc_entry_t *e)
{
	if (WG_Dc_Put(t, e) == 0)
	{
		return 0;
	}
	if (s_wgb.dcFull++ == 0)
	{
		char msg[96];

		wgb_Copy(msg, sizeof(msg), "deny cache full (");
		wgb_CatLong(msg, sizeof(msg), WG_DC_MAX);
		wgb_Cat(msg, sizeof(msg), " entries) - further entries refused");
		wgb_Log(WG_LOG_WARN, msg);
	}
	return -1;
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

/* Ban id and public reason checks: shared with the host and the deny
 * cache (wg_messages.c), so all three agree on what is valid. The host
 * checks again; the bridge checks first so the agent gets a precise
 * act_result ("invalid") instead of a generic "refused by the host". */
#define wgb_ValidBanId(s)                WG_Msg_ValidBanId(s)
#define wgb_SanitiseReason(in, out, sz)  WG_Msg_SanitiseReason((in), (out), (sz))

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

/* Strict unsigned decimal for "until" (Unix seconds): digits only, at
 * most WG_MSG_TIME_MAX. WGB_ParseInt works on long, which is 32 bits on
 * Windows and would end in 2038. Returns 0 on success. */
static int wgb_ParseUnix(const char *v, unsigned long *out)
{
	unsigned long t = 0;

	if (!*v || strlen(v) > 10)
	{
		return -1;
	}
	for (; *v; v++)
	{
		if (*v < '0' || *v > '9' || t > (WG_MSG_TIME_MAX - (unsigned long)(*v - '0')) / 10UL)
		{
			return -1;
		}
		t = t * 10UL + (unsigned long)(*v - '0');
	}
	*out = t;
	return 0;
}

/* An act (verdict) from the agent: validate everything, then hand it to
 * the host, which formats and executes it (since v0.9.0 all five tiers:
 * KICK and above drop the player with the message of wg_messages.c).
 * The outcome always goes back as act_result, so the agent never
 * assumes a verdict took effect when it did not.
 *
 * Fields beyond protocol-1 v0.9.0-bridge: until (ban end, Unix s),
 * announce (0/1: chat line override; absent = server default), source
 * (local/backend/banlist/...: shown as "agent:<source>" in the log and
 * wg_players). All optional, unknown values rejected, not guessed. */
static void wgb_OnAct(const unsigned char *p, size_t n)
{
	char             id[40], slotS[16], sid[24], tierS[24], banId[24], reasonIn[256];
	char             untilS[24], annS[8], srcIn[24], src[40];
	char             reason[WGB_REASON_MAX + 1];
	wg_client_info_t ci;
	wg_dc_entry_t    de;
	unsigned char    gh[32];
	int              haveGuid;
	long             slot = -1, ann = -1;
	unsigned long    until = 0, now = wgb_UnixNow();
	int              tier, flags = 0, rc;
	size_t           i;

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
	/* End time: required and in the future for TEMP_BAN, optional for
	 * GLOBAL_BAN (0 / absent = no end). The host re-checks. */
	if (WGB_KvGet(p, n, "until", untilS, sizeof(untilS)) >= 0 && untilS[0]
	    && wgb_ParseUnix(untilS, &until) != 0)
	{
		wgb_SendActResult(id, (int)slot, sid, tier, "invalid", "until is not a Unix time");
		return;
	}
	if (tier == WG_TIER_TEMP_BAN && until <= now)
	{
		wgb_SendActResult(id, (int)slot, sid, tier, "invalid", "TEMP_BAN needs until in the future");
		return;
	}
	if (tier == WG_TIER_GLOBAL_BAN && until != 0 && until <= now)
	{
		wgb_SendActResult(id, (int)slot, sid, tier, "invalid", "until lies in the past");
		return;
	}
	if (WGB_KvGet(p, n, "announce", annS, sizeof(annS)) >= 0
	    && WGB_ParseInt(annS, 0, 1, &ann) != 0)
	{
		wgb_SendActResult(id, (int)slot, sid, tier, "invalid", "announce must be 0 or 1");
		return;
	}
	flags = (ann == 1) ? WG_ACT_F_ANNOUNCE : (ann == 0) ? WG_ACT_F_NO_ANNOUNCE : 0;
	/* source: a short lower-case token; prefixed with "agent:" so the
	 * views can never show an agent verdict as the mod's own. */
	wgb_Copy(src, sizeof(src), "agent");
	if (WGB_KvGet(p, n, "source", srcIn, sizeof(srcIn)) >= 0 && srcIn[0])
	{
		for (i = 0; srcIn[i]; i++)
		{
			if (!((srcIn[i] >= 'a' && srcIn[i] <= 'z') || srcIn[i] == '_'))
			{
				break;
			}
		}
		if (srcIn[i] || i > 16)
		{
			wgb_SendActResult(id, (int)slot, sid, tier, "invalid", "source must be a-z/_");
			return;
		}
		wgb_Cat(src, sizeof(src), ":");
		wgb_Cat(src, sizeof(src), srcIn);
	}
	if (WGB_KvGet(p, n, "reason", reasonIn, sizeof(reasonIn)) < 0)
	{
		reasonIn[0] = '\0';
	}
	wgb_SanitiseReason(reasonIn, reason, sizeof(reason));

	/* The GUID hash must be taken BEFORE the act: KICK and above drop
	 * the player synchronously, after which the slot is empty. */
	haveGuid = (wgb_GuidHashBin(&ci, gh) == 0);

	if (WGB_HOST_HAS(s_wgb.host, act_ex))
	{
		rc = s_wgb.host->act_ex((int)slot, (wg_ban_tier_t)tier, banId[0] ? banId : NULL, reason,
		                        until, flags, src);
	}
	else
	{
		/* Pre-v0.9.0 host (mismatched build): only the plain service. */
		rc = s_wgb.host->act((int)slot, (wg_ban_tier_t)tier, banId[0] ? banId : NULL, reason);
	}
	if (rc != 0)
	{
		wgb_SendActResult(id, (int)slot, sid, tier, "refused", "refused by the host");
		return;
	}

	/* A ban that was carried out also goes into the deny cache (design
	 * §6.10.5: "drop + deny-cache entry"), so the player is refused at
	 * every connect until it ends — with or without the agent. */
	if (tier == WG_TIER_TEMP_BAN || tier == WG_TIER_GLOBAL_BAN)
	{
		if (!haveGuid)
		{
			wgb_SendActResult(id, (int)slot, sid, tier, "done", "no cl_guid: not added to the deny cache");
			return;
		}
		memset(&de, 0, sizeof(de));
		memcpy(de.hash, gh, sizeof(de.hash));
		wgb_Copy(de.banId, sizeof(de.banId), banId);
		de.tier  = tier;
		de.until = until;
		wgb_Copy(de.reason, sizeof(de.reason), reason);
		if (wgb_DcPut(&s_wgb.dc, &de) != 0)
		{
			wgb_SendActResult(id, (int)slot, sid, tier, "done", "deny cache full: not cached");
			return;
		}
		if (s_wgb.dcStaging)
		{
			/* Keep a running multi-frame full sync consistent too. */
			wgb_DcPut(&s_wgb.dcStage, &de);
		}
		s_wgb.dcDirty = 1;
		wgb_SendActResult(id, (int)slot, sid, tier, "done", "deny cache entry added");
		return;
	}
	wgb_SendActResult(id, (int)slot, sid, tier, "done", "");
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
	/* MOD-7: the same values become the serverinfo keys. */
	wgb_Publish();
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

/* deny_sync (MOD-6): the agent's ban list for this server.
 *
 *   mode=full   the entries are the complete list and replace the cache.
 *               A list too big for one 64 KiB frame (~400 entries per
 *               frame) is sent as several full frames with last=0 and a
 *               final one with last=1 (default 1): they are collected in
 *               a staging table and swapped in at once, so a connect in
 *               between is checked against the complete old list, never
 *               a half-filled new one. The agent must include the bans
 *               it issued itself (they are part of "its" list).
 *   mode=delta  entry= adds or replaces, remove=<guid_sha256> deletes.
 *
 * entry = <guid_sha256>,<ban_id|->,<TEMP_BAN|GLOBAL_BAN>,<until>,<reason>
 * (wg_denycache.h). Malformed entries are skipped and counted; the
 * outcome goes back as deny_ack and into one log line per sync. */
static void wgb_OnDenySync(const unsigned char *p, size_t n)
{
	char          v[WGB_MAX_VALUE + 1], mode[16], lastS[8], msg[200];
	size_t        pos;
	long          last = 1;
	unsigned long added = 0, removed = 0, invalid = 0;
	unsigned char h[32];
	wg_dc_entry_t e;
	wg_dc_table_t *dst;
	wgb_frame_t   f;

	if (WGB_KvGet(p, n, "mode", mode, sizeof(mode)) < 0
	    || (strcmp(mode, "full") != 0 && strcmp(mode, "delta") != 0))
	{
		wgb_Log(WG_LOG_WARN, "deny_sync without mode=full|delta ignored");
		return;
	}
	if (WGB_KvGet(p, n, "last", lastS, sizeof(lastS)) >= 0 && WGB_ParseInt(lastS, 0, 1, &last) != 0)
	{
		last = 1;
	}

	if (!strcmp(mode, "full"))
	{
		/* First frame of a full sync: start a fresh staging table. */
		if (!s_wgb.dcStaging)
		{
			WG_Dc_Clear(&s_wgb.dcStage);
			s_wgb.dcStaging = 1;
		}
		dst = &s_wgb.dcStage;
	}
	else
	{
		dst = &s_wgb.dc;
		pos = 0;
		while (WGB_KvNext(p, n, &pos, "remove", v, sizeof(v)) >= 0)
		{
			if (WG_HexDecode(v, strlen(v), h, sizeof(h)) != 0)
			{
				invalid++;
				continue;
			}
			removed += (unsigned long)WG_Dc_Remove(&s_wgb.dc, h);
			if (s_wgb.dcStaging)
			{
				WG_Dc_Remove(&s_wgb.dcStage, h);
			}
		}
	}

	pos = 0;
	while (WGB_KvNext(p, n, &pos, "entry", v, sizeof(v)) >= 0)
	{
		if (WG_Dc_ParseEntry(v, &e) != 0)
		{
			invalid++;
			continue;
		}
		if (wgb_DcPut(dst, &e) == 0)
		{
			added++;
			/* A delta during a running full sync must survive the swap. */
			if (dst == &s_wgb.dc && s_wgb.dcStaging)
			{
				wgb_DcPut(&s_wgb.dcStage, &e);
			}
		}
	}

	if (!strcmp(mode, "full") && last)
	{
		/* Complete: the staged list becomes the cache in one step. */
		memcpy(&s_wgb.dc, &s_wgb.dcStage, sizeof(s_wgb.dc));
		s_wgb.dcStaging = 0;
	}
	if (dst == &s_wgb.dc || (!strcmp(mode, "full") && last))
	{
		WG_Dc_Prune(&s_wgb.dc, wgb_UnixNow());
		s_wgb.dcDirty = 1;
	}

	/* One line per sync frame: deny syncs are rare (agent start, list
	 * changes), and an admin wants to see that the list arrived. */
	wgb_Copy(msg, sizeof(msg), "deny_sync ");
	wgb_Cat(msg, sizeof(msg), mode);
	if (!strcmp(mode, "full") && !last)
	{
		wgb_Cat(msg, sizeof(msg), " (part)");
	}
	wgb_Cat(msg, sizeof(msg), ": +");
	wgb_CatLong(msg, sizeof(msg), (long)added);
	wgb_Cat(msg, sizeof(msg), " -");
	wgb_CatLong(msg, sizeof(msg), (long)removed);
	wgb_Cat(msg, sizeof(msg), " invalid=");
	wgb_CatLong(msg, sizeof(msg), (long)invalid);
	wgb_Cat(msg, sizeof(msg), ", cache now ");
	wgb_CatLong(msg, sizeof(msg), s_wgb.dc.n);
	wgb_Cat(msg, sizeof(msg), " entries");
	wgb_Log(invalid ? WG_LOG_WARN : WG_LOG_INFO, msg);

	/* deny_ack: the agent learns what the mod actually holds now. */
	WGB_FrameBegin(&f, s_wgb.fbuf, sizeof(s_wgb.fbuf));
	WGB_FrameStr(&f, "mode", mode);
	WGB_FrameInt(&f, "last", last);
	WGB_FrameInt(&f, "added", (long)added);
	WGB_FrameInt(&f, "removed", (long)removed);
	WGB_FrameInt(&f, "invalid", (long)invalid);
	WGB_FrameInt(&f, "entries", s_wgb.dc.n);
	WGB_FrameInt(&f, "staged", s_wgb.dcStaging ? s_wgb.dcStage.n : 0);
	wgb_Send(&f, WGB_T_DENY_ACK, -1);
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
	/* MOD-6: the persisted deny cache applies from the first connect of
	 * the map on, agent or not (fail-open for gameplay, but a known ban
	 * stays enforced until it expires). Only with a configured bridge:
	 * wg_bridge "" means "WolfGuard bridge off", completely inert. */
	wgb_DcLoad();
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
	/* Persist a changed deny cache now: the next map's module loads it
	 * from disk a moment later, and a server quit must not lose bans. */
	if (s_wgb.on)
	{
		wgb_DcSave(1);
	}
	WGB_IO_Close(&s_wgb.io);
	memset(s_wgb.key, 0, sizeof(s_wgb.key));
	s_wgb.state = WGB_ST_OFF;
	s_wgb.on    = 0;
	wgb_UpdateHooks();
	s_wgb.host = NULL;
}

/* MOD-5: refuse a client whose GUID hash is in the deny cache. Runs
 * synchronously inside client_connect (one SHA-256, one table scan), so
 * the banned player sees the ban message on the connect screen instead
 * of after loading the map. Bots are never checked (never acted on).
 * Also applies to the automatic reconnect of a map change: a player
 * banned through a deny_sync while playing is refused at the next map.
 * Returns 1 when the client must be refused. */
static int wgb_DenyCheck(int clientNum, int isBot)
{
	wg_client_info_t    ci;
	const wg_dc_entry_t *e;
	unsigned char       h[32];
	char                hex[65];
	wgb_frame_t         f;

	if (isBot || s_wgb.dc.n == 0 || s_wgb.host->client_info(clientNum, &ci) != 0 || ci.isBot
	    || wgb_GuidHashBin(&ci, h) != 0)
	{
		return 0;
	}
	e = WG_Dc_Find(&s_wgb.dc, h, wgb_UnixNow());
	if (!e)
	{
		return 0;
	}
	s_wgb.dcRejects++;

	/* Tell the agent (if connected): the player never gets a session,
	 * so this is the only trace it sees of the attempt. */
	if (s_wgb.state == WGB_ST_READY)
	{
		WG_HexEncode(h, sizeof(h), hex);
		WGB_FrameBegin(&f, s_wgb.fbuf, sizeof(s_wgb.fbuf));
		WGB_FrameInt(&f, "slot", clientNum);
		WGB_FrameStr(&f, "guid_sha256", hex);
		WGB_FrameStr(&f, "ban_id", e->banId[0] ? e->banId : "-");
		WGB_FrameInt(&f, "tier", e->tier);
		WGB_FrameInt(&f, "t", s_wgb.host->level_time());
		wgb_Send(&f, WGB_T_CLIENT_REJECTED, -1);
	}

	/* The host formats the message (same templates as a live ban) and,
	 * because this runs inside client_connect, keeps it as the
	 * rejection text instead of dropping anyone. A host without act_ex
	 * still refuses the client, with its generic text. */
	if (WGB_HOST_HAS(s_wgb.host, act_ex))
	{
		s_wgb.host->act_ex(clientNum, (wg_ban_tier_t)e->tier, e->banId[0] ? e->banId : NULL,
		                   e->reason, e->until, WG_ACT_F_NO_ANNOUNCE, "denycache");
	}
	return 1;
}

static int wgb_ClientConnect(int clientNum, const char *userinfo, int firstTime, int isBot)
{
	(void)userinfo;
	if (!s_wgb.on || clientNum < 0 || clientNum >= WGB_MAX_CLIENTS)
	{
		return 0;
	}
	if (wgb_DenyCheck(clientNum, isBot))
	{
		/* No session, no client_connect event: the client never joins.
		 * Forget whatever was cached for the slot. */
		s_wgb.sid[clientNum][0] = '\0';
		return 1;
	}
	/* Fresh state for the slot (a new player may have taken it). */
	memset(&s_wgb.aim[clientNum], 0, sizeof(s_wgb.aim[clientNum]));
	s_wgb.cmdCount[clientNum] = 0;
	wgb_Sid(clientNum, 1);
	if (s_wgb.state == WGB_ST_READY)
	{
		wgb_SendConnect(clientNum, firstTime, isBot, 0);
	}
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

/* Server command wg_denycache (MOD-6), handled by the bridge itself so
 * it also works while the agent is down — which is exactly when an admin
 * may need it (e.g. a wrong ban must be lifted and the agent cannot
 * sync):
 *   wg_denycache                      list the entries (at most 64)
 *   wg_denycache remove <WG-id|hash>  delete by ban id, or by GUID hash
 *                                     (full 64 hex or a prefix of >= 8)
 * The list shows only the first 16 hex digits of the hash (the raw GUID
 * is never known to the mod's cache). A removal is local: the agent's
 * next full sync brings back what its list still contains — a global
 * ban is lifted on the website, not here (design: rcon stays local). */
static void wgb_DenyCacheCmd(const char *line)
{
	void        (*pr)(const char *) = s_wgb.host->console_print;
	char        out[300], hex[65], when[20], arg[80];
	const char  *a;
	int         i, removed = 0;
	size_t      alen;

	if (!pr)
	{
		return;
	}
	/* argv[1] / argv[2] from the dispatched command line. */
	a = strchr(line, ' ');
	while (a && *a == ' ')
	{
		a++;
	}
	if (!a || !*a)
	{
		wgb_Copy(out, sizeof(out), "deny cache: ");
		wgb_CatLong(out, sizeof(out), s_wgb.dc.n);
		wgb_Cat(out, sizeof(out), " entries (");
		wgb_Cat(out, sizeof(out), s_wgb.dcPath);
		wgb_Cat(out, sizeof(out), ")");
		pr(out);
		for (i = 0; i < s_wgb.dc.n && i < 64; i++)
		{
			const wg_dc_entry_t *e = &s_wgb.dc.e[i];

			WG_HexEncode(e->hash, sizeof(e->hash), hex);
			hex[16] = '\0';
			/* Rounded up like the player message and the enforcement
			 * log line (WG_Msg_FormatUtcCeil): before the rc1 fix
			 * this printed the raw end rounded DOWN, so the list said
			 * 00:18 for a ban the player was told ends at 00:19.
			 * Minute precision instead of seconds keeps the column
			 * width and lets an admin quote exactly what the player
			 * saw. */
			WG_Msg_FormatUtcCeil(e->until, when, sizeof(when));
			wgb_Copy(out, sizeof(out), "  ");
			wgb_Cat(out, sizeof(out), hex);
			wgb_Cat(out, sizeof(out), e->tier == WG_TIER_GLOBAL_BAN ? " GLOBAL_BAN " : " TEMP_BAN   ");
			wgb_Cat(out, sizeof(out), e->banId[0] ? e->banId : "(pending)   ");
			wgb_Cat(out, sizeof(out), " until ");
			wgb_Cat(out, sizeof(out), e->until ? when : "-");
			wgb_Cat(out, sizeof(out), " \"");
			wgb_Cat(out, sizeof(out), e->reason);
			wgb_Cat(out, sizeof(out), "\"");
			pr(out);
		}
		if (s_wgb.dc.n > 64)
		{
			pr("  ... (list cut at 64 entries)");
		}
		return;
	}
	if (strncmp(a, "remove ", 7) != 0)
	{
		pr("usage: wg_denycache [remove <WG-XXXX-XXXX | guid_sha256 or a prefix of >= 8 hex>]");
		return;
	}
	a += 7;
	while (*a == ' ')
	{
		a++;
	}
	wgb_Copy(arg, sizeof(arg), a);
	alen = strlen(arg);
	while (alen > 0 && arg[alen - 1] == ' ')
	{
		arg[--alen] = '\0';
	}
	if (wgb_ValidBanId(arg))
	{
		removed = WG_Dc_RemoveBanId(&s_wgb.dc, arg);
	}
	else if (alen >= 8 && alen <= 64)
	{
		for (i = s_wgb.dc.n - 1; i >= 0; i--)
		{
			size_t k;

			WG_HexEncode(s_wgb.dc.e[i].hash, 32, hex);
			for (k = 0; k < alen; k++)
			{
				char c = arg[k];

				if (c >= 'A' && c <= 'F')
				{
					c = (char)(c - 'A' + 'a');
				}
				if (c != hex[k])
				{
					break;
				}
			}
			if (k == alen)
			{
				removed += WG_Dc_Remove(&s_wgb.dc, s_wgb.dc.e[i].hash);
			}
		}
	}
	else
	{
		pr("wg_denycache: give a ban id WG-XXXX-XXXX or at least 8 hex digits of the GUID hash");
		return;
	}
	if (removed)
	{
		s_wgb.dcDirty = 1;
		wgb_DcSave(1);
	}
	/* Logged (games.log), not only printed: lifting a ban by hand is an
	 * admin action that must be traceable. */
	wgb_Copy(out, sizeof(out), "deny cache: ");
	wgb_CatLong(out, sizeof(out), removed);
	wgb_Cat(out, sizeof(out), " entries removed by console command (");
	wgb_Cat(out, sizeof(out), arg);
	wgb_Cat(out, sizeof(out), "), ");
	wgb_CatLong(out, sizeof(out), s_wgb.dc.n);
	wgb_Cat(out, sizeof(out), " left");
	wgb_Log(WG_LOG_INFO, out);
	pr(out);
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
	/* The bridge's own command (MOD-6) is never forwarded. */
	if (!strcmp(cmd + 3, "denycache"))
	{
		s_wgb.host->cmd_args(line, sizeof(line));
		wgb_DenyCacheCmd(line);
		return 1;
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

	/* Deny cache upkeep, independent of the agent link: drop expired
	 * entries once a minute, write a changed cache at most every 2 s. */
	if (now - s_wgb.dcLastPrune >= WGB_DC_PRUNE_MS)
	{
		s_wgb.dcLastPrune = now;
		if (WG_Dc_Prune(&s_wgb.dc, wgb_UnixNow()) > 0)
		{
			s_wgb.dcDirty = 1;
		}
	}
	wgb_DcSave(0);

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

	/* MOD-6 deny cache: size, file state, refusals this map. */
	wgb_Copy(line, sizeof(line), "^7  Deny cache:   ");
	wgb_CatLong(line, sizeof(line), s_wgb.dc.n);
	wgb_Cat(line, sizeof(line), " entries, ");
	wgb_CatLong(line, sizeof(line), (long)s_wgb.dcRejects);
	wgb_Cat(line, sizeof(line), " connects refused this map, file ");
	wgb_Cat(line, sizeof(line), s_wgb.dcLoadState < 0 ? "^3corrupt (ignored)^7" : s_wgb.dcDirty ? "pending write"
	        : s_wgb.dcLoadState == 1 ? "none yet" : "ok");
	if (s_wgb.dcLastErr[0])
	{
		wgb_Cat(line, sizeof(line), " ^3(");
		wgb_Cat(line, sizeof(line), s_wgb.dcLastErr);
		wgb_Cat(line, sizeof(line), ")^7");
	}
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
	0,                       /* flags: not WG_PROVIDER_ACTIVE (that variant claims a
	                          * verified backend link), see wg_interface.h */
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

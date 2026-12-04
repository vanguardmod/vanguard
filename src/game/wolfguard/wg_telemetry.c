/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_telemetry.c — WolfGuard telemetry collector (DESIGN.md P1.3).
 *
 * Data path, and why it is split in two:
 *
 *   hook (usercmd / fire / hit)  -> fixed-size record into a ring buffer
 *   WG_Tel_Frame (once a second) -> ring formatted as JSON Lines -> file
 *
 * The hooks run in hot paths (usercmd: up to ~125 per player per
 * second), so they only copy a few numbers. Formatting and file I/O
 * happen once per second in the frame, batched through a write buffer
 * into trap_FS_Write. DESIGN.md asked for writing "at round end"; the
 * collector flushes every second instead so memory stays bounded at any
 * level of activity and a crash loses at most one second of data. The
 * round end is still marked in the file (type "round_end").
 *
 * Rare events with strings (begin, userinfo, disconnect) are written
 * directly, after flushing the ring first so lines stay in time order.
 *
 * Levels (cvar wg_telemetry):
 *   0  off (default): nothing recorded, no file.
 *   1  events: sessions, shots, hits, plus one "aim" summary line per
 *      player per second (aggregated view movement and command timing).
 *   2  like 1, plus one "cmd" line per usercmd (raw input, large files:
 *      roughly 10 KB/s per player).
 *
 * The format is specified in docs/WG_TELEMETRY.md.
 */

#include "../g_local.h"
#include "version_generated.h"    /* ETL_BUILD_VERSION */
#include "wg_host.h"              /* WG_Host_TraceVisible */
#include "wg_telemetry.h"

/* File format version written into the header line. Bump when a field
 * changes meaning or is removed; adding fields does not need a bump. */
#define WG_TEL_FORMAT 1

/* Ring capacity in records. 8192 records x 48 bytes = 384 KiB. At level
 * 2 with 64 players at 125 cmds/s that is ~1 s of input, which is the
 * flush interval; when the ring is a quarter full it is flushed early
 * in the next frame. If it ever overflows, new records are dropped and
 * counted (footer "dropped"), never written out of order. */
#define WG_TEL_RING        8192
#define WG_TEL_FLUSH_FILL  (WG_TEL_RING / 4)
#define WG_TEL_FLUSH_MS    1000

/* Output batching: lines are collected here and written with one
 * trap_FS_Write per ~16 KiB instead of one per line. */
#define WG_TEL_WBUF        16384
/* Longest line: a begin/present line with a fully escaped 35-byte name
 * and 32-byte GUID (6 output bytes per input byte) is ~510 bytes. */
#define WG_TEL_LINE        1024

/* Aim summaries are emitted per player once this many ms of level time
 * have passed since the last one (and the player sent commands). */
#define WG_TEL_AIM_MS      1000

typedef enum
{
	WG_REC_CMD = 0,
	WG_REC_FIRE,
	WG_REC_HIT,
	WG_REC_AIM
} wg_tel_rec_type_t;

/* One ring entry. Deliberately generic (a few ints and floats) instead
 * of a union, so it stays C89-simple; the meaning of each slot per type
 * is documented at the writer (wg_TelFormat). */
typedef struct
{
	int   type;                /* wg_tel_rec_type_t */
	int   t;                   /* level.time */
	int   c;                   /* client (attacker for hits) */
	int   i[6];
	float f[3];
} wg_tel_rec_t;

/* Per-player accumulator for the once-a-second "aim" summary. */
typedef struct
{
	int   start;               /* level.time of the first cmd in the window, 0 = empty */
	int   n;                   /* commands */
	int   msMin, msMax;        /* per-command msec */
	int   leadMin, leadMax;    /* serverTime - level.time */
	float yawSum, pitchSum;    /* sum of |delta| in degrees */
	float turnMax;             /* largest per-command |dyaw| + |dpitch| */
	float lastYaw, lastPitch;  /* previous view angles */
	int   haveLast;            /* lastYaw/lastPitch valid */
} wg_tel_aim_t;

typedef struct
{
	vmCvar_t     cvar;         /* wg_telemetry */
	int          level;        /* latched value of cvar.integer, 0..2 */
	int          nextCvarCheck;/* level.time of the next cvar re-read */
	int          lastFlush;    /* level.time of the last ring flush */

	fileHandle_t file;         /* 0 = closed */
	char         path[MAX_QPATH];
	int          written;      /* lines written to the current file */
	int          dropped;      /* records lost to a full ring */
	int          failed;       /* opening the file failed this map: stop trying */

	wg_tel_rec_t ring[WG_TEL_RING];
	int          head;         /* next record to write out */
	int          count;        /* records waiting */

	char         wbuf[WG_TEL_WBUF];
	int          wlen;

	wg_tel_aim_t aim[MAX_CLIENTS];
} wg_tel_state_t;

static wg_tel_state_t s_wg_tel;

/* ------------------------------------------------------------------ */
/* Output helpers                                                     */
/* ------------------------------------------------------------------ */

static void wg_TelWriteOut(void)
{
	if (s_wg_tel.wlen > 0 && s_wg_tel.file)
	{
		trap_FS_Write(s_wg_tel.wbuf, s_wg_tel.wlen, s_wg_tel.file);
	}
	s_wg_tel.wlen = 0;
}

/* Append one finished line (without newline) to the write buffer. */
static void wg_TelEmit(const char *line)
{
	int len = (int)strlen(line);

	if (!s_wg_tel.file)
	{
		return;
	}
	if (s_wg_tel.wlen + len + 1 > WG_TEL_WBUF)
	{
		wg_TelWriteOut();
	}
	Com_Memcpy(s_wg_tel.wbuf + s_wg_tel.wlen, line, len);
	s_wg_tel.wlen                += len;
	s_wg_tel.wbuf[s_wg_tel.wlen++] = '\n';
	s_wg_tel.written++;
}

/*
 * Copy src into dst as the body of a JSON string. ET names are byte
 * strings with colour codes and possibly non-ASCII bytes in no defined
 * encoding; to keep every line valid JSON (and valid UTF-8), quotes,
 * backslashes, control characters and every byte >= 0x80 are written
 * as escapes. Bytes >= 0x80 become \u00XX, i.e. they are read back as
 * Latin-1 characters — lossless for the original byte value.
 */
static void wg_TelEscape(const char *src, char *dst, int dstSize)
{
	int                 o = 0;
	const unsigned char *s;

	if (dstSize <= 0)
	{
		return;
	}
	for (s = (const unsigned char *)(src ? src : ""); *s; s++)
	{
		/* Longest escape is 6 chars; stop early rather than cut one. */
		if (o + 7 >= dstSize)
		{
			break;
		}
		if (*s == '"' || *s == '\\')
		{
			dst[o++] = '\\';
			dst[o++] = (char)*s;
		}
		else if (*s < 0x20 || *s >= 0x7f)
		{
			Com_sprintf(dst + o, dstSize - o, "\\u%04x", (unsigned int)*s);
			o += 6;
		}
		else
		{
			dst[o++] = (char)*s;
		}
	}
	dst[o] = '\0';
}

/* Format and emit one ring record. Slot meaning per type:
 *   CMD : i0 serverTime, i1 msec, i2 buttons, i3 wbuttons, i4 weapon,
 *         i5 moves packed (f+128)|(r+128)<<8|(u+128)<<16;
 *         f0 pitch, f1 yaw
 *   FIRE: i0 weapon; f0 pitch, f1 yaw
 *   HIT : c attacker, i0 target, i1 mod, i2 damage, i3 hit region,
 *         i4 target visible (1/0/-1); f0 distance
 *   AIM : i0 n, i1 msMin, i2 msMax, i3 leadMin, i4 leadMax;
 *         f0 yawSum, f1 pitchSum, f2 turnMax */
static void wg_TelFormat(const wg_tel_rec_t *r)
{
	char line[WG_TEL_LINE];

	switch (r->type)
	{
	case WG_REC_CMD:
		Com_sprintf(line, sizeof(line),
		            "{\"type\":\"cmd\",\"t\":%d,\"c\":%d,\"st\":%d,\"ms\":%d,"
		            "\"p\":%.2f,\"y\":%.2f,\"b\":%d,\"wb\":%d,\"w\":%d,"
		            "\"f\":%d,\"r\":%d,\"u\":%d}",
		            r->t, r->c, r->i[0], r->i[1], (double)r->f[0], (double)r->f[1],
		            r->i[2], r->i[3], r->i[4],
		            (r->i[5] & 0xff) - 128, ((r->i[5] >> 8) & 0xff) - 128,
		            ((r->i[5] >> 16) & 0xff) - 128);
		break;
	case WG_REC_FIRE:
		Com_sprintf(line, sizeof(line),
		            "{\"type\":\"fire\",\"t\":%d,\"c\":%d,\"w\":%d,\"p\":%.2f,\"y\":%.2f}",
		            r->t, r->c, r->i[0], (double)r->f[0], (double)r->f[1]);
		break;
	case WG_REC_HIT:
		Com_sprintf(line, sizeof(line),
		            "{\"type\":\"hit\",\"t\":%d,\"a\":%d,\"v\":%d,\"mod\":%d,\"dmg\":%d,"
		            "\"hr\":%d,\"dist\":%.1f,\"vis\":%d}",
		            r->t, r->c, r->i[0], r->i[1], r->i[2], r->i[3], (double)r->f[0], r->i[4]);
		break;
	case WG_REC_AIM:
		Com_sprintf(line, sizeof(line),
		            "{\"type\":\"aim\",\"t\":%d,\"c\":%d,\"n\":%d,\"ms_min\":%d,\"ms_max\":%d,"
		            "\"lead_min\":%d,\"lead_max\":%d,\"yaw_sum\":%.2f,\"pitch_sum\":%.2f,"
		            "\"turn_max\":%.2f}",
		            r->t, r->c, r->i[0], r->i[1], r->i[2], r->i[3], r->i[4],
		            (double)r->f[0], (double)r->f[1], (double)r->f[2]);
		break;
	default:
		return;
	}
	wg_TelEmit(line);
}

/* Write out everything waiting in the ring, then the write buffer. */
static void wg_TelFlush(void)
{
	while (s_wg_tel.count > 0)
	{
		wg_TelFormat(&s_wg_tel.ring[s_wg_tel.head]);
		s_wg_tel.head = (s_wg_tel.head + 1) % WG_TEL_RING;
		s_wg_tel.count--;
	}
	wg_TelWriteOut();
	s_wg_tel.lastFlush = level.time;
}

/* Reserve the next ring slot, or NULL (counted as dropped) when full. */
static wg_tel_rec_t *wg_TelAlloc(int type, int t, int c)
{
	wg_tel_rec_t *r;

	if (s_wg_tel.count >= WG_TEL_RING)
	{
		s_wg_tel.dropped++;
		return NULL;
	}
	r = &s_wg_tel.ring[(s_wg_tel.head + s_wg_tel.count) % WG_TEL_RING];
	s_wg_tel.count++;
	memset(r, 0, sizeof(*r));
	r->type = type;
	r->t    = t;
	r->c    = c;
	return r;
}

/* Rare string-carrying line: keep time order by flushing the ring first. */
static void wg_TelDirect(const char *line)
{
	wg_TelFlush();
	wg_TelEmit(line);
	wg_TelWriteOut();
}

/* "begin"/"present" line for one client: who is in this slot. */
static void wg_TelSessionLine(const char *type, int clientNum)
{
	gclient_t *cl = &level.clients[clientNum];
	char      name[MAX_NETNAME * 6];
	char      guid[(MAX_GUID_LENGTH + 1) * 6];
	char      line[WG_TEL_LINE];

	wg_TelEscape(cl->pers.netname, name, sizeof(name));
	wg_TelEscape(cl->pers.cl_guid, guid, sizeof(guid));
	Com_sprintf(line, sizeof(line),
	            "{\"type\":\"%s\",\"t\":%d,\"c\":%d,\"guid\":\"%s\",\"name\":\"%s\","
	            "\"bot\":%d,\"team\":%d}",
	            type, level.time, clientNum, guid, name,
	            (g_entities[clientNum].r.svFlags & SVF_BOT) ? 1 : 0,
	            (int)cl->sess.sessionTeam);
	wg_TelDirect(line);
}

/* ------------------------------------------------------------------ */
/* File lifecycle                                                     */
/* ------------------------------------------------------------------ */

static void wg_TelOpen(void)
{
	qtime_t t;
	char    mapname[MAX_QPATH];
	char    emap[MAX_QPATH * 6];
	char    line[WG_TEL_LINE];
	int     fps;

	if (s_wg_tel.file || s_wg_tel.failed)
	{
		return;
	}

	trap_RealTime(&t);
	trap_Cvar_VariableStringBuffer("mapname", mapname, sizeof(mapname));
	/* One file per map load; the timestamp keeps names unique and sorts
	 * chronologically. The map name is only used if it is a plain file
	 * name (it always is for a real map, but never trust a cvar in a
	 * path). */
	Com_sprintf(s_wg_tel.path, sizeof(s_wg_tel.path),
	            "wolfguard/telemetry/%04d%02d%02d-%02d%02d%02d_%s.jsonl",
	            t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec,
	            (strchr(mapname, '/') || strchr(mapname, '\\') || strstr(mapname, ".."))
	            ? "map" : mapname);

	if (trap_FS_FOpenFile(s_wg_tel.path, &s_wg_tel.file, FS_WRITE) < 0 || !s_wg_tel.file)
	{
		s_wg_tel.file   = 0;
		s_wg_tel.failed = 1;
		G_LogPrintf("WolfGuard: [warn] telemetry: cannot open %s - telemetry off for "
		            "this map\n", s_wg_tel.path);
		return;
	}

	s_wg_tel.written = 0;
	s_wg_tel.dropped = 0;
	fps              = trap_Cvar_VariableIntegerValue("sv_fps");
	wg_TelEscape(mapname, emap, sizeof(emap));
	Com_sprintf(line, sizeof(line),
	            "{\"type\":\"header\",\"format\":%d,\"mod\":\"%s\",\"map\":\"%s\","
	            "\"level\":%d,\"sv_fps\":%d,"
	            "\"start\":\"%04d-%02d-%02dT%02d:%02d:%02d\",\"t\":%d}",
	            WG_TEL_FORMAT, ETL_BUILD_VERSION, emap, s_wg_tel.level, fps,
	            t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec,
	            level.time);
	wg_TelEmit(line);
	wg_TelWriteOut();

	/* Players already in the game when the file opens (telemetry
	 * switched on mid-map) would otherwise have no "begin" line, and
	 * their slot numbers could not be mapped to a GUID. */
	{
		int i;

		for (i = 0; i < level.maxclients; i++)
		{
			if (level.clients[i].pers.connected == CON_CONNECTED)
			{
				wg_TelSessionLine("present", i);
			}
		}
	}
	G_LogPrintf("WolfGuard: telemetry level %d -> %s\n", s_wg_tel.level, s_wg_tel.path);
}

static void wg_TelClose(void)
{
	char line[WG_TEL_LINE];

	if (!s_wg_tel.file)
	{
		return;
	}
	wg_TelFlush();
	Com_sprintf(line, sizeof(line), "{\"type\":\"footer\",\"t\":%d,\"lines\":%d,\"dropped\":%d}",
	            level.time, s_wg_tel.written + 1, s_wg_tel.dropped);
	wg_TelEmit(line);
	wg_TelWriteOut();
	trap_FS_FCloseFile(s_wg_tel.file);
	s_wg_tel.file = 0;
	if (s_wg_tel.dropped > 0)
	{
		G_LogPrintf("WolfGuard: [warn] telemetry dropped %d records (ring full)\n",
		            s_wg_tel.dropped);
	}
}

/* Re-read the cvar; open/close the file when the level crosses 0. */
static void wg_TelUpdateCvar(void)
{
	int lvl;

	trap_Cvar_Update(&s_wg_tel.cvar);
	lvl = s_wg_tel.cvar.integer;
	if (lvl < 0)
	{
		lvl = 0;
	}
	if (lvl > 2)
	{
		lvl = 2;
	}

	if (lvl == s_wg_tel.level)
	{
		return;
	}
	if (lvl == 0)
	{
		/* Switched off mid-map: write what we have and close. */
		wg_TelClose();
		s_wg_tel.level = 0;
		s_wg_tel.count = 0;
		return;
	}
	s_wg_tel.level = lvl;
	/* Accumulators may hold data from before the change; start fresh. */
	memset(s_wg_tel.aim, 0, sizeof(s_wg_tel.aim));
	wg_TelOpen();
}

/* ------------------------------------------------------------------ */
/* Lifecycle                                                          */
/* ------------------------------------------------------------------ */

void WG_Tel_Init(void)
{
	memset(&s_wg_tel, 0, sizeof(s_wg_tel));
	/* Not CVAR_ARCHIVE: telemetry is a deliberate per-server decision in
	 * server.cfg, it should not silently persist in etconfig. */
	trap_Cvar_Register(&s_wg_tel.cvar, "wg_telemetry", "0", 0);
	s_wg_tel.level = 0;
	wg_TelUpdateCvar();
	s_wg_tel.nextCvarCheck = level.time + 1000;
	s_wg_tel.lastFlush     = level.time;
}

void WG_Tel_Shutdown(void)
{
	wg_TelClose();
	s_wg_tel.level = 0;
	s_wg_tel.count = 0;
}

qboolean WG_Tel_Active(void)
{
	return s_wg_tel.level > 0 ? qtrue : qfalse;
}

/* Emit the aim summary of one player if its window is due (or forced). */
static void wg_TelAimEmit(int clientNum, qboolean force)
{
	wg_tel_aim_t *a = &s_wg_tel.aim[clientNum];
	wg_tel_rec_t *r;

	if (!a->start || a->n == 0)
	{
		return;
	}
	if (!force && level.time - a->start < WG_TEL_AIM_MS)
	{
		return;
	}
	r = wg_TelAlloc(WG_REC_AIM, level.time, clientNum);
	if (r)
	{
		r->i[0] = a->n;
		r->i[1] = a->msMin;
		r->i[2] = a->msMax;
		r->i[3] = a->leadMin;
		r->i[4] = a->leadMax;
		r->f[0] = a->yawSum;
		r->f[1] = a->pitchSum;
		r->f[2] = a->turnMax;
	}
	/* Keep the last angles so the next window's first delta is real. */
	a->start    = 0;
	a->n        = 0;
	a->yawSum   = 0.0f;
	a->pitchSum = 0.0f;
	a->turnMax  = 0.0f;
}

void WG_Tel_Frame(int levelTime)
{
	int i;

	/* The cvar is re-read once a second, not every frame: a vmCvar
	 * update is cheap, but at 0 this keeps the module at practically
	 * zero cost. */
	if (levelTime >= s_wg_tel.nextCvarCheck)
	{
		s_wg_tel.nextCvarCheck = levelTime + 1000;
		wg_TelUpdateCvar();
	}
	if (!s_wg_tel.level)
	{
		return;
	}

	for (i = 0; i < level.maxclients; i++)
	{
		wg_TelAimEmit(i, qfalse);
	}

	if (s_wg_tel.count >= WG_TEL_FLUSH_FILL || levelTime - s_wg_tel.lastFlush >= WG_TEL_FLUSH_MS)
	{
		wg_TelFlush();
	}
}

void WG_Tel_RoundEnd(void)
{
	char line[WG_TEL_LINE];
	int  i;

	if (!s_wg_tel.level)
	{
		return;
	}
	for (i = 0; i < level.maxclients; i++)
	{
		wg_TelAimEmit(i, qtrue);
	}
	Com_sprintf(line, sizeof(line), "{\"type\":\"round_end\",\"t\":%d}", level.time);
	wg_TelDirect(line);
}

/* ------------------------------------------------------------------ */
/* Events                                                             */
/* ------------------------------------------------------------------ */

void WG_Tel_ClientBegin(int clientNum)
{
	if (!s_wg_tel.level || clientNum < 0 || clientNum >= level.maxclients)
	{
		return;
	}
	wg_TelSessionLine("begin", clientNum);
}

void WG_Tel_ClientUserinfo(int clientNum, const char *userinfo)
{
	char name[MAX_NETNAME * 6];
	char line[WG_TEL_LINE];

	if (!s_wg_tel.level || !userinfo || clientNum < 0 || clientNum >= level.maxclients)
	{
		return;
	}
	/* Only the fields analysis needs. The userinfo also carries the IP
	 * ("ip" key) — deliberately never copied (privacy, D9). */
	wg_TelEscape(Info_ValueForKey(userinfo, "name"), name, sizeof(name));
	Com_sprintf(line, sizeof(line),
	            "{\"type\":\"userinfo\",\"t\":%d,\"c\":%d,\"name\":\"%s\",\"rate\":%d,"
	            "\"snaps\":%d}",
	            level.time, clientNum, name,
	            Q_atoi(Info_ValueForKey(userinfo, "rate")),
	            Q_atoi(Info_ValueForKey(userinfo, "snaps")));
	wg_TelDirect(line);
}

void WG_Tel_ClientDisconnect(int clientNum)
{
	char line[WG_TEL_LINE];

	if (clientNum < 0 || clientNum >= MAX_CLIENTS)
	{
		return;
	}
	if (s_wg_tel.level)
	{
		wg_TelAimEmit(clientNum, qtrue);
		Com_sprintf(line, sizeof(line), "{\"type\":\"disconnect\",\"t\":%d,\"c\":%d}",
		            level.time, clientNum);
		wg_TelDirect(line);
	}
	/* The slot may be reused: never carry angles over to a new player. */
	memset(&s_wg_tel.aim[clientNum], 0, sizeof(s_wg_tel.aim[clientNum]));
}

/* Smallest absolute difference between two angles in degrees (0..180). */
static float wg_TelAngleDelta(float a, float b)
{
	float d = AngleNormalize180(a - b);

	return d < 0 ? -d : d;
}

void WG_Tel_Usercmd(const wg_usercmd_t *c)
{
	wg_tel_aim_t *a;
	wg_tel_rec_t *r;
	int          lead;

	if (!s_wg_tel.level || !c || c->clientNum < 0 || c->clientNum >= MAX_CLIENTS)
	{
		return;
	}

	if (s_wg_tel.level >= 2)
	{
		r = wg_TelAlloc(WG_REC_CMD, c->levelTime, c->clientNum);
		if (r)
		{
			r->i[0] = c->serverTime;
			r->i[1] = c->msec;
			r->i[2] = c->buttons;
			r->i[3] = c->wbuttons;
			r->i[4] = c->weapon;
			r->i[5] = ((c->forwardmove + 128) & 0xff)
			          | (((c->rightmove + 128) & 0xff) << 8)
			          | (((c->upmove + 128) & 0xff) << 16);
			r->f[0] = c->viewangles[PITCH];
			r->f[1] = c->viewangles[YAW];
		}
	}

	/* Aim summary accumulator. */
	a    = &s_wg_tel.aim[c->clientNum];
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
		float dy = wg_TelAngleDelta(c->viewangles[YAW], a->lastYaw);
		float dp = wg_TelAngleDelta(c->viewangles[PITCH], a->lastPitch);

		a->yawSum   += dy;
		a->pitchSum += dp;
		if (dy + dp > a->turnMax)
		{
			a->turnMax = dy + dp;
		}
	}
	a->lastYaw   = c->viewangles[YAW];
	a->lastPitch = c->viewangles[PITCH];
	a->haveLast  = 1;
}

void WG_Tel_Fire(const wg_fire_t *f)
{
	wg_tel_rec_t *r;

	if (!s_wg_tel.level || !f)
	{
		return;
	}
	r = wg_TelAlloc(WG_REC_FIRE, f->levelTime, f->clientNum);
	if (r)
	{
		r->i[0] = f->weapon;
		r->f[0] = f->viewangles[PITCH];
		r->f[1] = f->viewangles[YAW];
	}
}

void WG_Tel_Damage(const wg_damage_t *d)
{
	wg_tel_rec_t *r;

	/* Only player-on-player hits are interesting for aim analysis;
	 * self-damage, world damage and hits on map objects are skipped. */
	if (!s_wg_tel.level || !d || d->attacker < 0 || d->attacker >= level.maxclients
	    || d->target < 0 || d->target >= level.maxclients || d->attacker == d->target)
	{
		return;
	}
	r = wg_TelAlloc(WG_REC_HIT, d->levelTime, d->attacker);
	if (r)
	{
		r->i[0] = d->target;
		r->i[1] = d->mod;
		r->i[2] = d->damage;
		r->i[3] = d->hitRegion;
		/* One or two traces per hit; hits are rare compared to usercmds,
		 * and this only runs with telemetry on. */
		r->i[4] = WG_Host_TraceVisible(d->attacker, d->target);
		r->f[0] = d->distance;
	}
}

void WG_Tel_Flag(int clientNum, const char *check, int value, int limit)
{
	char line[WG_TEL_LINE];

	if (!s_wg_tel.level || !check)
	{
		return;
	}
	Com_sprintf(line, sizeof(line),
	            "{\"type\":\"flag\",\"t\":%d,\"c\":%d,\"check\":\"%s\",\"value\":%d,"
	            "\"limit\":%d}",
	            level.time, clientNum, check, value, limit);
	wg_TelDirect(line);
}

void WG_Tel_PrintStatus(void)
{
	if (!s_wg_tel.level)
	{
		G_Printf("^7  Telemetry:    ^9off (wg_telemetry 0)\n");
		return;
	}
	G_Printf("^7  Telemetry:    ^2level %d^7, %d lines, %d dropped\n", s_wg_tel.level,
	         s_wg_tel.written, s_wg_tel.dropped);
	G_Printf("^7  File:         ^5%s\n", s_wg_tel.file ? s_wg_tel.path : "(not open)");
}

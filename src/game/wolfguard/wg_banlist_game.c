/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_banlist_game.c — game glue of the signed global WolfGuard ban
 * list. Why it lives in the host and how it shares the enforcement
 * path with the deny cache: wg_banlist_game.h. Contract and key model:
 * wg_banlist.h. Worker thread and HTTP: wg_banlist_io.h.
 *
 * Cvars:
 *   wg_banlist           1 = fetch and enforce (default), 0 = off.
 *                        Archived; takes effect within a second.
 *   wg_banlist_url       CVAR_INIT (command line / config before the
 *                        first map only), like wg_bridge and
 *                        wg_appeal_url: a remote rcon user must not be
 *                        able to point the server at another list
 *                        source. (The signature would refuse a foreign
 *                        list anyway; this just keeps the knob closed.)
 *   wg_banlist_interval  seconds between checks, default 300, min 60.
 *   wg_bl                serverinfo (ROM): serial of the enforced list,
 *                        "none" (no valid list) or "off".
 *   wg_bl_state          hidden ROM cvar: time of the last check and of
 *                        the last success plus the ETag, so a map
 *                        change (qagame is reloaded) neither re-fetches
 *                        at once nor forgets when it last succeeded.
 *   wg_banlist_testroot  ONLY in builds configured with
 *                        -DWG_BANLIST_TEST_ROOT=ON (never the release
 *                        workflows): 64 hex chars of an extra, TEST root key
 *                        for the headless tests. Production builds have
 *                        no such cvar and trust only wg_rootkeys.h.
 *
 * Files (fs_homepath/<fs_game>/wolfguard/, next to the deny cache):
 *   banlist.txt     the last list that passed every check, byte for
 *                   byte as signed (re-verified at every map start)
 *   banlist.serial  the highest serial ever accepted (rollback guard)
 *
 * Console / rcon: wg_banlist_status, wg_banlist_refresh (and
 * "wg_banlist refresh", see the console commands at the end).
 *
 * Logging: one line per event, and failures once per distinct error
 * (a dead website must not print a warning every five minutes).
 */

#include <time.h>

#include "../g_local.h"
#include "version_generated.h"    /* ETL_BUILD_VERSION (User-Agent)     */
#include "wg_interface.h"         /* WG_TIER_*                          */
#include "wg_host.h"              /* WG_Host_EnforceBan                 */
#include "wg_sha256.h"            /* WG_GuidSha256Hex, WG_HexDecode     */
#include "wg_banlist.h"
#include "wg_banlist_io.h"
#include "wg_banlist_game.h"
#include "wg_rootkeys.h"          /* the compiled-in ROOT public keys   */

#define WG_BLG_URL_DEFAULT       "http://vanguardmod.com/api/v1/wolfguard/banlist"
#define WG_BLG_INTERVAL_DEFAULT  300
#define WG_BLG_INTERVAL_MIN      60

typedef struct
{
	int            inited;

	vmCvar_t       enable;     /* wg_banlist           */
	vmCvar_t       interval;   /* wg_banlist_interval  */
	char           url[WG_BLIO_URL_MAX];

	wg_bl_list_t   list;       /* the enforced list (or empty)           */
	char           lastSerial[WG_BL_SERIAL_SIZE]; /* highest ever accepted */
	char           etag[WG_BLIO_ETAG_MAX];

	unsigned long  lastCheck;  /* Unix time of the last fetch start      */
	unsigned long  lastOk;     /* Unix time the list was last confirmed  */
	int            loadedFromDisk;

	char           lastErr[WG_BLIO_ERR_MAX];   /* last logged failure     */
	char           lastRollback[WG_BL_SERIAL_SIZE];
	int            expiredWarned;
	int            lastEnabled;
	int            nextTick;   /* level.time of the next 1 s housekeeping */

	wg_blio_job_t  *job;       /* running download, or NULL              */

	char           dir[WG_BLIO_PATH_MAX];
	char           listPath[WG_BLIO_PATH_MAX];
	char           serialPath[WG_BLIO_PATH_MAX];

	wg_bl_rootkey_t roots[WG_BLIO_MAX_ROOTS];
	int            nRoots;
	int            testRoot;   /* 1 = a TEST root is trusted (test build) */
} wg_blg_state_t;

static wg_blg_state_t s_blg;

static void wg_BlgRefresh(void);

static unsigned long wg_BlgNow(void)
{
	return (unsigned long)time(NULL);
}

/* ------------------------------------------------------------------ */
/* Persisted state across map changes                                  */
/* ------------------------------------------------------------------ */

/* wg_bl_state = "<lastCheck> <lastOk> <etag>" (etag may be empty and
 * may contain blanks, so it comes last). */
static void wg_BlgSaveState(void)
{
	trap_Cvar_Set("wg_bl_state", va("%lu %lu %s", s_blg.lastCheck, s_blg.lastOk, s_blg.etag));
}

static void wg_BlgLoadState(void)
{
	char       buf[MAX_CVAR_VALUE_STRING];
	const char *p;
	int        field = 0;

	trap_Cvar_VariableStringBuffer("wg_bl_state", buf, sizeof(buf));
	s_blg.lastCheck = strtoul(buf, NULL, 10);
	for (p = buf; *p && field < 2; p++)
	{
		if (*p == ' ')
		{
			field++;
			if (field == 1)
			{
				s_blg.lastOk = strtoul(p + 1, NULL, 10);
			}
		}
	}
	Q_strncpyz(s_blg.etag, field == 2 ? p : "", sizeof(s_blg.etag));
	/* A clock that jumped backwards would otherwise postpone the next
	 * check by the size of the jump. */
	if (s_blg.lastCheck > wg_BlgNow())
	{
		s_blg.lastCheck = 0;
	}
}

/* ------------------------------------------------------------------ */
/* Serverinfo and texts                                                */
/* ------------------------------------------------------------------ */

static void wg_BlgPublish(void)
{
	const char *v;

	if (!s_blg.enable.integer)
	{
		v = "off";
	}
	else if (WG_Bl_Active(&s_blg.list, wg_BlgNow()))
	{
		v = s_blg.list.serial;
	}
	else
	{
		/* Not loaded yet, or expired: nothing is enforced. */
		v = "none";
	}
	trap_Cvar_Set("wg_bl", v);
}

void WG_BlG_ShortText(char *out, size_t size)
{
	unsigned long now = wg_BlgNow();

	if (!s_blg.inited)
	{
		Q_strncpyz(out, "not loaded", (int)size);
	}
	else if (!s_blg.enable.integer)
	{
		Q_strncpyz(out, "off (wg_banlist 0)", (int)size);
	}
	else if (WG_Bl_Active(&s_blg.list, now))
	{
		Com_sprintf(out, (int)size, "serial %s (%lu entries)", s_blg.list.serial, s_blg.list.n);
	}
	else if (s_blg.list.serial[0])
	{
		Com_sprintf(out, (int)size, "expired (serial %s)", s_blg.list.serial);
	}
	else
	{
		Q_strncpyz(out, "not loaded", (int)size);
	}
}

/* "N min ago" / "N h ago" for the status line. */
static void wg_BlgAgo(unsigned long t, char *out, int size)
{
	unsigned long now = wg_BlgNow(), d;

	if (!t)
	{
		Q_strncpyz(out, "never", size);
		return;
	}
	d = now > t ? now - t : 0;
	if (d < 7200)
	{
		Com_sprintf(out, size, "%lu min ago", d / 60);
	}
	else
	{
		Com_sprintf(out, size, "%lu h ago", d / 3600);
	}
}

void WG_BlG_PrintStatus(void)
{
	char          ago[32], when[20];
	unsigned long now = wg_BlgNow();
	long          next;

	if (!s_blg.inited)
	{
		G_Printf("^7  Global ban list: not loaded\n");
		return;
	}
	wg_BlgAgo(s_blg.lastOk, ago, sizeof(ago));
	if (!s_blg.enable.integer)
	{
		G_Printf("^7  Global ban list: off (wg_banlist 0) - nothing from the list is enforced\n");
	}
	else if (WG_Bl_Active(&s_blg.list, now))
	{
		WG_Msg_FormatUtc(s_blg.list.expires, when, sizeof(when));
		G_Printf("^7  Global ban list: serial %s, %lu entries, updated %s (expires %s UTC)\n",
		         s_blg.list.serial, s_blg.list.n, ago, when);
	}
	else if (s_blg.list.serial[0])
	{
		G_Printf("^7  Global ban list: ^3expired^7 (serial %s) - not enforced until a fresh "
		         "list arrives\n", s_blg.list.serial);
	}
	else
	{
		G_Printf("^7  Global ban list: not loaded\n");
	}
	next = (long)(s_blg.lastCheck + (unsigned long)s_blg.interval.integer) - (long)now;
	G_Printf("^7  Ban list source: %s (every %d s; %s)\n", s_blg.url, s_blg.interval.integer,
	         s_blg.job ? "download running" : (next > 0 ? va("next check in %ld s", next)
	                                                    : "check due"));
	if (s_blg.lastErr[0])
	{
		G_Printf("^7  Ban list error:  %s\n", s_blg.lastErr);
	}
#ifdef WG_BANLIST_TEST_ROOT
	if (s_blg.testRoot)
	{
		G_Printf("^1  Ban list:        TEST BUILD - a test root key is trusted "
		         "(wg_banlist_testroot)\n");
	}
#endif
}

/* Log a failure once per distinct text (empty text clears). */
static void wg_BlgLogErr(const char *prefix, const char *err)
{
	char line[WG_BLIO_ERR_MAX + 64];

	Com_sprintf(line, sizeof(line), "%s%s", prefix, err);
	if (!Q_stricmp(line, s_blg.lastErr))
	{
		return;
	}
	Q_strncpyz(s_blg.lastErr, line, sizeof(s_blg.lastErr));
	G_LogPrintf("WolfGuard: [warn] global ban list: %s - keeping %s%s, retry in %d s\n", line,
	            s_blg.list.serial[0] ? "serial " : "", s_blg.list.serial[0] ? s_blg.list.serial
	            : "no list", s_blg.interval.integer);
}

/* ------------------------------------------------------------------ */
/* Lookup and enforcement                                              */
/* ------------------------------------------------------------------ */

int WG_BlG_Tier(const wg_bl_entry_t *e)
{
	return e->tier == WG_BL_TIER_TEMP ? WG_TIER_TEMP_BAN : WG_TIER_GLOBAL_BAN;
}

int WG_BlG_Lookup(const char *clGuid, wg_bl_entry_t *out)
{
	char                hex[65];
	unsigned char       h[32];
	const wg_bl_entry_t *e;

	if (!s_blg.inited || !s_blg.enable.integer || !s_blg.list.n || !clGuid
	    || WG_GuidSha256Hex(clGuid, hex) != 0 || WG_HexDecode(hex, 64, h, 32) != 0)
	{
		return 0;
	}
	/* The same key as the deny cache and the website: SHA-256 of the
	 * raw cl_guid (WG_GuidSha256Hex is its one definition). */
	e = WG_Bl_Find(&s_blg.list, h, wg_BlgNow());
	if (!e)
	{
		return 0;
	}
	*out = *e;
	return 1;
}

/* A new list arrived: refuse everybody on it who is already here. The
 * host drops them with the normal ban message (and the wg_announce
 * chat line), exactly like a live verdict of the agent. Bots are never
 * acted on (checked again by the host). */
static void wg_BlgKickListed(void)
{
	int i, kicked = 0;

	for (i = 0; i < level.maxclients; i++)
	{
		gclient_t     *cl = &level.clients[i];
		wg_bl_entry_t e;

		if (cl->pers.connected == CON_DISCONNECTED || (g_entities[i].r.svFlags & SVF_BOT))
		{
			continue;
		}
		if (WG_BlG_Lookup(cl->pers.cl_guid, &e))
		{
			if (WG_Host_EnforceBan(i, WG_BlG_Tier(&e), e.banId, e.until, "banlist") == 0)
			{
				kicked++;
			}
		}
	}
	if (kicked)
	{
		G_LogPrintf("WolfGuard: global ban list: removed %d listed player(s)\n", kicked);
	}
}

/* ------------------------------------------------------------------ */
/* Load at map start                                                   */
/* ------------------------------------------------------------------ */

static void wg_BlgPaths(void)
{
	char home[MAX_OSPATH], game[MAX_QPATH];

	/* Same place as the bridge's deny cache: the mod's own directory in
	 * the server's home path, one per game directory. '/' works as a
	 * separator on Windows too. */
	trap_Cvar_VariableStringBuffer("fs_homepath", home, sizeof(home));
	trap_Cvar_VariableStringBuffer("fs_game", game, sizeof(game));
	Com_sprintf(s_blg.dir, sizeof(s_blg.dir), "%s/%s/wolfguard", home[0] ? home : ".",
	            game[0] ? game : "etmain");
	Com_sprintf(s_blg.listPath, sizeof(s_blg.listPath), "%s/banlist.txt", s_blg.dir);
	Com_sprintf(s_blg.serialPath, sizeof(s_blg.serialPath), "%s/banlist.serial", s_blg.dir);
}

/* The trusted roots: the compiled-in production keys, plus - only in a
 * test build - the key from wg_banlist_testroot. */
static void wg_BlgRoots(void)
{
	int i;

	s_blg.nRoots = 0;
	for (i = 0; i < WG_BL_NUM_ROOTKEYS && s_blg.nRoots < WG_BLIO_MAX_ROOTS; i++)
	{
		s_blg.roots[s_blg.nRoots++] = wg_bl_rootKeys[i];
	}
#ifdef WG_BANLIST_TEST_ROOT
	/* Test builds only (CMake option WG_BANLIST_TEST_ROOT, OFF by
	 * default and never set by the release workflows): lets the
	 * headless test serve lists signed by a throw-away root. The cvar
	 * does not even exist in production builds, so no configuration can
	 * make a release trust anything but wg_rootkeys.h. */
	{
		char hex[80];

		/* Hex, not base64: base64 contains '+', which the engine's
		 * command line treats as the start of a new command, so a
		 * base64 key could not be passed as +set on the command line. */
		trap_Cvar_Register(NULL, "wg_banlist_testroot", "", CVAR_INIT);
		trap_Cvar_VariableStringBuffer("wg_banlist_testroot", hex, sizeof(hex));
		if (hex[0] && s_blg.nRoots < WG_BLIO_MAX_ROOTS)
		{
			wg_bl_rootkey_t *r = &s_blg.roots[s_blg.nRoots];

			r->name = "TEST";
			if (strlen(hex) == 64 && WG_HexDecode(hex, 64, r->pub, 32) == 0)
			{
				s_blg.nRoots++;
				s_blg.testRoot = 1;
				G_LogPrintf("WolfGuard: [ALERT] TEST BUILD: the global ban list trusts the test "
				            "root key from wg_banlist_testroot - never run this build in "
				            "production\n");
			}
			else
			{
				G_LogPrintf("WolfGuard: [warn] wg_banlist_testroot is not 64 hex characters "
				            "(32-byte Ed25519 public key)\n");
			}
		}
	}
#endif
}

static void wg_BlgLoadDisk(void)
{
	char          *buf = NULL;
	size_t        len  = 0;
	char          stored[WG_BL_SERIAL_SIZE], err[160], when[20];
	wg_bl_list_t  l;
	int           rc;
	unsigned long now = wg_BlgNow();

	WG_BlIo_ReadSerial(s_blg.serialPath, stored);
	Q_strncpyz(s_blg.lastSerial, stored, sizeof(s_blg.lastSerial));

	rc = WG_BlIo_ReadFile(s_blg.listPath, WG_BL_MAX_BYTES, &buf, &len);
	if (rc == 1)
	{
		return;   /* first start: nothing stored yet, the fetch follows */
	}
	if (rc < 0)
	{
		G_LogPrintf("WolfGuard: [warn] global ban list: %s is unreadable or larger than 4 MiB - "
		            "ignored\n", s_blg.listPath);
		return;
	}
	WG_Bl_Init(&l);
	/* Re-verified in full every map: the file could have been edited or
	 * damaged since it was saved; only a list that passes every check
	 * (with the roots trusted NOW) is enforced. */
	rc = WG_Bl_Parse(buf, len, s_blg.roots, s_blg.nRoots, now, &l, err, sizeof(err));
	free(buf);
	if (rc == WG_BL_OK || rc == WG_BL_E_EXPIRED)
	{
		if (WG_Bl_SerialCmp(l.serial, stored) < 0)
		{
			/* An older, validly signed list was put in place of ours. */
			G_LogPrintf("WolfGuard: [warn] global ban list: stored list serial %s is older than "
			            "the accepted serial %s (rollback) - ignored\n", l.serial, stored);
			WG_Bl_Free(&l);
			return;
		}
		Q_strncpyz(s_blg.lastSerial, l.serial, sizeof(s_blg.lastSerial));
		if (rc == WG_BL_E_EXPIRED)
		{
			/* Keep the header (status shows "expired (serial N)") but
			 * enforce nothing: see WG_Bl_Find for why. */
			WG_Msg_FormatUtc(l.expires, when, sizeof(when));
			G_LogPrintf("WolfGuard: [warn] global ban list: stored list serial %s expired at %s "
			            "UTC - not enforced until a fresh list is downloaded\n", l.serial, when);
			s_blg.expiredWarned = 1;
		}
		WG_Bl_Move(&s_blg.list, &l);
		s_blg.loadedFromDisk = 1;
		return;
	}
	WG_Bl_Free(&l);
	G_LogPrintf("WolfGuard: [warn] global ban list: stored list ignored: %s\n", err);
}

void WG_BlG_Init(void)
{
	char url[WG_BLIO_URL_MAX];

	if (s_blg.inited)
	{
		return;
	}
	memset(&s_blg, 0, sizeof(s_blg));
	trap_Cvar_Register(&s_blg.enable, "wg_banlist", "1", CVAR_ARCHIVE);
	trap_Cvar_Register(&s_blg.interval, "wg_banlist_interval", va("%d", WG_BLG_INTERVAL_DEFAULT),
	                   CVAR_ARCHIVE);
	trap_Cvar_Register(NULL, "wg_banlist_url", WG_BLG_URL_DEFAULT, CVAR_INIT);
	trap_Cvar_Register(NULL, "wg_bl", "", CVAR_SERVERINFO | CVAR_ROM);
	trap_Cvar_Register(NULL, "wg_bl_state", "", CVAR_ROM);
	trap_Cvar_VariableStringBuffer("wg_banlist_url", url, sizeof(url));
	Q_strncpyz(s_blg.url, url[0] ? url : WG_BLG_URL_DEFAULT, sizeof(s_blg.url));
	if (s_blg.interval.integer < WG_BLG_INTERVAL_MIN)
	{
		/* Below a minute would only load the website, not help anyone. */
		trap_Cvar_Set("wg_banlist_interval", va("%d", WG_BLG_INTERVAL_MIN));
		trap_Cvar_Update(&s_blg.interval);
	}
	WG_Bl_Init(&s_blg.list);
	wg_BlgPaths();
	wg_BlgRoots();
	wg_BlgLoadState();
	s_blg.lastEnabled = s_blg.enable.integer;
	s_blg.inited      = 1;
	if (s_blg.enable.integer)
	{
		wg_BlgLoadDisk();
	}
	wg_BlgPublish();
}

void WG_BlG_Shutdown(void)
{
	if (s_blg.job)
	{
		/* Must finish before the module is unloaded (wg_banlist_io.h). */
		WG_BlIo_Join(s_blg.job);
		WG_Bl_Free(&s_blg.job->list);
		free(s_blg.job);
		s_blg.job = NULL;
	}
	WG_Bl_Free(&s_blg.list);
	s_blg.inited = 0;
}

/* ------------------------------------------------------------------ */
/* Fetch schedule                                                      */
/* ------------------------------------------------------------------ */

static void wg_BlgStartFetch(void)
{
	wg_blio_job_t *job;
	const char    *ver = ETL_BUILD_VERSION;
	unsigned long now  = wg_BlgNow();

	if (s_blg.job)
	{
		return;
	}
	s_blg.lastCheck = now;
	wg_BlgSaveState();
	job = (wg_blio_job_t *)calloc(1, sizeof(*job));
	if (!job)
	{
		wg_BlgLogErr("", "out of memory");
		return;
	}
	Q_strncpyz(job->url, s_blg.url, sizeof(job->url));
	/* "VanguardMod/0.9.0": the version without the tag's leading v. */
	if (ver[0] == 'v')
	{
		ver++;
	}
	Com_sprintf(job->userAgent, sizeof(job->userAgent), "VanguardMod/%s", ver);
	job->haveList = WG_Bl_Active(&s_blg.list, now);
	/* Conditional GET only while we hold the list the ETag belongs to;
	 * without an enforced list we need the body whatever it is. */
	if (job->haveList)
	{
		Q_strncpyz(job->ifNoneMatch, s_blg.etag, sizeof(job->ifNoneMatch));
	}
	Q_strncpyz(job->lastSerial, s_blg.lastSerial, sizeof(job->lastSerial));
	Q_strncpyz(job->listPath, s_blg.listPath, sizeof(job->listPath));
	Q_strncpyz(job->serialPath, s_blg.serialPath, sizeof(job->serialPath));
	Q_strncpyz(job->dirPath, s_blg.dir, sizeof(job->dirPath));
	memcpy(job->roots, s_blg.roots, sizeof(job->roots));
	job->nRoots = s_blg.nRoots;
	job->now    = now;
	if (WG_BlIo_Start(job) != 0)
	{
		wg_BlgLogErr("cannot start the download: ", job->err);
		free(job);
		return;
	}
	s_blg.job = job;
}

/* A download finished: act on its result (game thread). */
static void wg_BlgFinish(void)
{
	wg_blio_job_t *job = s_blg.job;
	unsigned long now  = wg_BlgNow();
	char          when[20];

	WG_BlIo_Join(job);   /* already done: returns at once, frees the thread state */
	s_blg.job = NULL;

	switch (job->result)
	{
	case WG_BLIO_NEW:
		WG_Bl_Move(&s_blg.list, &job->list);
		Q_strncpyz(s_blg.lastSerial, s_blg.list.serial, sizeof(s_blg.lastSerial));
		Q_strncpyz(s_blg.etag, job->etag, sizeof(s_blg.etag));
		s_blg.lastOk         = now;
		s_blg.expiredWarned  = 0;
		s_blg.lastErr[0]     = '\0';
		s_blg.lastRollback[0] = '\0';
		WG_Msg_FormatUtc(s_blg.list.expires, when, sizeof(when));
		G_LogPrintf("WolfGuard: global ban list serial %s installed (%lu entries, key %s, "
		            "expires %s UTC)\n", s_blg.list.serial, s_blg.list.n, s_blg.list.keyId, when);
		if (job->saveErr[0])
		{
			G_LogPrintf("WolfGuard: [warn] global ban list: enforced but not saved: %s\n",
			            job->saveErr);
		}
		wg_BlgPublish();
		wg_BlgKickListed();
		break;
	case WG_BLIO_UNCHANGED:
		s_blg.lastOk = now;
		if (job->etag[0])
		{
			Q_strncpyz(s_blg.etag, job->etag, sizeof(s_blg.etag));
		}
		if (s_blg.lastErr[0])
		{
			G_LogPrintf("WolfGuard: global ban list: download works again (serial %s)\n",
			            s_blg.list.serial[0] ? s_blg.list.serial : "-");
			s_blg.lastErr[0] = '\0';
		}
		break;
	case WG_BLIO_ROLLBACK:
		/* Logged once per refused serial. */
		if (Q_stricmp(job->gotSerial, s_blg.lastRollback))
		{
			Q_strncpyz(s_blg.lastRollback, job->gotSerial, sizeof(s_blg.lastRollback));
			G_LogPrintf("WolfGuard: [warn] global ban list: refused serial %s - older than the "
			            "accepted serial %s (rollback)\n", job->gotSerial, s_blg.lastSerial);
		}
		break;
	case WG_BLIO_REJECTED:
		wg_BlgLogErr("downloaded list rejected: ", job->err);
		break;
	case WG_BLIO_NETFAIL:
		wg_BlgLogErr("download failed: ", job->err);
		break;
	default:   /* WG_BLIO_ABORTED: shutdown, nothing to say */
		break;
	}
	wg_BlgSaveState();
	WG_Bl_Free(&job->list);
	free(job);
}

void WG_BlG_Frame(void)
{
	unsigned long now;

	if (!s_blg.inited)
	{
		return;
	}
	if (s_blg.job && WG_BlIo_Done(s_blg.job))
	{
		wg_BlgFinish();
	}
	/* Everything else once a second: cvar changes, expiry, schedule. */
	if (level.time < s_blg.nextTick)
	{
		return;
	}
	s_blg.nextTick = level.time + 1000;
	trap_Cvar_Update(&s_blg.enable);
	if (!Q_stricmp(s_blg.enable.string, "refresh"))
	{
		/* "wg_banlist refresh" typed as a command (see the console
		 * commands below): restore the cvar and do what was meant. */
		trap_Cvar_Set("wg_banlist", "1");
		trap_Cvar_Update(&s_blg.enable);
		s_blg.lastEnabled = 1;
		wg_BlgRefresh();
	}
	trap_Cvar_Update(&s_blg.interval);
	if (s_blg.interval.integer < WG_BLG_INTERVAL_MIN)
	{
		trap_Cvar_Set("wg_banlist_interval", va("%d", WG_BLG_INTERVAL_MIN));
		trap_Cvar_Update(&s_blg.interval);
	}
	now = wg_BlgNow();
	if (s_blg.enable.integer != s_blg.lastEnabled)
	{
		s_blg.lastEnabled = s_blg.enable.integer;
		G_LogPrintf("WolfGuard: global ban list %s (wg_banlist %d)\n",
		            s_blg.enable.integer ? "enabled" : "disabled", s_blg.enable.integer);
		if (s_blg.enable.integer && !s_blg.list.serial[0])
		{
			wg_BlgLoadDisk();
			s_blg.lastCheck = 0;   /* fetch right away */
		}
		wg_BlgPublish();
		if (s_blg.enable.integer)
		{
			/* Players who joined while the list was off. */
			wg_BlgKickListed();
		}
	}
	if (!s_blg.enable.integer)
	{
		return;
	}
	/* A list that runs out while the server is up: stop enforcing it
	 * and say so once. */
	if (s_blg.list.serial[0] && !WG_Bl_Active(&s_blg.list, now) && !s_blg.expiredWarned)
	{
		s_blg.expiredWarned = 1;
		G_LogPrintf("WolfGuard: [warn] global ban list serial %s expired - not enforced until a "
		            "fresh list is downloaded\n", s_blg.list.serial);
		wg_BlgPublish();
	}
	if (!s_blg.job && now >= s_blg.lastCheck + (unsigned long)s_blg.interval.integer)
	{
		wg_BlgStartFetch();
	}
}

/* ------------------------------------------------------------------ */
/* Console commands                                                    */
/* ------------------------------------------------------------------ */

/* Why two commands and not "wg_banlist [refresh]": the engine looks up
 * a cvar of the typed name BEFORE it hands the line to the game
 * (Cmd_ExecuteString -> Cvar_Command -> game ConsoleCommand), so with
 * the cvar wg_banlist a game command of the same name could never run.
 * "wg_banlist" alone therefore just shows the cvar, and "wg_banlist
 * refresh" would SET the cvar to "refresh" — which WG_BlG_Frame
 * catches and turns into a refresh (restoring the value 1), so the
 * intuitive spelling still works and can never disable the list by
 * accident. */

static void wg_BlgRefresh(void)
{
	if (!s_blg.inited || !s_blg.enable.integer)
	{
		G_Printf("wg_banlist: the global ban list is off (wg_banlist 0)\n");
		return;
	}
	if (s_blg.job)
	{
		G_Printf("wg_banlist: a download is already running\n");
		return;
	}
	/* Forget the last error so the result of this attempt is logged
	 * even if it is the same failure again. */
	s_blg.lastErr[0] = '\0';
	wg_BlgStartFetch();
	G_Printf("wg_banlist: download started (%s); the result is logged\n", s_blg.url);
}

void WG_BlG_StatusCmd(void)
{
	WG_BlG_PrintStatus();
}

void WG_BlG_RefreshCmd(void)
{
	wg_BlgRefresh();
}

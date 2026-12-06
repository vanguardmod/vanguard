/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 *
 * VanguardMod is built on ETLegacy (https://www.etlegacy.com),
 * which is licensed under GPL-3.0-or-later.
 */

/*
 * g_vg_admin.c — game glue of the VanguardMod admin system (design:
 * docs/ADMIN.md; decisions live in the SDK-free core
 * g_vg_admin_core.c, which tests/admin/ pins).
 *
 * What this file does
 * -------------------
 *  - Loads the levels file (vg_adminlevels) and the database
 *    (vg_admindb) at every map start and on !readconfig; writes the
 *    database atomically after every change.
 *  - Knows every connected player's identity (guid_sha256, computed
 *    from cl_guid by the same function WolfGuard and /vg_link use) and
 *    admin level.
 *  - Refuses locally banned players in ClientConnect, restores mutes on
 *    connect, lifts timed mutes, greets admins.
 *  - Dispatches commands from chat ("!kick ..."), the client console
 *    ("/!kick ...") and the server console/rcon ("!kick ...",
 *    "vg_adm kick ...", "vg_admin_setlevel ...") with permission check,
 *    rate limit, buffered replies and logging.
 *  - Implements the basic commands (help, admintest, time, listplayers,
 *    setlevel, levlist, levinfo, readconfig). The moderation and match
 *    commands are in g_vg_admin_cmds.c.
 *  - Phase 2: keeps the name history (vg_AdminDB_TouchPlayer at every
 *    ClientBegin and on name changes, saved lazily), resolves "#id"
 *    targets of players who are not connected, and serves the in-game
 *    admin menu (vgadm_perms / vgadm_list, bg_vg_admin_proto.h) and
 *    the "/ac" admin chat shortcut.
 *
 * State lives in file-static variables, like g_vg_link.c: the module
 * is reloaded on every map change, so everything is rebuilt in
 * vg_Admin_Init and in the ClientConnect calls the engine repeats for
 * every connected player after a map change.
 */

#include "g_vg_admin_local.h"
#include "g_vg_link_core.h"          /* vg_Link_GuidValid / vg_Link_GuidHash */
#include "wolfguard/wg_messages.h"   /* WG_Msg_FormatUtc(Ceil)               */

#include <time.h>                    /* time(): vg_Admin_Now (see there)    */

/* Default file names; also used when a cvar holds an unsafe name. */
#define VG_ADMIN_DEF_LEVELS  "vg_adminlevels.cfg"
#define VG_ADMIN_DEF_DB      "vg_admin.db"

/* Read chunk for the files (any file size works, see vg_admin_load). */
#define VG_ADMIN_READ_CHUNK  4096

/* Per-slot state. */
typedef struct
{
	char            id[VG_ADMIN_ID_LEN + 1]; /* guid_sha256, "" = none      */
	int             level;
	vg_admin_rate_t rate;
	qboolean        rateWarned;              /* log the flood only once    */
	qboolean        greetPending;            /* first connect: greet in Begin */
	int             localWarns;              /* warnings of id-less players */
	/* phase 2 */
	char            lastName[VG_ADMIN_NAME_MAX]; /* name last put into the
	                                          * history ("" = not yet)  */
	int             nextReport;              /* level.time from which the
	                                          * next !report is allowed  */
	int             nextList;                /* level.time from which the
	                                          * next vgadm_list is served */
	int             nextBans;                /* v0.12.0: same for vgadm_bans */
} vg_admin_slot_t;

/* !report cooldown per player: one report per 30 s is plenty for a
 * real incident and keeps a troll from flooding the admins. */
#define VG_ADMIN_REPORT_COOLDOWN_MS 30000
/* vgadm_list cooldown: the menu asks on open and on "refresh"; more
 * than one answer per second is never needed. */
#define VG_ADMIN_LIST_COOLDOWN_MS   1000
/* Lazy save of the name history: at most once per minute while it has
 * unsaved changes (it changes at every ClientBegin; writing the whole
 * database for each would be wasteful), plus at shutdown. */
#define VG_ADMIN_HISTORY_SAVE_MS    60000

static vg_admin_db_t   vg_admin_db;
static vg_admin_slot_t vg_admin_slots[MAX_CLIENTS];

/* qfalse while the database file exists but could not be read: saving
 * would then replace real data by an empty table. See vg_Admin_SaveDB. */
static qboolean vg_admin_dbWritable;

/* level.time of the next timed-mute check (once per second is plenty). */
static int vg_admin_nextMuteCheck;

/* Phase 2: the name history has changes that are not on disk yet, and
 * the level.time from which the next lazy save may happen. */
static qboolean vg_admin_historyDirty;
static int      vg_admin_nextHistorySave;

/* Basic commands of this file; see vg_admin_cmdTable. */
static void vg_admin_cmdHelp(vg_admin_ctx_t *ctx);
static void vg_admin_cmdAdmintest(vg_admin_ctx_t *ctx);
static void vg_admin_cmdTime(vg_admin_ctx_t *ctx);
static void vg_admin_cmdListplayers(vg_admin_ctx_t *ctx);
static void vg_admin_cmdSetlevel(vg_admin_ctx_t *ctx);
static void vg_admin_cmdLevlist(vg_admin_ctx_t *ctx);
static void vg_admin_cmdLevinfo(vg_admin_ctx_t *ctx);
static void vg_admin_cmdReadconfig(vg_admin_ctx_t *ctx);

/* Help texts: VG_N_-marked for the .pot, sent with vg_TrStr by !help
 * (docs/I18N.md). */
static const vg_admin_cmd_t vg_admin_baseCmds[] =
{
	{ "help",        VG_PERM_HELP,        vg_admin_cmdHelp,        "[command]",         VG_N_("list the commands you may use, or show one") },
	{ "admintest",   VG_PERM_ADMINTEST,   vg_admin_cmdAdmintest,   "",                  VG_N_("show everybody your admin level") },
	{ "time",        VG_PERM_TIME,        vg_admin_cmdTime,        "",                  VG_N_("show the server time") },
	{ "listplayers", VG_PERM_LISTPLAYERS, vg_admin_cmdListplayers, "",                  VG_N_("slot, level, short id, team and name of every player") },
	{ "setlevel",    VG_PERM_SETLEVEL,    vg_admin_cmdSetlevel,    "<player|#id> <level>", VG_N_("set the admin level of a player (#id also for stored admins who are offline)") },
	{ "levlist",     VG_PERM_LEVLIST,     vg_admin_cmdLevlist,     "",                  VG_N_("list the admin levels") },
	{ "levinfo",     VG_PERM_LEVLIST,     vg_admin_cmdLevinfo,     "<level>",           VG_N_("permissions of one level") },
	{ "readconfig",  VG_PERM_READCONFIG,  vg_admin_cmdReadconfig,  "",                  VG_N_("reload the levels file and the admin database") }
};

#define VG_ADMIN_NUM_BASE ((int)(sizeof(vg_admin_baseCmds) / sizeof(vg_admin_baseCmds[0])))

/* ------------------------------------------------------------------ */
/* Command table lookup                                                */
/* ------------------------------------------------------------------ */

/* Total number of commands (base + moderation + fun mode, v0.13.0). */
static int vg_admin_numCmds(void)
{
	return VG_ADMIN_NUM_BASE + vg_admin_numModCmds + vg_admin_numFunCmds;
}

/* Command i of the combined table: base, then moderation, then the
 * fun-mode commands (g_vg_fun_admin.c) — !help lists them in this
 * order. */
static const vg_admin_cmd_t *vg_admin_cmdAt(int i)
{
	if (i < VG_ADMIN_NUM_BASE)
	{
		return &vg_admin_baseCmds[i];
	}
	i -= VG_ADMIN_NUM_BASE;
	if (i < vg_admin_numModCmds)
	{
		return &vg_admin_modCmds[i];
	}
	return &vg_admin_funCmds[i - vg_admin_numModCmds];
}

static const vg_admin_cmd_t *vg_admin_findCmd(const char *name)
{
	int i;

	for (i = 0; i < vg_admin_numCmds(); i++)
	{
		if (!Q_stricmp(vg_admin_cmdAt(i)->name, name))
		{
			return vg_admin_cmdAt(i);
		}
	}
	return NULL;
}

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

vg_admin_db_t *vg_Admin_DB(void)
{
	return &vg_admin_db;
}

int vg_Admin_Now(void)
{
	/* Wall clock straight from the C library (Unix seconds are UTC by
	 * definition). Do NOT use the return value of trap_RealTime: the
	 * engine's Com_RealTime returns a success flag (1), not the time.
	 * Found in the v0.10.0 real-client test: every admin log line was
	 * stamped 1970-01-01T00:00:01Z, and because "now" never advanced,
	 * timed bans/mutes never expired and warnings never aged out (same
	 * bug as wg_players.c, fixed there in v0.9.0). */
	time_t t = time(NULL);

	return t > 0 ? (int)t : 0;
}

int vg_Admin_ExpiryFrom(int now, int secs)
{
	/* Durations are capped at 10 years by the parser; this guards the
	 * sum anyway, so a corrupt clock can never wrap an end time into
	 * the past (= "already expired") or to 0 (= "permanent"). */
	if (secs <= 0)
	{
		return 0;
	}
	if (now > 2147483647 - secs)
	{
		return 2147483647;
	}
	return now + secs;
}

qboolean vg_Admin_IsConsole(const vg_admin_ctx_t *ctx)
{
	return ctx->clientNum < 0 ? qtrue : qfalse;
}

qboolean vg_Admin_Has(const vg_admin_ctx_t *ctx, int perm)
{
	if (vg_Admin_IsConsole(ctx))
	{
		return qtrue;
	}
	return vg_AdminDB_LevelHasPerm(&vg_admin_db, ctx->level, perm) ? qtrue : qfalse;
}

const char *vg_Admin_SlotId(int slot)
{
	return (slot >= 0 && slot < MAX_CLIENTS) ? vg_admin_slots[slot].id : "";
}

int vg_Admin_SlotLevel(int slot)
{
	return (slot >= 0 && slot < MAX_CLIENTS) ? vg_admin_slots[slot].level : 0;
}

void vg_Admin_RefreshSlot(int slot)
{
	if (slot >= 0 && slot < MAX_CLIENTS)
	{
		vg_admin_slots[slot].level = vg_AdminDB_LevelOf(&vg_admin_db, vg_admin_slots[slot].id);
	}
}

void vg_Admin_SlotName(int slot, char *out, int size)
{
	if (slot < 0 || slot >= MAX_CLIENTS)
	{
		Q_strncpyz(out, "?", size);
		return;
	}
	vg_Admin_Sanitize(level.clients[slot].pers.netname, out, size);
}

int vg_Admin_BumpLocalWarn(int slot)
{
	if (slot < 0 || slot >= MAX_CLIENTS)
	{
		return 0;
	}
	return ++vg_admin_slots[slot].localWarns;
}

/* Level name for messages ("" if the level is not defined). */
static const char *vg_admin_levelName(int lvl)
{
	int i = vg_AdminDB_FindLevel(&vg_admin_db, lvl);

	return i >= 0 ? vg_admin_db.levels[i].name : "";
}

/* A file-name cvar, or its default when the value is unsafe (see
 * vg_Admin_SafeFileName: the engine aborts the server on some names). */
static const char *vg_admin_fileName(const vmCvar_t *cv, const char *cvarName, const char *def)
{
	if (vg_Admin_SafeFileName(cv->string))
	{
		return cv->string;
	}
	G_Printf("^3vg_admin: %s \"%s\" is not a safe file name, using \"%s\"\n", cvarName, cv->string, def);
	return def;
}

/* ------------------------------------------------------------------ */
/* Output                                                              */
/* ------------------------------------------------------------------ */

qboolean vg_Admin_PanelClient(int slot)
{
	char userinfo[MAX_INFO_STRING];

	if (slot < 0 || slot >= MAX_CLIENTS || level.clients[slot].pers.connected == CON_DISCONNECTED
	    || (g_entities[slot].r.svFlags & SVF_BOT))
	{
		return qfalse;
	}
	/* cgame (v0.12.0+) registers the USERINFO cvar cg_vgadmpanel "1";
	 * the engine sends it with the userinfo, so the server knows the
	 * client understands vgadm_out / vgadm_chat / vgadm_ban without a
	 * handshake (a client command would be dropped before ClientBegin,
	 * and the flag would have to be renewed on every map). Read on
	 * demand: only admin output asks, a few times per command. */
	trap_GetUserinfo(slot, userinfo, sizeof(userinfo));
	return Q_atoi(Info_ValueForKey(userinfo, "cg_vgadmpanel")) >= 1 ? qtrue : qfalse;
}

void vg_Admin_Flush(vg_admin_ctx_t *ctx)
{
	if (ctx->outLen <= 0)
	{
		return;
	}
	if (vg_Admin_IsConsole(ctx))
	{
		/* G_Printf goes to the server console and, for rcon, back to
		 * the rcon client. One call per line: the engine's rcon
		 * redirect buffer is only 240 bytes (SV_OUTPUTBUF_LENGTH in
		 * sv_main.c) and silently cuts a longer single print, but it
		 * flushes between prints.
		 * i18n: the buffer holds vg_Tr segments; the console has no
		 * cgame to decode them, so render plain English first (never
		 * longer than the encoded text, so it fits ctx->out). */
		char *line = ctx->out;

		Q_strncpyz(ctx->out, vg_TrEnglish(ctx->out), sizeof(ctx->out));

		while (*line)
		{
			char *nl = strchr(line, '\n');

			if (nl)
			{
				*nl = '\0';
			}
			G_Printf("%s\n", line);
			if (!nl)
			{
				break;
			}
			line = nl + 1;
		}
	}
	else
	{
		trap_SendServerCommand(ctx->clientNum, va("print \"%s\"", ctx->out));
		/* v0.12.0 admin panel: the same chunk once more as
		 * "vgadm_out <command> "<text>"", so the panel can show the
		 * result of every action of the menu (and of typed commands)
		 * without the console. Only for a cgame that announced it
		 * (cg_vgadmpanel), so older clients never see an unknown
		 * command. ctx->out is already quote-free (vg_Admin_Reply)
		 * and at most VG_ADMIN_OUT_CHUNK + one line, so the command
		 * stays below the engine's 1022-byte limit like the print.
		 * Every chunk costs a second reliable command; the biggest
		 * reply (!help) has three chunks, far from the 64 slots. */
		if (vg_Admin_PanelClient(ctx->clientNum))
		{
			const char *name = ctx->args.argc > 0 ? ctx->args.argv[0] : "";

			trap_SendServerCommand(ctx->clientNum, va("vgadm_out %s \"%s\"", vg_AdmProto_ValidCmdName(name) ? name : "-", ctx->out));
		}
	}
	ctx->outLen = 0;
	ctx->out[0] = '\0';
}

void QDECL vg_Admin_Reply(vg_admin_ctx_t *ctx, const char *fmt, ...)
{
	va_list argptr;
	char    line[512];
	int     i;
	int     len;

	/* i18n: the format is the msgid. A sentence becomes a vg_Tr
	 * segment that the player's cgame translates; table rows without
	 * words stay plain text (bg_vg_i18n.h). Callers need no change. */
	va_start(argptr, fmt);
	vg_TrEncodeV(line, sizeof(line), fmt, argptr);
	va_end(argptr);

	/* The reply ends up inside print "...": a '"' would end the string
	 * early and let the rest be parsed as further arguments. Values are
	 * sanitised already; this is the last line of defence for any
	 * format string that slips through. */
	for (i = 0; line[i]; i++)
	{
		if (line[i] == '"')
		{
			line[i] = '\'';
		}
	}
	len = (int)strlen(line);
	if (ctx->outLen + len + 1 > VG_ADMIN_OUT_CHUNK)
	{
		vg_Admin_Flush(ctx);
	}
	Q_strcat(ctx->out, sizeof(ctx->out), line);
	Q_strcat(ctx->out, sizeof(ctx->out), "\n");
	ctx->outLen = (int)strlen(ctx->out);
}

void QDECL vg_Admin_Announce(const char *fmt, ...)
{
	va_list argptr;
	char    msg[512];
	int     i;

	/* i18n: encoded like vg_Admin_Reply; every client translates the
	 * chat line into its own language. */
	va_start(argptr, fmt);
	vg_TrEncodeV(msg, sizeof(msg), fmt, argptr);
	va_end(argptr);

	for (i = 0; msg[i]; i++)
	{
		if (msg[i] == '"')
		{
			msg[i] = '\'';
		}
	}
	/* "chat" so it lands in the chat area where players look; the
	 * console copy keeps it in the server log. */
	trap_SendServerCommand(-1, va("chat \"%s\"", msg));
	G_Printf("vg_admin: %s\n", vg_TrEnglish(msg));  /* console: English */
}

/* ------------------------------------------------------------------ */
/* Logging                                                             */
/* ------------------------------------------------------------------ */

/* "2026-12-05T14:03:11Z" for a Unix time. WG_Msg_FormatUtc gives
 * "YYYY-MM-DD HH:MM" without a time-zone database (localtime/gmtime
 * differ between platforms); seconds are added here. */
static void vg_admin_isoTime(int t, char *out, int size)
{
	char base[32];

	if (WG_Msg_FormatUtc((unsigned long)t, base, sizeof(base)) != 0)
	{
		Q_strncpyz(out, "?", size);
		return;
	}
	base[10] = 'T';
	Com_sprintf(out, size, "%s:%02dZ", base, t % 60);
}

/* One log line; tname/tid NULL = no target. Since phase 2 shared by
 * vg_Admin_Log (connected target) and vg_Admin_LogId (offline target,
 * e.g. an offline !ban): both write the same format, the target is
 * always the sanitised name and the SHORT id. */
static void vg_admin_logLine(const vg_admin_ctx_t *ctx, const char *result, const char *tnameIn, const char *tid, const char *detail)
{
	char         when[32];
	char         line[1024];
	char         tname[VG_ADMIN_NAME_MAX];
	char         det[VG_ADMIN_REASON_MAX];
	const char   *cmd = ctx->args.argc > 0 ? ctx->args.argv[0] : "?";
	fileHandle_t f;

	vg_admin_isoTime(vg_Admin_Now(), when, sizeof(when));
	vg_Admin_Sanitize(detail ? detail : "", det, sizeof(det));

	if (tnameIn && tid)
	{
		vg_Admin_Sanitize(tnameIn, tname, sizeof(tname));
		Com_sprintf(line, sizeof(line), "%s %s %s actor=\"%s\" actor_id=%s level=%d target=\"%s\" target_id=%s args=\"%s\"\n",
		            when, cmd, result, ctx->name, ctx->shortId,
		            vg_Admin_IsConsole(ctx) ? -1 : ctx->level, tname, tid, det);
	}
	else
	{
		Com_sprintf(line, sizeof(line), "%s %s %s actor=\"%s\" actor_id=%s level=%d args=\"%s\"\n",
		            when, cmd, result, ctx->name, ctx->shortId,
		            vg_Admin_IsConsole(ctx) ? -1 : ctx->level, det);
	}

	/* games.log: same line without the time stamp (G_LogPrintf adds
	 * its own), so existing log parsers see admin actions. */
	G_LogPrintf("vg_admin: %s", line + strlen(when) + 1);

	if (!vg_adminlog.string[0])
	{
		return;   /* admin log switched off */
	}
	if (!vg_Admin_SafeFileName(vg_adminlog.string))
	{
		return;   /* reported at map start, see vg_Admin_Init */
	}
	/* Opened per line: admin actions are rare, and an open handle
	 * would have to survive map changes (it cannot; the module is
	 * reloaded). FS_APPEND creates the file if needed. */
	if (trap_FS_FOpenFile(vg_adminlog.string, &f, FS_APPEND) < 0 || !f)
	{
		return;
	}
	trap_FS_Write(line, (int)strlen(line), f);
	trap_FS_FCloseFile(f);
}

void vg_Admin_Log(const vg_admin_ctx_t *ctx, const char *result, int target, const char *detail)
{
	char tname[VG_ADMIN_NAME_MAX];
	char tid[VG_ADMIN_SHORTID_LEN + 1];

	if (target < 0)
	{
		vg_admin_logLine(ctx, result, NULL, NULL, detail);
		return;
	}
	vg_Admin_SlotName(target, tname, sizeof(tname));
	vg_Admin_ShortId(vg_Admin_SlotId(target), tid);
	vg_admin_logLine(ctx, result, tname, tid, detail);
}

void vg_Admin_LogId(const vg_admin_ctx_t *ctx, const char *result, const char *id, const char *name, const char *detail)
{
	char tid[VG_ADMIN_SHORTID_LEN + 1];

	vg_Admin_ShortId(id, tid);   /* never the full id in a log */
	vg_admin_logLine(ctx, result, name ? name : "", tid, detail);
}

/* ------------------------------------------------------------------ */
/* Files                                                               */
/* ------------------------------------------------------------------ */

/* Feed a file through the core parser line by line. Returns qfalse if
 * the file does not exist (or cannot be opened), qtrue otherwise; the
 * parser's error count tells how clean it was. */
static qboolean vg_admin_load(const char *name, vg_admin_parser_t *p)
{
	fileHandle_t f;
	int          len;
	int          done = 0;
	char         chunk[VG_ADMIN_READ_CHUNK];
	char         line[VG_ADMIN_LINE_MAX];
	int          n = 0;

	vg_AdminDB_ParseBegin(p);
	len = trap_FS_FOpenFile(name, &f, FS_READ);
	if (len < 0 || !f)
	{
		return qfalse;
	}
	while (done < len)
	{
		int want = len - done;
		int i;

		if (want > (int)sizeof(chunk))
		{
			want = (int)sizeof(chunk);
		}
		trap_FS_Read(chunk, want, f);
		done += want;
		for (i = 0; i < want; i++)
		{
			if (chunk[i] == '\n')
			{
				line[n] = '\0';
				vg_AdminDB_ParseLine(&vg_admin_db, p, line);
				n = 0;
			}
			else if (n < (int)sizeof(line) - 1)
			{
				line[n++] = chunk[i];
			}
			/* Longer lines are cut; the parser sees the start, which
			 * is all a valid line can need (values are bounded). */
		}
	}
	if (n > 0)
	{
		line[n] = '\0';
		vg_AdminDB_ParseLine(&vg_admin_db, p, line);
	}
	trap_FS_FCloseFile(f);
	vg_AdminDB_ParseEnd(&vg_admin_db, p);
	return qtrue;
}

/* Writer context: buffer lines and write in large blocks. */
typedef struct
{
	fileHandle_t f;
	char         buf[8192];
	int          len;
	qboolean     failed;
} vg_admin_writer_t;

static void vg_admin_writerFlush(vg_admin_writer_t *w)
{
	if (w->len > 0)
	{
		if (trap_FS_Write(w->buf, w->len, w->f) != w->len)
		{
			w->failed = qtrue;
		}
		w->len = 0;
	}
}

static void vg_admin_writeLine(void *ctx, const char *line)
{
	vg_admin_writer_t *w = (vg_admin_writer_t *)ctx;
	int               l  = (int)strlen(line);

	if (w->len + l > (int)sizeof(w->buf))
	{
		vg_admin_writerFlush(w);
	}
	if (l > (int)sizeof(w->buf))
	{
		return;   /* cannot happen: lines are < VG_ADMIN_LINE_MAX */
	}
	memcpy(w->buf + w->len, line, (size_t)l);
	w->len += l;
}

/* Write the data part (levels = qfalse) or the levels to a file name
 * directly. Returns qtrue on success. */
static qboolean vg_admin_writeFile(const char *name, qboolean levels)
{
	vg_admin_writer_t w;

	memset(&w, 0, sizeof(w));
	if (trap_FS_FOpenFile(name, &w.f, FS_WRITE) < 0 || !w.f)
	{
		return qfalse;
	}
	if (levels)
	{
		vg_AdminDB_WriteLevels(&vg_admin_db, vg_admin_writeLine, &w);
	}
	else
	{
		vg_AdminDB_WriteData(&vg_admin_db, vg_admin_writeLine, &w);
	}
	vg_admin_writerFlush(&w);
	trap_FS_FCloseFile(w.f);
	return w.failed ? qfalse : qtrue;
}

/* ------------------------------------------------------------------ */
/* v0.16.0: safe rewrite of a configuration file (levels, banners)     */
/* ------------------------------------------------------------------ */

/* Adapter: lets vg_Admin_WriteTextFile hand its buffered writer to an
 * emitter that only knows vg_admin_writefn_t. */
static void vg_admin_emitLevels(vg_admin_writefn_t fn, void *fnCtx, void *unused)
{
	(void)unused;
	vg_AdminDB_WriteLevels(&vg_admin_db, fn, fnCtx);
}

/* Copy a file byte for byte (the backup). qtrue on success. */
static qboolean vg_admin_copyFile(const char *from, const char *to)
{
	fileHandle_t in;
	fileHandle_t out;
	int          len  = trap_FS_FOpenFile(from, &in, FS_READ);
	int          done = 0;
	qboolean     ok   = qtrue;
	char         chunk[VG_ADMIN_READ_CHUNK];

	if (len < 0 || !in)
	{
		return qfalse;
	}
	if (trap_FS_FOpenFile(to, &out, FS_WRITE) < 0 || !out)
	{
		trap_FS_FCloseFile(in);
		return qfalse;
	}
	while (done < len)
	{
		int want = len - done > (int)sizeof(chunk) ? (int)sizeof(chunk) : len - done;

		trap_FS_Read(chunk, want, in);
		if (trap_FS_Write(chunk, want, out) != want)
		{
			ok = qfalse;
			break;
		}
		done += want;
	}
	trap_FS_FCloseFile(in);
	trap_FS_FCloseFile(out);
	return ok;
}

qboolean vg_Admin_WriteTextFile(const char *name, vg_admin_emit_fn emit, void *emitCtx, char *err, int errSize)
{
	vg_admin_writer_t w;
	fileHandle_t      f;
	char              tmp[MAX_QPATH];
	int               len;

	err[0] = '\0';
	if (!vg_Admin_SafeFileName(name))
	{
		Q_strncpyz(err, va("\"%s\" is not a safe file name", name), errSize);
		return qfalse;
	}

	/* 1. Read-only check. The engine's FS calls cannot stat a file,
	 * and the temp file + rename below would happily replace a file
	 * the owner made read-only on purpose (rename(2) only needs a
	 * writable directory). Opening the existing file for APPEND fails
	 * exactly when it is not writable, and writes nothing. */
	len = trap_FS_FOpenFile(name, &f, FS_READ);
	if (len >= 0 && f)
	{
		trap_FS_FCloseFile(f);
		if (trap_FS_FOpenFile(name, &f, FS_APPEND) < 0 || !f)
		{
			Q_strncpyz(err, va("%s is read-only", name), errSize);
			return qfalse;
		}
		trap_FS_FCloseFile(f);

		/* 2. Timestamped backup of the file as it is now:
		 * "<name>.YYYYMMDD-HHMM.bak" next to it. At most one per
		 * minute, and an existing one is kept: a burst of GUI clicks
		 * (one save each) then leaves the state from BEFORE the
		 * burst, which is the one an owner wants back. The game module
		 * cannot delete files (no FS delete syscall), so old backups
		 * stay until the owner removes them (docs/ADMIN.md). */
		{
			qtime_t t;
			char    bak[MAX_QPATH];

			trap_RealTime(&t);
			Com_sprintf(bak, sizeof(bak), "%s.%04d%02d%02d-%02d%02d.bak", name,
			            t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min);
			if (trap_FS_FOpenFile(bak, &f, FS_READ) >= 0 && f)
			{
				trap_FS_FCloseFile(f);
			}
			else if (!vg_admin_copyFile(name, bak))
			{
				Q_strncpyz(err, va("could not write the backup %s", bak), errSize);
				return qfalse;
			}
		}
	}

	/* 3. Atomic replace, like vg_Admin_SaveDB: write a temp file, then
	 * rename it over the old one. A full disk or a crash leaves the
	 * old file intact. */
	Com_sprintf(tmp, sizeof(tmp), "%s.tmp", name);
	memset(&w, 0, sizeof(w));
	if (trap_FS_FOpenFile(tmp, &w.f, FS_WRITE) < 0 || !w.f)
	{
		Q_strncpyz(err, va("could not write %s (no permission?)", tmp), errSize);
		return qfalse;
	}
	emit(vg_admin_writeLine, &w, emitCtx);
	vg_admin_writerFlush(&w);
	trap_FS_FCloseFile(w.f);
	if (w.failed)
	{
		Q_strncpyz(err, va("could not write %s (disk full?)", tmp), errSize);
		return qfalse;
	}
	trap_FS_Rename(tmp, name);
	return qtrue;
}

qboolean vg_Admin_SaveLevels(char *err, int errSize)
{
	return vg_Admin_WriteTextFile(vg_admin_fileName(&vg_adminlevels, "vg_adminlevels", VG_ADMIN_DEF_LEVELS),
	                              vg_admin_emitLevels, NULL, err, errSize);
}

const char *vg_Admin_LevelsFileName(void)
{
	return vg_admin_fileName(&vg_adminlevels, "vg_adminlevels", VG_ADMIN_DEF_LEVELS);
}

qboolean vg_Admin_SaveDB(void)
{
	const char *name = vg_admin_fileName(&vg_admindb, "vg_admindb", VG_ADMIN_DEF_DB);
	char       tmp[MAX_QPATH];

	if (!vg_admin_dbWritable)
	{
		G_Printf("^1vg_admin: NOT saving %s: it could not be read at load time. Fix the file and run !readconfig.\n", name);
		return qfalse;
	}
	/* Atomic replace: a crash or a full disk during the write leaves
	 * the old file intact. FS_Rename overwrites on POSIX (rename(2) is
	 * atomic there) and falls back to copy+delete on Windows. */
	Com_sprintf(tmp, sizeof(tmp), "%s.tmp", name);
	if (!vg_admin_writeFile(tmp, qfalse))
	{
		G_Printf("^1vg_admin: could not write %s (disk full or no permission?)\n", tmp);
		return qfalse;
	}
	trap_FS_Rename(tmp, name);
	/* Every save writes the whole database, history included. */
	vg_admin_historyDirty = qfalse;
	return qtrue;
}

/* (Re)load both files into vg_admin_db and refresh every slot's level.
 * Prints a short report to the server console. */
static void vg_admin_loadAll(void)
{
	const char        *lname = vg_admin_fileName(&vg_adminlevels, "vg_adminlevels", VG_ADMIN_DEF_LEVELS);
	const char        *dname = vg_admin_fileName(&vg_admindb, "vg_admindb", VG_ADMIN_DEF_DB);
	vg_admin_parser_t p;
	int               i;
	int               pruned;
	int               warnSecs = 0;

	vg_AdminDB_Clear(&vg_admin_db);

	/* Levels: configuration, written by the mod only when missing. */
	if (!vg_admin_load(lname, &p))
	{
		vg_AdminDB_DefaultLevels(&vg_admin_db);
		if (vg_admin_writeFile(lname, qtrue))
		{
			G_Printf("vg_admin: wrote default levels to %s\n", lname);
		}
	}
	else
	{
		if (p.errors)
		{
			G_Printf("^3vg_admin: %s: %d problem(s), first: %s\n", lname, p.errors, p.firstError);
		}
		if (vg_admin_db.numLevels == 0)
		{
			/* An empty levels file would leave even !help unusable;
			 * the defaults only grant harmless commands to level 0. */
			G_Printf("^3vg_admin: %s defines no level, using the built-in defaults\n", lname);
			vg_AdminDB_DefaultLevels(&vg_admin_db);
		}
	}

	/* Database. A missing file is normal (fresh install): it is
	 * created on the first change. The engine cannot tell "missing"
	 * from "unreadable" (both are -1), so the guard against turning a
	 * read problem into data loss is on the content: a file that
	 * yields errors and not a single valid record is most likely not
	 * an admin database at all (wrong vg_admindb, damaged file), and
	 * saving is disabled until the admin fixes it and runs
	 * !readconfig. */
	vg_admin_dbWritable = qtrue;
	if (vg_admin_load(dname, &p))
	{
		if (p.errors)
		{
			G_Printf("^3vg_admin: %s: %d problem(s), first: %s\n", dname, p.errors, p.firstError);
			if (vg_admin_db.numAdmins + vg_admin_db.numBans + vg_admin_db.numMutes + vg_admin_db.numWarns == 0)
			{
				vg_admin_dbWritable = qfalse;
				G_Printf("^1vg_admin: %s has errors and no valid record; it will NOT be overwritten until fixed (!readconfig)\n", dname);
			}
		}
		/* Keep the state as loaded in <db>.bak: one step of history
		 * for hand edits and tool mistakes. */
		if (vg_admin_dbWritable)
		{
			char bak[MAX_QPATH];

			Com_sprintf(bak, sizeof(bak), "%s.bak", dname);
			vg_admin_writeFile(bak, qfalse);
		}
	}

	/* Report admins whose level is not defined (they keep the number
	 * for protection but have no permissions). */
	for (i = 0; i < vg_admin_db.numAdmins; i++)
	{
		if (vg_AdminDB_FindLevel(&vg_admin_db, vg_admin_db.admins[i].level) < 0)
		{
			G_Printf("^3vg_admin: admin %.8s (%s) has undefined level %d: no permissions\n",
			         vg_admin_db.admins[i].id, vg_admin_db.admins[i].name, vg_admin_db.admins[i].level);
		}
	}

	if (vg_Admin_ParseDuration(vg_admin_warnexpire.string, &warnSecs) != 0)
	{
		warnSecs = 0;   /* "perm"/invalid: warnings never expire */
	}
	pruned = vg_AdminDB_Prune(&vg_admin_db, vg_Admin_Now(), warnSecs);
	/* Phase 2: retention of the name history (privacy: a visitor who
	 * does not come back is forgotten after vg_admin_historyexpire;
	 * "off" forgets everybody now and records nothing). */
	if (!vg_Admin_HistoryOn())
	{
		pruned                 += vg_admin_db.numPlayers;
		vg_admin_db.numPlayers  = 0;
	}
	else
	{
		int histSecs;

		if (vg_Admin_ParseDuration(vg_admin_historyexpire.string, &histSecs) != 0)
		{
			histSecs = 0;   /* "perm"/invalid: keep forever */
		}
		pruned += vg_AdminDB_PruneHistory(&vg_admin_db, vg_Admin_Now(), histSecs);
	}
	if (pruned > 0)
	{
		vg_Admin_SaveDB();
	}

	for (i = 0; i < MAX_CLIENTS; i++)
	{
		vg_Admin_RefreshSlot(i);
	}

	G_Printf("vg_admin: %d levels, %d admins, %d bans, %d mutes, %d warnings, %d known players (%s, %s)\n",
	         vg_admin_db.numLevels, vg_admin_db.numAdmins, vg_admin_db.numBans, vg_admin_db.numMutes,
	         vg_admin_db.numWarns, vg_admin_db.numPlayers, lname, dname);
}

/* ------------------------------------------------------------------ */
/* Life cycle hooks                                                    */
/* ------------------------------------------------------------------ */

void vg_Admin_Init(void)
{
	int i;

	/* v0.16.0: banners first - they work with vg_admin 0 as well, so
	 * they must load before the early return below. */
	vg_Banner_Init();
	for (i = 0; i < MAX_CLIENTS; i++)
	{
		vg_AdminGui_Reset(i);
	}
	memset(vg_admin_slots, 0, sizeof(vg_admin_slots));
	vg_admin_nextMuteCheck   = 0;
	vg_admin_historyDirty    = qfalse;
	vg_admin_nextHistorySave = 0;

	if (!vg_admin.integer)
	{
		/* Off: nothing is loaded, so nothing is enforced either. The
		 * database stays untouched on disk. */
		vg_AdminDB_Clear(&vg_admin_db);
		vg_admin_dbWritable = qfalse;
		G_Printf("vg_admin: admin system disabled (vg_admin 0)\n");
		return;
	}
	if (vg_adminlog.string[0] && !vg_Admin_SafeFileName(vg_adminlog.string))
	{
		G_Printf("^3vg_admin: vg_adminlog \"%s\" is not a safe file name, admin log disabled\n", vg_adminlog.string);
	}
	vg_admin_loadAll();
}

void vg_Admin_Frame(int levelTime)
{
	int      i;
	int      now;
	qboolean changed = qfalse;

	/* v0.16.0: the banner rotation runs with the admin system off too
	 * (banners are server presentation, not administration); only
	 * editing them needs vg_admin 1. */
	vg_Banner_Frame(levelTime);
	if (!vg_admin.integer)
	{
		return;
	}
	/* v0.16.0: paced sending of the BANNERS / LEVELS page lists. */
	vg_AdminGui_Frame();
	/* v0.14.0: Omni-bot state for !bot and the BOTS panel. Before the
	 * once-per-second gate below: it keeps its own timer, and right
	 * after a !bot change it polls sooner (300 ms) than that gate. */
	vg_AdminBot_Frame(levelTime);

	if (levelTime < vg_admin_nextMuteCheck)
	{
		return;
	}
	vg_admin_nextMuteCheck = levelTime + 1000;

	/* Phase 2: name changes during the map go into the history. Polled
	 * once per second instead of hooking ClientUserinfoChanged: no
	 * upstream code has to change, and a second of delay does not
	 * matter for a history. */
	if (vg_Admin_HistoryOn())
	{
		for (i = 0; i < MAX_CLIENTS; i++)
		{
			char nm[VG_ADMIN_NAME_MAX];

			if (level.clients[i].pers.connected != CON_CONNECTED || !vg_admin_slots[i].id[0]
			    || !vg_admin_slots[i].lastName[0])
			{
				continue;   /* lastName "" = not begun yet: Begin records */
			}
			vg_Admin_SlotName(i, nm, sizeof(nm));
			if (strcmp(nm, vg_admin_slots[i].lastName))
			{
				Q_strncpyz(vg_admin_slots[i].lastName, nm, sizeof(vg_admin_slots[i].lastName));
				if (vg_AdminDB_TouchPlayer(&vg_admin_db, vg_admin_slots[i].id, nm, vg_Admin_Now()) > 0)
				{
					vg_admin_historyDirty = qtrue;
				}
			}
		}
		if (vg_admin_historyDirty && levelTime >= vg_admin_nextHistorySave)
		{
			vg_admin_nextHistorySave = levelTime + VG_ADMIN_HISTORY_SAVE_MS;
			vg_Admin_SaveDB();
		}
	}

	if (vg_admin_db.numMutes == 0)
	{
		return;
	}

	/* Lift timed mutes that ran out: for the connected player (if any)
	 * clear the session flag, then drop the record. */
	now = vg_Admin_Now();
	for (i = 0; i < vg_admin_db.numMutes; )
	{
		vg_admin_rec_t *m = &vg_admin_db.mutes[i];

		if (m->expires != 0 && m->expires <= now)
		{
			int c;

			for (c = 0; c < MAX_CLIENTS; c++)
			{
				if (level.clients[c].pers.connected != CON_DISCONNECTED && !strcmp(vg_admin_slots[c].id, m->id)
				    && level.clients[c].sess.muted)
				{
					level.clients[c].sess.muted = qfalse;
					trap_SendServerCommand(c, va("cpm \"%s\"", vg_Tr("^2Your mute has expired")));  /* i18n */
					ClientUserinfoChanged(c);
				}
			}
			vg_AdminDB_RemoveMute(&vg_admin_db, m->id);
			changed = qtrue;
			continue;   /* the next record moved into slot i */
		}
		i++;
	}
	if (changed)
	{
		vg_Admin_SaveDB();
	}
}

char *vg_Admin_ClientConnect(int clientNum, qboolean firstTime, qboolean isBot)
{
	gclient_t       *client;
	vg_admin_slot_t *s;
	int             now;
	int             b;

	if (clientNum < 0 || clientNum >= MAX_CLIENTS)
	{
		return NULL;
	}
	client = &level.clients[clientNum];
	s      = &vg_admin_slots[clientNum];
	memset(s, 0, sizeof(*s));

	if (!vg_admin.integer)
	{
		return NULL;
	}

	/* Identity: bots and clients without a usable cl_guid have none
	 * (docs/ADMIN.md "Identity"). The raw GUID is never stored. */
	if (!isBot && vg_Link_GuidValid(client->pers.cl_guid))
	{
		if (vg_Link_GuidHash(client->pers.cl_guid, s->id) != 0)
		{
			s->id[0] = '\0';
		}
	}
	if (!s->id[0])
	{
		return NULL;
	}

	now = vg_Admin_Now();

	/* Local ban (this server's database), kept apart from WolfGuard's
	 * global bans: the caller asks WolfGuard right after this. The text
	 * names the source so the player knows whom to ask. */
	b = vg_AdminDB_FindBan(&vg_admin_db, s->id, now);
	if (b >= 0)
	{
		static char    msg[MAX_STRING_CHARS];
		vg_admin_rec_t *ban = &vg_admin_db.bans[b];
		char           until[40];

		if (ban->expires == 0)
		{
			Q_strncpyz(until, "permanently", sizeof(until));
		}
		else
		{
			char t[32];

			/* Rounded UP to the minute: never tell a player a time
			 * at which the ban is still active. */
			if (WG_Msg_FormatUtcCeil((unsigned long)ban->expires, t, sizeof(t)) != 0)
			{
				Q_strncpyz(t, "?", sizeof(t));
			}
			Com_sprintf(until, sizeof(until), "until %s UTC", t);
		}
		Com_sprintf(msg, sizeof(msg), "You are banned from this server (local ban #%d) %s.%s%s",
		            ban->num, until, ban->reason[0] ? " Reason: " : "", ban->reason);
		G_LogPrintf("vg_admin: refused client %d (local ban #%d, id %.8s)\n", clientNum, ban->num, s->id);
		s->id[0] = '\0';
		return msg;
	}

	s->level        = vg_AdminDB_LevelOf(&vg_admin_db, s->id);
	s->greetPending = firstTime;

	/* A mute survives reconnects: that is the point of storing it. */
	if (vg_AdminDB_FindMute(&vg_admin_db, s->id, now) >= 0)
	{
		client->sess.muted = qtrue;
	}
	return NULL;
}

void vg_Admin_ClientBegin(int clientNum)
{
	vg_admin_slot_t *s;
	int             li;
	char            name[VG_ADMIN_NAME_MAX];

	if (clientNum < 0 || clientNum >= MAX_CLIENTS)
	{
		return;
	}
	/* Phase 2: tell the client its level and commands (admin menu, tab
	 * completion) at every Begin — also with the system off (level 0,
	 * no commands), so a client never keeps an old map's state. */
	vg_Admin_SendPerms(clientNum);
	if (!vg_admin.integer)
	{
		return;
	}
	s = &vg_admin_slots[clientNum];

	/* Keep the stored name of admins current (for !levlist-like views
	 * and the database's readability). Saved only when it changed. */
	vg_Admin_SlotName(clientNum, name, sizeof(name));
	if (s->id[0] && vg_AdminDB_TouchName(&vg_admin_db, s->id, name))
	{
		vg_Admin_SaveDB();
	}

	/* Phase 2: name history (last seen, aliases). Saved lazily by
	 * vg_Admin_Frame / vg_Admin_Shutdown. */
	if (s->id[0] && vg_Admin_HistoryOn())
	{
		Q_strncpyz(s->lastName, name, sizeof(s->lastName));
		if (vg_AdminDB_TouchPlayer(&vg_admin_db, s->id, name, vg_Admin_Now()) > 0)
		{
			vg_admin_historyDirty = qtrue;
		}
	}

	if (!s->greetPending)
	{
		return;
	}
	s->greetPending = qfalse;
	li              = vg_AdminDB_FindLevel(&vg_admin_db, s->level);
	if (s->level > 0 && li >= 0 && vg_admin_db.levels[li].greeting[0])
	{
		char msg[VG_ADMIN_LINE_MAX];

		vg_Admin_FormatGreeting(vg_admin_db.levels[li].greeting, level.clients[clientNum].pers.netname,
		                        vg_admin_db.levels[li].name, msg, sizeof(msg));
		vg_Admin_Announce("%s", msg);
	}
}

void vg_Admin_Shutdown(void)
{
	if (vg_admin.integer && vg_admin_historyDirty)
	{
		vg_Admin_SaveDB();
	}
}

void vg_Admin_ClientDisconnect(int clientNum)
{
	if (clientNum >= 0 && clientNum < MAX_CLIENTS)
	{
		/* Phase 2: "last seen" is the time he left, not the time of
		 * his last map start. Only for players who began (lastName
		 * set): a refused or aborted connect is no visit. */
		vg_admin_slot_t *s = &vg_admin_slots[clientNum];

		/* v0.16.0: a list still being sent must not go to the next
		 * player in this slot. */
		vg_AdminGui_Reset(clientNum);

		if (vg_admin.integer && s->id[0] && s->lastName[0] && vg_Admin_HistoryOn())
		{
			char nm[VG_ADMIN_NAME_MAX];

			vg_Admin_SlotName(clientNum, nm, sizeof(nm));
			if (vg_AdminDB_TouchPlayer(&vg_admin_db, s->id, nm, vg_Admin_Now()) > 0)
			{
				vg_admin_historyDirty = qtrue;
			}
		}
		memset(&vg_admin_slots[clientNum], 0, sizeof(vg_admin_slots[clientNum]));
	}
}

/* ------------------------------------------------------------------ */
/* Targets                                                             */
/* ------------------------------------------------------------------ */

/* Match argument argIndex against every connecting or connected
 * player. Returns the match count; matches gets up to 8 slots. */
static int vg_admin_matchOnline(const char *arg, int *matches)
{
	vg_admin_cand_t cands[MAX_CLIENTS];
	char            names[MAX_CLIENTS][VG_ADMIN_NAME_MAX];
	int             n = 0;
	int             i;

	/* Every slot that is connecting or connected (a cheater can be
	 * removed before he finishes loading). */
	for (i = 0; i < MAX_CLIENTS; i++)
	{
		if (level.clients[i].pers.connected == CON_DISCONNECTED)
		{
			continue;
		}
		Q_strncpyz(names[n], level.clients[i].pers.netname, sizeof(names[n]));
		cands[n].slot = i;
		cands[n].name = names[n];
		cands[n].id   = vg_admin_slots[i].id;
		n++;
	}
	return vg_Admin_MatchTarget(arg, cands, n, matches, 8);
}

/* Shared message for "no single match" (count 0 or > 1); always
 * returns -1. */
static int vg_admin_noSingleMatch(vg_admin_ctx_t *ctx, int argIndex, int count, const int *matches)
{
	int i;

	if (count == 0)
	{
		char arg[64];

		vg_Admin_Sanitize(ctx->args.argv[argIndex], arg, sizeof(arg));
		vg_Admin_Reply(ctx, "^3!%s:^7 no player matches '%s' (use the slot number from !listplayers)", ctx->args.argv[0], arg);
		return -1;
	}
	/* Anti-impersonation: never guess. List the candidates with slot
	 * and short id so the admin can repeat the command unambiguously. */
	vg_Admin_Reply(ctx, "^3!%s:^7 %d players match, use the slot number:", ctx->args.argv[0], count);
	for (i = 0; i < count && i < 8; i++)
	{
		char nm[VG_ADMIN_NAME_MAX];
		char sid[VG_ADMIN_SHORTID_LEN + 1];

		vg_Admin_SlotName(matches[i], nm, sizeof(nm));
		vg_Admin_ShortId(vg_admin_slots[matches[i]].id, sid);
		vg_Admin_Reply(ctx, "  %2d  %-8s  %s^7", matches[i], sid, nm);
	}
	return -1;
}

int vg_Admin_Resolve(vg_admin_ctx_t *ctx, int argIndex, qboolean allowSelf)
{
	int matches[8];
	int count;

	if (argIndex >= ctx->args.argc)
	{
		vg_Admin_Reply(ctx, "^3!%s:^7 no player given", ctx->args.argv[0]);
		return -1;
	}
	count = vg_admin_matchOnline(ctx->args.argv[argIndex], matches);
	if (count != 1)
	{
		return vg_admin_noSingleMatch(ctx, argIndex, count, matches);
	}
	if (matches[0] == ctx->clientNum && !allowSelf)
	{
		vg_Admin_Reply(ctx, "^3!%s:^7 not on yourself", ctx->args.argv[0]);
		return -1;
	}
	return matches[0];
}

/* The protection rule for a level; prints and logs a refusal. who is
 * the display name, slot the target slot (-1 = offline, then id/name
 * go to the log). */
static qboolean vg_admin_protected(vg_admin_ctx_t *ctx, int targetLevel, int slot, const char *id, const char *who)
{
	qboolean immune = vg_AdminDB_LevelHasPerm(&vg_admin_db, targetLevel, VG_PERM_IMMUNE) ? qtrue : qfalse;

	if (vg_Admin_CanTarget(ctx->level, vg_Admin_IsConsole(ctx), targetLevel, immune))
	{
		return qfalse;
	}
	/* i18n: two whole sentences instead of a glued ", immune" (a
	 * translator must see the complete text, docs/I18N.md). */
	if (immune)
	{
		vg_Admin_Reply(ctx, "^3!%s:^7 %s^7 is protected (level %d, immune)", ctx->args.argv[0], who, targetLevel);
	}
	else
	{
		vg_Admin_Reply(ctx, "^3!%s:^7 %s^7 is protected (level %d)", ctx->args.argv[0], who, targetLevel);
	}
	if (slot >= 0)
	{
		vg_Admin_Log(ctx, "protected", slot, NULL);
	}
	else
	{
		vg_Admin_LogId(ctx, "protected", id, who, NULL);
	}
	return qtrue;
}

int vg_Admin_Target(vg_admin_ctx_t *ctx, int argIndex, qboolean allowSelf)
{
	int  t = vg_Admin_Resolve(ctx, argIndex, allowSelf);
	char nm[VG_ADMIN_NAME_MAX];

	if (t < 0 || t == ctx->clientNum)
	{
		return t;   /* self: only reached when allowSelf */
	}
	vg_Admin_SlotName(t, nm, sizeof(nm));
	if (vg_admin_protected(ctx, vg_admin_slots[t].level, t, NULL, nm))
	{
		return -1;
	}
	return t;
}

int vg_Admin_TargetAny(vg_admin_ctx_t *ctx, int argIndex, qboolean allowSelf, qboolean protect, int *slot, char id[VG_ADMIN_ID_LEN + 1])
{
	const char *arg;
	int        matches[8];
	int        count;
	int        n;

	*slot = -1;
	id[0] = '\0';
	if (argIndex >= ctx->args.argc)
	{
		vg_Admin_Reply(ctx, "^3!%s:^7 no player given", ctx->args.argv[0]);
		return VG_ADMIN_TGT_NONE;
	}
	arg = ctx->args.argv[argIndex];

	/* Connected players first, by exactly the phase 1 rules: an
	 * offline lookup only happens for a "#id" that matches nobody
	 * here, so it can never shadow a connected player. */
	count = vg_admin_matchOnline(arg, matches);
	if (count >= 1 || arg[0] != '#')
	{
		int t = protect ? vg_Admin_Target(ctx, argIndex, allowSelf) : vg_Admin_Resolve(ctx, argIndex, allowSelf);

		if (t < 0)
		{
			return VG_ADMIN_TGT_NONE;
		}
		*slot = t;
		Q_strncpyz(id, vg_admin_slots[t].id, VG_ADMIN_ID_LEN + 1);
		return VG_ADMIN_TGT_ONLINE;
	}

	n = vg_AdminDB_FindIdPrefix(&vg_admin_db, arg, id);
	if (n == 0)
	{
		char a[72];

		vg_Admin_Sanitize(arg, a, sizeof(a));
		vg_Admin_Reply(ctx, "^3!%s:^7 nobody here or in the database matches '%s' (offline players need at least %d hex digits of the id)",
		               ctx->args.argv[0], a, VG_ADMIN_OFFLINE_ID_MIN);
		return VG_ADMIN_TGT_NONE;
	}
	if (n > 1)
	{
		vg_Admin_Reply(ctx, "^3!%s:^7 %d stored players start with that id, give more digits", ctx->args.argv[0], n);
		id[0] = '\0';
		return VG_ADMIN_TGT_NONE;
	}
	if (protect)
	{
		char nm[VG_ADMIN_NAME_MAX];

		Q_strncpyz(nm, vg_AdminDB_KnownName(&vg_admin_db, id), sizeof(nm));
		if (vg_admin_protected(ctx, vg_AdminDB_LevelOf(&vg_admin_db, id), -1, id, nm[0] ? nm : "(unknown name)"))
		{
			id[0] = '\0';
			return VG_ADMIN_TGT_NONE;
		}
	}
	return VG_ADMIN_TGT_OFFLINE;
}

int vg_Admin_SlotOfId(const char *id)
{
	int i;

	if (!id || !id[0])
	{
		return -1;
	}
	for (i = 0; i < MAX_CLIENTS; i++)
	{
		if (level.clients[i].pers.connected != CON_DISCONNECTED && !strcmp(vg_admin_slots[i].id, id))
		{
			return i;
		}
	}
	return -1;
}

int vg_Admin_WarnSecs(void)
{
	int secs;

	if (vg_Admin_ParseDuration(vg_admin_warnexpire.string, &secs) != 0)
	{
		return 0;
	}
	return secs;
}

qboolean vg_Admin_HistoryOn(void)
{
	return Q_stricmp(vg_admin_historyexpire.string, "off") ? qtrue : qfalse;
}

qboolean vg_Admin_ReportAllowed(int slot)
{
	if (slot < 0 || slot >= MAX_CLIENTS)
	{
		return qtrue;   /* console */
	}
	if (level.time < vg_admin_slots[slot].nextReport)
	{
		return qfalse;
	}
	vg_admin_slots[slot].nextReport = level.time + VG_ADMIN_REPORT_COOLDOWN_MS;
	return qtrue;
}

void vg_Admin_FormatDate(int t, char *out, int size)
{
	if (t <= 0 || WG_Msg_FormatUtc((unsigned long)t, out, size) != 0)
	{
		Q_strncpyz(out, "?", size);
	}
}

/* ------------------------------------------------------------------ */
/* Admin menu protocol (phase 2, bg_vg_admin_proto.h)                  */
/* ------------------------------------------------------------------ */

void vg_Admin_SendPerms(int slot)
{
	char buf[MAX_STRING_CHARS - 64];
	int  lvl;
	int  i;

	if (slot < 0 || slot >= MAX_CLIENTS || level.clients[slot].pers.connected == CON_DISCONNECTED
	    || (g_entities[slot].r.svFlags & SVF_BOT))
	{
		return;
	}
	lvl = vg_admin.integer ? vg_admin_slots[slot].level : 0;
	Com_sprintf(buf, sizeof(buf), "vgadm_perms %d", lvl);
	if (vg_admin.integer)
	{
		for (i = 0; i < vg_admin_numCmds(); i++)
		{
			const vg_admin_cmd_t *c = vg_admin_cmdAt(i);

			if (!vg_AdminDB_LevelHasPerm(&vg_admin_db, lvl, c->perm))
			{
				continue;
			}
			/* ~40 names of <= 10 characters: far below the limit;
			 * the check only keeps a future, longer table safe. */
			if (strlen(buf) + strlen(c->name) + 2 >= sizeof(buf))
			{
				break;
			}
			Q_strcat(buf, sizeof(buf), " ");
			Q_strcat(buf, sizeof(buf), c->name);
		}
	}
	trap_SendServerCommand(slot, buf);

	/* v0.13.0: the admin menu's FUN panel (ui/vg_adminfun.menu) needs
	 * to know whether the admin fun commands (!slap ... !lol,
	 * g_vg_fun_admin.c) can run at all - the permission list above
	 * only says the LEVEL may use them, but they also need vg_fun 1
	 * AND vg_fun_tyranny 1 (vg_FunAdmin_On: always 0 on a cup server),
	 * and "all" as target needs vg_fun_tyranny_all 1. Two flags, sent
	 * right after vgadm_perms, so the menu can grey the buttons (and
	 * hide the "all players" box) instead of offering commands the
	 * server would refuse. Like vgadm_perms purely cosmetic: every
	 * fun command checks the same gates again (vg_FA_Ready /
	 * vg_FA_Targets). Only to admins (level > 0) whose cgame announced
	 * the panel protocol (cg_vgadmpanel), so an older client never sees
	 * an unknown server command. Not pushed when the cvars change: the
	 * menu asks again (client command "vgadm_perms", rate-limited
	 * above) every time it or the FUN panel opens, which is the only
	 * moment the flags matter. */
	if (lvl > 0 && vg_Admin_PanelClient(slot))
	{
		int on  = vg_FunAdmin_On() ? 1 : 0;
		int all = on && vg_Fun_GetInt("vg_fun_tyranny_all", 0) ? 1 : 0;

		trap_SendServerCommand(slot, va("vgadm_fun %d %d", on, all));
		/* v0.14.0: and the state of the WEAPON WAR / INSANITY rows
		 * (running war mode, switches that are on; g_vg_fun_warcmds.c).
		 * Same audience and same moment, for the same reason. */
		vg_FunWar_SendState(slot);

		/* v0.14.0: the BOTS panel (ui/vg_adminbots.menu) needs the same
		 * kind of "can it run at all" flag for !bot - whether Omni-bot
		 * is loaded - plus the numbers of its status line. Sent with
		 * the fun flags for the same reasons (cosmetic, asked again on
		 * every menu open); while the state changes, admins holding the
		 * bot permission also get it pushed (g_vg_admin_bot.c). */
		vg_AdminBot_SendState(slot);
	}
}

/* Answer the client command "vgadm_list" (the admin menu's player list):
 * permission listplayers, one answer per second at most, no log line
 * (the menu asks on every open; a list is no admin action). */
static void vg_admin_sendList(gentity_t *ent)
{
	int  slot = (int)(ent - g_entities);
	int  i;
	int  inChunk = 0;
	int  now     = vg_Admin_Now();
	int  warnSecs = vg_Admin_WarnSecs();
	char buf[MAX_STRING_CHARS - 64];

	if (!vg_AdminDB_LevelHasPerm(&vg_admin_db, vg_admin_slots[slot].level, VG_PERM_LISTPLAYERS))
	{
		trap_SendServerCommand(slot, "print \"The admin menu needs the listplayers permission.\n\"");
		return;
	}
	if (level.time < vg_admin_slots[slot].nextList)
	{
		return;
	}
	vg_admin_slots[slot].nextList = level.time + VG_ADMIN_LIST_COOLDOWN_MS;

	Q_strncpyz(buf, "vgadm_list 1", sizeof(buf));
	for (i = 0; i < MAX_CLIENTS; i++)
	{
		gclient_t *cl = &level.clients[i];
		char      marks[16];
		char      sid[VG_ADMIN_SHORTID_LEN + 1];
		char      entry[64];
		int       warns;

		if (cl->pers.connected == CON_DISCONNECTED)
		{
			continue;
		}
		/* Same marks as !listplayers (M muted, W<n> warnings, B bot). */
		marks[0] = '\0';
		if (cl->sess.muted)
		{
			Q_strcat(marks, sizeof(marks), "M");
		}
		warns = vg_admin_slots[i].id[0] ? vg_AdminDB_CountWarns(&vg_admin_db, vg_admin_slots[i].id, now, warnSecs)
		        : vg_admin_slots[i].localWarns;
		if (warns > 0)
		{
			Q_strcat(marks, sizeof(marks), va("W%d", warns > 99 ? 99 : warns));
		}
		if (g_entities[i].r.svFlags & SVF_BOT)
		{
			Q_strcat(marks, sizeof(marks), "B");
		}
		if (vg_admin_slots[i].id[0])
		{
			vg_Admin_ShortId(vg_admin_slots[i].id, sid);
		}
		else
		{
			sid[0] = '\0';
		}
		vg_AdmProto_FormatListEntry(i, vg_admin_slots[i].level, sid, marks, entry, sizeof(entry));
		if (inChunk >= VG_ADMPROTO_PER_CHUNK)
		{
			trap_SendServerCommand(slot, buf);
			Q_strncpyz(buf, "vgadm_list 0", sizeof(buf));
			inChunk = 0;
		}
		Q_strcat(buf, sizeof(buf), " ");
		Q_strcat(buf, sizeof(buf), entry);
		inChunk++;
	}
	trap_SendServerCommand(slot, buf);
}

/* Answer the client command "vgadm_bans <page>" (the admin panel's ban
 * table, v0.12.0): permission showbans, one answer per second at most,
 * no log line (looking is no admin action; !unban, which the panel's
 * UNBAN button sends, is logged as usual). A header plus one command
 * per ban, because ten bans with name, admin and reason do not fit one
 * 1024-byte command. The free texts are run through
 * vg_AdmProto_CleanText (no quote, no control byte) before they are
 * put between quotes. */
static void vg_admin_sendBans(gentity_t *ent, const char *pageArg)
{
	int                 slot  = (int)(ent - g_entities);
	const vg_admin_db_t *db   = &vg_admin_db;
	int                 per   = VG_ADMPROTO_BANS_PER_PAGE;
	int                 page  = 1;
	int                 pages;
	int                 now   = vg_Admin_Now();
	int                 i;

	if (!vg_AdminDB_LevelHasPerm(&vg_admin_db, vg_admin_slots[slot].level, VG_PERM_SHOWBANS))
	{
		/* The panel greys its BANS buttons for such a level; this only
		 * answers a forged request. Same wording as a typed command. */
		trap_SendServerCommand(slot, va("print \"%s\n\"", vg_Tr("^3!%s:^7 you do not have permission for this command (see !help)", "showbans")));
		return;
	}
	if (level.time < vg_admin_slots[slot].nextBans && vg_admin_slots[slot].nextBans - level.time <= VG_ADMIN_LIST_COOLDOWN_MS)
	{
		return;
	}
	vg_admin_slots[slot].nextBans = level.time + VG_ADMIN_LIST_COOLDOWN_MS;

	if (vg_AdmProto_ParseInt(pageArg, 1, 99999, &page) != 0)
	{
		page = 1;
	}
	pages = db->numBans > 0 ? (db->numBans + per - 1) / per : 1;
	if (page > pages)
	{
		page = pages;
	}
	trap_SendServerCommand(slot, va("vgadm_bans %d %d %d", page, pages, db->numBans));
	for (i = (page - 1) * per; i < db->numBans && i < page * per; i++)
	{
		const vg_admin_rec_t *b = &db->bans[i];
		char                 sid[VG_ADMIN_SHORTID_LEN + 1];
		char                 nm[VG_ADMPROTO_TEXT_MAX];
		char                 by[VG_ADMPROTO_TEXT_MAX];
		char                 reason[VG_ADMPROTO_TEXT_MAX];
		int                  left;

		if (b->expires == 0)
		{
			left = -1;
		}
		else
		{
			left = b->expires - now;
			if (left < 0)
			{
				left = 0;
			}
			if (left > VG_ADMPROTO_SECS_MAX)
			{
				left = VG_ADMPROTO_SECS_MAX;
			}
		}
		vg_Admin_ShortId(b->id, sid);
		vg_AdmProto_CleanText(b->name, nm, sizeof(nm));
		vg_AdmProto_CleanText(b->by, by, sizeof(by));
		vg_AdmProto_CleanText(b->reason, reason, sizeof(reason));
		trap_SendServerCommand(slot, va("vgadm_ban %d %s %d \"%s\" \"%s\" \"%s\"",
		                                b->num > VG_ADMPROTO_BANNUM_MAX ? VG_ADMPROTO_BANNUM_MAX : b->num,
		                                vg_AdmProto_ValidSid(sid) ? sid : "-", left, nm, by, reason));
	}
}

/* ------------------------------------------------------------------ */
/* Dispatch                                                            */
/* ------------------------------------------------------------------ */

/* Run one tokenised command for an issuer. Returns qtrue if argv[0]
 * named an admin command (handled, refused or failed), qfalse if not
 * (the caller then treats the text as normal chat / unknown command). */
static qboolean vg_admin_run(gentity_t *ent, const char *line)
{
	static vg_admin_ctx_t ctx;   /* large (args + output): not on the stack */
	const vg_admin_cmd_t  *cmd;

	memset(&ctx, 0, sizeof(ctx));
	if (vg_Admin_Tokenize(line, &ctx.args) == 0)
	{
		return qfalse;
	}
	cmd = vg_admin_findCmd(ctx.args.argv[0]);
	if (!cmd)
	{
		return qfalse;
	}

	if (ent)
	{
		vg_admin_slot_t *s;

		ctx.ent       = ent;
		ctx.clientNum = (int)(ent - g_entities);
		s             = &vg_admin_slots[ctx.clientNum];
		ctx.level     = s->level;
		vg_Admin_SlotName(ctx.clientNum, ctx.name, sizeof(ctx.name));
		vg_Admin_ShortId(s->id, ctx.shortId);

		if (!vg_Admin_RateCheck(&s->rate, level.time))
		{
			if (!s->rateWarned)
			{
				s->rateWarned = qtrue;
				vg_Admin_Log(&ctx, "ratelimited", -1, NULL);
			}
			vg_Admin_Reply(&ctx, "^3admin:^7 too many commands, wait a few seconds");
			vg_Admin_Flush(&ctx);
			return qtrue;
		}
		s->rateWarned = qfalse;
	}
	else
	{
		ctx.ent       = NULL;
		ctx.clientNum = -1;
		ctx.level     = VG_ADMIN_CONSOLE_LEVEL;
		Q_strncpyz(ctx.name, "console", sizeof(ctx.name));
		Q_strncpyz(ctx.shortId, "console", sizeof(ctx.shortId));
	}

	if (!vg_Admin_Has(&ctx, cmd->perm))
	{
		/* Logged, so probing for commands is visible to the admins. */
		vg_Admin_Reply(&ctx, "^3!%s:^7 you do not have permission for this command (see !help)", cmd->name);
		vg_Admin_Log(&ctx, "denied", -1, vg_Admin_ArgsRest(&ctx.args, 1));
	}
	else
	{
		cmd->fn(&ctx);
	}
	vg_Admin_Flush(&ctx);
	return qtrue;
}

qboolean vg_Admin_ChatCommand(gentity_t *ent, const char *text)
{
	if (!vg_admin.integer || !ent || !ent->client || !text)
	{
		return qfalse;
	}
	while (*text == ' ')
	{
		text++;
	}
	/* Only lines starting with '!' are candidates; vg_admin_run then
	 * only takes KNOWN commands, so "!!!" or "!gg" stays chat. */
	if (text[0] != '!' || !text[1])
	{
		return qfalse;
	}
	return vg_admin_run(ent, text);
}

/* Rebuild a command line from the engine's argv, quoting arguments
 * that contain blanks (the engine removed the original quotes, so
 * "/!put "Some Guy" r" arrives as argv "Some Guy"). */
static void vg_admin_joinArgv(int start, char *out, int size)
{
	int  i;
	char arg[MAX_TOKEN_CHARS];

	out[0] = '\0';
	for (i = start; i < trap_Argc(); i++)
	{
		trap_Argv(i, arg, sizeof(arg));
		if (out[0])
		{
			Q_strcat(out, size, " ");
		}
		if (strchr(arg, ' '))
		{
			Q_strcat(out, size, va("\"%s\"", arg));
		}
		else
		{
			Q_strcat(out, size, arg);
		}
	}
}

qboolean vg_Admin_ClientCommand(gentity_t *ent, const char *cmd)
{
	char     line[VG_ADMIN_LINE_MAX];
	qboolean isAc   = !Q_stricmp(cmd, "ac") ? qtrue : qfalse;
	qboolean isList = !Q_stricmp(cmd, "vgadm_list") ? qtrue : qfalse;
	qboolean isBans = !Q_stricmp(cmd, "vgadm_bans") ? qtrue : qfalse;
	/* v0.16.0: data requests of the BANNERS and LEVELS pages. */
	qboolean isGui  = (!Q_stricmp(cmd, "vgadm_banners") || !Q_stricmp(cmd, "vgadm_levels")
	                   || !Q_stricmp(cmd, "vgadm_lvladm")) ? qtrue : qfalse;

	/* "vgadm_perms": cgame asks for its own level and command list again
	 * (CG_VgAdmin_Init). Needed after a vid_restart or a cl_lang change:
	 * cgame and the UI restart and forget the level, but the server sends
	 * vgadm_perms only on ClientBegin and on level changes, so the admin
	 * menu said "no admin level" and tab completion was gone until the
	 * next reconnect. The answer only describes the asking client and is
	 * small; at most one per second per slot, so it cannot be used to
	 * flood. Handled before the vg_admin check: with the system off the
	 * answer is level 0, which is correct, and prints nothing. */
	if (!Q_stricmp(cmd, "vgadm_perms"))
	{
		static int nextPerms[MAX_CLIENTS];
		int        slot;

		if (!ent || !ent->client)
		{
			return qfalse;
		}
		slot = (int)(ent - g_entities);
		if (slot < 0 || slot >= MAX_CLIENTS)
		{
			return qfalse;
		}
		/* level.time restarts at 0 on every map; a value left from the
		 * previous map (far in the future) must not block the request. */
		if (level.time >= nextPerms[slot] || nextPerms[slot] - level.time > 1000)
		{
			nextPerms[slot] = level.time + 1000;
			vg_Admin_SendPerms(slot);
		}
		return qtrue;
	}

	if (!ent || !ent->client || (cmd[0] != '!' && !isAc && !isList && !isBans && !isGui))
	{
		return qfalse;
	}
	if (!vg_admin.integer)
	{
		trap_SendServerCommand((int)(ent - g_entities), va("print \"%s\n\"", vg_Tr("The admin system is disabled on this server.")));  /* i18n */
		return qtrue;
	}
	if (isList)
	{
		vg_admin_sendList(ent);
		return qtrue;
	}
	if (isGui)
	{
		if (!Q_stricmp(cmd, "vgadm_banners"))
		{
			vg_Banner_ClientRequest(ent);
		}
		else
		{
			vg_AdminLvl_ClientRequest(ent, cmd);
		}
		return qtrue;
	}
	if (isBans)
	{
		char page[16];

		trap_Argv(1, page, sizeof(page));
		vg_admin_sendBans(ent, page);
		return qtrue;
	}
	if (isAc)
	{
		/* "/ac text" is the short form of "/!ac text": the same
		 * command (permission adminchat, rate limit, log). */
		char rest[VG_ADMIN_LINE_MAX];

		vg_admin_joinArgv(1, rest, sizeof(rest));
		Com_sprintf(line, sizeof(line), "ac %s", rest);
	}
	else
	{
		vg_admin_joinArgv(0, line, sizeof(line));
	}
	if (!vg_admin_run(ent, line))
	{
		trap_SendServerCommand((int)(ent - g_entities), va("print \"%s\n\"", vg_Tr("Unknown admin command. Type !help for the list.")));  /* i18n */
	}
	return qtrue;
}

qboolean vg_Admin_ConsoleCommand(const char *cmd)
{
	char line[VG_ADMIN_LINE_MAX];

	if (cmd[0] == '!')
	{
		vg_admin_joinArgv(0, line, sizeof(line));
	}
	else if (!Q_stricmp(cmd, "vg_adm"))
	{
		/* Prefix-less form: "vg_adm kick 3" = "!kick 3". Handy in
		 * scripts and for rcon tools that treat '!' specially. */
		vg_admin_joinArgv(1, line, sizeof(line));
		if (!line[0])
		{
			G_Printf("usage: vg_adm <command> [arguments]   (same as !<command>; try: vg_adm help)\n");
			return qtrue;
		}
	}
	else if (!Q_stricmp(cmd, "vg_admin_setlevel"))
	{
		/* Bootstrap of the first admin, console/rcon only (this
		 * function is only reached from ConsoleCommand). */
		char rest[VG_ADMIN_LINE_MAX];

		vg_admin_joinArgv(1, rest, sizeof(rest));
		if (!rest[0])
		{
			G_Printf("usage: vg_admin_setlevel <slot|name|#shortid> <level>\n");
			return qtrue;
		}
		Com_sprintf(line, sizeof(line), "setlevel %s", rest);
	}
	else
	{
		return qfalse;
	}

	if (!vg_admin.integer)
	{
		G_Printf("vg_admin: the admin system is disabled (set vg_admin 1 and change the map)\n");
		return qtrue;
	}
	if (!vg_admin_run(NULL, line))
	{
		G_Printf("vg_admin: unknown command. Try: !help\n");
	}
	return qtrue;
}

/* ------------------------------------------------------------------ */
/* Basic commands                                                      */
/* ------------------------------------------------------------------ */

static void vg_admin_cmdHelp(vg_admin_ctx_t *ctx)
{
	int  i;
	char line[256];
	int  shown = 0;

	if (ctx->args.argc > 1)
	{
		const char *want = ctx->args.argv[1];
		const vg_admin_cmd_t *c;

		if (want[0] == '!')
		{
			want++;
		}
		c = vg_admin_findCmd(want);
		/* Commands the issuer may not use are reported as unknown:
		 * !help must not hand out the list of hidden commands. */
		if (!c || !vg_Admin_Has(ctx, c->perm))
		{
			char w[32];

			vg_Admin_Sanitize(want, w, sizeof(w));
			vg_Admin_Reply(ctx, "^3!help:^7 no command you can use is called '%s'", w);
			return;
		}
		vg_Admin_Reply(ctx, "^3!%s^7 %s", c->name, c->syntax);
		vg_Admin_Reply(ctx, "  %s", vg_TrStr(c->help));  /* i18n: VG_N_-marked table text */
		vg_Admin_Reply(ctx, "  permission: %s (letter %c)", vg_Admin_PermName(c->perm), vg_Admin_PermLetter(c->perm));
		return;
	}

	vg_Admin_Reply(ctx, "^3!help:^7 commands you can use (!help <command> for details):");
	line[0] = '\0';
	for (i = 0; i < vg_admin_numCmds(); i++)
	{
		const vg_admin_cmd_t *c = vg_admin_cmdAt(i);

		if (!vg_Admin_Has(ctx, c->perm))
		{
			continue;
		}
		if (strlen(line) + strlen(c->name) + 2 > 72)
		{
			vg_Admin_Reply(ctx, "  %s", line);
			line[0] = '\0';
		}
		Q_strcat(line, sizeof(line), va("!%s ", c->name));
		shown++;
	}
	if (line[0])
	{
		vg_Admin_Reply(ctx, "  %s", line);
	}
	if (!shown)
	{
		vg_Admin_Reply(ctx, "  (none)");
	}
}

static void vg_admin_cmdAdmintest(vg_admin_ctx_t *ctx)
{
	if (vg_Admin_IsConsole(ctx))
	{
		vg_Admin_Reply(ctx, "^3!admintest:^7 the console has every permission");
		return;
	}
	vg_Admin_Announce("^3admintest:^7 %s^7 is a level %d user (%s^7)", ctx->name, ctx->level,
	                  vg_admin_levelName(ctx->level)[0] ? vg_admin_levelName(ctx->level) : "undefined level");
	/* The answer is public (chat), not a reply, so it would never reach
	 * the issuer's admin panel (v0.12.0), and the panel's ADMIN TEST
	 * button would seem to do nothing. Echo the same line to the
	 * issuer's RESULTS; quotes are impossible in it (sanitised name,
	 * level name from the levels file is sanitised on load) but are
	 * replaced anyway, like in vg_Admin_Reply. */
	if (vg_Admin_PanelClient(ctx->clientNum))
	{
		char msg[512];
		int  i;

		Q_strncpyz(msg, vg_Tr("^3admintest:^7 %s^7 is a level %d user (%s^7)", ctx->name, ctx->level,
		                      vg_admin_levelName(ctx->level)[0] ? vg_admin_levelName(ctx->level) : "undefined level"), sizeof(msg));
		for (i = 0; msg[i]; i++)
		{
			if (msg[i] == '"')
			{
				msg[i] = '\'';
			}
		}
		trap_SendServerCommand(ctx->clientNum, va("vgadm_out admintest \"%s\"", msg));
	}
	vg_Admin_Log(ctx, "ok", -1, NULL);
}

static void vg_admin_cmdTime(vg_admin_ctx_t *ctx)
{
	qtime_t qt;
	int     t = vg_Admin_Now(); /* NOT trap_RealTime's return value (= 1, see vg_Admin_Now) */
	char    utc[32];

	/* Only for the local calendar time in the struct. */
	trap_RealTime(&qt);

	if (WG_Msg_FormatUtc((unsigned long)t, utc, sizeof(utc)) != 0)
	{
		Q_strncpyz(utc, "?", sizeof(utc));
	}
	/* qt is the server's local calendar time; UTC is what ban end
	 * times are shown in, so both are given. */
	vg_Admin_Reply(ctx, "^3!time:^7 server time %04d-%02d-%02d %02d:%02d:%02d (local), %s UTC",
	               qt.tm_year + 1900, qt.tm_mon + 1, qt.tm_mday, qt.tm_hour, qt.tm_min, qt.tm_sec, utc);
}

static void vg_admin_cmdListplayers(vg_admin_ctx_t *ctx)
{
	int i;
	int n   = 0;
	int now = vg_Admin_Now();
	int warnSecs;

	if (vg_Admin_ParseDuration(vg_admin_warnexpire.string, &warnSecs) != 0)
	{
		warnSecs = 0;
	}
	vg_Admin_Reply(ctx, "^3!listplayers:^7 slot lvl id       team marks name");
	for (i = 0; i < MAX_CLIENTS; i++)
	{
		gclient_t  *cl = &level.clients[i];
		char       nm[VG_ADMIN_NAME_MAX];
		char       sid[VG_ADMIN_SHORTID_LEN + 1];
		char       marks[16];
		const char *team;
		int        warns;

		if (cl->pers.connected == CON_DISCONNECTED)
		{
			continue;
		}
		switch (cl->sess.sessionTeam)
		{
		case TEAM_AXIS:   team = "R"; break;
		case TEAM_ALLIES: team = "B"; break;
		default:          team = "S"; break;
		}
		if (cl->pers.connected == CON_CONNECTING)
		{
			team = "C";   /* still loading */
		}
		/* Marks: M = muted, W<n> = warnings, B = bot. */
		marks[0] = '\0';
		if (cl->sess.muted)
		{
			Q_strcat(marks, sizeof(marks), "M");
		}
		warns = vg_admin_slots[i].id[0] ? vg_AdminDB_CountWarns(&vg_admin_db, vg_admin_slots[i].id, now, warnSecs)
		        : vg_admin_slots[i].localWarns;
		if (warns > 0)
		{
			Q_strcat(marks, sizeof(marks), va("W%d", warns));
		}
		if (g_entities[i].r.svFlags & SVF_BOT)
		{
			Q_strcat(marks, sizeof(marks), "B");
		}
		vg_Admin_SlotName(i, nm, sizeof(nm));
		vg_Admin_ShortId(vg_admin_slots[i].id, sid);
		vg_Admin_Reply(ctx, "  %4d %3d %-8s %-4s %-5s %s^7", i, vg_admin_slots[i].level, sid, team, marks, nm);
		n++;
	}
	/* i18n: singular and plural are separate sentences. */
	if (n == 1)
	{
		vg_Admin_Reply(ctx, "  1 player. Target players by slot number to be exact.");
	}
	else
	{
		vg_Admin_Reply(ctx, "  %d players. Target players by slot number to be exact.", n);
	}
}

static void vg_admin_cmdSetlevel(vg_admin_ctx_t *ctx)
{
	int      t;
	int      newLevel;
	qboolean immune;
	char     nm[VG_ADMIN_NAME_MAX];

	if (ctx->args.argc < 3)
	{
		vg_Admin_Reply(ctx, "^3usage:^7 !setlevel <player> <level>");
		return;
	}
	if (vg_Admin_ParseInt(ctx->args.argv[2], &newLevel) != 0 || newLevel < 0)
	{
		vg_Admin_Reply(ctx, "^3!setlevel:^7 the level must be a number >= 0");
		return;
	}
	if (vg_AdminDB_FindLevel(&vg_admin_db, newLevel) < 0)
	{
		vg_Admin_Reply(ctx, "^3!setlevel:^7 level %d is not defined (see !levlist)", newLevel);
		return;
	}
	/* v0.16.0: also stored admins who are not connected, by "#id"
	 * (at least 8 hex digits) - the LEVELS page of the admin menu lists
	 * every admin of a level and changes levels with "!setlevel #id".
	 * A "#id" that matches a connected player still resolves to him
	 * (vg_Admin_TargetAny tries the online players first). */
	if (ctx->args.argv[1][0] == '#')
	{
		int  slot;
		char id[VG_ADMIN_ID_LEN + 1];
		int  r = vg_Admin_TargetAny(ctx, 1, qtrue, qtrue, &slot, id);

		if (r == VG_ADMIN_TGT_NONE)
		{
			return;
		}
		if (r == VG_ADMIN_TGT_OFFLINE)
		{
			int oldLevel = vg_AdminDB_LevelOf(&vg_admin_db, id);

			Q_strncpyz(nm, vg_AdminDB_KnownName(&vg_admin_db, id), sizeof(nm));
			immune = vg_AdminDB_LevelHasPerm(&vg_admin_db, oldLevel, VG_PERM_IMMUNE) ? qtrue : qfalse;
			if (!vg_Admin_SetLevelAllowed(ctx->level, vg_Admin_IsConsole(ctx), oldLevel, immune, newLevel))
			{
				vg_Admin_Reply(ctx, "^3!setlevel:^7 you can only change players below your level, to a level below yours");
				vg_Admin_LogId(ctx, "denied", id, nm, ctx->args.argv[2]);
				return;
			}
			if (vg_AdminDB_SetLevel(&vg_admin_db, id, nm, newLevel, ctx->name, vg_Admin_Now()) != 0)
			{
				vg_Admin_Reply(ctx, "^3!setlevel:^7 failed: the admin table is full");
				vg_Admin_LogId(ctx, "failed", id, nm, ctx->args.argv[2]);
				return;
			}
			vg_Admin_SaveDB();
			/* Not connected: no announcement to the players, only the
			 * reply and the log. */
			vg_Admin_Reply(ctx, "^3!setlevel:^7 %s^7 (not connected) is now a level %d user (%s^7)", nm[0] ? nm : "?", newLevel, vg_admin_levelName(newLevel));
			vg_Admin_LogId(ctx, "ok", id, nm, ctx->args.argv[2]);
			return;
		}
		t = slot;
	}
	else
	{
		/* Self-targeting is allowed by the resolver here so the rule
		 * below gives the precise answer ("only below your own
		 * level"). */
		t = vg_Admin_Target(ctx, 1, qtrue);
		if (t < 0)
		{
			return;
		}
	}
	vg_Admin_SlotName(t, nm, sizeof(nm));
	if (!vg_admin_slots[t].id[0])
	{
		vg_Admin_Reply(ctx, "^3!setlevel:^7 %s^7 has no valid cl_guid (bot or old client), levels cannot be stored", nm);
		return;
	}
	immune = vg_AdminDB_LevelHasPerm(&vg_admin_db, vg_admin_slots[t].level, VG_PERM_IMMUNE) ? qtrue : qfalse;
	if (t == ctx->clientNum || !vg_Admin_SetLevelAllowed(ctx->level, vg_Admin_IsConsole(ctx), vg_admin_slots[t].level, immune, newLevel))
	{
		vg_Admin_Reply(ctx, "^3!setlevel:^7 you can only change players below your level, to a level below yours");
		vg_Admin_Log(ctx, "denied", t, ctx->args.argv[2]);
		return;
	}
	if (vg_AdminDB_SetLevel(&vg_admin_db, vg_admin_slots[t].id, level.clients[t].pers.netname, newLevel, ctx->name, vg_Admin_Now()) != 0)
	{
		vg_Admin_Reply(ctx, "^3!setlevel:^7 failed: the admin table is full");
		vg_Admin_Log(ctx, "failed", t, ctx->args.argv[2]);
		return;
	}
	vg_Admin_SaveDB();
	vg_admin_slots[t].level = newLevel;
	vg_Admin_SendPerms(t);   /* phase 2: his menu/completion follow */
	vg_Admin_Announce("^3setlevel:^7 %s^7 is now a level %d user (%s^7)", nm, newLevel, vg_admin_levelName(newLevel));
	vg_Admin_Log(ctx, "ok", t, ctx->args.argv[2]);
}

static void vg_admin_cmdLevlist(vg_admin_ctx_t *ctx)
{
	int i;

	vg_Admin_Reply(ctx, "^3!levlist:^7 level admins name");
	for (i = 0; i < vg_admin_db.numLevels; i++)
	{
		int j;
		int admins = 0;

		for (j = 0; j < vg_admin_db.numAdmins; j++)
		{
			if (vg_admin_db.admins[j].level == vg_admin_db.levels[i].level)
			{
				admins++;
			}
		}
		vg_Admin_Reply(ctx, "  %5d %6d %s^7", vg_admin_db.levels[i].level, admins, vg_admin_db.levels[i].name);
	}
}

static void vg_admin_cmdLevinfo(vg_admin_ctx_t *ctx)
{
	int                    lvl;
	int                    i;
	char                   perms[512];
	char                   letters[VG_PERM_COUNT + 1];
	int                    n = 0;
	const vg_admin_level_t *l;

	if (ctx->args.argc < 2 || vg_Admin_ParseInt(ctx->args.argv[1], &lvl) != 0)
	{
		vg_Admin_Reply(ctx, "^3usage:^7 !levinfo <level>");
		return;
	}
	i = vg_AdminDB_FindLevel(&vg_admin_db, lvl);
	if (i < 0)
	{
		vg_Admin_Reply(ctx, "^3!levinfo:^7 level %d is not defined", lvl);
		return;
	}
	l = &vg_admin_db.levels[i];
	vg_Admin_FormatPerms(l->perms, perms, sizeof(perms));
	for (i = 0; i < VG_PERM_COUNT; i++)
	{
		if (l->perms[i])
		{
			letters[n++] = vg_Admin_PermLetter(i);
		}
	}
	letters[n] = '\0';
	vg_Admin_Reply(ctx, "^3!levinfo:^7 level %d: %s^7", l->level, l->name);
	vg_Admin_Reply(ctx, "  greeting: %s^7", l->greeting[0] ? l->greeting : "(none)");
	vg_Admin_Reply(ctx, "  letters:  %s", letters[0] ? letters : "(none)");
	vg_Admin_Reply(ctx, "  permissions: %s", perms[0] ? perms : "(none)");
}

/* v0.16.0: the body of !readconfig, shared with the level editor
 * (g_vg_admin_levels.c), which reloads the file it has just written so
 * that what is in force is exactly what is on disk. */
void vg_Admin_ReloadAll(void)
{
	int i;

	/* The name history is saved lazily (once a minute); write what is
	 * pending first, or the reload below would drop it. */
	if (vg_admin_historyDirty)
	{
		vg_Admin_SaveDB();
	}
	vg_admin_loadAll();
	/* Levels or permissions may have changed for everybody. */
	for (i = 0; i < MAX_CLIENTS; i++)
	{
		if (level.clients[i].pers.connected == CON_CONNECTED)
		{
			vg_Admin_SendPerms(i);
		}
	}
}

static void vg_admin_cmdReadconfig(vg_admin_ctx_t *ctx)
{
	vg_admin_loadAll();
	vg_Admin_Reply(ctx, "^3!readconfig:^7 %d levels, %d admins, %d bans, %d mutes, %d warnings loaded",
	               vg_admin_db.numLevels, vg_admin_db.numAdmins, vg_admin_db.numBans, vg_admin_db.numMutes,
	               vg_admin_db.numWarns);
	/* The issuer's own level may have changed with the reload. */
	if (!vg_Admin_IsConsole(ctx))
	{
		ctx->level = vg_admin_slots[ctx->clientNum].level;
	}
	/* Phase 2: levels or permissions may have changed for everybody. */
	{
		int i;

		for (i = 0; i < MAX_CLIENTS; i++)
		{
			if (level.clients[i].pers.connected == CON_CONNECTED)
			{
				vg_Admin_SendPerms(i);
			}
		}
	}
	vg_Admin_Log(ctx, "ok", -1, NULL);
}

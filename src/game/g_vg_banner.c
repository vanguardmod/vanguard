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
 * g_vg_banner.c — server banners (v0.16.0): rotating server messages,
 * the !banner admin command and the data of the admin menu's BANNERS
 * page. Design: docs/ADMIN.md "Server banners". Everything that decides
 * something (format, placeholders, conditions, rotation, editing) is in
 * the SDK-free core g_vg_banner_core.c; this file is the game glue.
 *
 * STORAGE DECISION: the banners live in a plain text file in the mod's
 * homepath, vg_banners_file (default vg_banners.cfg), in the same
 * "[section] key = value" format as the admin files - not in the
 * SQLite progress database. Why:
 *   - it is the one form that is at the same time the storage, the
 *     import/export format for server owners and the output of the
 *     config builder: nothing to convert, nothing to sync;
 *   - SQLite exists only in builds with FEATURE_DBMS (the minimal
 *     bootstrap build has none), banners must work in every build;
 *   - writes are rare (an admin edits a banner) and small (< 15 KB),
 *     so a full rewrite costs nothing. It is done like the admin
 *     database: read-only check, timestamped backup, temp file +
 *     rename (vg_Admin_WriteTextFile), so a crash or a full disk never
 *     leaves a half-written file.
 *
 * WHERE THEY APPEAR: five stock ETLegacy 2.83 print targets (cgame
 * cg_servercmds.c): "chat" (chat area), "cp" (centre print), "bp" (the
 * top banner print), "cpm" (popup/notify messages at the left) and the
 * console; the last one uses VanguardMod's own "vgcon" because the
 * stock "print" also shows in the notify lines.
 *
 * LANGUAGE: a banner may carry a German text next to the English one.
 * The server does not know a player's language (docs/I18N.md), so both
 * travel in one bilingual vg_Tr segment (vg_TrEncodeLang) and each
 * client's cgame shows the variant for its cl_lang.
 *
 * Own design and code, built only on stock ETLegacy GPL code; no other
 * mod's banner implementation, configuration or text was used.
 */

#include "g_vg_admin_local.h"
#include "g_vg_banner_core.h"

#define VG_BNR_DEF_FILE     "vg_banners.cfg"
#define VG_BNR_READ_CHUNK   4096
/* One banner as sent: both texts (each up to 200 bytes) in a bilingual
 * segment plus the command - far below MAX_STRING_CHARS (1024). */
#define VG_BNR_MSG_MAX      640

static vg_banner_list_t vg_bnr_list;
static int              vg_bnr_last;       /* index shown last, -1 none */
static int              vg_bnr_nextTime;   /* level.time of the next one */
static unsigned int     vg_bnr_seed;
/* qfalse while the file exists but did not yield a single banner and
 * had errors: then it is most likely not a banners file (wrong
 * vg_banners_file) and saving would destroy it - the same guard as the
 * admin database. */
static qboolean vg_bnr_writable;
/* Per-slot level.time of the next served vgadm_banners request. */
static int vg_bnr_nextReq[MAX_CLIENTS];

/* ------------------------------------------------------------------ */
/* File                                                                */
/* ------------------------------------------------------------------ */

static const char *vg_bnr_fileName(void)
{
	if (vg_banners_file.string[0] && vg_Admin_SafeFileName(vg_banners_file.string))
	{
		return vg_banners_file.string;
	}
	return VG_BNR_DEF_FILE;
}

/* (Re)load the file into vg_bnr_list. Prints a short report. */
static void vg_bnr_load(void)
{
	const char         *name = vg_bnr_fileName();
	vg_banner_parser_t p;
	fileHandle_t       f;
	int                len;
	int                done = 0;
	int                n    = 0;
	char               chunk[VG_BNR_READ_CHUNK];
	char               line[640];

	vg_bnr_writable = qtrue;
	vg_Banner_ParseBegin(&vg_bnr_list, &p);
	len = trap_FS_FOpenFile(name, &f, FS_READ);
	if (len < 0 || !f)
	{
		/* Missing is normal: no banners until the first one is added
		 * (the file is created then). */
		vg_Banner_ParseEnd(&vg_bnr_list, &p);
		return;
	}
	while (done < len)
	{
		int want = len - done > (int)sizeof(chunk) ? (int)sizeof(chunk) : len - done;
		int i;

		trap_FS_Read(chunk, want, f);
		done += want;
		for (i = 0; i < want; i++)
		{
			if (chunk[i] == '\n')
			{
				line[n] = '\0';
				vg_Banner_ParseLine(&vg_bnr_list, &p, line);
				n = 0;
			}
			else if (n < (int)sizeof(line) - 1)
			{
				line[n++] = chunk[i];
			}
		}
	}
	if (n > 0)
	{
		line[n] = '\0';
		vg_Banner_ParseLine(&vg_bnr_list, &p, line);
	}
	trap_FS_FCloseFile(f);
	vg_Banner_ParseEnd(&vg_bnr_list, &p);
	if (p.errors)
	{
		G_Printf("^3vg_banners: %s: %d problem(s), first: %s\n", name, p.errors, p.firstError);
		if (vg_bnr_list.num == 0)
		{
			vg_bnr_writable = qfalse;
			G_Printf("^1vg_banners: %s has errors and no valid banner; it will NOT be overwritten until fixed (!banner reload)\n", name);
		}
	}
	G_Printf("vg_banners: %d banner(s) from %s\n", vg_bnr_list.num, name);
}

static void vg_bnr_emit(vg_admin_writefn_t fn, void *fnCtx, void *unused)
{
	(void)unused;
	vg_Banner_Write(&vg_bnr_list, fn, fnCtx);
}

/* Save the list; on failure the reason goes to the issuer and the
 * console. qtrue if written. */
static qboolean vg_bnr_save(vg_admin_ctx_t *ctx)
{
	char err[160];

	if (!vg_bnr_writable)
	{
		vg_Admin_Reply(ctx, "^3!banner:^7 NOT saved: %s could not be read at map start. Fix it and run !banner reload.", vg_bnr_fileName());
		return qfalse;
	}
	if (!vg_Admin_WriteTextFile(vg_bnr_fileName(), vg_bnr_emit, NULL, err, sizeof(err)))
	{
		G_Printf("^1vg_banners: %s\n", err);
		vg_Admin_Reply(ctx, "^3!banner:^7 NOT saved: %s", err);
		return qfalse;
	}
	return qtrue;
}

/* ------------------------------------------------------------------ */
/* Showing a banner                                                    */
/* ------------------------------------------------------------------ */

static int vg_bnr_teamOf(int slot)
{
	switch (level.clients[slot].sess.sessionTeam)
	{
	case TEAM_AXIS:
		return VG_BTEAM_AXIS;
	case TEAM_ALLIES:
		return VG_BTEAM_ALLIES;
	default:
		return VG_BTEAM_SPECTATORS;
	}
}

static void vg_bnr_state(vg_banner_state_t *s)
{
	int i;

	memset(s, 0, sizeof(*s));
	for (i = 0; i < level.maxclients; i++)
	{
		if (level.clients[i].pers.connected == CON_CONNECTED && vg_bnr_teamOf(i) != VG_BTEAM_SPECTATORS)
		{
			s->players++;
		}
	}
	if (level.intermissiontime || g_gamestate.integer == GS_INTERMISSION)
	{
		s->phase = VG_BPHASE_INTERMISSION;
	}
	else if (g_gamestate.integer == GS_PLAYING)
	{
		s->phase = VG_BPHASE_MATCH;
	}
	else
	{
		s->phase = VG_BPHASE_WARMUP;   /* waiting, warmup, countdown */
	}
	s->fun = vg_fun.integer ? 1 : 0;
}

/* vg_Banner_NextMap's cvar lookup: rotating buffers, the core copies
 * each value before the next call. */
static const char *vg_bnr_lookup(void *ctx, const char *cvarName)
{
	static char buf[2][256];
	static int  idx;

	(void)ctx;
	idx = (idx + 1) & 1;
	trap_Cvar_VariableStringBuffer(cvarName, buf[idx], sizeof(buf[idx]));
	return buf[idx];
}

/* Build the text of banner b for the current server state. */
static void vg_bnr_compose(const vg_banner_t *b, char *out, int size)
{
	vg_banner_vars_t  v;
	vg_banner_state_t st;
	char              host[128];
	char              map[64];
	char              nextRaw[256];
	char              next[64];
	char              tm[16];
	char              ver[64];
	char              en[VG_BANNER_TEXT_MAX];
	char              de[VG_BANNER_TEXT_MAX];
	qtime_t           t;
	int               maxc;

	trap_Cvar_VariableStringBuffer("sv_hostname", host, sizeof(host));
	trap_Cvar_VariableStringBuffer("mapname", map, sizeof(map));
	trap_Cvar_VariableStringBuffer("nextmap", nextRaw, sizeof(nextRaw));
	vg_Banner_NextMap(nextRaw, vg_bnr_lookup, NULL, next, sizeof(next));
	/* mod_version: the version string the server browser shows. */
	trap_Cvar_VariableStringBuffer("mod_version", ver, sizeof(ver));
	trap_RealTime(&t);
	Com_sprintf(tm, sizeof(tm), "%02d:%02d", t.tm_hour, t.tm_min);
	vg_bnr_state(&st);
	/* Public slots: private (password) slots are not for everybody. */
	maxc = trap_Cvar_VariableIntegerValue("sv_maxclients") - trap_Cvar_VariableIntegerValue("sv_privateClients");

	memset(&v, 0, sizeof(v));
	v.hostname   = host;
	v.map        = map;
	v.nextmap    = next;
	v.version    = ver;
	v.time       = tm;
	v.players    = st.players;
	v.maxplayers = maxc > 0 ? maxc : 0;

	vg_Banner_Expand(b->text, &v, en, sizeof(en));
	de[0] = '\0';
	if (b->textDe[0])
	{
		vg_Banner_Expand(b->textDe, &v, de, sizeof(de));
	}
	vg_TrEncodeLang(out, (size_t)size, en, de);
}

/*
 * Send banner idx. onlySlot >= 0: to that player only (!banner test),
 * ignoring the team condition so the admin always sees his test.
 */
static void vg_bnr_show(int idx, int onlySlot)
{
	const vg_banner_t *b;
	char              msg[VG_BNR_MSG_MAX];
	char              line[VG_BNR_MSG_MAX + 32];
	const char        *cmd;
	int               i;

	if (idx < 0 || idx >= vg_bnr_list.num)
	{
		return;
	}
	b   = &vg_bnr_list.b[idx];
	cmd = vg_Banner_PosCommand(b->pos);
	if (!cmd)
	{
		return;
	}
	vg_bnr_compose(b, msg, sizeof(msg));
	/* The texts are cleaned (no '"' or control bytes besides the
	 * segment framing), so the quoting cannot break. A centre print
	 * wants its own line break handling, the others none. */
	Com_sprintf(line, sizeof(line), "%s \"%s\"", cmd, msg);

	if (onlySlot >= 0)
	{
		trap_SendServerCommand(onlySlot, line);
		return;
	}
	if (b->team == VG_BTEAM_ANY)
	{
		trap_SendServerCommand(-1, line);
	}
	else
	{
		for (i = 0; i < level.maxclients; i++)
		{
			if (level.clients[i].pers.connected == CON_CONNECTED && !(g_entities[i].r.svFlags & SVF_BOT)
			    && vg_Banner_TeamMatches(b, vg_bnr_teamOf(i)))
			{
				trap_SendServerCommand(i, line);
			}
		}
	}
	G_DPrintf("vg_banners: #%d (%s) %s\n", idx + 1, vg_Banner_PosName(b->pos), vg_TrEnglish(msg));
}

static int vg_bnr_interval(void)
{
	int s = vg_banners_interval.integer;

	if (s < VG_BANNER_INTERVAL_MIN)
	{
		s = VG_BANNER_INTERVAL_MIN;
	}
	if (s > VG_BANNER_INTERVAL_MAX)
	{
		s = VG_BANNER_INTERVAL_MAX;
	}
	return s;
}

/* ------------------------------------------------------------------ */
/* Life cycle                                                          */
/* ------------------------------------------------------------------ */

void vg_Banner_Init(void)
{
	qtime_t t;

	vg_bnr_last = -1;
	/* The first banner one interval after the map start: right at the
	 * start the clients are still loading and would miss it. */
	vg_bnr_nextTime = level.time + vg_bnr_interval() * 1000;
	trap_RealTime(&t);
	vg_bnr_seed = (unsigned int)(t.tm_sec + 60 * t.tm_min + 3600 * t.tm_hour + 86400 * t.tm_yday);
	memset(vg_bnr_nextReq, 0, sizeof(vg_bnr_nextReq));
	vg_bnr_load();
}

void vg_Banner_Frame(int levelTime)
{
	vg_banner_state_t st;
	int               idx;

	if (!vg_banners.integer || levelTime < vg_bnr_nextTime)
	{
		return;
	}
	vg_bnr_nextTime = levelTime + vg_bnr_interval() * 1000;
	if (vg_bnr_list.num <= 0)
	{
		return;
	}
	vg_bnr_state(&st);
	idx = vg_Banner_Next(&vg_bnr_list, &st, vg_bnr_last, vg_banners_order.integer == 1, &vg_bnr_seed);
	if (idx >= 0)
	{
		vg_bnr_last = idx;
		vg_bnr_show(idx, -1);
	}
}

/* ------------------------------------------------------------------ */
/* Admin GUI data                                                      */
/* ------------------------------------------------------------------ */

/* Number of banners (rows of the GUI list). */
int vg_Banner_GuiCount(void)
{
	return vg_bnr_list.num;
}

/*
 * One line of the GUI list for slot: row -1 = the header
 *   vgadm_bnrs <on> <interval> <order> <count> <writable>
 * else banner row (0-based)
 *   vgadm_bnr <num> <enabled> <pos> <phase> <mode> <team> <min> <max> "<text>" "<text_de>"
 * (num 1-based, the number !banner uses; protocol in
 * bg_vg_admin_proto.h). The texts are cleaned, so they cannot break
 * the quoting.
 */
void vg_Banner_GuiSend(int slot, int row)
{
	if (row < 0)
	{
		trap_SendServerCommand(slot, va("vgadm_bnrs %d %d %d %d %d", vg_banners.integer ? 1 : 0, vg_bnr_interval(),
		                                vg_banners_order.integer == 1 ? 1 : 0, vg_bnr_list.num, vg_bnr_writable ? 1 : 0));
		return;
	}
	if (row < vg_bnr_list.num)
	{
		const vg_banner_t *b = &vg_bnr_list.b[row];

		trap_SendServerCommand(slot, va("vgadm_bnr %d %d %d %d %d %d %d %d \"%s\" \"%s\"", row + 1, b->enabled, b->pos,
		                                b->phase, b->mode, b->team, b->minPlayers, b->maxPlayers, b->text, b->textDe));
	}
}

void vg_Banner_ClientRequest(gentity_t *ent)
{
	int slot = (int)(ent - g_entities);

	if (slot < 0 || slot >= MAX_CLIENTS)
	{
		return;
	}
	if (!vg_AdminDB_LevelHasPerm(vg_Admin_DB(), vg_Admin_SlotLevel(slot), VG_PERM_BANNER))
	{
		return;   /* silently: the page shows "not allowed" by itself */
	}
	/* level.time restarts on every map; a stale value far in the
	 * future must not block. */
	if (level.time < vg_bnr_nextReq[slot] && vg_bnr_nextReq[slot] - level.time <= 1000)
	{
		return;
	}
	vg_bnr_nextReq[slot] = level.time + 1000;
	vg_AdminGui_QueueBanners(slot);
}

/* After a change: send the new list to the issuer (if he has the
 * panel protocol) so the page shows it at once. */
static void vg_bnr_pushTo(const vg_admin_ctx_t *ctx)
{
	if (!vg_Admin_IsConsole(ctx) && vg_Admin_PanelClient(ctx->clientNum))
	{
		vg_AdminGui_QueueBanners(ctx->clientNum);
	}
}

/* ------------------------------------------------------------------ */
/* !banner                                                             */
/* ------------------------------------------------------------------ */

/* "3" -> index 2, with a reply if it is not a banner number. */
static int vg_bnr_argIndex(vg_admin_ctx_t *ctx, int arg)
{
	int n;

	if (ctx->args.argc <= arg || vg_Admin_ParseInt(ctx->args.argv[arg], &n) != 0 || n < 1 || n > vg_bnr_list.num)
	{
		vg_Admin_Reply(ctx, "^3!banner:^7 no banner with that number (1-%d, see !banner list)", vg_bnr_list.num);
		return -1;
	}
	return n - 1;
}

static void vg_bnr_list_f(vg_admin_ctx_t *ctx)
{
	int i;

	vg_Admin_Reply(ctx, "^3!banner:^7 %d banner(s), rotation %s, every %d s, %s order (file %s)", vg_bnr_list.num,
	               vg_banners.integer ? "on" : "off", vg_bnr_interval(), vg_banners_order.integer == 1 ? "random" : "sequential",
	               vg_bnr_fileName());
	for (i = 0; i < vg_bnr_list.num; i++)
	{
		const vg_banner_t *b = &vg_bnr_list.b[i];

		/* Table row: plain text, not a sentence (no translation). */
		vg_Admin_Reply(ctx, " %2d %s %-7s %s^7%s", i + 1, b->enabled ? "+" : "-", vg_Banner_PosName(b->pos), b->text,
		               b->textDe[0] ? " [de]" : "");
	}
}

/* Log line detail "#3 top: text". */
static void vg_bnr_log(vg_admin_ctx_t *ctx, const char *what, int idx)
{
	char detail[300];

	if (idx >= 0 && idx < vg_bnr_list.num)
	{
		Com_sprintf(detail, sizeof(detail), "%s #%d %s: %s", what, idx + 1, vg_Banner_PosName(vg_bnr_list.b[idx].pos),
		            vg_bnr_list.b[idx].text);
	}
	else
	{
		Q_strncpyz(detail, what, sizeof(detail));
	}
	vg_Admin_Log(ctx, "ok", -1, detail);
}

/* The GUI's one-command form:
 *   !banner set <num|new> <on> <pos> <phase> <mode> <team> <min> <max> <text> [<text_de>]
 * One command per SAVE so the GUI never runs into the admin rate limit
 * (5 commands per 10 s) and the file is written once. */
static void vg_bnr_set_f(vg_admin_ctx_t *ctx)
{
	vg_banner_t b;
	int         idx = -1;
	int         on, mn, mx;
	qboolean    isNew;

	if (ctx->args.argc < 11)
	{
		vg_Admin_Reply(ctx, "^3usage:^7 !banner set <number|new> <on 0/1> <position> <phase> <mode> <team> <minplayers> <maxplayers> <text> [<german text>]");
		return;
	}
	isNew = !Q_stricmp(ctx->args.argv[2], "new") ? qtrue : qfalse;
	if (!isNew)
	{
		idx = vg_bnr_argIndex(ctx, 2);
		if (idx < 0)
		{
			return;
		}
	}
	vg_Banner_Default(&b);
	if (vg_Admin_ParseInt(ctx->args.argv[3], &on) != 0 || vg_Admin_ParseInt(ctx->args.argv[8], &mn) != 0
	    || vg_Admin_ParseInt(ctx->args.argv[9], &mx) != 0)
	{
		vg_Admin_Reply(ctx, "^3!banner:^7 on, minplayers and maxplayers must be numbers");
		return;
	}
	b.enabled    = on ? 1 : 0;
	b.minPlayers = mn;
	b.maxPlayers = mx;
	b.pos        = vg_Banner_PosByName(ctx->args.argv[4]);
	b.phase      = vg_Banner_PhaseByName(ctx->args.argv[5]);
	b.mode       = vg_Banner_ModeByName(ctx->args.argv[6]);
	b.team       = vg_Banner_TeamByName(ctx->args.argv[7]);
	if (b.pos < 0 || b.phase < 0 || b.mode < 0 || b.team < 0)
	{
		vg_Admin_Reply(ctx, "^3!banner:^7 unknown position, phase, mode or team (see !help banner)");
		return;
	}
	vg_Banner_CleanText(ctx->args.argv[10], b.text, sizeof(b.text));
	if (ctx->args.argc > 11)
	{
		vg_Banner_CleanText(ctx->args.argv[11], b.textDe, sizeof(b.textDe));
	}
	if (isNew)
	{
		idx = vg_Banner_Add(&vg_bnr_list, &b);
		if (idx < 0)
		{
			if (b.text[0])
			{
				vg_Admin_Reply(ctx, "^3!banner:^7 the list is full (%d banners)", VG_BANNER_MAX);
			}
			else
			{
				vg_Admin_Reply(ctx, "^3!banner:^7 the text is empty");
			}
			return;
		}
	}
	else if (vg_Banner_Replace(&vg_bnr_list, idx, &b) != 0)
	{
		vg_Admin_Reply(ctx, "^3!banner:^7 the text is empty");
		return;
	}
	if (vg_bnr_save(ctx))
	{
		vg_Admin_Reply(ctx, "^3!banner:^7 banner %d saved to %s", idx + 1, vg_bnr_fileName());
	}
	vg_bnr_log(ctx, isNew ? "add" : "edit", idx);
}

/* !banner edit <n> <field> <value...> */
static void vg_bnr_edit_f(vg_admin_ctx_t *ctx)
{
	vg_banner_t b;
	int         idx;
	const char  *field;
	const char  *val;
	int         n = 0;

	idx = vg_bnr_argIndex(ctx, 2);
	if (idx < 0)
	{
		return;
	}
	if (ctx->args.argc < 4)
	{
		vg_Admin_Reply(ctx, "^3usage:^7 !banner edit <number> <text|de|position|on|phase|mode|team|minplayers|maxplayers> <value>");
		return;
	}
	b     = vg_bnr_list.b[idx];
	field = ctx->args.argv[3];
	val   = vg_Admin_ArgsRest(&ctx->args, 4);
	if (!Q_stricmp(field, "text"))
	{
		vg_Banner_CleanText(val, b.text, sizeof(b.text));
	}
	else if (!Q_stricmp(field, "de") || !Q_stricmp(field, "text_de"))
	{
		/* "-" clears the German text (an empty argument cannot be
		 * typed after a command name). */
		vg_Banner_CleanText(!strcmp(val, "-") ? "" : val, b.textDe, sizeof(b.textDe));
	}
	else if (!Q_stricmp(field, "position") || !Q_stricmp(field, "pos"))
	{
		b.pos = vg_Banner_PosByName(val);
	}
	else if (!Q_stricmp(field, "phase"))
	{
		b.phase = vg_Banner_PhaseByName(val);
	}
	else if (!Q_stricmp(field, "mode"))
	{
		b.mode = vg_Banner_ModeByName(val);
	}
	else if (!Q_stricmp(field, "team"))
	{
		b.team = vg_Banner_TeamByName(val);
	}
	else if (!Q_stricmp(field, "on") || !Q_stricmp(field, "enabled") || !Q_stricmp(field, "minplayers")
	         || !Q_stricmp(field, "maxplayers"))
	{
		if (!Q_stricmp(val, "on") || !Q_stricmp(val, "yes"))
		{
			n = 1;
		}
		else if (!Q_stricmp(val, "off") || !Q_stricmp(val, "no"))
		{
			n = 0;
		}
		else if (vg_Admin_ParseInt(val, &n) != 0)
		{
			vg_Admin_Reply(ctx, "^3!banner:^7 that value must be a number");
			return;
		}
		if (!Q_stricmp(field, "minplayers"))
		{
			b.minPlayers = n;
		}
		else if (!Q_stricmp(field, "maxplayers"))
		{
			b.maxPlayers = n;
		}
		else
		{
			b.enabled = n ? 1 : 0;
		}
	}
	else
	{
		vg_Admin_Reply(ctx, "^3usage:^7 !banner edit <number> <text|de|position|on|phase|mode|team|minplayers|maxplayers> <value>");
		return;
	}
	if (b.pos < 0 || b.phase < 0 || b.mode < 0 || b.team < 0)
	{
		vg_Admin_Reply(ctx, "^3!banner:^7 unknown position, phase, mode or team (see !help banner)");
		return;
	}
	if (vg_Banner_Replace(&vg_bnr_list, idx, &b) != 0)
	{
		vg_Admin_Reply(ctx, "^3!banner:^7 the text is empty");
		return;
	}
	if (vg_bnr_save(ctx))
	{
		vg_Admin_Reply(ctx, "^3!banner:^7 banner %d saved to %s", idx + 1, vg_bnr_fileName());
	}
	vg_bnr_log(ctx, "edit", idx);
}

void vg_admin_cmdBanner(vg_admin_ctx_t *ctx)
{
	const char *sub = ctx->args.argc > 1 ? ctx->args.argv[1] : "list";
	int        idx;

	if (!Q_stricmp(sub, "list"))
	{
		vg_bnr_list_f(ctx);
		vg_bnr_pushTo(ctx);
		return;
	}
	if (!Q_stricmp(sub, "set"))
	{
		vg_bnr_set_f(ctx);
		vg_bnr_pushTo(ctx);
		return;
	}
	if (!Q_stricmp(sub, "edit"))
	{
		vg_bnr_edit_f(ctx);
		vg_bnr_pushTo(ctx);
		return;
	}
	if (!Q_stricmp(sub, "add"))
	{
		/* !banner add <position> <text...> - the typed short form. */
		vg_banner_t b;

		vg_Banner_Default(&b);
		if (ctx->args.argc < 4 || (b.pos = vg_Banner_PosByName(ctx->args.argv[2])) < 0)
		{
			vg_Admin_Reply(ctx, "^3usage:^7 !banner add <chat|center|top|popup|console> <text>");
			return;
		}
		vg_Banner_CleanText(vg_Admin_ArgsRest(&ctx->args, 3), b.text, sizeof(b.text));
		idx = vg_Banner_Add(&vg_bnr_list, &b);
		if (idx < 0)
		{
			if (b.text[0])
			{
				vg_Admin_Reply(ctx, "^3!banner:^7 the list is full (%d banners)", VG_BANNER_MAX);
			}
			else
			{
				vg_Admin_Reply(ctx, "^3!banner:^7 the text is empty");
			}
			return;
		}
		if (vg_bnr_save(ctx))
		{
			vg_Admin_Reply(ctx, "^3!banner:^7 banner %d saved to %s", idx + 1, vg_bnr_fileName());
		}
		vg_bnr_log(ctx, "add", idx);
		vg_bnr_pushTo(ctx);
		return;
	}
	if (!Q_stricmp(sub, "del") || !Q_stricmp(sub, "delete") || !Q_stricmp(sub, "remove"))
	{
		char detail[300];

		idx = vg_bnr_argIndex(ctx, 2);
		if (idx < 0)
		{
			return;
		}
		Com_sprintf(detail, sizeof(detail), "del #%d %s: %s", idx + 1, vg_Banner_PosName(vg_bnr_list.b[idx].pos), vg_bnr_list.b[idx].text);
		vg_Banner_Delete(&vg_bnr_list, idx);
		if (vg_bnr_last >= vg_bnr_list.num)
		{
			vg_bnr_last = -1;
		}
		if (vg_bnr_save(ctx))
		{
			vg_Admin_Reply(ctx, "^3!banner:^7 banner %d deleted, %d left", idx + 1, vg_bnr_list.num);
		}
		vg_Admin_Log(ctx, "ok", -1, detail);
		vg_bnr_pushTo(ctx);
		return;
	}
	if (!Q_stricmp(sub, "move"))
	{
		int        to;
		const char *dir = ctx->args.argc > 3 ? ctx->args.argv[3] : "";

		idx = vg_bnr_argIndex(ctx, 2);
		if (idx < 0)
		{
			return;
		}
		if (!Q_stricmp(dir, "up"))
		{
			to = idx - 1;
		}
		else if (!Q_stricmp(dir, "down"))
		{
			to = idx + 1;
		}
		else if (vg_Admin_ParseInt(dir, &to) == 0)
		{
			to--;
		}
		else
		{
			vg_Admin_Reply(ctx, "^3usage:^7 !banner move <number> <up|down|new number>");
			return;
		}
		if (to < 0 || to >= vg_bnr_list.num)
		{
			vg_Admin_Reply(ctx, "^3!banner:^7 banner %d cannot move there", idx + 1);
			return;
		}
		vg_Banner_Move(&vg_bnr_list, idx, to);
		vg_bnr_last = -1;
		if (vg_bnr_save(ctx))
		{
			vg_Admin_Reply(ctx, "^3!banner:^7 banner %d is now number %d", idx + 1, to + 1);
		}
		vg_bnr_log(ctx, "move", to);
		vg_bnr_pushTo(ctx);
		return;
	}
	if (!Q_stricmp(sub, "test"))
	{
		idx = vg_bnr_argIndex(ctx, 2);
		if (idx < 0)
		{
			return;
		}
		/* A player sees it alone, in its real position; the console
		 * has no screen, so from rcon it goes to everybody (that is
		 * what an owner testing from rcon wants to watch in game). */
		vg_bnr_show(idx, vg_Admin_IsConsole(ctx) ? -1 : ctx->clientNum);
		vg_Admin_Reply(ctx, "^3!banner:^7 banner %d shown (%s)", idx + 1, vg_Banner_PosName(vg_bnr_list.b[idx].pos));
		return;
	}
	if (!Q_stricmp(sub, "on") || !Q_stricmp(sub, "off"))
	{
		/* vg_banners is CVAR_ARCHIVE: the switch survives a restart
		 * unless server.cfg sets it again (docs/ADMIN.md). */
		trap_Cvar_Set("vg_banners", !Q_stricmp(sub, "on") ? "1" : "0");
		trap_Cvar_Update(&vg_banners);
		if (!Q_stricmp(sub, "on"))
		{
			vg_Admin_Reply(ctx, "^3!banner:^7 rotation switched on");
		}
		else
		{
			vg_Admin_Reply(ctx, "^3!banner:^7 rotation switched off");
		}
		vg_Admin_Log(ctx, "ok", -1, sub);
		vg_bnr_pushTo(ctx);
		return;
	}
	if (!Q_stricmp(sub, "interval"))
	{
		int s;

		if (ctx->args.argc < 3 || vg_Admin_ParseInt(ctx->args.argv[2], &s) != 0 || s < VG_BANNER_INTERVAL_MIN || s > VG_BANNER_INTERVAL_MAX)
		{
			vg_Admin_Reply(ctx, "^3usage:^7 !banner interval <seconds %d-%d>", VG_BANNER_INTERVAL_MIN, VG_BANNER_INTERVAL_MAX);
			return;
		}
		trap_Cvar_Set("vg_banners_interval", va("%d", s));
		trap_Cvar_Update(&vg_banners_interval);
		/* The new interval counts from now, also when it is shorter. */
		vg_bnr_nextTime = level.time + s * 1000;
		vg_Admin_Reply(ctx, "^3!banner:^7 a banner every %d seconds", s);
		vg_Admin_Log(ctx, "ok", -1, va("interval %d", s));
		vg_bnr_pushTo(ctx);
		return;
	}
	if (!Q_stricmp(sub, "order"))
	{
		const char *o = ctx->args.argc > 2 ? ctx->args.argv[2] : "";
		qboolean   rnd;

		if (!Q_stricmp(o, "random"))
		{
			rnd = qtrue;
		}
		else if (!Q_stricmp(o, "seq") || !Q_stricmp(o, "sequential"))
		{
			rnd = qfalse;
		}
		else
		{
			vg_Admin_Reply(ctx, "^3usage:^7 !banner order <seq|random>");
			return;
		}
		trap_Cvar_Set("vg_banners_order", rnd ? "1" : "0");
		trap_Cvar_Update(&vg_banners_order);
		if (rnd)
		{
			vg_Admin_Reply(ctx, "^3!banner:^7 random order");
		}
		else
		{
			vg_Admin_Reply(ctx, "^3!banner:^7 sequential order");
		}
		vg_Admin_Log(ctx, "ok", -1, rnd ? "order random" : "order seq");
		vg_bnr_pushTo(ctx);
		return;
	}
	if (!Q_stricmp(sub, "reload"))
	{
		vg_bnr_load();
		vg_bnr_last = -1;
		vg_Admin_Reply(ctx, "^3!banner:^7 %d banner(s) loaded from %s", vg_bnr_list.num, vg_bnr_fileName());
		vg_Admin_Log(ctx, "ok", -1, "reload");
		vg_bnr_pushTo(ctx);
		return;
	}
	vg_Admin_Reply(ctx, "^3usage:^7 !banner [list|add|set|edit|del|move|test|on|off|interval|order|reload] (see !help banner)");
}

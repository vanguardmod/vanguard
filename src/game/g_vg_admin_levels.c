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
 * g_vg_admin_levels.c — the level editor (v0.16.0): the !level command
 * behind the admin menu's LEVELS page, the data that page shows, and
 * the paced sender for the BANNERS / LEVELS page lists. Design:
 * docs/ADMIN.md "Level editor".
 *
 * Every rule that decides whether an edit is allowed (rank, grant, top
 * level, level 0, levels in use) lives in the SDK-free core
 * (g_vg_admin_core.c, vg_AdminLvl_*) and is pinned by
 * tests/admin/test_vg_admin.c. This file only:
 *   - builds the actor (level + permission set) of the issuer,
 *   - applies one change to the loaded levels, writes the levels file
 *     safely (read-only check, timestamped backup, atomic replace:
 *     vg_Admin_WriteTextFile) and then RELOADS it (vg_Admin_ReloadAll),
 *     so what is in force is exactly what is on disk,
 *   - restores the previous levels if the write fails (a read-only
 *     file must not leave the server running on rules that are not
 *     saved anywhere),
 *   - logs every attempt with who/what (vg_Admin_Log).
 */

#include "g_vg_admin_local.h"

/* GUI lines per client and server frame. 4 x 20 frames = 80 lines per
 * second: a full list (33 lines) arrives within half a second, and the
 * client's 64-slot reliable command buffer never sees more than a
 * handful at once. */
#define VG_ADMGUI_PER_FRAME   4
/* Stored admins per page of the LEVELS page's admin list. */
#define VG_ADMGUI_ADM_PAGE    10
/* "Idle" marker of a queue. */
#define VG_ADMGUI_IDLE        (-2)

typedef struct
{
	int bnrNext;     /* -1 header, >= 0 row, IDLE                     */
	int lvlNext;     /* same for the levels list                      */
	int admLevel;    /* admin list: level and page being sent         */
	int admPage;
	int admNext;     /* -1 header, >= 0 row of the page, IDLE         */
	int nextLvlReq;  /* level.time of the next served vgadm_levels    */
	int nextAdmReq;  /* same for vgadm_lvladm (separate: the page asks
	                  * for the admins right after the levels arrive) */
	int pendAdmLevel; /* a rate-limited vgadm_lvladm, served later    */
	int pendAdmPage;  /* (VG_ADMGUI_IDLE = none)                      */
} vg_admgui_slot_t;

static vg_admgui_slot_t vg_admgui[MAX_CLIENTS];

/* Copy of the levels before a change, restored if the write fails. */
static vg_admin_level_t vg_lvl_backup[VG_ADMIN_MAX_LEVELS];
static int              vg_lvl_backupNum;

/* ------------------------------------------------------------------ */
/* Paced GUI sender                                                    */
/* ------------------------------------------------------------------ */

void vg_AdminGui_Reset(int slot)
{
	if (slot >= 0 && slot < MAX_CLIENTS)
	{
		vg_admgui[slot].bnrNext = VG_ADMGUI_IDLE;
		vg_admgui[slot].lvlNext = VG_ADMGUI_IDLE;
		vg_admgui[slot].admNext = VG_ADMGUI_IDLE;
		vg_admgui[slot].nextLvlReq = 0;
		vg_admgui[slot].nextAdmReq = 0;
		vg_admgui[slot].pendAdmLevel = VG_ADMGUI_IDLE;
		vg_admgui[slot].pendAdmPage  = 1;
	}
}

/* Start sending the admins of level "want", page "page" (clamped). */
static void vg_admgui_serveAdmins(int slot, int want, int page)
{
	vg_admin_db_t *db = vg_Admin_DB();
	int           total;
	int           pages;

	if (vg_AdminDB_FindLevel(db, want) < 0)
	{
		return;   /* deleted meanwhile */
	}
	total = vg_AdminLvl_CountAdmins(db, want);
	pages = total > 0 ? (total + VG_ADMGUI_ADM_PAGE - 1) / VG_ADMGUI_ADM_PAGE : 1;
	if (page > pages)
	{
		page = pages;
	}
	vg_admgui[slot].nextAdmReq = level.time + 500;
	vg_admgui[slot].admLevel   = want;
	vg_admgui[slot].admPage    = page;
	vg_admgui[slot].admNext    = -1;
}

void vg_AdminGui_QueueBanners(int slot)
{
	if (slot >= 0 && slot < MAX_CLIENTS)
	{
		/* Restart from the header: a list already being sent is
		 * replaced by the current one. */
		vg_admgui[slot].bnrNext = -1;
	}
}

static void vg_admgui_queueLevels(int slot)
{
	if (slot >= 0 && slot < MAX_CLIENTS)
	{
		vg_admgui[slot].lvlNext = -1;
	}
}

/* The stored admins of a level, in table order: index of the k-th one
 * in db->admins, or -1. */
static int vg_admgui_adminAt(int lvl, int k)
{
	vg_admin_db_t *db = vg_Admin_DB();
	int           i;

	for (i = 0; i < db->numAdmins; i++)
	{
		if (db->admins[i].level == lvl && k-- == 0)
		{
			return i;
		}
	}
	return -1;
}

/* Header of the levels list:
 *   vgadm_lvls <mylevel> <canedit> <writable> <count> <myletters>
 * canedit = the level holds leveledit; myletters = his own permissions
 * (the page greys the ones he cannot grant). writable is always 1 here:
 * a read-only file is only found when writing (the reply says so). */
static void vg_admgui_sendLevelsHeader(int slot)
{
	vg_admin_db_t *db = vg_Admin_DB();
	int           lvl = vg_Admin_SlotLevel(slot);
	int           li  = vg_AdminDB_FindLevel(db, lvl);
	char          letters[VG_PERM_COUNT + 2];

	if (li >= 0)
	{
		vg_Admin_PermLetters(db->levels[li].perms, letters, sizeof(letters));
	}
	else
	{
		Q_strncpyz(letters, "-", sizeof(letters));
	}
	trap_SendServerCommand(slot, va("vgadm_lvls %d %d 1 %d %s", lvl,
	                                vg_AdminDB_LevelHasPerm(db, lvl, VG_PERM_LEVELEDIT) ? 1 : 0, db->numLevels, letters));
}

/* One level: vgadm_lvl <level> <admins> <letters> "<name>" "<greeting>"
 * (name and greeting are sanitised when loaded: no '"'). */
static void vg_admgui_sendLevel(int slot, int i)
{
	vg_admin_db_t          *db = vg_Admin_DB();
	const vg_admin_level_t *l  = &db->levels[i];
	char                   letters[VG_PERM_COUNT + 2];

	vg_Admin_PermLetters(l->perms, letters, sizeof(letters));
	trap_SendServerCommand(slot, va("vgadm_lvl %d %d %s \"%s\" \"%s\"", l->level, vg_AdminLvl_CountAdmins(db, l->level),
	                                letters, l->name, l->greeting));
}

/* Admin list header: vgadm_lvlah <level> <page> <pages> <total>;
 * rows: vgadm_lvla <level> <shortid> <slot> "<name>" (slot -1 = not
 * connected). */
static void vg_admgui_sendAdmin(int slot, int row)
{
	vg_admgui_slot_t *g     = &vg_admgui[slot];
	vg_admin_db_t    *db    = vg_Admin_DB();
	int              total  = vg_AdminLvl_CountAdmins(db, g->admLevel);
	int              pages  = total > 0 ? (total + VG_ADMGUI_ADM_PAGE - 1) / VG_ADMGUI_ADM_PAGE : 1;

	if (row < 0)
	{
		trap_SendServerCommand(slot, va("vgadm_lvlah %d %d %d %d", g->admLevel, g->admPage, pages, total));
		return;
	}
	{
		int  a = vg_admgui_adminAt(g->admLevel, (g->admPage - 1) * VG_ADMGUI_ADM_PAGE + row);
		char sid[VG_ADMIN_SHORTID_LEN + 1];
		char nm[VG_ADMIN_NAME_MAX];

		if (a < 0)
		{
			return;
		}
		vg_Admin_ShortId(db->admins[a].id, sid);
		vg_Admin_Sanitize(db->admins[a].name, nm, sizeof(nm));
		trap_SendServerCommand(slot, va("vgadm_lvla %d %s %d \"%s\"", g->admLevel, sid, vg_Admin_SlotOfId(db->admins[a].id), nm));
	}
}

void vg_AdminGui_Frame(void)
{
	int slot;

	for (slot = 0; slot < MAX_CLIENTS; slot++)
	{
		vg_admgui_slot_t *g = &vg_admgui[slot];
		int              budget = VG_ADMGUI_PER_FRAME;

		if (g->bnrNext == VG_ADMGUI_IDLE && g->lvlNext == VG_ADMGUI_IDLE && g->admNext == VG_ADMGUI_IDLE
		    && g->pendAdmLevel == VG_ADMGUI_IDLE)
		{
			continue;
		}
		if (level.clients[slot].pers.connected != CON_CONNECTED)
		{
			vg_AdminGui_Reset(slot);
			continue;
		}
		while (budget > 0 && g->bnrNext != VG_ADMGUI_IDLE)
		{
			vg_Banner_GuiSend(slot, g->bnrNext);
			budget--;
			g->bnrNext++;
			if (g->bnrNext >= vg_Banner_GuiCount())
			{
				g->bnrNext = VG_ADMGUI_IDLE;
			}
		}
		while (budget > 0 && g->lvlNext != VG_ADMGUI_IDLE)
		{
			if (g->lvlNext < 0)
			{
				vg_admgui_sendLevelsHeader(slot);
			}
			else if (g->lvlNext < vg_Admin_DB()->numLevels)
			{
				vg_admgui_sendLevel(slot, g->lvlNext);
			}
			budget--;
			g->lvlNext++;
			if (g->lvlNext >= vg_Admin_DB()->numLevels)
			{
				g->lvlNext = VG_ADMGUI_IDLE;
			}
		}
		/* a kept (rate-limited) admin list request, once allowed */
		if (g->pendAdmLevel != VG_ADMGUI_IDLE
		    && (level.time >= g->nextAdmReq || g->nextAdmReq - level.time > 500))
		{
			int want = g->pendAdmLevel;

			g->pendAdmLevel = VG_ADMGUI_IDLE;
			vg_admgui_serveAdmins(slot, want, g->pendAdmPage);
		}
		while (budget > 0 && g->admNext != VG_ADMGUI_IDLE)
		{
			vg_admgui_sendAdmin(slot, g->admNext);
			budget--;
			g->admNext++;
			if (g->admNext >= VG_ADMGUI_ADM_PAGE
			    || (g->admPage - 1) * VG_ADMGUI_ADM_PAGE + g->admNext >= vg_AdminLvl_CountAdmins(vg_Admin_DB(), g->admLevel))
			{
				g->admNext = VG_ADMGUI_IDLE;
			}
		}
	}
}

void vg_AdminLvl_ClientRequest(gentity_t *ent, const char *cmd)
{
	int           slot = (int)(ent - g_entities);
	int           lvl;
	vg_admin_db_t *db  = vg_Admin_DB();

	if (slot < 0 || slot >= MAX_CLIENTS)
	{
		return;
	}
	lvl = vg_Admin_SlotLevel(slot);

	if (!Q_stricmp(cmd, "vgadm_levels"))
	{
		int *next = &vg_admgui[slot].nextLvlReq;

		/* Two requests per second at most (level.time restarts every
		 * map: a stale value far in the future must not block). */
		if (level.time < *next && *next - level.time <= 500)
		{
			return;
		}
		*next = level.time + 500;
		/* Same information as !levlist / !levinfo: same permission. */
		if (vg_AdminDB_LevelHasPerm(db, lvl, VG_PERM_LEVLIST) || vg_AdminDB_LevelHasPerm(db, lvl, VG_PERM_LEVELEDIT))
		{
			vg_admgui_queueLevels(slot);
		}
		return;
	}
	/* vgadm_lvladm <level> <page>: who holds a level, also offline.
	 * Only for those who can act on it (setlevel) or edit levels. */
	if (vg_AdminDB_LevelHasPerm(db, lvl, VG_PERM_SETLEVEL) || vg_AdminDB_LevelHasPerm(db, lvl, VG_PERM_LEVELEDIT))
	{
		char a1[16];
		char a2[16];
		int  want;
		int  page;

		trap_Argv(1, a1, sizeof(a1));
		trap_Argv(2, a2, sizeof(a2));
		if (vg_Admin_ParseInt(a1, &want) != 0 || vg_AdminDB_FindLevel(db, want) < 0)
		{
			return;
		}
		if (vg_Admin_ParseInt(a2, &page) != 0 || page < 1)
		{
			page = 1;
		}
		/* Two per second at most. A request inside the limit is NOT
		 * dropped but kept (the latest one wins) and served by
		 * vg_AdminGui_Frame when the limit allows: arrowing quickly
		 * through the levels list sends one request per row, and the
		 * list must end up showing the row the admin stopped on. */
		if (level.time < vg_admgui[slot].nextAdmReq && vg_admgui[slot].nextAdmReq - level.time <= 500)
		{
			vg_admgui[slot].pendAdmLevel = want;
			vg_admgui[slot].pendAdmPage  = page;
			return;
		}
		vg_admgui[slot].pendAdmLevel = VG_ADMGUI_IDLE;
		vg_admgui_serveAdmins(slot, want, page);
	}
}

/* ------------------------------------------------------------------ */
/* !level                                                              */
/* ------------------------------------------------------------------ */

/* The issuer as the core sees him. */
static void vg_lvl_actor(const vg_admin_ctx_t *ctx, vg_admin_actor_t *a)
{
	vg_admin_db_t *db = vg_Admin_DB();
	int           li  = vg_AdminDB_FindLevel(db, ctx->level);
	static unsigned char none[VG_PERM_COUNT];

	a->level     = ctx->level;
	a->isConsole = vg_Admin_IsConsole(ctx) ? 1 : 0;
	a->perms     = li >= 0 ? db->levels[li].perms : none;
}

/* Reply for a refused edit (VG_LVLERR_*). */
static void vg_lvl_replyErr(vg_admin_ctx_t *ctx, int err, int lvl, int badPerm)
{
	switch (err)
	{
	case VG_LVLERR_NOTFOUND:
		vg_Admin_Reply(ctx, "^3!level:^7 level %d is not defined (see !levlist)", lvl);
		break;
	case VG_LVLERR_RANK:
		vg_Admin_Reply(ctx, "^3!level:^7 you can only edit levels below your own level (%d)", ctx->level);
		break;
	case VG_LVLERR_GRANT:
		vg_Admin_Reply(ctx, "^3!level:^7 you cannot grant '%s': your own level does not have it", vg_Admin_PermName(badPerm) ? vg_Admin_PermName(badPerm) : "?");
		break;
	case VG_LVLERR_TOP:
		vg_Admin_Reply(ctx, "^3!level:^7 level %d is the highest level (server owner): it cannot be deleted or lose permissions here - edit the file by hand", lvl);
		break;
	case VG_LVLERR_ZERO:
		vg_Admin_Reply(ctx, "^3!level:^7 level 0 is everybody's default level and cannot be deleted");
		break;
	case VG_LVLERR_INUSE:
		vg_Admin_Reply(ctx, "^3!level:^7 %d admin(s) still have level %d: give them another level first (!setlevel)", vg_AdminLvl_CountAdmins(vg_Admin_DB(), lvl), lvl);
		break;
	case VG_LVLERR_EXISTS:
		vg_Admin_Reply(ctx, "^3!level:^7 level %d exists already", lvl);
		break;
	case VG_LVLERR_RANGE:
		vg_Admin_Reply(ctx, "^3!level:^7 the level number must be between 0 and %d", VG_ADMIN_LEVEL_MAX);
		break;
	case VG_LVLERR_FULL:
		vg_Admin_Reply(ctx, "^3!level:^7 no room for another level (at most %d)", VG_ADMIN_MAX_LEVELS);
		break;
	case VG_LVLERR_NAME:
		vg_Admin_Reply(ctx, "^3!level:^7 the name must not be empty");
		break;
	default:
		break;
	}
}

static void vg_lvl_saveBackup(void)
{
	vg_admin_db_t *db = vg_Admin_DB();

	memcpy(vg_lvl_backup, db->levels, sizeof(vg_lvl_backup));
	vg_lvl_backupNum = db->numLevels;
}

static void vg_lvl_restoreBackup(void)
{
	vg_admin_db_t *db = vg_Admin_DB();

	memcpy(db->levels, vg_lvl_backup, sizeof(vg_lvl_backup));
	db->numLevels = vg_lvl_backupNum;
}

/*
 * What an edit changed, for the admin log ("who changed what"): the
 * level before the edit comes from the backup, the level after from the
 * database. Gives e.g. "+permban -kick", "name 'Admin' -> 'Mod'",
 * "greeting", "added 'Trial'", "deleted 'Trial'". Cut to the buffer.
 */
static void vg_lvl_describe(int lvl, char *out, int size)
{
	vg_admin_db_t          *db     = vg_Admin_DB();
	const vg_admin_level_t *before = NULL;
	const vg_admin_level_t *after  = NULL;
	int                    i;

	out[0] = '\0';
	for (i = 0; i < vg_lvl_backupNum; i++)
	{
		if (vg_lvl_backup[i].level == lvl)
		{
			before = &vg_lvl_backup[i];
		}
	}
	i = vg_AdminDB_FindLevel(db, lvl);
	if (i >= 0)
	{
		after = &db->levels[i];
	}
	if (!before && after)
	{
		Q_strncpyz(out, va("added '%s'", after->name), size);
		return;
	}
	if (before && !after)
	{
		Q_strncpyz(out, va("deleted '%s'", before->name), size);
		return;
	}
	if (!before || !after)
	{
		return;
	}
	if (strcmp(before->name, after->name))
	{
		Q_strcat(out, size, va("name '%s' -> '%s' ", before->name, after->name));
	}
	if (strcmp(before->greeting, after->greeting))
	{
		Q_strcat(out, size, "greeting ");
	}
	for (i = 0; i < VG_PERM_COUNT; i++)
	{
		if (before->perms[i] != after->perms[i])
		{
			Q_strcat(out, size, va("%c%s ", after->perms[i] ? '+' : '-', vg_Admin_PermName(i)));
		}
	}
	if (!out[0])
	{
		Q_strncpyz(out, "no change", size);
	}
}

/*
 * After a successful core edit: write, reload, report, log. On a write
 * failure the levels in memory go back to the state before the edit.
 */
static void vg_lvl_commit(vg_admin_ctx_t *ctx, const char *what, int lvl)
{
	char err[160];
	char change[160];
	char detail[200];

	if (!vg_Admin_SaveLevels(err, sizeof(err)))
	{
		vg_lvl_restoreBackup();
		G_Printf("^1vg_admin: level editor: %s\n", err);
		vg_Admin_Reply(ctx, "^3!level:^7 NOT saved, nothing changed: %s", err);
		Com_sprintf(detail, sizeof(detail), "%s %d: %s", what, lvl, err);
		vg_Admin_Log(ctx, "failed", -1, detail);
		return;
	}
	/* Reload from disk: the file is the truth, and every player gets
	 * his (possibly changed) command list. The issuer's level number
	 * cannot change through !level, but his permissions can't either
	 * (rule 1), so ctx stays valid. */
	vg_lvl_describe(lvl, change, sizeof(change));
	vg_Admin_ReloadAll();
	vg_Admin_Reply(ctx, "^3!level:^7 level %d saved to %s and reloaded", lvl, vg_Admin_LevelsFileName());
	/* the log gets the actual change, not just the command, so "who
	 * gave level 2 ban?" can be answered from vg_admin.log alone */
	Com_sprintf(detail, sizeof(detail), "%s %d: %s", what, lvl, change);
	vg_Admin_Log(ctx, "ok", -1, detail);
	if (!vg_Admin_IsConsole(ctx) && vg_Admin_PanelClient(ctx->clientNum))
	{
		vg_admgui_queueLevels(ctx->clientNum);
	}
}

/* Parse "<level>" at argument i, with a usage reply. */
static qboolean vg_lvl_argLevel(vg_admin_ctx_t *ctx, int i, int *lvl)
{
	if (ctx->args.argc <= i || vg_Admin_ParseInt(ctx->args.argv[i], lvl) != 0)
	{
		vg_Admin_Reply(ctx, "^3usage:^7 !level <add|del|name|greeting|perms|grant|revoke> <level> ... (see !help level)");
		return qfalse;
	}
	return qtrue;
}

/* Log a refused attempt too: probing the rules must be visible. */
static void vg_lvl_denied(vg_admin_ctx_t *ctx, int err, int lvl, int badPerm)
{
	/* Readable rule names for the log, in vg_admin_lvlerr_t order. */
	static const char *const rules[] = { "ok", "notfound", "rank", "grant", "top", "zero", "inuse", "exists", "range", "full", "name" };
	char                     detail[200];

	vg_lvl_replyErr(ctx, err, lvl, badPerm);

	Com_sprintf(detail, sizeof(detail), "%s %d: %s%s%s", ctx->args.argc > 1 ? ctx->args.argv[1] : "?", lvl,
	            (err >= 0 && err < (int)ARRAY_LEN(rules)) ? rules[err] : "?",
	            badPerm >= 0 ? " perm " : "", badPerm >= 0 ? vg_Admin_PermName(badPerm) : "");
	vg_Admin_Log(ctx, "denied", -1, detail);
}

void vg_admin_cmdLevel(vg_admin_ctx_t *ctx)
{
	vg_admin_db_t    *db = vg_Admin_DB();
	vg_admin_actor_t a;
	const char       *sub = ctx->args.argc > 1 ? ctx->args.argv[1] : "";
	int              lvl  = -1;
	int              err  = VG_LVLERR_OK;
	int              bad  = -1;

	vg_lvl_actor(ctx, &a);

	if (!sub[0] || !Q_stricmp(sub, "list"))
	{
		int i;

		vg_Admin_Reply(ctx, "^3!level:^7 level admins letters name");
		for (i = 0; i < db->numLevels; i++)
		{
			char letters[VG_PERM_COUNT + 2];

			vg_Admin_PermLetters(db->levels[i].perms, letters, sizeof(letters));
			vg_Admin_Reply(ctx, "  %5d %6d %-12s %s^7", db->levels[i].level, vg_AdminLvl_CountAdmins(db, db->levels[i].level), letters,
			               db->levels[i].name);
		}
		if (!vg_Admin_IsConsole(ctx) && vg_Admin_PanelClient(ctx->clientNum))
		{
			vg_admgui_queueLevels(ctx->clientNum);
		}
		return;
	}
	if (!vg_lvl_argLevel(ctx, 2, &lvl))
	{
		return;
	}
	vg_lvl_saveBackup();

	if (!Q_stricmp(sub, "add"))
	{
		if (ctx->args.argc < 4)
		{
			vg_Admin_Reply(ctx, "^3usage:^7 !level add <level> <name>");
			return;
		}
		err = vg_AdminLvl_Add(db, &a, lvl, vg_Admin_ArgsRest(&ctx->args, 3));
	}
	else if (!Q_stricmp(sub, "del") || !Q_stricmp(sub, "delete"))
	{
		err = vg_AdminLvl_Delete(db, &a, lvl);
	}
	else if (!Q_stricmp(sub, "name") || !Q_stricmp(sub, "rename"))
	{
		if (ctx->args.argc < 4)
		{
			vg_Admin_Reply(ctx, "^3usage:^7 !level name <level> <new name>");
			return;
		}
		err = vg_AdminLvl_Rename(db, &a, lvl, vg_Admin_ArgsRest(&ctx->args, 3));
	}
	else if (!Q_stricmp(sub, "greeting"))
	{
		/* "-" = no greeting (an empty argument cannot be typed). */
		const char *g = vg_Admin_ArgsRest(&ctx->args, 3);

		err = vg_AdminLvl_SetGreeting(db, &a, lvl, !strcmp(g, "-") ? "" : g);
	}
	else if (!Q_stricmp(sub, "perms") || !Q_stricmp(sub, "grant") || !Q_stricmp(sub, "revoke"))
	{
		unsigned char newp[VG_PERM_COUNT];
		int           li = vg_AdminDB_FindLevel(db, lvl);
		int           i;

		if (li < 0)
		{
			vg_lvl_denied(ctx, VG_LVLERR_NOTFOUND, lvl, -1);
			return;
		}
		if (ctx->args.argc < 4)
		{
			vg_Admin_Reply(ctx, "^3usage:^7 !level perms <level> <letters|->   or   !level grant|revoke <level> <permission names>");
			return;
		}
		if (!Q_stricmp(sub, "perms"))
		{
			/* The complete new set as permission letters (the GUI's
			 * SAVE sends exactly this: one command per save). "-" =
			 * none. Letters are case-sensitive ('b' ban, 'B'
			 * showbans); '*' is refused here on purpose - the set
			 * must be explicit. */
			const char *letters = ctx->args.argv[3];

			memset(newp, 0, sizeof(newp));
			if (strcmp(letters, "-"))
			{
				for (i = 0; letters[i]; i++)
				{
					int p = vg_Admin_PermByLetter(letters[i]);

					if (p < 0)
					{
						vg_Admin_Reply(ctx, "^3!level:^7 '%c' is not a permission letter (see !levinfo)", letters[i]);
						return;
					}
					newp[p] = 1;
				}
			}
		}
		else
		{
			qboolean grant = !Q_stricmp(sub, "grant") ? qtrue : qfalse;

			memcpy(newp, db->levels[li].perms, sizeof(newp));
			for (i = 3; i < ctx->args.argc; i++)
			{
				int p = vg_Admin_PermByName(ctx->args.argv[i]);

				if (p < 0)
				{
					char nm[64];

					vg_Admin_Sanitize(ctx->args.argv[i], nm, sizeof(nm));
					vg_Admin_Reply(ctx, "^3!level:^7 '%s' is not a permission name (see !levinfo)", nm);
					return;
				}
				newp[p] = grant ? 1 : 0;
			}
		}
		err = vg_AdminLvl_SetPerms(db, &a, lvl, newp, &bad);
	}
	else
	{
		vg_Admin_Reply(ctx, "^3usage:^7 !level <list|add|del|name|greeting|perms|grant|revoke> <level> ... (see !help level)");
		return;
	}

	if (err != VG_LVLERR_OK)
	{
		/* Nothing was changed by a refused core call; restore anyway
		 * so a future core change cannot leave half an edit behind. */
		vg_lvl_restoreBackup();
		vg_lvl_denied(ctx, err, lvl, bad);
		return;
	}
	vg_lvl_commit(ctx, sub, lvl);
}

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
 * ui_vg_admin.c — the in-game admin menu (admin system phase 2).
 *
 * The menu is a thin front end for the "!commands" of the server-side
 * admin system (src/game/g_vg_admin*.c): every button sends the same
 * client command an admin could type ("!kick 3 spam"), always with the
 * SLOT number (never a name — names are chosen by players and could be
 * ambiguous or crafted), so permissions, the protection rule, the rate
 * limit and the admin log stay in one place on the server. Nothing in
 * this file decides who may do what: the level and the command list the
 * server announced only open the menu, show the admin his level and
 * grey out the buttons he could not use anyway (v0.11.1) - a forged
 * cvar re-enables a button the server still refuses.
 *
 * Data flow: the server sends vgadm_perms / vgadm_list to cgame
 * (src/game/bg_vg_admin_proto.h); cgame validates them and hands them
 * over as the console commands vgadm_ui_perms / vgadm_ui_list
 * (src/cgame/cg_vg_admin.c), handled below. Names and teams come from
 * the public player configstrings, like the stock vote menus.
 *
 * Admin panel (v0.12.0, etmain/ui/vg_adminpanel.menu): RESULTS, BANS
 * and ADMIN CHAT tabs fed by vgadm_ui_out / _chat / _bans / _ban (hex
 * texts from cgame), plus the "last results" strip of the admin menu,
 * so an admin never needs the console. See "Admin panel" below.
 *
 * Labels: the menu file (etmain/ui/vg_admin.menu) holds English texts;
 * the UI translates every menu text at load time through the mod's
 * catalog (cl_lang), so German needs only the .po entries.
 */

#include "ui_local.h"
#include "ui_vg_admin.h"
#include "../game/bg_vg_admin_proto.h"   /* panel texts: hex transport, cleaning */
#include "../game/bg_vg_funwar.h"       /* v0.14.0: war modes + !insanity switches */

/* Durations offered by the menu (cvar ui_vg_adm_duration). Only these
 * characters ever reach the command line, see UI_VgAdmin_Duration. */
#define UI_VGADM_DEFAULT_DURATION "1h"

typedef struct
{
	int  slot;
	char name[MAX_NAME_LENGTH * 2];
	char team[8];
	char level[12];
	char marks[16];
} uiVgAdmRow_t;

static struct
{
	int          level;                      /* own level, from the server */
	qboolean     have[MAX_CLIENTS];          /* vgadm_list data per slot   */
	int          lvl[MAX_CLIENTS];
	char         sid[MAX_CLIENTS][12];
	char         marks[MAX_CLIENTS][16];
	uiVgAdmRow_t rows[MAX_CLIENTS];
	int          numRows;
	int          selRow;                     /* listbox selection          */
	int          selMap;                     /* map listbox selection      */
	int          nextBuild;                  /* realTime of the next rebuild */
	/* v0.13.0 FUN panel: the server's fun flags (vgadm_fun) and which
	 * fun commands the level holds (bit i = uiVgAdmFunCmds[i]). */
	qboolean     funOn;                      /* vg_fun + vg_fun_tyranny  */
	qboolean     funAll;                     /* + vg_fun_tyranny_all     */
	int          funPerms;
	/* v0.14.0 WEAPON WAR / INSANITY rows: vg_fun (vgadm_war), the running
	 * war mode (index into bg_vg_funwar.c's table), the !insanity
	 * switches that are on (bit i = vg_INS_Get(i)), and whether the
	 * level holds "war" / "insanity" (vgadm_perms). */
	qboolean     warFun;
	int          warMode;
	int          warBits;
	qboolean     warPerm;
	qboolean     insPerm;
	/* v0.14.0 BOTS panel: does the level hold "bot" (vgadm_perms), and
	 * the server's Omni-bot state (vgadm_bot, UIVGB_* indices). */
	qboolean     botPerm;
	qboolean     botValid;                   /* a vgadm_bot arrived       */
	int          bot[VG_ADMPROTO_BOT_FIELDS];
	/* v0.13.1: menu to open as soon as the server confirms the level
	 * (see UI_VgAdmin_Open), and the realTime of that request. */
	char         pendingOpen[32];
	int          pendingTime;
} uiVgAdm;

/* How long a deferred open (pendingOpen) waits for the server's
 * vgadm_perms answer before it is dropped: long enough for a laggy
 * server, short enough that a late answer never pops the menu up out
 * of the blue. */
#define UI_VGADM_PENDING_MS 5000

static void UI_VgAdmin_Send(const char *line);
static void UI_VgAdmin_BuildRows(void);
static void UI_VgAdmin_Open(const char *menuName);
static void UI_VgAdmin_BotCvars(void);

/* Field indices of vgadm_bot / uiVgAdm.bot (bg_vg_admin_proto.h). */
enum
{
	UIVGB_ON = 0, UIVGB_BOTS, UIVGB_AXIS, UIVGB_ALLIES, UIVGB_HUMANS, UIVGB_SLOTS,
	UIVGB_MIN, UIVGB_MAX, UIVGB_DIFF, UIVGB_MOVE, UIVGB_BALANCE, UIVGB_VERSUS, UIVGB_RATIO
};

/* ------------------------------------------------------------------ */
/* Admin panel state (v0.12.0)                                         */
/* ------------------------------------------------------------------ */

/* The panel (etmain/ui/vg_adminpanel.menu, three tab menus) and the
 * results strip of the admin menu show what the server answered to
 * this admin's commands, the admin chat and one page of local bans -
 * everything an admin used to read in the console. The server sends
 * these IN ADDITION to the console/chat output (bg_vg_admin_proto.h),
 * cgame validates, translates and hex-encodes them, and the commands
 * below store them in fixed ring buffers.
 *
 * Lines are wrapped when stored (UI_VGADM_WRAP visible characters,
 * colour codes not counted), so a listbox row never runs out of the
 * window and the feeder needs no layout code.
 *
 * v0.13.1: the LAST RESULTS strip of the admin menu is much narrower
 * (300 units at .14, column maxChars 60) than the panel and the FUN
 * panel (both fit the 108-character rows). It showed the shared
 * 108-character rows cut at 60 characters, so a long answer lost its
 * end ("... (braucht vg_fun 1 und", the !time line). Every result is
 * therefore stored twice: wrapped at 108 for the wide lists and at
 * UI_VGADM_WRAP_NARROW for the strip, which reads its own feeder
 * FEEDER_VG_ADMINOUT_NARROW (menudef.h). Two rings instead of
 * re-wrapping in the feeder keep the feeder free of layout code, as
 * before; the cost is one more 50 KB static ring. */
#define UI_VGADM_OUT_ROWS   256   /* results ring: wrapped rows       */
#define UI_VGADM_CHAT_ROWS  128   /* admin chat ring: wrapped rows     */
#define UI_VGADM_ROW_LEN    200   /* bytes per stored row incl. NUL    */
#define UI_VGADM_WRAP       108   /* visible characters per row: fills the panel list (596 units at .16) */
#define UI_VGADM_WRAP_NARROW 58   /* the admin menu's LAST RESULTS strip: its column cuts at 60, 2 spare */

typedef struct
{
	char rows[UI_VGADM_OUT_ROWS][UI_VGADM_ROW_LEN];
	int  max;     /* capacity actually used (<= UI_VGADM_OUT_ROWS) */
	int  head;    /* next row to write                             */
	int  count;   /* stored rows                                   */
} uiVgAdmRing_t;

typedef struct
{
	int  num;
	char sid[VG_ADMPROTO_SID_LEN + 1];
	int  left;          /* -1 permanent, 0 expired, else seconds */
	char name[64];
	char by[64];
	char reason[160];
} uiVgAdmBan_t;

static struct
{
	uiVgAdmRing_t out;
	uiVgAdmRing_t outNarrow;   /* same texts as out, wrapped for the strip (v0.13.1) */
	uiVgAdmRing_t chat;
	char          lastCmd[VG_ADMPROTO_CMD_MAX];
	int           lastOutTime;               /* realTime of the last result row */
	uiVgAdmBan_t  bans[VG_ADMPROTO_BANS_PER_PAGE];
	int           numBans;
	int           banPage;                   /* page shown (1-based) */
	int           banPages;
	int           banTotal;
	int           selBan;
	int           unreadChat;
} uiVgPanel;

/* ------------------------------------------------------------------ */
/* Data from cgame                                                     */
/* ------------------------------------------------------------------ */

/* Button commands of the menu (etmain/ui/vg_admin.menu, VGBTN) whose
 * state follows the server's command list: for each one the cvar
 * "ui_vg_admp_<name>" is 1 if the admin's level has it, else 0, and the
 * menu shows either the live button or its greyed twin. The names are
 * the server's command names (g_vg_admin*.c tables), i.e. exactly the
 * words vgadm_perms lists. A command the server adds later simply has
 * no button until the menu gets one; a button whose command the server
 * does not list (renamed, removed, or a level without it) is greyed. */
static const char *const uiVgAdmButtonCmds[] =
{
	"finger", "kick",    "ban",     "mute",       "unmute",   "warn",
	"put",    "rename",  "report",  "listplayers", "showbans", "restart",
	"nextmap", "lock",   "unlock",  "shuffle",    "swap",     "cancelvote",
	"passvote", "spec999", "map",
	/* v0.12.0 admin panel (vg_adminpanel.menu) */
	"seen",   "levlist", "help",    "admintest",  "time",     "ac",
	"unban",
	/* v0.16.0 BANNERS / LEVELS pages (ui_vg_admin_pages.c) */
	"banner", "level",   "setlevel"
};

/* v0.13.0: the admin fun commands of group C (g_vg_fun_admin.c,
 * vg_admin_funCmds) - the buttons of the FUN panel
 * (etmain/ui/vg_adminfun.menu). Same names as the server's table, so
 * they are compared against the vgadm_perms words like the table
 * above. Their button cvars are NOT ui_vg_admp_<name> but
 * ui_vg_admf_<name>: those are 1 only if the level has the command
 * AND the server reports the commands as usable (vgadm_fun, i.e.
 * vg_fun 1 and vg_fun_tyranny 1) - see UI_VgAdmin_FunCvars. */
static const char *const uiVgAdmFunCmds[] =
{
	"slap", "fling", "throw", "launch", "pip", "pop", "burn", "lol"
};

/* Write the FUN panel's cvars from the two sources (permissions from
 * vgadm_perms, flags from vgadm_fun), whichever of them changed:
 *   ui_vg_admf_<name>  1 = live button, else the greyed twin;
 *   ui_vg_admf_any     1 = at least one live button: the admin menu's
 *                      FUN button opens the panel, else it is greyed;
 *   ui_vg_admfunall    1 = the server accepts "all" as target: the
 *                      panel shows the "all players" box.
 * A fixed set of non-archived cvars; nothing from the server text
 * becomes part of a cvar name or value. */
static void UI_VgAdmin_FunCvars(void)
{
	size_t   b;
	qboolean any = qfalse;

	for (b = 0; b < ARRAY_LEN(uiVgAdmFunCmds); b++)
	{
		qboolean live = (uiVgAdm.funOn && uiVgAdm.level > 0 && (uiVgAdm.funPerms & (1 << b))) ? qtrue : qfalse;

		trap_Cvar_Set(va("ui_vg_admf_%s", uiVgAdmFunCmds[b]), live ? "1" : "0");
		if (live)
		{
			any = qtrue;
		}
	}
	trap_Cvar_Set("ui_vg_admfunall", (any && uiVgAdm.funAll) ? "1" : "0");
	if (!any || !uiVgAdm.funAll)
	{
		/* The "all players" box must not stay ticked behind a hidden
		 * checkbox: the next button would then go to "all" without the
		 * admin seeing why (the server would refuse it anyway). */
		trap_Cvar_Set("ui_vg_adm_funall", "0");
	}

	/* v0.14.0 WEAPON WAR / INSANITY rows (see the top of
	 * ui/vg_adminfun.menu for the cvars). They need vg_fun but not
	 * vg_fun_tyranny, so they have their own "live" flags; the panel
	 * opens when any row of it is usable. The cvar names come from our
	 * own compiled tables (bg_vg_funwar.c), never from server text. */
	{
		qboolean warLive = (uiVgAdm.warFun && uiVgAdm.level > 0 && uiVgAdm.warPerm) ? qtrue : qfalse;
		qboolean insLive = (uiVgAdm.warFun && uiVgAdm.level > 0 && uiVgAdm.insPerm) ? qtrue : qfalse;
		int      i;

		trap_Cvar_Set("ui_vg_admw_live", warLive ? "1" : "0");
		trap_Cvar_Set("ui_vg_admi_live", insLive ? "1" : "0");
		trap_Cvar_Set("ui_vg_admw_cur", vg_WW_Name(uiVgAdm.warMode));
		for (i = 0; i < vg_INS_Count(); i++)
		{
			trap_Cvar_Set(va("ui_vg_admi_%s", vg_INS_Get(i)->name), (uiVgAdm.warBits & (1 << i)) ? "1" : "0");
		}
		if (warLive || insLive)
		{
			any = qtrue;
		}
	}
	trap_Cvar_Set("ui_vg_admf_any", any ? "1" : "0");
}

void UI_VgAdmin_Fun_f(void)
{
	/* cgame has range-checked both values already (cg_vg_admin.c,
	 * CG_VgAdmin_Fun); anybody can type "vgadm_ui_fun 1 1" in the
	 * console, but that only shows buttons the server still refuses
	 * (vg_FA_Ready). */
	uiVgAdm.funOn  = Q_atoi(UI_Argv(1)) == 1 ? qtrue : qfalse;
	uiVgAdm.funAll = (uiVgAdm.funOn && Q_atoi(UI_Argv(2)) == 1) ? qtrue : qfalse;
	UI_VgAdmin_FunCvars();
}

void UI_VgAdmin_War_f(void)
{
	/* cgame range-checked all three (cg_vg_admin.c, CG_VgAdmin_War);
	 * clamped again here because anybody can type the command into the
	 * console - it only changes what the buttons look like. */
	int mode = Q_atoi(UI_Argv(2));
	int bits = Q_atoi(UI_Argv(3));

	uiVgAdm.warFun  = Q_atoi(UI_Argv(1)) == 1 ? qtrue : qfalse;
	uiVgAdm.warMode = (mode > VG_WW_NONE && mode < VG_WW_COUNT) ? mode : VG_WW_NONE;
	uiVgAdm.warBits = (bits > 0) ? (bits & ((1 << vg_INS_Count()) - 1)) : 0;
	UI_VgAdmin_FunCvars();
}

/* ------------------------------------------------------------------ */
/* v0.14.0 BOTS panel state                                            */
/* ------------------------------------------------------------------ */

/* Whether the BOTS panel's buttons are live: the level holds "bot"
 * AND the server reports Omni-bot as running (vgadm_bot on >= 1).
 * Cosmetic like every gate of the menu; the server checks both again
 * on every !bot. */
static qboolean UI_VgAdmin_BotLive(void)
{
	return (uiVgAdm.level > 0 && uiVgAdm.botPerm && uiVgAdm.botValid && uiVgAdm.bot[UIVGB_ON] >= 1) ? qtrue : qfalse;
}

/* "off" for -1, else the number (a static rotating pair: two values
 * per status line at most are formatted before use). */
static const char *UI_VgAdmin_BotCount(int v)
{
	static char buf[2][16];
	static int  idx;

	if (v < 0)
	{
		return __("off");
	}
	idx = (idx + 1) & 1;
	Com_sprintf(buf[idx], sizeof(buf[idx]), "%d", v);
	return buf[idx];
}

/* Write the BOTS cvars from the two sources (permission from
 * vgadm_perms, state from vgadm_bot):
 *   ui_vg_admb_any     1 = live BOTS button / live panel buttons;
 *   ui_vg_admbot_on    the server's "on" value (0/1/2), for the panel's
 *                      "not running" line;
 *   ui_vg_admbot_st1/2 the two status lines, already translated.
 * A fixed set of non-archived cvars; the texts are built here from the
 * validated integers, nothing of the server text is copied. */
static void UI_VgAdmin_BotCvars(void)
{
	const int *b = uiVgAdm.bot;

	trap_Cvar_Set("ui_vg_admb_any", UI_VgAdmin_BotLive() ? "1" : "0");
	trap_Cvar_Set("ui_vg_admbot_on", va("%d", uiVgAdm.botValid ? b[UIVGB_ON] : 0));

	if (!uiVgAdm.botValid || b[UIVGB_ON] == 0)
	{
		trap_Cvar_Set("ui_vg_admbot_st1", __("Omni-bot is not running on this server."));
		trap_Cvar_Set("ui_vg_admbot_st2", "");
		return;
	}
	trap_Cvar_Set("ui_vg_admbot_st1", va(__("Bots: %d (Axis %d, Allies %d)   human players: %d   slots: %d"),
	                                     b[UIVGB_BOTS], b[UIVGB_AXIS], b[UIVGB_ALLIES], b[UIVGB_HUMANS], b[UIVGB_SLOTS]));
	if (b[UIVGB_ON] == 1)
	{
		trap_Cvar_Set("ui_vg_admbot_st2", __("Reading the Omni-bot settings ..."));
		return;
	}
	{
		char diff[16];
		char vs[64];

		if (b[UIVGB_DIFF] < 0)
		{
			Q_strncpyz(diff, __("random"), sizeof(diff));
		}
		else
		{
			Com_sprintf(diff, sizeof(diff), "%d", b[UIVGB_DIFF]);
		}
		if (b[UIVGB_VERSUS])
		{
			Com_sprintf(vs, sizeof(vs), __("bots on %s, %d per human"),
			            b[UIVGB_VERSUS] == 1 ? __("Axis") : __("Allies"), b[UIVGB_RATIO]);
		}
		else
		{
			Q_strncpyz(vs, __("off"), sizeof(vs));
		}
		trap_Cvar_Set("ui_vg_admbot_st2", va(__("minbots %s   maxbots %s   difficulty %s   team balance %s   humans vs bots: %s"),
		                                     UI_VgAdmin_BotCount(b[UIVGB_MIN]), UI_VgAdmin_BotCount(b[UIVGB_MAX]), diff,
		                                     b[UIVGB_BALANCE] ? __("on") : __("off"), vs));
	}
}

void UI_VgAdmin_Bot_f(void)
{
	const char *fields[VG_ADMPROTO_BOT_FIELDS];
	char       copies[VG_ADMPROTO_BOT_FIELDS][16];
	int        vals[VG_ADMPROTO_BOT_FIELDS];
	int        i;

	/* cgame validated every field (CG_VgAdmin_Bot); anybody can type
	 * "vgadm_ui_bot ..." in the console, so check again - the worst a
	 * typed line can do is change one's own status line and button. */
	if (trap_Argc() != VG_ADMPROTO_BOT_FIELDS + 1)
	{
		return;
	}
	for (i = 0; i < VG_ADMPROTO_BOT_FIELDS; i++)
	{
		Q_strncpyz(copies[i], UI_Argv(i + 1), sizeof(copies[i]));
		fields[i] = copies[i];
	}
	if (vg_AdmProto_ParseBot(fields, vals) != 0)
	{
		return;
	}
	memcpy(uiVgAdm.bot, vals, sizeof(uiVgAdm.bot));
	uiVgAdm.botValid = qtrue;
	UI_VgAdmin_BotCvars();
}

void UI_VgAdmin_Perms_f(void)
{
	int    level = Q_atoi(UI_Argv(1));
	int    argc  = trap_Argc();
	size_t b;

	uiVgAdm.level = level > 0 ? level : 0;
	if (!uiVgAdm.level)
	{
		memset(uiVgAdm.have, 0, sizeof(uiVgAdm.have));
	}
	/* For the level line of the admin menu (CVARLABEL) - and usable
	 * as a cvarTest by any menu that wants an admin-only entry. Faking
	 * it changes nothing: the server refuses every command of a
	 * non-admin. */
	trap_Cvar_Set("ui_vg_adminlevel", va("%d", uiVgAdm.level));

	/* Permission state of the buttons. Arguments 2.. are the command
	 * names cgame has validated ([a-z0-9], src/cgame/cg_vg_admin.c) -
	 * here they are only compared against our fixed table, never used
	 * to build a cvar name, so the set of cvars the UI writes is fixed
	 * (28 non-archived ui_vg_admp_* cvars, gone with the session).
	 * Level 0 (or a server without the list) leaves every button
	 * greyed; the menu does not open then anyway. */
	for (b = 0; b < ARRAY_LEN(uiVgAdmButtonCmds); b++)
	{
		qboolean allowed = qfalse;
		int      i;

		for (i = 2; i < argc && uiVgAdm.level > 0; i++)
		{
			if (!Q_stricmp(UI_Argv(i), uiVgAdmButtonCmds[b]))
			{
				allowed = qtrue;
				break;
			}
		}
		trap_Cvar_Set(va("ui_vg_admp_%s", uiVgAdmButtonCmds[b]), allowed ? "1" : "0");
	}

	/* The fun commands (v0.13.0): remember which the level holds; the
	 * cvars also depend on vgadm_fun, which the server sends right
	 * after this line (UI_VgAdmin_FunCvars runs again then). */
	uiVgAdm.funPerms = 0;
	/* v0.14.0: !war and !insanity (fixed words, compared only). */
	uiVgAdm.warPerm = qfalse;
	uiVgAdm.insPerm = qfalse;
	{
		int i;

		for (i = 2; i < argc && uiVgAdm.level > 0; i++)
		{
			if (!Q_stricmp(UI_Argv(i), "war"))
			{
				uiVgAdm.warPerm = qtrue;
			}
			else if (!Q_stricmp(UI_Argv(i), "insanity"))
			{
				uiVgAdm.insPerm = qtrue;
			}
		}
	}
	for (b = 0; b < ARRAY_LEN(uiVgAdmFunCmds); b++)
	{
		int i;

		for (i = 2; i < argc && uiVgAdm.level > 0; i++)
		{
			if (!Q_stricmp(UI_Argv(i), uiVgAdmFunCmds[b]))
			{
				uiVgAdm.funPerms |= 1 << b;
				break;
			}
		}
	}
	UI_VgAdmin_FunCvars();

	/* v0.14.0: the bot permission. Like the fun commands it is only
	 * one of two gates - the other (Omni-bot running) comes with
	 * vgadm_bot right after this line. */
	uiVgAdm.botPerm = qfalse;
	{
		int i;

		for (i = 2; i < argc && uiVgAdm.level > 0; i++)
		{
			if (!Q_stricmp(UI_Argv(i), "bot"))
			{
				uiVgAdm.botPerm = qtrue;
				break;
			}
		}
	}
	UI_VgAdmin_BotCvars();

	/* The server sends vgadm_perms again whenever this admin's level
	 * changes (e.g. !setlevel by another admin). If the menu is open
	 * right then, its own row would keep the old level in the list
	 * until the next REFRESH: ask for the list now. vgadm_list is
	 * rate-limited on the server, so this cannot be abused. */
	if (uiVgAdm.level > 0)
	{
		menuDef_t *m = Menus_FindByName("vg_admin");

		if (m && (m->window.flags & WINDOW_VISIBLE))
		{
			UI_VgAdmin_Send("vgadm_list");
		}
	}

	/* v0.13.1: a menu the admin asked for while the level was not
	 * known yet (UI_VgAdmin_Open). Opened only if the server's answer
	 * confirms a level and came within UI_VGADM_PENDING_MS; otherwise
	 * the request is dropped with the old console hint. */
	if (uiVgAdm.pendingOpen[0])
	{
		char menuName[32];

		Q_strncpyz(menuName, uiVgAdm.pendingOpen, sizeof(menuName));
		uiVgAdm.pendingOpen[0] = '\0';
		if (uiInfo.uiDC.realTime - uiVgAdm.pendingTime <= UI_VGADM_PENDING_MS)
		{
			if (uiVgAdm.level > 0)
			{
				UI_VgAdmin_Open(menuName);
			}
			else
			{
				Com_Printf("%s\n", __("You have no admin level on this server."));
			}
		}
	}
}

/* v0.13.1: called once from UI_Init. The UI module can be restarted
 * while the client stays on the server (ui_restart; newer ET Legacy
 * clients restart the UI on their own in more places). Its memory -
 * the admin level above - starts at 0 again, but cgame keeps running
 * and does not ask the server again, so the admin's ESC-menu ADMIN
 * entry (shown from the surviving ui_vg_adminlevel cvar) opened
 * nothing. Hide the entry until the server answers (cvar "0") and ask
 * for this client's level and permissions now; the answer comes back
 * through cgame as vgadm_ui_perms like on a fresh connect. Not
 * connected: nothing to ask, cgame's init does it on the next connect. */
void UI_VgAdmin_Init(void)
{
	uiClientState_t cs;

	UI_VgPages_Init();   /* v0.16.0: BANNERS / LEVELS page state */

	trap_Cvar_Set("ui_vg_adminlevel", "0");
	trap_GetClientState(&cs);
	if (cs.connState == CA_ACTIVE)
	{
		UI_VgAdmin_Send("vgadm_perms");
	}
}

/* Copy src into dst if every character is in the allowed class
 * (hex = lower-case hex, marks = [A-Z0-9]); "-" means empty. cgame
 * has validated the data already; this is the second fence. */
static void UI_VgAdmin_CopyField(const char *src, int len, char *dst, int size, qboolean hex)
{
	int i;

	dst[0] = '\0';
	if (len <= 0 || len >= size || (len == 1 && src[0] == '-'))
	{
		return;
	}
	for (i = 0; i < len; i++)
	{
		char c = src[i];

		if (hex ? !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) : !((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z')))
		{
			dst[0] = '\0';
			return;
		}
		dst[i] = c;
	}
	dst[len] = '\0';
}

void UI_VgAdmin_List_f(void)
{
	int argc = trap_Argc();
	int i;

	if (Q_atoi(UI_Argv(1)))
	{
		memset(uiVgAdm.have, 0, sizeof(uiVgAdm.have));
	}
	for (i = 2; i < argc; i++)
	{
		const char *e = UI_Argv(i);
		const char *c1 = strchr(e, ':');
		const char *c2 = c1 ? strchr(c1 + 1, ':') : NULL;
		const char *c3 = c2 ? strchr(c2 + 1, ':') : NULL;
		int        slot;

		if (!c3)
		{
			continue;
		}
		slot = Q_atoi(e);
		if (slot < 0 || slot >= MAX_CLIENTS)
		{
			continue;
		}
		uiVgAdm.have[slot] = qtrue;
		uiVgAdm.lvl[slot]  = Q_atoi(c1 + 1);
		UI_VgAdmin_CopyField(c2 + 1, (int)(c3 - c2 - 1), uiVgAdm.sid[slot], sizeof(uiVgAdm.sid[slot]), qtrue);
		UI_VgAdmin_CopyField(c3 + 1, (int)strlen(c3 + 1), uiVgAdm.marks[slot], sizeof(uiVgAdm.marks[slot]), qfalse);
	}
	uiVgAdm.nextBuild = 0;   /* show it now */
}

/* ------------------------------------------------------------------ */
/* Admin panel data (v0.12.0)                                          */
/* ------------------------------------------------------------------ */

static void UI_VgAdmin_RingPush(uiVgAdmRing_t *r, const char *row)
{
	if (!r->max)
	{
		r->max = (r == &uiVgPanel.chat) ? UI_VGADM_CHAT_ROWS : UI_VGADM_OUT_ROWS;
	}
	Q_strncpyz(r->rows[r->head], row, UI_VGADM_ROW_LEN);
	r->head = (r->head + 1) % r->max;
	if (r->count < r->max)
	{
		r->count++;
	}
}

/* Row index (0 = oldest) of a ring, or "" if out of range. */
static const char *UI_VgAdmin_RingRow(const uiVgAdmRing_t *r, int index)
{
	if (index < 0 || index >= r->count || !r->max)
	{
		return "";
	}
	return r->rows[(r->head - r->count + index + r->max) % r->max];
}

/* Store one (already cleaned) text, wrapped at `wrap` visible
 * characters. A break prefers the last blank of the row; a continuation
 * row starts with two blanks and the colour that was active, so a
 * coloured name keeps its colour on the next row.
 *
 * v0.13.1: UTF-8 continuation bytes (10xxxxxx) are copied along with
 * their lead byte and not counted, so a German text ("Spaß") is
 * measured in characters and a row never ends in the middle of a
 * character - with the 58-character strip rows such a split became
 * likely, and half a character renders as garbage. */
static void UI_VgAdmin_AddTextW(uiVgAdmRing_t *r, const char *text, int wrap)
{
	char        row[UI_VGADM_ROW_LEN];
	const char  *p    = text;
	char        color = 0;
	int         first = 1;

	do
	{
		int        n       = 0;
		int        vis     = 0;
		int        lastSp  = -1;     /* index in row of the last blank */
		const char *spSrc  = NULL;   /* source position after it       */
		char       colAtSp = 0;

		if (!first)
		{
			row[n++] = ' ';
			row[n++] = ' ';
			vis      = 2;
			if (color)
			{
				row[n++] = '^';
				row[n++] = color;
			}
		}
		while (*p && (vis < wrap || ((unsigned char)*p & 0xC0) == 0x80) && n < UI_VGADM_ROW_LEN - 3)
		{
			if (p[0] == '^' && p[1])
			{
				color    = p[1];
				row[n++] = *p++;
				row[n++] = *p++;
				continue;
			}
			if (*p == ' ')
			{
				lastSp  = n;
				spSrc   = p + 1;
				colAtSp = color;
			}
			if (((unsigned char)*p & 0xC0) != 0x80)
			{
				vis++;   /* a continuation byte belongs to the character before */
			}
			row[n++] = *p++;
		}
		/* Cut in the middle of a word: go back to the last blank if
		 * that does not leave an almost empty row. */
		if (*p && lastSp > wrap / 2 && spSrc)
		{
			n     = lastSp;
			p     = spSrc;
			color = colAtSp;
		}
		row[n] = '\0';
		UI_VgAdmin_RingPush(r, row);
		first = 0;
	}
	while (*p);
}

/* The chat ring: wrapped for the panel's chat list. */
static void UI_VgAdmin_AddText(uiVgAdmRing_t *r, const char *text)
{
	UI_VgAdmin_AddTextW(r, text, UI_VGADM_WRAP);
}

/* A result row (v0.13.1): into both result rings, see the comment at
 * UI_VGADM_WRAP_NARROW. Every writer of results goes through here so
 * the two rings always hold the same texts. */
static void UI_VgAdmin_AddOut(const char *text)
{
	UI_VgAdmin_AddTextW(&uiVgPanel.out, text, UI_VGADM_WRAP);
	UI_VgAdmin_AddTextW(&uiVgPanel.outNarrow, text, UI_VGADM_WRAP_NARROW);
}

/* Scroll a listbox so its newest row is visible (the results and chat
 * lists grow at the bottom). Only touches lists of visible menus. */
static void UI_VgAdmin_ScrollEnd(const char *menuName, const char *itemName, int count)
{
	menuDef_t    *m = Menus_FindByName(menuName);
	itemDef_t    *item;
	listBoxDef_t *lb;
	int          rows;

	if (!m)
	{
		return;
	}
	item = Menu_FindItemByName(m, itemName);
	if (!item || !item->typeData)
	{
		return;
	}
	lb = (listBoxDef_t *)item->typeData;
	if (lb->elementHeight <= 0)
	{
		return;
	}
	rows          = (int)((item->window.rect.h - 2) / lb->elementHeight);
	lb->startPos  = (rows > 0 && count > rows) ? count - rows : 0;
	lb->cursorPos = count > 0 ? count - 1 : 0;
}

static void UI_VgAdmin_OutChanged(void)
{
	UI_VgAdmin_ScrollEnd("vg_admin", "vgAdminResults", uiVgPanel.outNarrow.count);
	UI_VgAdmin_ScrollEnd("vg_adminpanel_results", "vgPanelResults", uiVgPanel.out.count);
	UI_VgAdmin_ScrollEnd("vg_adminfun", "vgFunResults", uiVgPanel.out.count);
	UI_VgAdmin_ScrollEnd("vg_adminbots", "vgBotResults", uiVgPanel.out.count);
	/* v0.16.0: the BANNERS and LEVELS pages show the same results; their
	 * strips are short (4 rows), so without this the answer to a SAVE
	 * would land below the visible rows. */
	UI_VgAdmin_ScrollEnd("vg_adminbanners", "vgBnrResults", uiVgPanel.out.count);
	UI_VgAdmin_ScrollEnd("vg_adminlevels", "vgLvlResults", uiVgPanel.out.count);
}

/* A note of the menu itself ("Select a player first.") goes to the
 * console as before AND to the results, where the admin is looking. */
static void UI_VgAdmin_Note(const char *text)
{
	Com_Printf("%s\n", text);
	UI_VgAdmin_AddOut(va("^3%s", text));
	uiVgPanel.lastCmd[0] = '\0';
	UI_VgAdmin_OutChanged();
}

/* Decode a hex argument from cgame into a cleaned text; "" if invalid. */
static void UI_VgAdmin_HexArg(int arg, char *out, int size)
{
	char raw[VG_ADMPROTO_TEXT_MAX];

	if (vg_AdmProto_HexDecode(UI_Argv(arg), raw, sizeof(raw)) != 0)
	{
		out[0] = '\0';
		return;
	}
	/* Second fence: cgame cleaned already, but the UI never trusts a
	 * console line (anybody can type "vgadm_ui_out x 41"). The worst a
	 * typed line can do is put a text into one's own panel. */
	vg_AdmProto_CleanText(raw, out, size);
}

/* v0.16.0: the helpers above for the BANNERS / LEVELS pages
 * (ui_vg_admin_pages.c), which share the menu's results strip, its
 * command path and its text rules. Thin wrappers keep the originals
 * static (one definition, one behaviour). */
void UI_VgAdmin_NoteText(const char *text)
{
	UI_VgAdmin_Note(text);
}

void UI_VgAdmin_HexArgText(int arg, char *out, int size)
{
	UI_VgAdmin_HexArg(arg, out, size);
}

void UI_VgAdmin_Out_f(void)
{
	char name[VG_ADMPROTO_CMD_MAX];
	char text[VG_ADMPROTO_TEXT_MAX];

	Q_strncpyz(name, UI_Argv(1), sizeof(name));
	if (!vg_AdmProto_ValidCmdName(name))
	{
		name[0] = '\0';
	}
	UI_VgAdmin_HexArg(2, text, sizeof(text));
	/* A header row in front of each command's answer: a new command
	 * name, or the same one again after a pause (two FINGERs in a row
	 * are two answers). Chunks of one reply arrive in the same frame. */
	if (Q_stricmp(name, uiVgPanel.lastCmd) || uiInfo.uiDC.realTime - uiVgPanel.lastOutTime > 1000)
	{
		UI_VgAdmin_AddOut(name[0] ? va("^5> !%s", name) : "^5>");
		Q_strncpyz(uiVgPanel.lastCmd, name, sizeof(uiVgPanel.lastCmd));
	}
	uiVgPanel.lastOutTime = uiInfo.uiDC.realTime;
	if (text[0])
	{
		UI_VgAdmin_AddOut(text);
	}
	UI_VgAdmin_OutChanged();
}

void UI_VgAdmin_Chat_f(void)
{
	char      kind[16];
	char      text[VG_ADMPROTO_TEXT_MAX];
	qtime_t   qt;
	menuDef_t *m;

	Q_strncpyz(kind, UI_Argv(1), sizeof(kind));
	if (!vg_AdmProto_ValidChatKind(kind))
	{
		return;
	}
	UI_VgAdmin_HexArg(2, text, sizeof(text));
	if (!text[0])
	{
		return;
	}
	/* Local time in front: reports can wait a while before an admin
	 * opens the panel. The text carries its own "(admins)" or
	 * "(report)" tag from the server, in the player's language. */
	trap_RealTime(&qt);
	UI_VgAdmin_AddText(&uiVgPanel.chat, va("^9%02d:%02d ^7%s", qt.tm_hour, qt.tm_min, text));
	UI_VgAdmin_ScrollEnd("vg_adminpanel_chat", "vgPanelChat", uiVgPanel.chat.count);

	/* Unread marker on the ADMIN CHAT tab unless that tab is open. */
	m = Menus_FindByName("vg_adminpanel_chat");
	if (!m || !(m->window.flags & WINDOW_VISIBLE))
	{
		uiVgPanel.unreadChat++;
		trap_Cvar_Set("ui_vg_admchatnew", va("%d", uiVgPanel.unreadChat > 99 ? 99 : uiVgPanel.unreadChat));
	}
}

void UI_VgAdmin_Bans_f(void)
{
	int page, pages, total;

	if (vg_AdmProto_ParseInt(UI_Argv(1), 1, 99999, &page) != 0 || vg_AdmProto_ParseInt(UI_Argv(2), 1, 99999, &pages) != 0
	    || vg_AdmProto_ParseInt(UI_Argv(3), 0, 9999999, &total) != 0)
	{
		return;
	}
	uiVgPanel.banPage  = page;
	uiVgPanel.banPages = pages;
	uiVgPanel.banTotal = total;
	uiVgPanel.numBans  = 0;
	uiVgPanel.selBan   = 0;
	/* "page/pages" for the page label; the word "Page" and the count
	 * are separate, translated menu labels. */
	trap_Cvar_Set("ui_vg_admbanpage", va("%d/%d", page, pages));
	trap_Cvar_Set("ui_vg_admbantotal", va("%d", total));
}

void UI_VgAdmin_Ban_f(void)
{
	uiVgAdmBan_t *b;
	int          num, left;

	if (uiVgPanel.numBans >= VG_ADMPROTO_BANS_PER_PAGE)
	{
		return;
	}
	if (vg_AdmProto_ParseInt(UI_Argv(1), 1, VG_ADMPROTO_BANNUM_MAX, &num) != 0 || !vg_AdmProto_ValidSid(UI_Argv(2))
	    || vg_AdmProto_ParseInt(UI_Argv(3), -1, VG_ADMPROTO_SECS_MAX, &left) != 0)
	{
		return;
	}
	b       = &uiVgPanel.bans[uiVgPanel.numBans];
	b->num  = num;
	b->left = left;
	Q_strncpyz(b->sid, Q_stricmp(UI_Argv(2), "-") ? UI_Argv(2) : "", sizeof(b->sid));
	UI_VgAdmin_HexArg(4, b->name, sizeof(b->name));
	UI_VgAdmin_HexArg(5, b->by, sizeof(b->by));
	UI_VgAdmin_HexArg(6, b->reason, sizeof(b->reason));
	uiVgPanel.numBans++;
}

/* "2d 3h", "45m" ... for the ban table's time-left column. */
static const char *UI_VgAdmin_Left(int secs)
{
	if (secs < 0)
	{
		return __("permanent");
	}
	if (secs == 0)
	{
		return __("expired");
	}
	if (secs >= 86400)
	{
		return va("%dd %dh", secs / 86400, (secs % 86400) / 3600);
	}
	if (secs >= 3600)
	{
		return va("%dh %dm", secs / 3600, (secs % 3600) / 60);
	}
	return va("%dm", secs >= 60 ? secs / 60 : 1);
}

/* ------------------------------------------------------------------ */
/* Opening the menu                                                    */
/* ------------------------------------------------------------------ */

/* Open one of the admin menus (vg_admin, or a panel tab menu). Shared
 * by /vg_adminmenu and /vg_adminpanel. */
static void UI_VgAdmin_Open(const char *menuName)
{
	uiClientState_t cs;

	trap_GetClientState(&cs);
	if (cs.connState != CA_ACTIVE)
	{
		Com_Printf("%s\n", __("The admin menu works only on a server."));
		return;
	}
	if (uiVgAdm.level <= 0)
	{
		/* v0.13.1: the level lives in this module's memory, the
		 * ui_vg_adminlevel cvar that shows the ESC menu's ADMIN entry
		 * survives a restart of the UI module (ui_restart, the UI
		 * restart of newer ET Legacy clients). Afterwards the entry
		 * was visible but the level here was 0, so ADMIN "did
		 * nothing" - only this console line said why. UI_VgAdmin_Init
		 * now asks the server again after such a restart; for the
		 * window until the answer arrives (or a slow server), ask
		 * once more and open the menu when the answer confirms a
		 * level (UI_VgAdmin_Perms_f). The level still comes only from
		 * the server: a non-admin gets level 0 back and nothing opens. */
		Q_strncpyz(uiVgAdm.pendingOpen, menuName, sizeof(uiVgAdm.pendingOpen));
		uiVgAdm.pendingTime = uiInfo.uiDC.realTime;
		UI_VgAdmin_Send("vgadm_perms");
		return;
	}
	/* The menu's onOpen asks the server for levels, short ids and
	 * marks ("uiScript vgAdmin refresh"); the configstring part
	 * (names, teams) is there already. */
	uiVgAdm.nextBuild = 0;
	uiVgAdm.selRow    = 0;

	/* MAPS list: it shows uiInfo.mapList, but UI_Init does not read the
	 * .arena files - only the main menu's host/campaign screens and the
	 * vote menus ("uiScript loadArenas") do. A client that connected
	 * straight away (e.g. +connect) therefore had mapCount 0 and an
	 * empty list. Load them once here; it only reads scripts/*.arena
	 * from the client's own pk3s. */
	if (uiInfo.mapCount <= 0)
	{
		UI_LoadArenas();
	}

	/* Duration selector: ui_vg_adm_duration is not registered anywhere,
	 * so on first use it is empty and the MULTI shows "Custom" although
	 * BAN/MUTE then send UI_VGADM_DEFAULT_DURATION. Preset it to that
	 * value so the menu shows what will be sent; an admin's earlier
	 * choice is kept. */
	{
		char dur[32];

		trap_Cvar_VariableStringBuffer("ui_vg_adm_duration", dur, sizeof(dur));
		if (!dur[0])
		{
			trap_Cvar_Set("ui_vg_adm_duration", UI_VGADM_DEFAULT_DURATION);
		}
	}

	/* Unread counter of the panel's ADMIN CHAT tab: "0" until the first
	 * line arrives. An unset cvar reads "", which the menu's hideCvar
	 * list cannot match (the menu parser drops an empty string), so the
	 * "new:" label would show without a number. */
	{
		char cnt[16];

		trap_Cvar_VariableStringBuffer("ui_vg_admchatnew", cnt, sizeof(cnt));
		if (!cnt[0])
		{
			trap_Cvar_Set("ui_vg_admchatnew", "0");
		}
	}

	/* Same steps as UIMENU_INGAME in UI_SetActiveMenu: take the keys,
	 * close whatever is open, open ours on the modal stack. */
	/* v0.11.1 mouse fix: UI_SetActiveMenu begins every menu with
	 * "cursorVisible = qtrue" and the quick-chat / fireteam / limbo
	 * style menus (UIMENU_WM_QUICKMESSAGE ...) turn it OFF again; it
	 * stays off until the next UI_SetActiveMenu. This command opens its
	 * menu without that function, so after a vsay menu (V) the admin
	 * menu had no mouse cursor. Set it like UI_SetActiveMenu does. */
	uiInfo.uiDC.cursorVisible = qtrue;
	/* The quick-chat / team / class menus set cl_bypassMouseInput 1
	 * (their onOpen) so the mouse keeps aiming; with it set, the engine
	 * hands mouse motion to the game instead of the UI (CL_MouseEvent).
	 * Menus_CloseAll below runs their onClose, which resets it, but an
	 * admin menu must never inherit "mouse goes to the game", so clear
	 * it here as well. */
	trap_Cvar_Set("cl_bypassMouseInput", "0");
	trap_Key_SetCatcher(KEYCATCH_UI);
	Menus_CloseAll();
	Menus_ActivateByName(menuName, qtrue);
}

/* From the admin menu's FUN button (uiScript vgAdmin funopen) and from
 * "/vg_adminmenu fun", before the FUN panel opens: the panel's "Target:"
 * line shows the selected player (or a hint), and the flags are asked
 * for again so the buttons match the server right now. No selection is
 * no error here: the "all players" box, !war or !insanity may be what
 * the admin wants. */
static void UI_VgAdmin_FunOpen(void)
{
	UI_VgAdmin_BuildRows();
	if (uiVgAdm.selRow >= 0 && uiVgAdm.selRow < uiVgAdm.numRows)
	{
		trap_Cvar_Set("ui_vg_adm_funtarget", va("#%d  %s", uiVgAdm.rows[uiVgAdm.selRow].slot, uiVgAdm.rows[uiVgAdm.selRow].name));
	}
	else
	{
		trap_Cvar_Set("ui_vg_adm_funtarget", __("no player selected"));
	}
	UI_VgAdmin_Send("vgadm_perms");
}

void UI_VgAdmin_OpenMenu_f(void)
{
	/* v0.14.0: "/vg_adminmenu fun" opens the FUN panel directly (bind
	 * F10 "vg_adminmenu fun"): weapon wars and insanity switches without
	 * a detour through the player list. Same gates as the menu: the
	 * level check of UI_VgAdmin_Open; the panel shows greyed buttons
	 * where the server would refuse. Fixed word only. */
	if (!Q_stricmp(UI_Argv(1), "fun"))
	{
		UI_VgAdmin_FunOpen();
		UI_VgAdmin_Open("vg_adminfun");
		return;
	}
	/* v0.16.0: "/vg_adminmenu banners" and "/vg_adminmenu levels" open
	 * the BANNERS / LEVELS page directly (bindable in Options ->
	 * Controls -> VANGUARDMOD). Fixed words only. */
	if (UI_VgPages_Open(UI_Argv(1)))
	{
		return;
	}
	UI_VgAdmin_Open("vg_admin");
}

void UI_VgAdmin_OpenPanel_f(void)
{
	/* "/vg_adminpanel [results|bans|chat]": the results tab by default
	 * (what the admin most often wants: finger, seen, help ...); the
	 * argument lets a key open another tab directly, e.g.
	 * bind F10 "vg_adminpanel chat". Fixed words only. */
	const char *tab = UI_Argv(1);

	if (!Q_stricmp(tab, "bans"))
	{
		UI_VgAdmin_Open("vg_adminpanel_bans");
	}
	else if (!Q_stricmp(tab, "chat"))
	{
		UI_VgAdmin_Open("vg_adminpanel_chat");
	}
	else
	{
		UI_VgAdmin_Open("vg_adminpanel_results");
	}
}

/* ------------------------------------------------------------------ */
/* Player rows                                                         */
/* ------------------------------------------------------------------ */

static void UI_VgAdmin_BuildRows(void)
{
	char info[MAX_INFO_STRING];
	int  max;
	int  n;

	if (uiInfo.uiDC.realTime < uiVgAdm.nextBuild)
	{
		return;
	}
	/* The configstrings change with joins, renames and team changes;
	 * twice a second is current enough and costs nothing. */
	uiVgAdm.nextBuild = uiInfo.uiDC.realTime + 500;

	trap_GetConfigString(CS_SERVERINFO, info, sizeof(info));
	max = Q_atoi(Info_ValueForKey(info, "sv_maxclients"));
	if (max <= 0 || max > MAX_CLIENTS)
	{
		max = MAX_CLIENTS;
	}
	uiVgAdm.numRows = 0;
	for (n = 0; n < max; n++)
	{
		uiVgAdmRow_t *r = &uiVgAdm.rows[uiVgAdm.numRows];
		int          team;

		trap_GetConfigString(CS_PLAYERS + n, info, sizeof(info));
		if (!info[0])
		{
			continue;
		}
		r->slot = n;
		Q_strncpyz(r->name, Info_ValueForKey(info, "n"), sizeof(r->name));
		team = Q_atoi(Info_ValueForKey(info, "t"));
		/* Team tag, one colour code + two letters, drawn in the same
		 * font/scale as the other columns (one drawText per cell).
		 * v0.11.0 used ^4 (pure blue 0,0,1) for Allies: on the dark,
		 * semi-transparent menu that is nearly invisible and turned
		 * into coloured smear in scaled screenshots. Now ^1 red for
		 * Axis, ^D light blue (0,.5,1) for Allies, ^9 grey for
		 * spectators - all readable on dark and on the red
		 * selected-row fill. Language-neutral on purpose: the column
		 * is 28 units wide, "Alliierte" would not fit. */
		Q_strncpyz(r->team, team == TEAM_AXIS ? "^1AX" : team == TEAM_ALLIES ? "^DAL" : "^9SP", sizeof(r->team));
		if (uiVgAdm.have[n])
		{
			Com_sprintf(r->level, sizeof(r->level), "%d", uiVgAdm.lvl[n]);
			Q_strncpyz(r->marks, uiVgAdm.marks[n], sizeof(r->marks));
		}
		else
		{
			/* Joined after the last refresh: unknown until the next. */
			Q_strncpyz(r->level, "?", sizeof(r->level));
			r->marks[0] = '\0';
		}
		uiVgAdm.numRows++;
	}
	if (uiVgAdm.selRow >= uiVgAdm.numRows)
	{
		uiVgAdm.selRow = uiVgAdm.numRows > 0 ? uiVgAdm.numRows - 1 : 0;
	}
}

int UI_VgAdmin_FeederCount(int feederID)
{
	/* v0.16.0: BANNERS / LEVELS pages first (-1 = not theirs). */
	{
		int n = UI_VgPages_FeederCount(feederID);

		if (n >= 0)
		{
			return n;
		}
	}
	if (feederID == FEEDER_VG_ADMINPLAYERS)
	{
		UI_VgAdmin_BuildRows();
		return uiVgAdm.numRows;
	}
	if (feederID == FEEDER_VG_ADMINMAPS)
	{
		return uiInfo.mapCount;
	}
	if (feederID == FEEDER_VG_ADMINOUT)
	{
		return uiVgPanel.out.count;
	}
	if (feederID == FEEDER_VG_ADMINOUT_NARROW)
	{
		return uiVgPanel.outNarrow.count;
	}
	if (feederID == FEEDER_VG_ADMINCHAT)
	{
		return uiVgPanel.chat.count;
	}
	if (feederID == FEEDER_VG_ADMINBANS)
	{
		return uiVgPanel.numBans;
	}
	return -1;   /* not ours */
}

const char *UI_VgAdmin_FeederItemText(int feederID, int index, int column)
{
	/* v0.16.0: BANNERS / LEVELS pages first (NULL = not theirs). */
	{
		const char *t = UI_VgPages_FeederItemText(feederID, index, column);

		if (t)
		{
			return t;
		}
	}
	if (feederID == FEEDER_VG_ADMINPLAYERS)
	{
		const uiVgAdmRow_t *r;

		if (index < 0 || index >= uiVgAdm.numRows)
		{
			return "";
		}
		r = &uiVgAdm.rows[index];
		switch (column)
		{
		case 0:  return va("%2d", r->slot);
		case 1:  return r->name;
		case 2:  return r->team;
		case 3:  return r->level;
		case 4:  return r->marks;
		default: return "";
		}
	}
	if (feederID == FEEDER_VG_ADMINMAPS)
	{
		if (index >= 0 && index < uiInfo.mapCount && uiInfo.mapList[index].mapLoadName)
		{
			return uiInfo.mapList[index].mapLoadName;
		}
		return "";
	}
	if (feederID == FEEDER_VG_ADMINOUT)
	{
		return UI_VgAdmin_RingRow(&uiVgPanel.out, index);
	}
	if (feederID == FEEDER_VG_ADMINOUT_NARROW)
	{
		return UI_VgAdmin_RingRow(&uiVgPanel.outNarrow, index);
	}
	if (feederID == FEEDER_VG_ADMINCHAT)
	{
		return UI_VgAdmin_RingRow(&uiVgPanel.chat, index);
	}
	if (feederID == FEEDER_VG_ADMINBANS)
	{
		const uiVgAdmBan_t *b;

		if (index < 0 || index >= uiVgPanel.numBans)
		{
			return "";
		}
		b = &uiVgPanel.bans[index];
		switch (column)
		{
		case 0:  return va("#%d", b->num);
		case 1:  return b->sid[0] ? b->sid : "-";
		case 2:  return UI_VgAdmin_Left(b->left);
		case 3:  return b->name;
		case 4:  return b->by;
		case 5:  return b->reason;
		default: return "";
		}
	}
	return NULL;   /* not ours */
}

void UI_VgAdmin_FeederSelection(int feederID, int index)
{
	/* v0.16.0: BANNERS / LEVELS pages. */
	if (UI_VgPages_FeederSelection(feederID, index))
	{
		return;
	}
	if (feederID == FEEDER_VG_ADMINPLAYERS)
	{
		uiVgAdm.selRow = index;
	}
	else if (feederID == FEEDER_VG_ADMINMAPS)
	{
		uiVgAdm.selMap = index;
	}
	else if (feederID == FEEDER_VG_ADMINBANS)
	{
		uiVgPanel.selBan = index;
	}
}

/* ------------------------------------------------------------------ */
/* Actions                                                             */
/* ------------------------------------------------------------------ */

/* Text an admin typed into the menu (reason, new name), made safe for
 * the client's command buffer: ';' and line breaks would end the
 * command and start another one in the ADMIN'S OWN console, '"' would
 * break the quoting, "//" starts a comment for the engine's tokenizer
 * and would cut the text. The server sanitises again for its side. */
static void UI_VgAdmin_SafeText(const char *in, char *out, int size)
{
	int n = 0;

	for (; *in && n < size - 1; in++)
	{
		char c = *in;

		if (c == ';')
		{
			c = ',';
		}
		else if (c == '"')
		{
			c = '\'';
		}
		else if (c == '\\' || (unsigned char)c < 32)
		{
			c = ' ';
		}
		else if (c == '/' && n > 0 && out[n - 1] == '/')
		{
			continue;   /* "//" -> "/" */
		}
		out[n++] = c;
	}
	out[n] = '\0';
}

/* Duration from ui_vg_adm_duration: only [0-9a-z], else the default.
 * The server parses and checks it; this only keeps junk off the
 * command line. */
static void UI_VgAdmin_Duration(char *out, int size)
{
	char v[32];
	int  i;

	trap_Cvar_VariableStringBuffer("ui_vg_adm_duration", v, sizeof(v));
	for (i = 0; v[i]; i++)
	{
		if (!((v[i] >= '0' && v[i] <= '9') || (v[i] >= 'a' && v[i] <= 'z')))
		{
			v[0] = '\0';
			break;
		}
	}
	Q_strncpyz(out, v[0] ? v : UI_VGADM_DEFAULT_DURATION, size);
}

/* Slot of the selected player, or -1 (message printed). */
static int UI_VgAdmin_SelectedSlot(void)
{
	UI_VgAdmin_BuildRows();
	if (uiVgAdm.selRow < 0 || uiVgAdm.selRow >= uiVgAdm.numRows)
	{
		UI_VgAdmin_Note(__("Select a player first."));
		return -1;
	}
	return uiVgAdm.rows[uiVgAdm.selRow].slot;
}

/* Send one command line to the server as a client command. The engine
 * forwards "!..." because nothing on the client claims it. */
static void UI_VgAdmin_Send(const char *line)
{
	trap_Cmd_ExecuteText(EXEC_APPEND, va("%s\n", line));
}

/* v0.16.0 wrappers for ui_vg_admin_pages.c (see UI_VgAdmin_NoteText). */
void UI_VgAdmin_SendLine(const char *line)
{
	UI_VgAdmin_Send(line);
}

void UI_VgAdmin_Safe(const char *in, char *out, int size)
{
	UI_VgAdmin_SafeText(in, out, size);
}

void UI_VgAdmin_OpenByName(const char *menuName)
{
	UI_VgAdmin_Open(menuName);
}

void UI_VgAdmin_Script(char **args)
{
	const char *action;
	char       reason[128];
	char       dur[32];
	char       raw[256];
	int        slot;

	if (!String_Parse(args, &action))
	{
		return;
	}

	/* v0.16.0: actions of the BANNERS / LEVELS pages (fixed words,
	 * ui_vg_admin_pages.c), and the two buttons of this menu that open
	 * them. */
	if (UI_VgPages_Script(action))
	{
		return;
	}
	if (!Q_stricmp(action, "bannersopen"))
	{
		UI_VgPages_Open("banners");
		return;
	}
	if (!Q_stricmp(action, "levelsopen"))
	{
		UI_VgPages_Open("levels");
		return;
	}

	/* Commands without a player. Fixed words only. */
	if (!Q_stricmp(action, "restart") || !Q_stricmp(action, "nextmap") || !Q_stricmp(action, "lock")
	    || !Q_stricmp(action, "unlock") || !Q_stricmp(action, "shuffle") || !Q_stricmp(action, "swap")
	    || !Q_stricmp(action, "cancelvote") || !Q_stricmp(action, "passvote") || !Q_stricmp(action, "spec999")
	    || !Q_stricmp(action, "showbans") || !Q_stricmp(action, "listplayers"))
	{
		UI_VgAdmin_Send(va("!%s", action));
		return;
	}
	if (!Q_stricmp(action, "denied"))
	{
		/* The greyed twin of a button the admin's level lacks
		 * (vg_admin.menu, VGBTN): explain instead of sending a
		 * command the server would only refuse. */
		UI_VgAdmin_Note(__("Not allowed at your admin level."));
		return;
	}
	if (!Q_stricmp(action, "refresh"))
	{
		/* v0.13.0: also the permissions and fun flags (vgadm_perms +
		 * vgadm_fun): vg_fun_tyranny can be switched while the admin
		 * plays, and the server does not push that. Rate-limited on
		 * the server (one per second); its answer may trigger a second
		 * vgadm_list, which the server's list cooldown drops silently. */
		UI_VgAdmin_Send("vgadm_perms");
		UI_VgAdmin_Send("vgadm_list");
		return;
	}

	/* ---- v0.13.0 FUN panel (vg_adminfun.menu) ---- */
	if (!Q_stricmp(action, "funopen"))
	{
		UI_VgAdmin_FunOpen();
		return;
	}
	if (!Q_stricmp(action, "fundenied"))
	{
		/* Greyed twin of a FUN button (or of the FUN button itself):
		 * say which of the two gates is closed. */
		if (!uiVgAdm.funOn)
		{
			/* v0.13.1: shorter text, so it is one row even in the
			 * narrow LAST RESULTS strip of the admin menu. */
			UI_VgAdmin_Note(__("Fun commands off: needs vg_fun 1 + vg_fun_tyranny 1."));
		}
		else
		{
			UI_VgAdmin_Note(__("Not allowed at your admin level."));
		}
		return;
	}
	if (!Q_stricmp(action, "wardenied"))
	{
		/* v0.14.0: greyed twin of a WEAPON WAR / INSANITY button. */
		if (!uiVgAdm.warFun)
		{
			UI_VgAdmin_Note(__("Off: needs vg_fun 1 on this server."));
		}
		else
		{
			UI_VgAdmin_Note(__("Not allowed at your admin level."));
		}
		return;
	}
	if (!Q_stricmp(action, "war") || !Q_stricmp(action, "ins"))
	{
		/* v0.14.0 "uiScript vgAdmin war <mode>" / "ins <switch>": the
		 * word is looked up in the server's own tables (bg_vg_funwar.c)
		 * and the canonical name from the table is sent, never the menu
		 * text. A switch toggles: "on" if the last state from the server
		 * says it is off, else "off". The server checks permission,
		 * vg_fun and the whitelist again (g_vg_fun_warcmds.c) and sends
		 * the new state back (vgadm_war), which moves the green frames. */
		const char *what;
		qboolean   isWar = !Q_stricmp(action, "war") ? qtrue : qfalse;

		if (!String_Parse(args, &what))
		{
			return;
		}
		if (isWar)
		{
			int known = 0;
			int mode  = vg_WW_Parse(what, &known);

			if (!known)
			{
				return;
			}
			Q_strncpyz(raw, va("!war %s", vg_WW_Name(mode)), sizeof(raw));
		}
		else
		{
			int idx = vg_INS_Find(what);

			if (idx < 0)
			{
				return;
			}
			Q_strncpyz(raw, va("!insanity %s %s", vg_INS_Get(idx)->name,
			                   (uiVgAdm.warBits & (1 << idx)) ? "off" : "on"), sizeof(raw));
		}
		UI_VgAdmin_Send(raw);
		/* Echo under LAST RESULTS, like the fun buttons (see there): a
		 * success is only announced in the chat behind the menu. */
		UI_VgAdmin_AddOut(va("^5> %s", raw));
		Q_strncpyz(uiVgPanel.lastCmd, isWar ? "war" : "insanity", sizeof(uiVgPanel.lastCmd));
		uiVgPanel.lastOutTime = uiInfo.uiDC.realTime;
		UI_VgAdmin_OutChanged();
		return;
	}
	if (!Q_stricmp(action, "fun"))
	{
		/* "uiScript vgAdmin fun <name>": one of the eight fixed names,
		 * compared against our own table (never a word from the menu
		 * pasted through), sent as "!<name> <slot>" or "!<name> all".
		 * The server checks permission, vg_fun_tyranny, cooldown,
		 * protection and "all" again (g_vg_fun_admin.c). */
		const char *what;
		const char *cmdName = NULL;
		size_t      b;
		char        allBox[8];

		if (!String_Parse(args, &what))
		{
			return;
		}
		for (b = 0; b < ARRAY_LEN(uiVgAdmFunCmds); b++)
		{
			if (!Q_stricmp(what, uiVgAdmFunCmds[b]))
			{
				cmdName = uiVgAdmFunCmds[b];
				break;
			}
		}
		if (!cmdName)
		{
			return;
		}
		trap_Cvar_VariableStringBuffer("ui_vg_adm_funall", allBox, sizeof(allBox));
		if (uiVgAdm.funAll && Q_atoi(allBox) == 1)
		{
			Q_strncpyz(raw, va("!%s all", cmdName), sizeof(raw));
		}
		else
		{
			slot = UI_VgAdmin_SelectedSlot();
			if (slot < 0)
			{
				return;
			}
			Q_strncpyz(raw, va("!%s %d", cmdName, slot), sizeof(raw));
		}
		UI_VgAdmin_Send(raw);
		/* Echo the sent line under LAST RESULTS: on success the fun
		 * commands only announce to everybody in the chat (which the
		 * menu covers) and send no reply, so without this line the
		 * results stayed empty and a click looked like it did nothing.
		 * A refusal (cooldown, protection, switch off) arrives as a
		 * reply right below it: the line has the same "^5> !name"
		 * style as the header UI_VgAdmin_Out_f writes, and lastCmd /
		 * lastOutTime are set as if that header had been written, so a
		 * reply within the next second goes under this line instead of
		 * getting a second header. Not printed to the console: the
		 * announcement is there already. */
		UI_VgAdmin_AddOut(va("^5> %s", raw));
		Q_strncpyz(uiVgPanel.lastCmd, cmdName, sizeof(uiVgPanel.lastCmd));
		uiVgPanel.lastOutTime = uiInfo.uiDC.realTime;
		UI_VgAdmin_OutChanged();
		return;
	}

	/* ---- v0.14.0 BOTS panel (vg_adminbots.menu) ---- */
	if (!Q_stricmp(action, "botsopen") || !Q_stricmp(action, "botsdenied"))
	{
		/* "botsopen": the admin menu's BOTS button and its hotkey B.
		 * ETL turns the "^_" letter of a button text into a hotkey for
		 * that button's action when the menu opens
		 * (Menus_ActivateByName, "register accelerator") - whether the
		 * button is shown or not. The live button is declared after
		 * its greyed twin, so the hotkey runs this action even while
		 * the twin is shown; the gate is therefore checked HERE, not
		 * only by which button is visible. Closed gate = say which. */
		if (!Q_stricmp(action, "botsopen") && UI_VgAdmin_BotLive())
		{
			UI_VgAdmin_BuildRows();
			if (uiVgAdm.selRow >= 0 && uiVgAdm.selRow < uiVgAdm.numRows)
			{
				trap_Cvar_Set("ui_vg_adm_bottarget", va("#%d  %s", uiVgAdm.rows[uiVgAdm.selRow].slot, uiVgAdm.rows[uiVgAdm.selRow].name));
			}
			else
			{
				trap_Cvar_Set("ui_vg_adm_bottarget", __("no player selected"));
			}
			/* Selectors start at what the server runs now, so APPLY
			 * without touching them changes nothing. Team/class keep
			 * the admin's last choice (default auto / any). */
			if (uiVgAdm.bot[UIVGB_ON] == 2)
			{
				trap_Cvar_Set("ui_vg_admbot_min", va("%d", uiVgAdm.bot[UIVGB_MIN]));
				trap_Cvar_Set("ui_vg_admbot_max", va("%d", uiVgAdm.bot[UIVGB_MAX]));
				trap_Cvar_Set("ui_vg_admbot_diff", va("%d", uiVgAdm.bot[UIVGB_DIFF]));
			}
			{
				char v[16];

				trap_Cvar_VariableStringBuffer("ui_vg_admbot_team", v, sizeof(v));
				if (!v[0])
				{
					trap_Cvar_Set("ui_vg_admbot_team", "auto");
				}
				trap_Cvar_VariableStringBuffer("ui_vg_admbot_class", v, sizeof(v));
				if (!v[0])
				{
					trap_Cvar_Set("ui_vg_admbot_class", "any");
				}
			}
			/* Fresh state (and permissions) while the panel opens. */
			UI_VgAdmin_Send("vgadm_perms");
			Menus_CloseByName("vg_admin");
			Menus_ActivateByName("vg_adminbots", qtrue);
			return;
		}
		if (!uiVgAdm.botPerm)
		{
			UI_VgAdmin_Note(__("Not allowed at your admin level."));
		}
		else
		{
			UI_VgAdmin_Note(__("Omni-bot is not running on this server."));
		}
		return;
	}
	if (!Q_stricmp(action, "bot"))
	{
		/* "uiScript vgAdmin bot <what> [word]": every value that goes
		 * into the "!bot ..." line is a fixed word of this function or
		 * an integer parsed from one of the panel's selector cvars -
		 * never cvar text pasted through. The server parses, clamps
		 * and checks again (vg_Admin_BotParse). */
		const char *what;
		const char *word = NULL;
		char       v[32];
		int        n;

		if (!String_Parse(args, &what))
		{
			return;
		}
		/* The panel's hotkeys ("^_" letters, see botsopen) run these
		 * actions even while the greyed twins are shown: gate here. */
		if (!UI_VgAdmin_BotLive())
		{
			UI_VgAdmin_Note(uiVgAdm.botPerm ? __("Omni-bot is not running on this server.") : __("Not allowed at your admin level."));
			return;
		}
		raw[0] = '\0';
		if (!Q_stricmp(what, "add"))
		{
			static const char *const teams[]   = { "auto", "axis", "allies" };
			static const char *const classes[] = { "any", "soldier", "medic", "engineer", "fieldops", "covertops" };
			const char               *team     = "auto";
			const char               *cls      = "any";
			size_t                   i;

			trap_Cvar_VariableStringBuffer("ui_vg_admbot_team", v, sizeof(v));
			for (i = 0; i < ARRAY_LEN(teams); i++)
			{
				if (!Q_stricmp(v, teams[i]))
				{
					team = teams[i];
				}
			}
			trap_Cvar_VariableStringBuffer("ui_vg_admbot_class", v, sizeof(v));
			for (i = 0; i < ARRAY_LEN(classes); i++)
			{
				if (!Q_stricmp(v, classes[i]))
				{
					cls = classes[i];
				}
			}
			Q_strncpyz(raw, va("!bot add %s %s", team, cls), sizeof(raw));
		}
		else if (!Q_stricmp(what, "kick"))
		{
			slot = UI_VgAdmin_SelectedSlot();
			if (slot < 0)
			{
				return;
			}
			/* The list marks bots with B (vgadm_list); a human gets
			 * the hint here instead of a server refusal. */
			if (!strchr(uiVgAdm.marks[slot], 'B'))
			{
				UI_VgAdmin_Note(__("The selected player is not a bot."));
				return;
			}
			Q_strncpyz(raw, va("!bot kick %d", slot), sizeof(raw));
		}
		else if (!Q_stricmp(what, "kickall"))
		{
			Q_strncpyz(raw, "!bot kickall", sizeof(raw));
		}
		else if (!Q_stricmp(what, "minbots") || !Q_stricmp(what, "maxbots") || !Q_stricmp(what, "difficulty"))
		{
			const char *cvar = !Q_stricmp(what, "minbots") ? "ui_vg_admbot_min" : !Q_stricmp(what, "maxbots") ? "ui_vg_admbot_max" : "ui_vg_admbot_diff";
			/* -1 is "off" for the counts and "random" for the
			 * difficulty; the upper bounds are the protocol's
			 * (64 = MAX_CLIENTS, 6 = Omni-bot's hardest). */
			int        hi    = !Q_stricmp(what, "difficulty") ? 6 : 64;

			trap_Cvar_VariableStringBuffer(cvar, v, sizeof(v));
			if (vg_AdmProto_ParseInt(v, -1, hi, &n) != 0)
			{
				UI_VgAdmin_Note(__("Choose a value first."));
				return;
			}
			Q_strncpyz(raw, va("!bot %s %d", !Q_stricmp(what, "minbots") ? "minbots" : !Q_stricmp(what, "maxbots") ? "maxbots" : "difficulty", n), sizeof(raw));
		}
		else if (!Q_stricmp(what, "balance") || !Q_stricmp(what, "versus"))
		{
			qboolean versus = !Q_stricmp(what, "versus") ? qtrue : qfalse;

			if (!String_Parse(args, &word))
			{
				return;
			}
			if (!Q_stricmp(word, "off"))
			{
				word = "off";
			}
			else if (!versus && !Q_stricmp(word, "on"))
			{
				word = "on";
			}
			else if (versus && !Q_stricmp(word, "axis"))
			{
				word = "axis";
			}
			else if (versus && !Q_stricmp(word, "allies"))
			{
				word = "allies";
			}
			else
			{
				return;
			}
			Q_strncpyz(raw, va("!bot %s %s", versus ? "versus" : "balance", word), sizeof(raw));
		}
		else
		{
			return;
		}
		UI_VgAdmin_Send(raw);
		/* Echo the sent line under LAST RESULTS, as the FUN panel does:
		 * a successful !bot change answers only with the public
		 * announcement (chat), so without this line a click would look
		 * like nothing happened; a reply (clamp note, refusal) lands
		 * right under it because lastCmd/lastOutTime say "!bot" was
		 * just written. */
		UI_VgAdmin_AddOut(va("^5> %s", raw));
		Q_strncpyz(uiVgPanel.lastCmd, "bot", sizeof(uiVgPanel.lastCmd));
		uiVgPanel.lastOutTime = uiInfo.uiDC.realTime;
		UI_VgAdmin_OutChanged();
		if (!Q_stricmp(what, "kick"))
		{
			UI_VgAdmin_Send("vgadm_list");   /* the kicked bot leaves the list */
		}
		return;
	}

	/* ---- v0.12.0 admin panel ---- */
	/* Information commands without arguments: fixed words only. */
	if (!Q_stricmp(action, "levlist") || !Q_stricmp(action, "help") || !Q_stricmp(action, "admintest")
	    || !Q_stricmp(action, "time"))
	{
		UI_VgAdmin_Send(va("!%s", action));
		return;
	}
	if (!Q_stricmp(action, "levinfo"))
	{
		/* The level typed in the search field, else the admin's own. */
		char raw[64];
		int  lvl;

		trap_Cvar_VariableStringBuffer("ui_vg_adm_search", raw, sizeof(raw));
		if (vg_AdmProto_ParseInt(raw, 0, VG_ADMPROTO_LEVEL_MAX, &lvl) != 0)
		{
			lvl = uiVgAdm.level;
		}
		UI_VgAdmin_Send(va("!levinfo %d", lvl));
		return;
	}
	if (!Q_stricmp(action, "find"))
	{
		/* "find finger" / "find seen": the search field (name, part
		 * of a name, slot or #shortid - the server resolves it like a
		 * typed argument). FINGER falls back to the selected player
		 * of the admin menu when the field is empty. */
		const char *what;
		char       raw[128];
		char       q[96];

		if (!String_Parse(args, &what) || (Q_stricmp(what, "finger") && Q_stricmp(what, "seen")))
		{
			return;
		}
		trap_Cvar_VariableStringBuffer("ui_vg_adm_search", raw, sizeof(raw));
		UI_VgAdmin_SafeText(raw, q, sizeof(q));
		if (!q[0])
		{
			if (!Q_stricmp(what, "finger") && uiVgAdm.numRows > 0)
			{
				slot = UI_VgAdmin_SelectedSlot();
				if (slot >= 0)
				{
					UI_VgAdmin_Send(va("!finger %d", slot));
				}
				return;
			}
			UI_VgAdmin_Note(__("Type a name or #id in the search field first."));
			return;
		}
		/* Quoted, so a name with blanks stays one argument; the text is
		 * quote-free (UI_VgAdmin_SafeText). */
		UI_VgAdmin_Send(va("!%s \"%s\"", what, q));
		return;
	}
	if (!Q_stricmp(action, "bans") || !Q_stricmp(action, "bansprev") || !Q_stricmp(action, "bansnext"))
	{
		int page = uiVgPanel.banPage > 0 ? uiVgPanel.banPage : 1;

		if (!Q_stricmp(action, "bansprev") && page > 1)
		{
			page--;
		}
		else if (!Q_stricmp(action, "bansnext") && page < uiVgPanel.banPages)
		{
			page++;
		}
		UI_VgAdmin_Send(va("vgadm_bans %d", page));
		return;
	}
	if (!Q_stricmp(action, "unban"))
	{
		if (uiVgPanel.selBan < 0 || uiVgPanel.selBan >= uiVgPanel.numBans)
		{
			UI_VgAdmin_Note(__("Select a ban first."));
			return;
		}
		/* By the stable ban number, like a typed !unban. The table is
		 * reloaded so the removed row disappears (the server answers
		 * once per second; the admin rarely clicks faster). */
		UI_VgAdmin_Send(va("!unban %d", uiVgPanel.bans[uiVgPanel.selBan].num));
		UI_VgAdmin_Send(va("vgadm_bans %d", uiVgPanel.banPage > 0 ? uiVgPanel.banPage : 1));
		return;
	}
	if (!Q_stricmp(action, "chatsend"))
	{
		char raw[256];
		char msg[200];

		trap_Cvar_VariableStringBuffer("ui_vg_adm_chatmsg", raw, sizeof(raw));
		UI_VgAdmin_SafeText(raw, msg, sizeof(msg));
		if (!msg[0])
		{
			return;
		}
		/* "/ac <text>", the same command as typed; the server sends
		 * the line back to every admin (this one included), so it
		 * shows up in the chat list by the normal way. */
		UI_VgAdmin_Send(va("ac %s", msg));
		trap_Cvar_Set("ui_vg_adm_chatmsg", "");
		return;
	}
	if (!Q_stricmp(action, "chatseen"))
	{
		/* onOpen of the ADMIN CHAT tab. */
		uiVgPanel.unreadChat = 0;
		trap_Cvar_Set("ui_vg_admchatnew", "0");
		UI_VgAdmin_ScrollEnd("vg_adminpanel_chat", "vgPanelChat", uiVgPanel.chat.count);
		return;
	}
	if (!Q_stricmp(action, "resultsseen"))
	{
		UI_VgAdmin_OutChanged();
		return;
	}
	if (!Q_stricmp(action, "clearout"))
	{
		memset(&uiVgPanel.out, 0, sizeof(uiVgPanel.out));
		memset(&uiVgPanel.outNarrow, 0, sizeof(uiVgPanel.outNarrow));
		uiVgPanel.lastCmd[0] = '\0';
		return;
	}
	if (!Q_stricmp(action, "clearchat"))
	{
		memset(&uiVgPanel.chat, 0, sizeof(uiVgPanel.chat));
		return;
	}
	if (!Q_stricmp(action, "map"))
	{
		const char *m;
		int        i;

		if (uiVgAdm.selMap < 0 || uiVgAdm.selMap >= uiInfo.mapCount || !uiInfo.mapList[uiVgAdm.selMap].mapLoadName)
		{
			UI_VgAdmin_Note(__("Select a map first."));
			return;
		}
		m = uiInfo.mapList[uiVgAdm.selMap].mapLoadName;
		/* Same rule as the server's vg_Admin_ValidMapName. */
		for (i = 0; m[i]; i++)
		{
			if (!((m[i] >= 'a' && m[i] <= 'z') || (m[i] >= 'A' && m[i] <= 'Z') || (m[i] >= '0' && m[i] <= '9') || m[i] == '_' || m[i] == '-'))
			{
				return;
			}
		}
		UI_VgAdmin_Send(va("!map %s", m));
		return;
	}

	/* Commands on the selected player: always by slot number. */
	slot = UI_VgAdmin_SelectedSlot();
	if (slot < 0)
	{
		return;
	}
	trap_Cvar_VariableStringBuffer("ui_vg_adm_reason", raw, sizeof(raw));
	UI_VgAdmin_SafeText(raw, reason, sizeof(reason));
	UI_VgAdmin_Duration(dur, sizeof(dur));

	if (!Q_stricmp(action, "kick") || !Q_stricmp(action, "finger") || !Q_stricmp(action, "unmute"))
	{
		/* finger/unmute ignore a reason; kick uses it if there is one. */
		UI_VgAdmin_Send(va("!%s %d %s", action, slot, Q_stricmp(action, "kick") ? "" : reason));
	}
	else if (!Q_stricmp(action, "ban") || !Q_stricmp(action, "mute"))
	{
		UI_VgAdmin_Send(va("!%s %d %s %s", action, slot, dur, reason));
	}
	else if (!Q_stricmp(action, "warn"))
	{
		/* !warn needs a reason; an empty field gets a neutral one so
		 * the button never answers with a usage line. */
		UI_VgAdmin_Send(va("!warn %d %s", slot, reason[0] ? reason : "warned by an admin"));
	}
	else if (!Q_stricmp(action, "put"))
	{
		const char *team;

		if (!String_Parse(args, &team) || !(team[0] == 'r' || team[0] == 'b' || team[0] == 's') || team[1])
		{
			return;
		}
		UI_VgAdmin_Send(va("!put %d %s", slot, team));
	}
	else if (!Q_stricmp(action, "rename"))
	{
		char nm[64];

		trap_Cvar_VariableStringBuffer("ui_vg_adm_newname", raw, sizeof(raw));
		UI_VgAdmin_SafeText(raw, nm, sizeof(nm));
		if (!nm[0])
		{
			UI_VgAdmin_Note(__("Type the new name first."));
			return;
		}
		UI_VgAdmin_Send(va("!rename %d %s", slot, nm));
	}
	else if (!Q_stricmp(action, "report"))
	{
		UI_VgAdmin_Send(va("!report %d %s", slot, reason[0] ? reason : "see the admin menu"));
	}
	/* A refresh after every player action shows the new marks (muted,
	 * warnings) and levels; the server rate-limits both anyway. */
	UI_VgAdmin_Send("vgadm_list");
}

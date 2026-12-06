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
 * ui_vg_admin_pages.c — the BANNERS and LEVELS pages of the in-game
 * admin menu (v0.16.0; etmain/ui/vg_adminbanners.menu,
 * etmain/ui/vg_adminlevels.menu). Design: docs/ADMIN.md.
 *
 * Same trust model as the rest of the admin menu (ui_vg_admin.c):
 * nothing here decides anything. Each button sends ONE normal admin
 * command ("!banner set ...", "!level perms ...", "!setlevel #id N")
 * that the server checks (permission, the level editor's safety rules,
 * rate limit) and logs exactly like a typed command. The state the
 * pages show (which permissions you could grant, which buttons are
 * greyed) is only cosmetic - a forged cvar re-enables a button the
 * server still refuses.
 *
 * One command per action, on purpose: the server allows 5 admin
 * commands per 10 seconds per player. A SAVE that sent one "!banner
 * edit" per field, or one "!level grant" per permission, would run into
 * that limit and write the file many times. "!banner set" carries the
 * whole banner, "!level perms" the whole permission set (as letters).
 *
 * Data: cgame validates the server's vgadm_bnr* / vgadm_lvl* lines
 * (bg_vg_admin_proto.c) and hands them over as vgadm_ui_* console
 * commands with hex-encoded texts; the handlers below decode and clean
 * them again (a console line can be typed by anybody).
 *
 * Text input: ET menus only have a one-line edit field. Banner texts
 * are up to 200 bytes, so the field scrolls (maxPaintChars) and a
 * colour preview line under it shows the text as players will see it
 * (CVARLABEL renders the ^ colour codes). The placeholders are listed
 * next to the fields; TEST shows the banner for real, to you only.
 */

#include "ui_local.h"
#include "ui_vg_admin.h"
#include "../game/bg_vg_admin_proto.h"

/* ------------------------------------------------------------------ */
/* Permission table (mirror of g_vg_admin_core.c)                      */
/* ------------------------------------------------------------------ */

/* name, letter and a readable label for the LEVELS page, in the order
 * of vg_admin_perm_t (src/game/g_vg_admin_core.h). The UI cannot link
 * the server core, so the names and letters are repeated here;
 * tests/admin/test_permtable.py checks that both tables agree. The
 * labels are marked with _() (a no-op in C) for the extractor and
 * translated with __() when drawn, so German comes from de.po. */
typedef struct
{
	const char *name;
	char       letter;
	const char *label;
} uiVgPerm_t;

static const uiVgPerm_t uiVgPerms[] =
{
	{ "help",        'h', _("List the commands (!help)") },
	{ "admintest",   'a', _("Own admin level (!admintest)") },
	{ "time",        't', _("Show the server time (!time)") },
	{ "listplayers", 'i', _("Players and ids (!listplayers)") },
	{ "kick",        'k', _("Kick players") },
	{ "ban",         'b', _("Ban players for a time") },
	{ "permban",     'P', _("Ban players permanently") },
	{ "unban",       'u', _("Remove bans") },
	{ "showbans",    'B', _("Show the ban list") },
	{ "mute",        'm', _("Mute and unmute players") },
	{ "warn",        'w', _("Warn players") },
	{ "put",         'p', _("Move players to a team") },
	{ "spec999",     'S', _("Ping-999 players to spectators") },
	{ "setlevel",    's', _("Set admin levels of players") },
	{ "levlist",     'l', _("Levels and their permissions") },
	{ "readconfig",  'G', _("Reload the admin files") },
	{ "lock",        'K', _("Lock and unlock the teams") },
	{ "shuffle",     'f', _("Shuffle the teams") },
	{ "swap",        'W', _("Swap the teams") },
	{ "restart",     'r', _("Restart the map") },
	{ "map",         'M', _("Change the map") },
	{ "nextmap",     'n', _("Go to the next map") },
	{ "cancelvote",  'c', _("Cancel votes") },
	{ "passvote",    'V', _("Pass votes") },
	{ "rename",      'R', _("Rename players") },
	{ "finger",      'F', _("Player details (!finger)") },
	{ "seen",        'E', _("Last seen of a player (!seen)") },
	{ "adminchat",   'A', _("Admin chat and player reports") },
	{ "report",      'T', _("Report players to the admins") },
	{ "slap",        'x', _("Fun: slap") },
	{ "fling",       'y', _("Fun: fling") },
	{ "launch",      'L', _("Fun: launch") },
	{ "throw",       'o', _("Fun: throw") },
	{ "pip",         'j', _("Fun: pip") },
	{ "pop",         'O', _("Fun: pop the helmet") },
	{ "burn",        'U', _("Fun: burn") },
	{ "lol",         'D', _("Fun: grenade party (!lol)") },
	{ "war",         'X', _("Fun: weapon wars (!war)") },
	{ "insanity",    'N', _("Fun: insanity switches") },
	{ "bot",         'I', _("Omni-bot control (!bot)") },
	{ "banner",      'd', _("Edit the server banners") },
	{ "leveledit",   'C', _("Edit the admin levels") },
	{ "immune",      '!', _("Immune: cannot be targeted") }
};

#define UI_VGPERMS ((int)ARRAY_LEN(uiVgPerms))

/* Index of a letter in uiVgPerms, or -1. */
static int UI_VgPages_PermByLetter(char c)
{
	int i;

	for (i = 0; i < UI_VGPERMS; i++)
	{
		if (uiVgPerms[i].letter == c)
		{
			return i;
		}
	}
	return -1;
}

/* letters ("-" = none) -> set (1 byte per uiVgPerms entry). */
static void UI_VgPages_LettersToSet(const char *letters, unsigned char *set)
{
	memset(set, 0, UI_VGPERMS);
	if (!strcmp(letters, "-"))
	{
		return;
	}
	for (; *letters; letters++)
	{
		int p = UI_VgPages_PermByLetter(*letters);

		if (p >= 0)
		{
			set[p] = 1;
		}
	}
}

/* ------------------------------------------------------------------ */
/* State                                                               */
/* ------------------------------------------------------------------ */

#define UI_VGB_MAX       32    /* = VG_BANNER_MAX                         */
#define UI_VGB_TEXT      208   /* banner text incl. NUL (server: 200)     */
#define UI_VGL_MAX       32    /* = VG_ADMIN_MAX_LEVELS                   */
#define UI_VGL_ADMINS    10    /* admins per page (server page size)      */

typedef struct
{
	int  num;              /* 1-based, as !banner counts                */
	int  enabled, pos, phase, mode, team, minP, maxP;
	char text[UI_VGB_TEXT];
	char textDe[UI_VGB_TEXT];
} uiVgBanner_t;

typedef struct
{
	int           level;
	int           admins;
	unsigned char perms[64];
	char          name[64];
	char          greeting[160];
} uiVgLevel_t;

typedef struct
{
	char sid[VG_ADMPROTO_SID_LEN + 1];
	int  slot;
	char name[64];
} uiVgLvlAdmin_t;

static struct
{
	/* BANNERS */
	uiVgBanner_t  b[UI_VGB_MAX];
	int           numB;          /* rows received                       */
	int           expectB;       /* rows announced by the header        */
	int           on, interval, order, writable;
	int           selB;          /* list selection, -1 = new banner     */
	int           pendingSelB;   /* select this row when the list is complete (-2 none, -3 last) */

	/* LEVELS */
	uiVgLevel_t    l[UI_VGL_MAX];
	int            numL;
	int            expectL;
	int            myLevel;
	int            canEdit;
	unsigned char  myPerms[64];
	int            selL;
	int            selPerm;
	unsigned char  edit[64];     /* permissions being edited (selL)     */
	int            pendingLevel; /* reselect this level number after a refresh (-1 none) */
	uiVgLvlAdmin_t adm[UI_VGL_ADMINS];
	int            numAdm;
	int            admLevel, admPage, admPages, admTotal;
	int            selAdm;
} uiVgPages;

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

/* Fixed words of the selectors, by protocol number. The cvars hold
 * these words; the UI checks them against these tables before a
 * command is built, so a hand-edited cvar never reaches the server as
 * text. */
static const char *const uiVgPos[]   = { "chat", "center", "top", "popup", "console" };
static const char *const uiVgPhase[] = { "any", "warmup", "match", "intermission" };
static const char *const uiVgMode[]  = { "any", "cup", "fun" };
static const char *const uiVgTeam[]  = { "any", "axis", "allies", "spectators" };

static int UI_VgPages_Word(const char *cvar, const char *const *table, int n)
{
	char v[32];
	int  i;

	trap_Cvar_VariableStringBuffer(cvar, v, sizeof(v));
	for (i = 0; i < n; i++)
	{
		if (!Q_stricmp(v, table[i]))
		{
			return i;
		}
	}
	return 0;   /* unknown: the first word ("chat"/"any") */
}

/* A cvar as a number in [lo, hi]; digits only, else def. */
static int UI_VgPages_Num(const char *cvar, int lo, int hi, int def)
{
	char v[16];
	int  i;
	int  n;

	trap_Cvar_VariableStringBuffer(cvar, v, sizeof(v));
	if (!v[0])
	{
		return def;
	}
	for (i = 0; v[i]; i++)
	{
		if (v[i] < '0' || v[i] > '9')
		{
			return def;
		}
	}
	n = Q_atoi(v);
	return n < lo ? lo : (n > hi ? hi : n);
}

/* Translated position name for lists and the preview. */
static const char *UI_VgPages_PosLabel(int pos)
{
	switch (pos)
	{
	case 0:  return __("Chat");
	case 1:  return __("Centre");
	case 2:  return __("Top banner");
	case 3:  return __("Popup");
	case 4:  return __("Console");
	default: return "?";
	}
}

/* ------------------------------------------------------------------ */
/* BANNERS: data                                                       */
/* ------------------------------------------------------------------ */

/* Status line of the page from the header values. */
static void UI_VgPages_BannerStatus(void)
{
	trap_Cvar_Set("ui_vg_admban_st", va(__("Rotation %s, a banner every %d s, %s order, %d banner(s)%s"),
	                                    uiVgPages.on ? __("ON") : __("OFF"), uiVgPages.interval,
	                                    uiVgPages.order ? __("random") : __("file"), uiVgPages.expectB,
	                                    uiVgPages.writable ? "" : __(" - FILE NOT WRITABLE")));
	trap_Cvar_Set("ui_vg_admban_on_st", uiVgPages.on ? "1" : "0");
}

/* Load banner row i (or a blank new banner for -1) into the edit cvars. */
static void UI_VgPages_LoadBanner(int i)
{
	uiVgPages.selB = i;
	if (i < 0 || i >= uiVgPages.numB)
	{
		uiVgPages.selB = -1;
		trap_Cvar_Set("ui_vg_admban_text", "");
		trap_Cvar_Set("ui_vg_admban_textde", "");
		trap_Cvar_Set("ui_vg_admban_pos", "chat");
		trap_Cvar_Set("ui_vg_admban_phase", "any");
		trap_Cvar_Set("ui_vg_admban_mode", "any");
		trap_Cvar_Set("ui_vg_admban_team", "any");
		trap_Cvar_Set("ui_vg_admban_min", "0");
		trap_Cvar_Set("ui_vg_admban_max", "0");
		trap_Cvar_Set("ui_vg_admban_en", "1");
		trap_Cvar_Set("ui_vg_admban_sel", __("New banner (SAVE adds it at the end)"));
		return;
	}
	{
		const uiVgBanner_t *b = &uiVgPages.b[i];

		trap_Cvar_Set("ui_vg_admban_text", b->text);
		trap_Cvar_Set("ui_vg_admban_textde", b->textDe);
		trap_Cvar_Set("ui_vg_admban_pos", uiVgPos[b->pos]);
		trap_Cvar_Set("ui_vg_admban_phase", uiVgPhase[b->phase]);
		trap_Cvar_Set("ui_vg_admban_mode", uiVgMode[b->mode]);
		trap_Cvar_Set("ui_vg_admban_team", uiVgTeam[b->team]);
		trap_Cvar_Set("ui_vg_admban_min", va("%d", b->minP));
		trap_Cvar_Set("ui_vg_admban_max", va("%d", b->maxP));
		trap_Cvar_Set("ui_vg_admban_en", b->enabled ? "1" : "0");
		trap_Cvar_Set("ui_vg_admban_sel", va(__("Banner %d of %d"), b->num, uiVgPages.numB));
	}
}

/* The list is complete: apply a pending selection. */
static void UI_VgPages_BannersComplete(void)
{
	int sel = uiVgPages.pendingSelB;

	if (sel == -2)
	{
		/* No request: keep the selection if it still exists. */
		if (uiVgPages.selB >= uiVgPages.numB)
		{
			UI_VgPages_LoadBanner(-1);
		}
		return;
	}
	uiVgPages.pendingSelB = -2;
	if (sel == -3)
	{
		sel = uiVgPages.numB - 1;
	}
	UI_VgPages_LoadBanner(sel);
	/* Move the list's highlight too. */
	{
		menuDef_t *m = Menus_FindByName("vg_adminbanners");

		if (m)
		{
			Menu_SetFeederSelection(m, FEEDER_VG_ADMBANNERS, uiVgPages.selB >= 0 ? uiVgPages.selB : 0, NULL);
		}
	}
}

void UI_VgPages_Bnrs_f(void)
{
	uiVgPages.on       = Q_atoi(UI_Argv(1)) ? 1 : 0;
	uiVgPages.interval = Q_atoi(UI_Argv(2));
	uiVgPages.order    = Q_atoi(UI_Argv(3)) ? 1 : 0;
	uiVgPages.expectB  = Q_atoi(UI_Argv(4));
	uiVgPages.writable = Q_atoi(UI_Argv(5)) ? 1 : 0;
	if (uiVgPages.expectB < 0 || uiVgPages.expectB > UI_VGB_MAX)
	{
		uiVgPages.expectB = 0;
	}
	uiVgPages.numB = 0;
	trap_Cvar_Set("ui_vg_admban_interval", va("%d", uiVgPages.interval));
	trap_Cvar_Set("ui_vg_admban_order", uiVgPages.order ? "random" : "seq");
	UI_VgPages_BannerStatus();
	if (uiVgPages.expectB == 0)
	{
		UI_VgPages_BannersComplete();
	}
}

void UI_VgPages_Bnr_f(void)
{
	uiVgBanner_t *b;
	char         raw[VG_ADMPROTO_TEXT_MAX];
	int          num = Q_atoi(UI_Argv(1));

	/* Rows arrive in order (paced sender); anything else is a stale or
	 * typed line and is ignored. */
	if (uiVgPages.numB >= uiVgPages.expectB || num != uiVgPages.numB + 1)
	{
		return;
	}
	b          = &uiVgPages.b[uiVgPages.numB];
	b->num     = num;
	b->enabled = Q_atoi(UI_Argv(2)) ? 1 : 0;
	b->pos     = Q_atoi(UI_Argv(3));
	b->phase   = Q_atoi(UI_Argv(4));
	b->mode    = Q_atoi(UI_Argv(5));
	b->team    = Q_atoi(UI_Argv(6));
	b->minP    = Q_atoi(UI_Argv(7));
	b->maxP    = Q_atoi(UI_Argv(8));
	/* Second range fence (cgame checked already). */
	if (b->pos < 0 || b->pos > 4 || b->phase < 0 || b->phase > 3 || b->mode < 0 || b->mode > 2 || b->team < 0 || b->team > 3)
	{
		return;
	}
	UI_VgAdmin_HexArgText(9, raw, sizeof(raw));
	Q_strncpyz(b->text, raw, sizeof(b->text));
	UI_VgAdmin_HexArgText(10, raw, sizeof(raw));
	Q_strncpyz(b->textDe, raw, sizeof(b->textDe));
	uiVgPages.numB++;
	if (uiVgPages.numB == uiVgPages.expectB)
	{
		UI_VgPages_BannersComplete();
	}
}

/* ------------------------------------------------------------------ */
/* LEVELS: data                                                        */
/* ------------------------------------------------------------------ */

/* Copy the selected level's permissions into the edit set and its name
 * and greeting into the input fields. */
static void UI_VgPages_LoadLevel(int i)
{
	if (i < 0 || i >= uiVgPages.numL)
	{
		uiVgPages.selL = -1;
		memset(uiVgPages.edit, 0, sizeof(uiVgPages.edit));
		trap_Cvar_Set("ui_vg_admlvl_sel", __("Select a level on the left"));
		return;
	}
	uiVgPages.selL = i;
	memcpy(uiVgPages.edit, uiVgPages.l[i].perms, sizeof(uiVgPages.edit));
	trap_Cvar_Set("ui_vg_admlvl_name", uiVgPages.l[i].name);
	trap_Cvar_Set("ui_vg_admlvl_greeting", uiVgPages.l[i].greeting);
	trap_Cvar_Set("ui_vg_admlvl_sel", va(__("Level %d: %s^7 - %d admin(s)"), uiVgPages.l[i].level, uiVgPages.l[i].name, uiVgPages.l[i].admins));
	/* And who holds it (page 1). */
	uiVgPages.numAdm   = 0;
	uiVgPages.selAdm   = -1;
	uiVgPages.admLevel = uiVgPages.l[i].level;
	UI_VgAdmin_SendLine(va("vgadm_lvladm %d 1", uiVgPages.l[i].level));
}

void UI_VgPages_Lvls_f(void)
{
	uiVgPages.myLevel = Q_atoi(UI_Argv(1));
	uiVgPages.canEdit = Q_atoi(UI_Argv(2)) ? 1 : 0;
	uiVgPages.expectL = Q_atoi(UI_Argv(4));
	if (uiVgPages.expectL < 0 || uiVgPages.expectL > UI_VGL_MAX)
	{
		uiVgPages.expectL = 0;
	}
	UI_VgPages_LettersToSet(UI_Argv(5), uiVgPages.myPerms);
	uiVgPages.numL = 0;
	trap_Cvar_Set("ui_vg_admlvl_canedit", uiVgPages.canEdit ? "1" : "0");
}

void UI_VgPages_Lvl_f(void)
{
	uiVgLevel_t *l;
	char        raw[VG_ADMPROTO_TEXT_MAX];

	if (uiVgPages.numL >= uiVgPages.expectL)
	{
		return;
	}
	l         = &uiVgPages.l[uiVgPages.numL];
	l->level  = Q_atoi(UI_Argv(1));
	l->admins = Q_atoi(UI_Argv(2));
	UI_VgPages_LettersToSet(UI_Argv(3), l->perms);
	UI_VgAdmin_HexArgText(4, raw, sizeof(raw));
	Q_strncpyz(l->name, raw, sizeof(l->name));
	UI_VgAdmin_HexArgText(5, raw, sizeof(raw));
	Q_strncpyz(l->greeting, raw, sizeof(l->greeting));
	uiVgPages.numL++;
	if (uiVgPages.numL == uiVgPages.expectL)
	{
		/* Complete: reselect the level that was being edited (by
		 * number: an add/delete shifts the rows). */
		int i;
		int want = uiVgPages.pendingLevel;

		uiVgPages.pendingLevel = -1;
		if (want < 0 && uiVgPages.selL >= 0)
		{
			want = -2;   /* keep the row index */
		}
		for (i = 0; i < uiVgPages.numL && want >= 0; i++)
		{
			if (uiVgPages.l[i].level == want)
			{
				break;
			}
		}
		if (want == -2)
		{
			i = uiVgPages.selL < uiVgPages.numL ? uiVgPages.selL : uiVgPages.numL - 1;
		}
		else if (want < 0 || i >= uiVgPages.numL)
		{
			i = uiVgPages.numL > 0 ? 0 : -1;
		}
		UI_VgPages_LoadLevel(i);
		{
			menuDef_t *m = Menus_FindByName("vg_adminlevels");

			if (m && i >= 0)
			{
				Menu_SetFeederSelection(m, FEEDER_VG_ADMLEVELS, i, NULL);
			}
		}
	}
}

void UI_VgPages_Lvlah_f(void)
{
	if (Q_atoi(UI_Argv(1)) != uiVgPages.admLevel)
	{
		return;   /* an answer for a level no longer selected */
	}
	uiVgPages.admPage  = Q_atoi(UI_Argv(2));
	uiVgPages.admPages = Q_atoi(UI_Argv(3));
	uiVgPages.admTotal = Q_atoi(UI_Argv(4));
	uiVgPages.numAdm   = 0;
	uiVgPages.selAdm   = -1;
	trap_Cvar_Set("ui_vg_admlvl_admst", va(__("Page %d of %d, %d admin(s)"), uiVgPages.admPage, uiVgPages.admPages, uiVgPages.admTotal));
}

void UI_VgPages_Lvla_f(void)
{
	uiVgLvlAdmin_t *a;
	char           raw[VG_ADMPROTO_TEXT_MAX];

	if (Q_atoi(UI_Argv(1)) != uiVgPages.admLevel || uiVgPages.numAdm >= UI_VGL_ADMINS)
	{
		return;
	}
	a = &uiVgPages.adm[uiVgPages.numAdm];
	Q_strncpyz(a->sid, UI_Argv(2), sizeof(a->sid));
	if (!vg_AdmProto_ValidSid(a->sid) || !strcmp(a->sid, "-"))
	{
		return;   /* stored admins always have an id */
	}
	a->slot = Q_atoi(UI_Argv(3));
	UI_VgAdmin_HexArgText(4, raw, sizeof(raw));
	Q_strncpyz(a->name, raw, sizeof(a->name));
	uiVgPages.numAdm++;
}

/* ------------------------------------------------------------------ */
/* Feeders                                                             */
/* ------------------------------------------------------------------ */

int UI_VgPages_FeederCount(int feederID)
{
	switch (feederID)
	{
	case FEEDER_VG_ADMBANNERS:
		return uiVgPages.numB;
	case FEEDER_VG_ADMLEVELS:
		return uiVgPages.numL;
	case FEEDER_VG_ADMLVLPERMS:
		return uiVgPages.selL >= 0 ? UI_VGPERMS : 0;
	case FEEDER_VG_ADMLVLADMINS:
		return uiVgPages.numAdm;
	default:
		return -1;
	}
}

const char *UI_VgPages_FeederItemText(int feederID, int index, int column)
{
	if (feederID == FEEDER_VG_ADMBANNERS)
	{
		const uiVgBanner_t *b;

		if (index < 0 || index >= uiVgPages.numB)
		{
			return "";
		}
		b = &uiVgPages.b[index];
		switch (column)
		{
		case 0:  return va("%d", b->num);
		case 1:  return b->enabled ? __("on") : __("off");
		case 2:  return UI_VgPages_PosLabel(b->pos);
		case 3:  return va("%s%s", b->text, b->textDe[0] ? " ^7[DE]" : "");
		default: return "";
		}
	}
	if (feederID == FEEDER_VG_ADMLEVELS)
	{
		const uiVgLevel_t *l;

		if (index < 0 || index >= uiVgPages.numL)
		{
			return "";
		}
		l = &uiVgPages.l[index];
		switch (column)
		{
		case 0:  return va("%d", l->level);
		case 1:  return l->name;
		case 2:  return va("%d", l->admins);
		default: return "";
		}
	}
	if (feederID == FEEDER_VG_ADMLVLPERMS)
	{
		if (index < 0 || index >= UI_VGPERMS || uiVgPages.selL < 0)
		{
			return "";
		}
		switch (column)
		{
		case 0:
			/* [x] granted, [ ] not; a dash marks a permission the
			 * admin may not hand out (he lacks it himself). */
			if (uiVgPages.edit[index])
			{
				return "^2[x]";
			}
			return uiVgPages.myPerms[index] ? "[ ]" : "^8[-]";
		case 1:  return va("%c %s", uiVgPerms[index].letter, uiVgPerms[index].name);
		case 2:  return __(uiVgPerms[index].label);
		default: return "";
		}
	}
	if (feederID == FEEDER_VG_ADMLVLADMINS)
	{
		const uiVgLvlAdmin_t *a;

		if (index < 0 || index >= uiVgPages.numAdm)
		{
			return "";
		}
		a = &uiVgPages.adm[index];
		switch (column)
		{
		case 0:  return a->sid;
		case 1:  return a->name;
		case 2:  return a->slot >= 0 ? va("#%d", a->slot) : __("offline");
		default: return "";
		}
	}
	return NULL;
}

qboolean UI_VgPages_FeederSelection(int feederID, int index)
{
	switch (feederID)
	{
	case FEEDER_VG_ADMBANNERS:
		if (index != uiVgPages.selB)
		{
			UI_VgPages_LoadBanner(index);
		}
		return qtrue;
	case FEEDER_VG_ADMLEVELS:
		if (index != uiVgPages.selL)
		{
			UI_VgPages_LoadLevel(index);
		}
		return qtrue;
	case FEEDER_VG_ADMLVLPERMS:
		uiVgPages.selPerm = index;
		return qtrue;
	case FEEDER_VG_ADMLVLADMINS:
		uiVgPages.selAdm = index;
		return qtrue;
	default:
		return qfalse;
	}
}

/* ------------------------------------------------------------------ */
/* Opening                                                             */
/* ------------------------------------------------------------------ */

qboolean UI_VgPages_Open(const char *which)
{
	if (!Q_stricmp(which, "banners"))
	{
		/* Load the remembered row (the first one on the first open) into
		 * the fields as soon as the fresh list is complete, so the
		 * highlighted row and the fields always agree; an empty list
		 * gives a blank "new banner" form (UI_VgPages_LoadBanner). */
		uiVgPages.pendingSelB = uiVgPages.selB >= 0 ? uiVgPages.selB : 0;
		/* Fresh data every time the page opens (rate-limited on the
		 * server). */
		UI_VgAdmin_SendLine("vgadm_banners");
		UI_VgAdmin_OpenByName("vg_adminbanners");
		return qtrue;
	}
	if (!Q_stricmp(which, "levels"))
	{
		uiVgPages.pendingLevel = -1;
		UI_VgAdmin_SendLine("vgadm_levels");
		UI_VgAdmin_OpenByName("vg_adminlevels");
		return qtrue;
	}
	return qfalse;
}

/* ------------------------------------------------------------------ */
/* Actions                                                             */
/* ------------------------------------------------------------------ */

/* Text from an input cvar, safe for the command line, and quoted. */
static void UI_VgPages_QuotedField(const char *cvar, char *out, int size)
{
	char raw[256];
	char safe[256];

	trap_Cvar_VariableStringBuffer(cvar, raw, sizeof(raw));
	UI_VgAdmin_Safe(raw, safe, sizeof(safe));
	Q_strncpyz(out, safe, size);
}

static qboolean UI_VgPages_BannerScript(const char *action)
{
	if (!Q_stricmp(action, "bnrnew"))
	{
		UI_VgPages_LoadBanner(-1);
		return qtrue;
	}
	if (!Q_stricmp(action, "bnrrefresh"))
	{
		UI_VgAdmin_SendLine("vgadm_banners");
		return qtrue;
	}
	if (!Q_stricmp(action, "bnrsave"))
	{
		char en[256];
		char de[256];

		UI_VgPages_QuotedField("ui_vg_admban_text", en, sizeof(en));
		UI_VgPages_QuotedField("ui_vg_admban_textde", de, sizeof(de));
		if (!en[0])
		{
			UI_VgAdmin_NoteText(__("Type the English text first."));
			return qtrue;
		}
		/* The whole banner in one command (see the top of this
		 * file); the German text only if there is one (an empty
		 * quoted argument would be lost on the way). */
		UI_VgAdmin_SendLine(va("!banner set %s %d %s %s %s %s %d %d \"%s\"%s%s%s",
		                       uiVgPages.selB >= 0 ? va("%d", uiVgPages.b[uiVgPages.selB].num) : "new",
		                       UI_VgPages_Num("ui_vg_admban_en", 0, 1, 1),
		                       uiVgPos[UI_VgPages_Word("ui_vg_admban_pos", uiVgPos, 5)],
		                       uiVgPhase[UI_VgPages_Word("ui_vg_admban_phase", uiVgPhase, 4)],
		                       uiVgMode[UI_VgPages_Word("ui_vg_admban_mode", uiVgMode, 3)],
		                       uiVgTeam[UI_VgPages_Word("ui_vg_admban_team", uiVgTeam, 4)],
		                       UI_VgPages_Num("ui_vg_admban_min", 0, 64, 0), UI_VgPages_Num("ui_vg_admban_max", 0, 64, 0),
		                       en, de[0] ? " \"" : "", de, de[0] ? "\"" : ""));
		/* Keep the edited banner selected when the new list comes;
		 * a new one is the last row. */
		uiVgPages.pendingSelB = uiVgPages.selB >= 0 ? uiVgPages.selB : -3;
		return qtrue;
	}
	if (!Q_stricmp(action, "bnrdel") || !Q_stricmp(action, "bnrup") || !Q_stricmp(action, "bnrdown")
	    || !Q_stricmp(action, "bnrtest"))
	{
		int num;

		if (uiVgPages.selB < 0 || uiVgPages.selB >= uiVgPages.numB)
		{
			UI_VgAdmin_NoteText(__("Select a banner first."));
			return qtrue;
		}
		num = uiVgPages.b[uiVgPages.selB].num;
		if (!Q_stricmp(action, "bnrdel"))
		{
			UI_VgAdmin_SendLine(va("!banner del %d", num));
			uiVgPages.pendingSelB = -1;
		}
		else if (!Q_stricmp(action, "bnrup"))
		{
			UI_VgAdmin_SendLine(va("!banner move %d up", num));
			uiVgPages.pendingSelB = uiVgPages.selB > 0 ? uiVgPages.selB - 1 : 0;
		}
		else if (!Q_stricmp(action, "bnrdown"))
		{
			UI_VgAdmin_SendLine(va("!banner move %d down", num));
			uiVgPages.pendingSelB = uiVgPages.selB + 1 < uiVgPages.numB ? uiVgPages.selB + 1 : uiVgPages.selB;
		}
		else
		{
			UI_VgAdmin_SendLine(va("!banner test %d", num));
		}
		return qtrue;
	}
	if (!Q_stricmp(action, "bnrrotation"))
	{
		UI_VgAdmin_SendLine(uiVgPages.on ? "!banner off" : "!banner on");
		return qtrue;
	}
	if (!Q_stricmp(action, "bnrinterval"))
	{
		UI_VgAdmin_SendLine(va("!banner interval %d", UI_VgPages_Num("ui_vg_admban_interval", 10, 3600, 90)));
		return qtrue;
	}
	if (!Q_stricmp(action, "bnrorder"))
	{
		char v[16];

		trap_Cvar_VariableStringBuffer("ui_vg_admban_order", v, sizeof(v));
		UI_VgAdmin_SendLine(!Q_stricmp(v, "random") ? "!banner order random" : "!banner order seq");
		return qtrue;
	}
	if (!Q_stricmp(action, "bnrdenied"))
	{
		UI_VgAdmin_NoteText(__("Editing banners is not allowed at your admin level."));
		return qtrue;
	}
	return qfalse;
}

/* Level number of the selected level, or -1 (note printed). */
static int UI_VgPages_SelLevel(void)
{
	if (uiVgPages.selL < 0 || uiVgPages.selL >= uiVgPages.numL)
	{
		UI_VgAdmin_NoteText(__("Select a level first."));
		return -1;
	}
	return uiVgPages.l[uiVgPages.selL].level;
}

static qboolean UI_VgPages_LevelScript(const char *action)
{
	int lvl;

	if (!Q_stricmp(action, "lvlrefresh"))
	{
		uiVgPages.pendingLevel = uiVgPages.selL >= 0 ? uiVgPages.l[uiVgPages.selL].level : -1;
		UI_VgAdmin_SendLine("vgadm_levels");
		return qtrue;
	}
	if (!Q_stricmp(action, "lvldenied"))
	{
		UI_VgAdmin_NoteText(__("Editing levels needs the leveledit permission."));
		return qtrue;
	}
	if (!Q_stricmp(action, "lvltoggle"))
	{
		int p = uiVgPages.selPerm;

		if (UI_VgPages_SelLevel() < 0)
		{
			return qtrue;
		}
		if (p < 0 || p >= UI_VGPERMS)
		{
			UI_VgAdmin_NoteText(__("Select a permission first."));
			return qtrue;
		}
		/* Cosmetic mirror of the server's GRANT rule: only what you
		 * hold yourself can be switched ON. The server checks again. */
		if (!uiVgPages.edit[p] && !uiVgPages.myPerms[p])
		{
			UI_VgAdmin_NoteText(__("You cannot grant a permission your own level does not have."));
			return qtrue;
		}
		uiVgPages.edit[p] = uiVgPages.edit[p] ? 0 : 1;
		return qtrue;
	}
	if (!Q_stricmp(action, "lvlsaveperms"))
	{
		char letters[80];
		int  i;
		int  n = 0;

		lvl = UI_VgPages_SelLevel();
		if (lvl < 0)
		{
			return qtrue;
		}
		for (i = 0; i < UI_VGPERMS && n < (int)sizeof(letters) - 1; i++)
		{
			if (uiVgPages.edit[i])
			{
				letters[n++] = uiVgPerms[i].letter;
			}
		}
		letters[n] = '\0';
		UI_VgAdmin_SendLine(va("!level perms %d %s", lvl, n ? letters : "-"));
		uiVgPages.pendingLevel = lvl;
		return qtrue;
	}
	if (!Q_stricmp(action, "lvlrename") || !Q_stricmp(action, "lvlgreeting"))
	{
		char txt[256];
		int  isName = !Q_stricmp(action, "lvlrename");

		lvl = UI_VgPages_SelLevel();
		if (lvl < 0)
		{
			return qtrue;
		}
		UI_VgPages_QuotedField(isName ? "ui_vg_admlvl_name" : "ui_vg_admlvl_greeting", txt, sizeof(txt));
		if (isName && !txt[0])
		{
			UI_VgAdmin_NoteText(__("Type the new name first."));
			return qtrue;
		}
		UI_VgAdmin_SendLine(va("!level %s %d %s", isName ? "name" : "greeting", lvl, txt[0] ? txt : "-"));
		uiVgPages.pendingLevel = lvl;
		return qtrue;
	}
	if (!Q_stricmp(action, "lvladd"))
	{
		char nm[256];
		int  num = UI_VgPages_Num("ui_vg_admlvl_newnum", 0, 999999, -1);

		UI_VgPages_QuotedField("ui_vg_admlvl_newname", nm, sizeof(nm));
		if (num < 0 || !nm[0])
		{
			UI_VgAdmin_NoteText(__("Type the number and the name of the new level first."));
			return qtrue;
		}
		UI_VgAdmin_SendLine(va("!level add %d %s", num, nm));
		uiVgPages.pendingLevel = num;
		return qtrue;
	}
	if (!Q_stricmp(action, "lvldel"))
	{
		lvl = UI_VgPages_SelLevel();
		if (lvl < 0)
		{
			return qtrue;
		}
		UI_VgAdmin_SendLine(va("!level del %d", lvl));
		uiVgPages.pendingLevel = -1;
		return qtrue;
	}
	if (!Q_stricmp(action, "lvladmprev") || !Q_stricmp(action, "lvladmnext"))
	{
		int page = uiVgPages.admPage + (!Q_stricmp(action, "lvladmnext") ? 1 : -1);

		if (uiVgPages.selL < 0 || page < 1 || page > uiVgPages.admPages)
		{
			return qtrue;
		}
		UI_VgAdmin_SendLine(va("vgadm_lvladm %d %d", uiVgPages.admLevel, page));
		return qtrue;
	}
	if (!Q_stricmp(action, "lvlsetlevel"))
	{
		int num = UI_VgPages_Num("ui_vg_admlvl_target", 0, 999999, -1);

		if (uiVgPages.selAdm < 0 || uiVgPages.selAdm >= uiVgPages.numAdm)
		{
			UI_VgAdmin_NoteText(__("Select an admin in the list first."));
			return qtrue;
		}
		if (num < 0)
		{
			UI_VgAdmin_NoteText(__("Type the new level number first."));
			return qtrue;
		}
		/* By short id: works for offline admins too (!setlevel #id),
		 * and a connected one resolves to his slot on the server. */
		UI_VgAdmin_SendLine(va("!setlevel #%s %d", uiVgPages.adm[uiVgPages.selAdm].sid, num));
		/* Refresh counts and the list after the change. */
		uiVgPages.pendingLevel = uiVgPages.selL >= 0 ? uiVgPages.l[uiVgPages.selL].level : -1;
		UI_VgAdmin_SendLine("vgadm_levels");
		return qtrue;
	}
	return qfalse;
}

qboolean UI_VgPages_Script(const char *action)
{
	return UI_VgPages_BannerScript(action) || UI_VgPages_LevelScript(action);
}

void UI_VgPages_Init(void)
{
	memset(&uiVgPages, 0, sizeof(uiVgPages));
	uiVgPages.selB         = -1;
	uiVgPages.pendingSelB  = -2;
	uiVgPages.selL         = -1;
	uiVgPages.selPerm      = -1;
	uiVgPages.pendingLevel = -1;
	uiVgPages.selAdm       = -1;
	uiVgPages.interval     = 90;
	uiVgPages.writable     = 1;
}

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
 * Labels: the menu file (etmain/ui/vg_admin.menu) holds English texts;
 * the UI translates every menu text at load time through the mod's
 * catalog (cl_lang), so German needs only the .po entries.
 */

#include "ui_local.h"
#include "ui_vg_admin.h"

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
} uiVgAdm;

static void UI_VgAdmin_Send(const char *line);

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
	"passvote", "spec999", "map"
};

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
	 * (21 non-archived ui_vg_admp_* cvars, gone with the session).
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
/* Opening the menu                                                    */
/* ------------------------------------------------------------------ */

void UI_VgAdmin_OpenMenu_f(void)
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
		/* Typed "!admintest" style hint: the level comes from the
		 * server; nothing a client sets can change it. */
		Com_Printf("%s\n", __("You have no admin level on this server."));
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
	Menus_ActivateByName("vg_admin", qtrue);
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
	if (feederID == FEEDER_VG_ADMINPLAYERS)
	{
		UI_VgAdmin_BuildRows();
		return uiVgAdm.numRows;
	}
	if (feederID == FEEDER_VG_ADMINMAPS)
	{
		return uiInfo.mapCount;
	}
	return -1;   /* not ours */
}

const char *UI_VgAdmin_FeederItemText(int feederID, int index, int column)
{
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
	return NULL;   /* not ours */
}

void UI_VgAdmin_FeederSelection(int feederID, int index)
{
	if (feederID == FEEDER_VG_ADMINPLAYERS)
	{
		uiVgAdm.selRow = index;
	}
	else if (feederID == FEEDER_VG_ADMINMAPS)
	{
		uiVgAdm.selMap = index;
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
		Com_Printf("%s\n", __("Select a player first."));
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
		Com_Printf("%s\n", __("Not allowed at your admin level."));
		return;
	}
	if (!Q_stricmp(action, "refresh"))
	{
		UI_VgAdmin_Send("vgadm_list");
		return;
	}
	if (!Q_stricmp(action, "map"))
	{
		const char *m;
		int        i;

		if (uiVgAdm.selMap < 0 || uiVgAdm.selMap >= uiInfo.mapCount || !uiInfo.mapList[uiVgAdm.selMap].mapLoadName)
		{
			Com_Printf("%s\n", __("Select a map first."));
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
			Com_Printf("%s\n", __("Type the new name first."));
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

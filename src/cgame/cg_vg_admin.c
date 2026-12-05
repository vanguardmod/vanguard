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
 * cg_vg_admin.c — client side of the admin system (phase 2). See
 * cg_vg_admin.h for the overview and src/game/bg_vg_admin_proto.h for
 * the wire format.
 *
 * Trust model: nothing here grants anything. The server checks the
 * permission of every "!command" again (g_vg_admin.c), so a modified
 * client gains nothing by faking a level. What this file must get
 * right is the opposite direction: data from the server is copied into
 * the client's own console (to reach the UI module, which cannot
 * receive server commands), so every field is validated with
 * vg_AdmProto_ParseListEntry / vg_AdmProto_ValidCmdName and the
 * console text is rebuilt from the validated values only — a broken or
 * hostile server cannot inject "; quit" or a bind through it.
 *
 * Why the UI gets the data as console commands (vgadm_ui_perms,
 * vgadm_ui_list) and not as cvars: a cvar value is limited to 256
 * characters and the list of 64 players is longer; one cvar per slot
 * would leave 64 junk cvars in every config. A console command is
 * dispatched to the UI module directly (cgame does not claim it, the
 * listen-server game does not either) and leaves nothing behind.
 */

#include "cg_local.h"
#include "cg_vg_admin.h"
#include "../game/bg_vg_admin_proto.h"

/* Upper bound of admin commands the server may announce; the server
 * has ~40. More are ignored (a broken server cannot make us register
 * thousands of console commands). */
#define CG_VGADM_MAX_CMDS 64

/* Commands registered with trap_AddCommand as "!name", so they can be
 * removed again when the list changes or cgame shuts down (the engine
 * keeps console commands across cgame reloads). */
static char cg_vgadm_cmds[CG_VGADM_MAX_CMDS][VG_ADMPROTO_CMD_MAX + 1];
static int  cg_vgadm_numCmds;

/* Remove every "!command" this cgame registered. */
static void CG_VgAdmin_ClearCmds(void)
{
	int i;

	for (i = 0; i < cg_vgadm_numCmds; i++)
	{
		trap_RemoveCommand(cg_vgadm_cmds[i]);
	}
	cg_vgadm_numCmds = 0;
}

/* vgadm_perms <level> [command ...] */
static void CG_VgAdmin_Perms(void)
{
	char out[MAX_STRING_CHARS];
	int  level = Q_atoi(CG_Argv(1));
	int  argc  = trap_Argc();
	int  i;

	if (level < 0 || level > VG_ADMPROTO_LEVEL_MAX)
	{
		level = 0;
	}

	/* Tab completion: replace the registered set. A command that the
	 * engine already knows under that name (cannot happen for "!x",
	 * but stay safe) would only print a harmless warning. */
	CG_VgAdmin_ClearCmds();
	/* The UI gets the level and (since v0.11.1) the command names too,
	 * so the admin menu can grey out what this level cannot use. The
	 * line is rebuilt from validated values only: an integer and names
	 * that passed vg_AdmProto_ValidCmdName ([a-z0-9], no blank, no ';'
	 * or quote) - nothing else from the server reaches the console. */
	Com_sprintf(out, sizeof(out), "vgadm_ui_perms %d", level);
	for (i = 2; i < argc && cg_vgadm_numCmds < CG_VGADM_MAX_CMDS; i++)
	{
		const char *name = CG_Argv(i);

		if (!vg_AdmProto_ValidCmdName(name))
		{
			continue;
		}
		Com_sprintf(cg_vgadm_cmds[cg_vgadm_numCmds], sizeof(cg_vgadm_cmds[0]), "!%s", name);
		trap_AddCommand(cg_vgadm_cmds[cg_vgadm_numCmds]);
		cg_vgadm_numCmds++;
		/* 64 names of <= 23 characters fit easily in 1024; the check
		 * keeps the line whole (never a cut-off name) regardless. */
		if (strlen(out) + strlen(name) + 3 < sizeof(out))
		{
			Q_strcat(out, sizeof(out), " ");
			Q_strcat(out, sizeof(out), name);
		}
	}
	Q_strcat(out, sizeof(out), "\n");
	trap_SendConsoleCommand(out);
}

/* vgadm_list <first> [<slot>:<level>:<shortid>:<marks> ...] */
static void CG_VgAdmin_List(void)
{
	char out[MAX_STRING_CHARS];
	int  argc  = trap_Argc();
	int  first = Q_atoi(CG_Argv(1)) ? 1 : 0;
	int  i;
	int  n = 0;

	Com_sprintf(out, sizeof(out), "vgadm_ui_list %d", first);
	for (i = 2; i < argc && n < VG_ADMPROTO_PER_CHUNK; i++)
	{
		int  slot;
		int  level;
		char sid[VG_ADMPROTO_SID_LEN + 1];
		char marks[VG_ADMPROTO_MARKS_MAX];
		char entry[64];

		if (vg_AdmProto_ParseListEntry(CG_Argv(i), &slot, &level, sid, marks) != 0)
		{
			continue;   /* invalid entries are dropped, never copied */
		}
		/* Rebuilt from the validated values, not copied. */
		vg_AdmProto_FormatListEntry(slot, level, sid, marks, entry, sizeof(entry));
		Q_strcat(out, sizeof(out), " ");
		Q_strcat(out, sizeof(out), entry);
		n++;
	}
	Q_strcat(out, sizeof(out), "\n");
	trap_SendConsoleCommand(out);
}

qboolean CG_VgAdmin_ServerCommand(const char *cmd)
{
	/* Both names start with "vgadm_": one cheap test first, so the
	 * many other server commands pay only a few character compares. */
	if (Q_strncmp(cmd, "vgadm_", 6) != 0)
	{
		return qfalse;
	}
	if (!Q_stricmp(cmd, "vgadm_perms"))
	{
		CG_VgAdmin_Perms();
		return qtrue;
	}
	if (!Q_stricmp(cmd, "vgadm_list"))
	{
		CG_VgAdmin_List();
		return qtrue;
	}
	return qfalse;
}

void CG_VgAdmin_Init(void)
{
	cg_vgadm_numCmds = 0;
	/* Until the server says otherwise (ClientBegin), this client is no
	 * admin here: a menu opened on the previous server must not keep
	 * its state on this one. The server's vgadm_perms follows. */
	trap_SendConsoleCommand("vgadm_ui_perms 0\n");
	/* ... and ask for it: on a fresh connect ClientBegin sends it anyway
	 * (the extra answer is harmless), but after a vid_restart or a
	 * cl_lang change cgame starts again while the server sees no new
	 * ClientBegin, so without this request an admin lost the menu and
	 * the tab completion until he reconnected. Only the asking client's
	 * own level comes back (g_vg_admin.c, vg_Admin_ClientCommand). */
	trap_SendClientCommand("vgadm_perms");
}

void CG_VgAdmin_Shutdown(void)
{
	CG_VgAdmin_ClearCmds();
}

/* 1 if a player name may be offered as a completion (see below). */
static qboolean CG_VgAdmin_SafeCompletion(const char *s)
{
	for (; *s; s++)
	{
		if (*s == ';' || *s == '"' || *s == '\\' || *s == '\n' || *s == '\r' || (unsigned char)*s < 32)
		{
			return qfalse;
		}
	}
	return qtrue;
}

qboolean CG_VgAdmin_CompleteArgument(const char *baseCmd)
{
	int i;
	int found = 0;

	if (baseCmd[0] != '!')
	{
		return qfalse;
	}
	for (i = 0; i < cg_vgadm_numCmds; i++)
	{
		if (!Q_stricmp(cg_vgadm_cmds[i], baseCmd))
		{
			found = 1;
			break;
		}
	}
	if (!found)
	{
		return qfalse;
	}
	/* Only the first argument is a player for the targeted commands;
	 * argc counts the command itself plus the word being completed. */
	if (trap_Argc() > 2)
	{
		return qtrue;
	}
	for (i = 0; i < MAX_CLIENTS; i++)
	{
		const clientInfo_t *ci = &cgs.clientinfo[i];

		/* Clean names with a blank would need quotes; the engine's
		 * completion cannot add them, so those players are left out
		 * (their slot number always works). */
		if (!ci->infoValid || !ci->cleanname[0] || strchr(ci->cleanname, ' '))
		{
			continue;
		}
		/* A completed name lands in the admin's own console input and
		 * is executed with Enter: a player called "x;quit" must not be
		 * able to run "quit" on the admin's client. Names with a
		 * command separator, quote, backslash or control character are
		 * never offered (the slot number works for them). */
		if (!CG_VgAdmin_SafeCompletion(ci->cleanname))
		{
			continue;
		}
		trap_CommandComplete(ci->cleanname);
	}
	return qtrue;
}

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
 *
 * v0.12.0 admin panel: vgadm_out / vgadm_chat / vgadm_bans / vgadm_ban
 * carry free text (player names, reasons, the server's replies), which
 * cannot be "rebuilt" from validated pieces. They are translated
 * (vg_TrDecode), cleaned (vg_AdmProto_CleanText) and handed over
 * HEX-ENCODED, so no character of them can end the console command or
 * start another one; numbers and names are range/class-checked first
 * and a row with one bad field is dropped whole.
 */

#include "cg_local.h"
#include "cg_vg_admin.h"
#include "../game/bg_vg_admin_proto.h"
#include "../game/bg_vg_i18n.h"   /* vg_TrDecode: panel texts in the player's language */
#include "../game/bg_vg_funwar.h"     /* vgadm_war: war table / !insanity table sizes */

/* At most this many lines of one vgadm_out chunk reach the panel. A
 * reply chunk is <= ~900 bytes, so a real one has far fewer; the cap
 * only stops a broken server from flooding the console buffer. */
#define CG_VGADM_MAX_OUT_LINES 40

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

/* vgadm_fun <tyranny> <all> (v0.13.0, bg_vg_admin_proto.h). Both
 * values must be exactly 0 or 1 (vg_AdmProto_ParseInt with range
 * 0..1); anything else counts as 0, so a garbled or forged line can
 * only switch the FUN panel's buttons OFF. The UI line is rebuilt from
 * the two integers alone - nothing from the server text reaches the
 * console. */
static void CG_VgAdmin_Fun(void)
{
	int on  = 0;
	int all = 0;

	if (vg_AdmProto_ParseInt(CG_Argv(1), 0, 1, &on) != 0)
	{
		on = 0;
	}
	if (vg_AdmProto_ParseInt(CG_Argv(2), 0, 1, &all) != 0 || !on)
	{
		all = 0;   /* "all" without the switch itself makes no sense */
	}
	trap_SendConsoleCommand(va("vgadm_ui_fun %d %d\n", on, all));
}

/* vgadm_war <funmode> <mode> <bits> (v0.14.0, g_vg_fun_warcmds.c
 * vg_FunWar_SendState): state of the FUN panel's WEAPON WAR / INSANITY
 * rows. Every value is range-checked here (mode against the war table
 * of bg_vg_funwar.c, bits against the !insanity table) and handed to the
 * UI as plain integers; anything out of range counts as "off". */
static void CG_VgAdmin_War(void)
{
	int fun  = 0;
	int mode = 0;
	int bits = 0;
	int all  = (1 << vg_INS_Count()) - 1;   /* bits of known features */

	if (vg_AdmProto_ParseInt(CG_Argv(1), 0, 1, &fun) != 0)
	{
		fun = 0;
	}
	if (vg_AdmProto_ParseInt(CG_Argv(2), 0, VG_WW_COUNT - 1, &mode) != 0)
	{
		mode = 0;
	}
	if (vg_AdmProto_ParseInt(CG_Argv(3), 0, all, &bits) != 0)
	{
		bits = 0;
	}
	trap_SendConsoleCommand(va("vgadm_ui_war %d %d %d\n", fun, mode, bits));
}

/* vgadm_bot <13 integers> (v0.14.0, bg_vg_admin_proto.h): the BOTS
 * panel's state. Every field is range-checked by vg_AdmProto_ParseBot;
 * a line with one bad field is dropped whole (the panel then keeps the
 * previous state, and the button its previous look). The UI line is
 * rebuilt from the validated integers only. */
static void CG_VgAdmin_Bot(void)
{
	const char *fields[VG_ADMPROTO_BOT_FIELDS];
	char       copies[VG_ADMPROTO_BOT_FIELDS][16];
	int        vals[VG_ADMPROTO_BOT_FIELDS];
	int        i;

	if (trap_Argc() != VG_ADMPROTO_BOT_FIELDS + 1)
	{
		return;
	}
	/* CG_Argv returns one shared buffer: copy each field first. */
	for (i = 0; i < VG_ADMPROTO_BOT_FIELDS; i++)
	{
		Q_strncpyz(copies[i], CG_Argv(i + 1), sizeof(copies[i]));
		fields[i] = copies[i];
	}
	if (vg_AdmProto_ParseBot(fields, vals) != 0)
	{
		return;
	}
	trap_SendConsoleCommand(va("vgadm_ui_bot %d %d %d %d %d %d %d %d %d %d %d %d %d\n",
	                           vals[0], vals[1], vals[2], vals[3], vals[4], vals[5], vals[6],
	                           vals[7], vals[8], vals[9], vals[10], vals[11], vals[12]));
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

/* ------------------------------------------------------------------ */
/* Admin panel (v0.12.0)                                               */
/* ------------------------------------------------------------------ */

/* Translate (vg_Tr segments -> player's language), clean and hex-encode
 * one panel text for the UI. out must hold VG_ADMPROTO_HEX_MAX. */
static void CG_VgAdmin_PanelText(const char *in, char *out)
{
	static char decoded[MAX_STRING_CHARS];
	char        clean[VG_ADMPROTO_TEXT_MAX];

	if (vg_TrHasSegment(in))
	{
		vg_TrDecode(in, decoded, sizeof(decoded), CG_TranslateString);
	}
	else
	{
		Q_strncpyz(decoded, in, sizeof(decoded));
	}
	vg_AdmProto_CleanText(decoded, clean, sizeof(clean));
	vg_AdmProto_HexEncode(clean, out, VG_ADMPROTO_HEX_MAX);
}

/* vgadm_out <command> "<text>": the reply to one of this admin's own
 * commands. The chunk holds several lines; each becomes one
 * "vgadm_ui_out <command> <hex>" console command for the UI. */
static void CG_VgAdmin_Out(void)
{
	char       name[VG_ADMPROTO_CMD_MAX];
	static char text[MAX_STRING_CHARS];
	static char decoded[MAX_STRING_CHARS];
	char       hex[VG_ADMPROTO_HEX_MAX];
	char       *line;
	int        n = 0;

	Q_strncpyz(name, CG_Argv(1), sizeof(name));
	if (!vg_AdmProto_ValidCmdName(name))
	{
		Q_strncpyz(name, "-", sizeof(name));
	}
	/* Decode the whole chunk first: a segment never spans lines, but
	 * decoding once is cheaper and keeps the line split simple. */
	Q_strncpyz(text, CG_Argv(2), sizeof(text));
	if (vg_TrHasSegment(text))
	{
		vg_TrDecode(text, decoded, sizeof(decoded), CG_TranslateString);
	}
	else
	{
		Q_strncpyz(decoded, text, sizeof(decoded));
	}
	line = decoded;
	while (*line && n < CG_VGADM_MAX_OUT_LINES)
	{
		char *nl = strchr(line, '\n');
		char clean[VG_ADMPROTO_TEXT_MAX];

		if (nl)
		{
			*nl = '\0';
		}
		vg_AdmProto_CleanText(line, clean, sizeof(clean));
		vg_AdmProto_HexEncode(clean, hex, sizeof(hex));
		trap_SendConsoleCommand(va("vgadm_ui_out %s %s\n", name, hex));
		n++;
		if (!nl)
		{
			break;
		}
		line = nl + 1;
	}
}

/* vgadm_chat <kind> "<text>": an admin chat line or a report. */
static void CG_VgAdmin_Chat(void)
{
	char kind[16];
	char hex[VG_ADMPROTO_HEX_MAX];

	Q_strncpyz(kind, CG_Argv(1), sizeof(kind));
	if (!vg_AdmProto_ValidChatKind(kind))
	{
		return;
	}
	CG_VgAdmin_PanelText(CG_Argv(2), hex);
	trap_SendConsoleCommand(va("vgadm_ui_chat %s %s\n", kind, hex));
}

/* vgadm_bans <page> <pages> <total> */
static void CG_VgAdmin_Bans(void)
{
	int page, pages, total;

	if (vg_AdmProto_ParseInt(CG_Argv(1), 1, 99999, &page) != 0
	    || vg_AdmProto_ParseInt(CG_Argv(2), 1, 99999, &pages) != 0
	    || vg_AdmProto_ParseInt(CG_Argv(3), 0, 9999999, &total) != 0)
	{
		return;
	}
	trap_SendConsoleCommand(va("vgadm_ui_bans %d %d %d\n", page, pages, total));
}

/* vgadm_ban <num> <shortid> <secsleft> "<name>" "<by>" "<reason>" */
static void CG_VgAdmin_Ban(void)
{
	int  num, left;
	char sid[VG_ADMPROTO_SID_LEN + 2];
	char nm[VG_ADMPROTO_HEX_MAX];
	char by[VG_ADMPROTO_HEX_MAX];
	char reason[VG_ADMPROTO_HEX_MAX];

	Q_strncpyz(sid, CG_Argv(2), sizeof(sid));
	if (vg_AdmProto_ParseInt(CG_Argv(1), 1, VG_ADMPROTO_BANNUM_MAX, &num) != 0
	    || !vg_AdmProto_ValidSid(sid)
	    || vg_AdmProto_ParseInt(CG_Argv(3), -1, VG_ADMPROTO_SECS_MAX, &left) != 0)
	{
		return;   /* the whole row is dropped, never a partial copy */
	}
	CG_VgAdmin_PanelText(CG_Argv(4), nm);
	CG_VgAdmin_PanelText(CG_Argv(5), by);
	CG_VgAdmin_PanelText(CG_Argv(6), reason);
	/* 3 x <= 638 hex characters would pass the 1024-byte console line
	 * limit; real names (36) and reasons (<= 128) are far shorter, so
	 * the reason is the field that gets cut if the line is too long. */
	if (strlen(nm) + strlen(by) + strlen(reason) + 64 > MAX_STRING_CHARS)
	{
		int keep = MAX_STRING_CHARS - 64 - (int)strlen(nm) - (int)strlen(by);

		keep &= ~1;   /* whole bytes only */
		if (keep < 2)
		{
			Q_strncpyz(reason, "-", sizeof(reason));
		}
		else
		{
			reason[keep] = '\0';
		}
	}
	trap_SendConsoleCommand(va("vgadm_ui_ban %d %s %d %s %s %s\n", num, sid, left, nm, by, reason));
}

/* ------------------------------------------------------------------ */
/* v0.16.0: BANNERS and LEVELS pages                                   */
/* ------------------------------------------------------------------ */

/* Clean and hex-encode a raw text field (no vg_Tr decoding: banner
 * texts, level names and admin names are shown as typed). out must
 * hold VG_ADMPROTO_HEX_MAX. */
static void CG_VgAdmin_RawHex(const char *in, char *out)
{
	char clean[VG_ADMPROTO_TEXT_MAX];

	vg_AdmProto_CleanText(in, clean, sizeof(clean));
	vg_AdmProto_HexEncode(clean, out, VG_ADMPROTO_HEX_MAX);
}

/* vgadm_bnrs <on> <interval> <order> <count> <writable> */
static void CG_VgAdmin_BannerHdr(void)
{
	const char *fields[VG_ADMPROTO_BNRHDR_FIELDS];
	char       copies[VG_ADMPROTO_BNRHDR_FIELDS][16];
	int        vals[VG_ADMPROTO_BNRHDR_FIELDS];
	int        i;

	for (i = 0; i < VG_ADMPROTO_BNRHDR_FIELDS; i++)
	{
		Q_strncpyz(copies[i], CG_Argv(i + 1), sizeof(copies[i]));
		fields[i] = copies[i];
	}
	if (vg_AdmProto_ParseBannerHdr(fields, vals) != 0)
	{
		return;
	}
	trap_SendConsoleCommand(va("vgadm_ui_bnrs %d %d %d %d %d\n", vals[0], vals[1], vals[2], vals[3], vals[4]));
}

/* vgadm_bnr <8 integers> "<text>" "<text_de>" */
static void CG_VgAdmin_Banner(void)
{
	const char *fields[VG_ADMPROTO_BNR_FIELDS];
	char       copies[VG_ADMPROTO_BNR_FIELDS][16];
	int        vals[VG_ADMPROTO_BNR_FIELDS];
	char       en[VG_ADMPROTO_HEX_MAX];
	char       de[VG_ADMPROTO_HEX_MAX];
	int        i;

	for (i = 0; i < VG_ADMPROTO_BNR_FIELDS; i++)
	{
		Q_strncpyz(copies[i], CG_Argv(i + 1), sizeof(copies[i]));
		fields[i] = copies[i];
	}
	if (vg_AdmProto_ParseBanner(fields, vals) != 0)
	{
		return;   /* the whole row is dropped, never a partial copy */
	}
	/* 2 x <= 400 hex characters (200-byte texts) + 8 small numbers stay
	 * below the 1024-byte console line. */
	CG_VgAdmin_RawHex(CG_Argv(9), en);
	CG_VgAdmin_RawHex(CG_Argv(10), de);
	if (strlen(en) > 420 || strlen(de) > 420)
	{
		return;   /* longer than any valid banner: a broken server */
	}
	trap_SendConsoleCommand(va("vgadm_ui_bnr %d %d %d %d %d %d %d %d %s %s\n", vals[0], vals[1], vals[2], vals[3], vals[4],
	                           vals[5], vals[6], vals[7], en, de));
}

/* vgadm_lvls <mylevel> <canedit> <writable> <count> <myletters> */
static void CG_VgAdmin_LevelsHdr(void)
{
	int  lvl, canEdit, writable, count;
	char letters[VG_ADMPROTO_LETTERS_MAX];

	Q_strncpyz(letters, CG_Argv(5), sizeof(letters));
	if (vg_AdmProto_ParseInt(CG_Argv(1), 0, VG_ADMPROTO_LEVEL_MAX, &lvl) != 0
	    || vg_AdmProto_ParseInt(CG_Argv(2), 0, 1, &canEdit) != 0
	    || vg_AdmProto_ParseInt(CG_Argv(3), 0, 1, &writable) != 0
	    || vg_AdmProto_ParseInt(CG_Argv(4), 0, 32, &count) != 0
	    || !vg_AdmProto_ValidLetters(letters))
	{
		return;
	}
	trap_SendConsoleCommand(va("vgadm_ui_lvls %d %d %d %d %s\n", lvl, canEdit, writable, count, letters));
}

/* vgadm_lvl <level> <admins> <letters> "<name>" "<greeting>" */
static void CG_VgAdmin_Level(void)
{
	int  lvl, admins;
	char letters[VG_ADMPROTO_LETTERS_MAX];
	char nm[VG_ADMPROTO_HEX_MAX];
	char greet[VG_ADMPROTO_HEX_MAX];

	Q_strncpyz(letters, CG_Argv(3), sizeof(letters));
	if (vg_AdmProto_ParseInt(CG_Argv(1), 0, VG_ADMPROTO_LEVEL_MAX, &lvl) != 0
	    || vg_AdmProto_ParseInt(CG_Argv(2), 0, 99999, &admins) != 0
	    || !vg_AdmProto_ValidLetters(letters))
	{
		return;
	}
	CG_VgAdmin_RawHex(CG_Argv(4), nm);
	CG_VgAdmin_RawHex(CG_Argv(5), greet);
	trap_SendConsoleCommand(va("vgadm_ui_lvl %d %d %s %s %s\n", lvl, admins, letters, nm, greet));
}

/* vgadm_lvlah <level> <page> <pages> <total> */
static void CG_VgAdmin_LevelAdminsHdr(void)
{
	int lvl, page, pages, total;

	if (vg_AdmProto_ParseInt(CG_Argv(1), 0, VG_ADMPROTO_LEVEL_MAX, &lvl) != 0
	    || vg_AdmProto_ParseInt(CG_Argv(2), 1, 99999, &page) != 0
	    || vg_AdmProto_ParseInt(CG_Argv(3), 1, 99999, &pages) != 0
	    || vg_AdmProto_ParseInt(CG_Argv(4), 0, 999999, &total) != 0)
	{
		return;
	}
	trap_SendConsoleCommand(va("vgadm_ui_lvlah %d %d %d %d\n", lvl, page, pages, total));
}

/* vgadm_lvla <level> <shortid> <slot> "<name>" */
static void CG_VgAdmin_LevelAdmin(void)
{
	int  lvl, slot;
	char sid[VG_ADMPROTO_SID_LEN + 2];
	char nm[VG_ADMPROTO_HEX_MAX];

	Q_strncpyz(sid, CG_Argv(2), sizeof(sid));
	if (vg_AdmProto_ParseInt(CG_Argv(1), 0, VG_ADMPROTO_LEVEL_MAX, &lvl) != 0
	    || !vg_AdmProto_ValidSid(sid)
	    || vg_AdmProto_ParseInt(CG_Argv(3), -1, VG_ADMPROTO_MAX_SLOTS - 1, &slot) != 0)
	{
		return;
	}
	CG_VgAdmin_RawHex(CG_Argv(4), nm);
	trap_SendConsoleCommand(va("vgadm_ui_lvla %d %s %d %s\n", lvl, sid, slot, nm));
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
	if (!Q_stricmp(cmd, "vgadm_fun"))
	{
		CG_VgAdmin_Fun();
		return qtrue;
	}
	if (!Q_stricmp(cmd, "vgadm_war"))
	{
		CG_VgAdmin_War();
		return qtrue;
	}
	if (!Q_stricmp(cmd, "vgadm_bot"))
	{
		CG_VgAdmin_Bot();
		return qtrue;
	}
	if (!Q_stricmp(cmd, "vgadm_list"))
	{
		CG_VgAdmin_List();
		return qtrue;
	}
	if (!Q_stricmp(cmd, "vgadm_out"))
	{
		CG_VgAdmin_Out();
		return qtrue;
	}
	if (!Q_stricmp(cmd, "vgadm_chat"))
	{
		CG_VgAdmin_Chat();
		return qtrue;
	}
	if (!Q_stricmp(cmd, "vgadm_bans"))
	{
		CG_VgAdmin_Bans();
		return qtrue;
	}
	if (!Q_stricmp(cmd, "vgadm_ban"))
	{
		CG_VgAdmin_Ban();
		return qtrue;
	}
	/* v0.16.0 BANNERS / LEVELS pages */
	if (!Q_stricmp(cmd, "vgadm_bnrs"))
	{
		CG_VgAdmin_BannerHdr();
		return qtrue;
	}
	if (!Q_stricmp(cmd, "vgadm_bnr"))
	{
		CG_VgAdmin_Banner();
		return qtrue;
	}
	if (!Q_stricmp(cmd, "vgadm_lvls"))
	{
		CG_VgAdmin_LevelsHdr();
		return qtrue;
	}
	if (!Q_stricmp(cmd, "vgadm_lvl"))
	{
		CG_VgAdmin_Level();
		return qtrue;
	}
	if (!Q_stricmp(cmd, "vgadm_lvlah"))
	{
		CG_VgAdmin_LevelAdminsHdr();
		return qtrue;
	}
	if (!Q_stricmp(cmd, "vgadm_lvla"))
	{
		CG_VgAdmin_LevelAdmin();
		return qtrue;
	}
	return qfalse;
}

void CG_VgAdmin_Init(void)
{
	cg_vgadm_numCmds = 0;
	/* v0.12.0: tell the server (through the userinfo, see
	 * vg_Admin_PanelClient) that this client understands the admin
	 * panel messages. USERINFO cvars set by cgame are sent with the
	 * next userinfo update; the engine does that by itself when the
	 * value changes. Not archived and not meant to be touched:
	 * setting it to 0 only makes the server stop sending the extra
	 * panel copies (console and chat output are unaffected). */
	trap_Cvar_Register(NULL, "cg_vgadmpanel", "1", CVAR_USERINFO | CVAR_ROM);
	/* Until the server says otherwise (ClientBegin), this client is no
	 * admin here: a menu opened on the previous server must not keep
	 * its state on this one. The server's vgadm_perms follows. */
	trap_SendConsoleCommand("vgadm_ui_perms 0\n");
	/* Same for the fun flags (v0.13.0): off until this server says so. */
	trap_SendConsoleCommand("vgadm_ui_fun 0 0\n");
	/* ... and the war / insanity state (v0.14.0). */
	trap_SendConsoleCommand("vgadm_ui_war 0 0 0\n");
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

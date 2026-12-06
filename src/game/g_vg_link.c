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
 * g_vg_link.c — the client command `/vg_link CODE`: link the player's
 * game identity to a vanguardmod.com account.
 *
 * How it works
 * ------------
 * 1. The player opens the account page on vanguardmod.com, which shows
 *    a short code (8 Crockford base32 characters, e.g. ABCD-1234).
 * 2. In game the player types `/vg_link ABCD-1234` on a server that the
 *    website lists as VERIFIED.
 * 3. This file normalises the code and publishes "<c>.<g>" in the
 *    serverinfo key `vg_link`: c = a hash of the code, g = the player's
 *    guid_sha256 (exact contract in g_vg_link_core.h).
 * 4. The website polls every verified server with a UDP getstatus once
 *    a minute, finds the entry, matches c against the codes it handed
 *    out and links g to that account.
 *
 * Why serverinfo and not an HTTP call from the mod (owner decision):
 * the mod stays free of network code and secrets; the website already
 * polls servers, and it only trusts servers it has verified, so a fake
 * server cannot inject links. Only hashes are published (rationale in
 * g_vg_link_core.h): other players see neither the code nor the GUID.
 *
 * Life cycle of an entry: 120 s (VG_LINK_LIFETIME_MS), long enough for
 * one poll cycle (up to ~60 s) plus slack. It deliberately survives the
 * player's disconnect — the poller may not have run yet and the player
 * may quit right after typing the command — and a map change
 * (vg_Link_Init re-adopts the published value). At most 3 entries
 * (oldest dropped first; the contract allows 4, but 4 would exceed the
 * 255-character cvar value limit, see g_vg_link_core.h), one per
 * player.
 *
 * What is logged: only "vg_link: client N requested a link (c=...)".
 * The plaintext code is never logged or echoed (anyone holding the code
 * could try to link their own GUID to that account until it expires).
 */

#include "g_local.h"
#include "g_vanguard.h"
#include "g_vg_link_core.h"
/* vg_Tr: player texts are sent as translatable segments, so the
 * client shows them in its cl_lang (docs/I18N.md). */
#include "bg_vg_i18n.h"

/* Minimum time between two /vg_link of the same client slot: one poll
 * cycle cannot use more anyway, and it keeps serverinfo (sent to every
 * browser and client) from churning. */
#define VG_LINK_COOLDOWN_MS  10000

/* Bytes kept free in serverinfo beyond what vg_link needs. The space
 * check below reads the serverinfo of the last frame; other keys may
 * grow before the engine rebuilds it (a longer mapname, g_needpass
 * appearing, ...). If the engine's Info_SetValueForKey ran out of room
 * it would silently drop whichever key comes last — possibly a stock
 * one the server browsers rely on — so leave some slack. */
#define VG_LINK_INFO_MARGIN  32

/* Pending requests, oldest first. Rebuilt from the cvar on map load. */
static vg_link_table_t vg_link_table;

/* level.time from which each slot may use /vg_link again. Not kept
 * across maps: a map change takes longer than the cooldown anyway. */
static int vg_link_nextAllowed[MAX_CLIENTS];

/* qtrue once the VG_Player roster of this map's intermission was
 * written (vg_link_logRoster); reset per map by vg_Link_Init and
 * whenever the intermission is over (a map_restart from the
 * intermission keeps the module loaded). */
static qboolean vg_link_rosterLogged;

/* Write the table into the serverinfo cvar. trap_Cvar_Set may write a
 * CVAR_ROM cvar from the module; console and rcon may not, so nobody
 * but this file can inject entries. */
static void vg_link_publish(void)
{
	char value[VG_LINK_VALUE_MAX];

	if (vg_Link_TableFormat(&vg_link_table, value, sizeof(value)) < 0)
	{
		value[0] = '\0';   /* cannot happen: the buffer fits all entries */
	}
	trap_Cvar_Set("vg_link", value);
}

/* Would serverinfo still fit MAX_INFO_STRING with vg_link = value?
 * Mirrors the engine's own test in Info_SetValueForKey
 * (strlen("\\key\\value") + strlen(rest) >= MAX_INFO_STRING fails). */
static qboolean vg_link_fits(const char *value)
{
	char info[MAX_INFO_STRING];
	int  need;

	if (!value[0])
	{
		return qtrue;   /* an empty value is not put into serverinfo */
	}
	trap_GetServerinfo(info, sizeof(info));
	/* Our own current entry is replaced, so do not count it twice. */
	Info_RemoveKey(info, "vg_link");
	need = (int)strlen(info) + 2 + (int)strlen("vg_link") + (int)strlen(value);
	return (need + VG_LINK_INFO_MARGIN < MAX_INFO_STRING) ? qtrue : qfalse;
}

void vg_Link_Init(int levelTime)
{
	char value[VG_LINK_VALUE_MAX];

	/* Registered here (not in gameCvarTable) with a NULL vmCvar_t, like
	 * WolfGuard's wg_agent: nothing in qagame needs to read it every
	 * frame, the module keeps its own table. A full value is 245
	 * characters, inside MAX_CVAR_VALUE_STRING (256), so a vmCvar_t
	 * elsewhere (Lua, admin tools) would still work. CVAR_ROM: only this module
	 * writes it (see vg_link_publish). An existing value from the last
	 * map is kept by the engine on re-registration. */
	trap_Cvar_Register(NULL, "vg_link", "", CVAR_SERVERINFO | CVAR_ROM);

	memset(vg_link_nextAllowed, 0, sizeof(vg_link_nextAllowed));
	vg_Link_TableClear(&vg_link_table);
	vg_link_rosterLogged = qfalse;

	if (vg_link_enable.integer)
	{
		/* Re-adopt what the previous map published. The age is not
		 * known after the reload, so each entry gets a fresh 120 s — at
		 * worst a request stays up to 120 s longer, which is harmless
		 * (the website still needs the matching open code). */
		trap_Cvar_VariableStringBuffer("vg_link", value, sizeof(value));
		vg_Link_TableParse(&vg_link_table, value, levelTime, VG_LINK_LIFETIME_MS);
	}
	/* Always republish: drops malformed leftovers, and clears the key
	 * when the feature was switched off between maps. */
	vg_link_publish();
}

void vg_Link_LogPlayer(gentity_t *ent)
{
	char        guid[VG_LINK_G_LEN + 1];
	char        line[VG_LINK_PLAYERLINE_MAX];
	const char *team;
	gclient_t  *cl;

	if (!ent || !ent->client || ent->client->pers.connected != CON_CONNECTED)
	{
		return;
	}
	cl = ent->client;
	/* Contract in g_vg_link_core.h: only the guid_sha256 (or bot / -),
	 * computed exactly like the dog-tag stats block and /vg_link, so a
	 * stats shipper can map this client slot onto players.guid. Never
	 * the raw cl_guid, never the IP. */
	vg_Link_PlayerGuidField((ent->r.svFlags & SVF_BOT) ? 1 : 0, cl->pers.cl_guid, guid);
	team = cl->sess.sessionTeam == TEAM_AXIS ? "axis"
	       : cl->sess.sessionTeam == TEAM_ALLIES ? "allies" : "spectator";
	if (vg_Link_FormatPlayerLine(line, sizeof(line), (int)(ent - g_entities), guid, team) > 0)
	{
		G_LogPrintf("VG_Player: %s\n", line);
	}
}

/* One VG_Player line per connected client at the start of the
 * intermission: the final teams of the map in one place, and the GUID
 * hashes of everyone even when a stats shipper started mid-map and
 * missed their ClientBegin lines. */
static void vg_link_logRoster(void)
{
	int i;

	char cs[MAX_STRING_CHARS];

	for (i = 0; i < level.maxclients; i++)
	{
		vg_Link_LogPlayer(&g_entities[i]);
	}
	/* Match result for stats shippers (contract in g_vg_link_core.h):
	 * the same configstring the debriefing reads. */
	trap_GetConfigstring(CS_MULTI_MAPWINNER, cs, sizeof(cs));
	G_LogPrintf("VG_Match: winner=%s\n", vg_Link_WinnerName(Q_atoi(Info_ValueForKey(cs, "w"))));
}

void vg_Link_Frame(int levelTime)
{
	/* Intermission roster (see vg_link_logRoster), independent of
	 * vg_link_enable: it is a stats contract, not part of linking. */
	if (!level.intermissiontime)
	{
		vg_link_rosterLogged = qfalse;
	}
	else if (!vg_link_rosterLogged)
	{
		vg_link_rosterLogged = qtrue;
		vg_link_logRoster();
	}

	/* Fast path for the common case: nothing pending. */
	if (vg_link_table.n == 0)
	{
		return;
	}
	/* Switched off by the admin: withdraw all pending requests at once
	 * so the website does not act on them any more. */
	if (!vg_link_enable.integer)
	{
		vg_Link_TableClear(&vg_link_table);
		vg_link_publish();
		return;
	}
	if (vg_Link_TableExpire(&vg_link_table, levelTime) > 0)
	{
		vg_link_publish();
	}
}

void vg_Link_Cmd(gentity_t *ent, unsigned int dwCommand, int value)
{
	gclient_t       *client = ent->client;
	int             clientNum = (int)(ent - g_entities);
	char            norm[VG_LINK_CODE_LEN + 1];
	char            c[VG_LINK_C_LEN + 1];
	char            g[VG_LINK_G_LEN + 1];
	char            out[VG_LINK_VALUE_MAX];
	vg_link_table_t next;

	(void)dwCommand;
	(void)value;

	if (!client || clientNum < 0 || clientNum >= MAX_CLIENTS)
	{
		return;
	}

	/* i18n: every reply of this command is a vg_Tr sentence, so the
	 * player reads it in the language of the game client. */
	if (!vg_link_enable.integer)
	{
		CP(va("print \"%s\n\"", vg_Tr("Account linking is disabled on this server.")));
		return;
	}

	/* No GUID, no identity to link: bots (who never send commands, but
	 * a script could fake one through the bot interface), and clients
	 * with an empty or placeholder cl_guid ("unknown", "NO_GUID" of old
	 * 2.60b clients; possible when g_guidCheck is off), which are not
	 * unique per player. */
	if ((ent->r.svFlags & SVF_BOT) || !vg_Link_GuidValid(client->pers.cl_guid))
	{
		CP(va("print \"%s\n\"", vg_Tr("Your game client has no valid cl_guid (etkey), so it cannot be linked to an account. Use the ET: Legacy client.")));
		return;
	}

	if (trap_Argc() < 2)
	{
		CP(va("print \"%s\n\"", vg_Tr("Usage: /vg_link CODE  (the 8-character code shown on your account page on vanguardmod.com)")));
		return;
	}

	if (level.time < vg_link_nextAllowed[clientNum])
	{
		int wait = (vg_link_nextAllowed[clientNum] - level.time + 999) / 1000;

		/* Two sentences instead of "second%s": German (and most
		 * languages) cannot form the plural by appending one letter. */
		if (wait == 1)
		{
			CP(va("print \"%s\n\"", vg_Tr("Please wait 1 second before using /vg_link again.")));
		}
		else
		{
			CP(va("print \"%s\n\"", vg_Tr("Please wait %d seconds before using /vg_link again.", wait)));
		}
		return;
	}
	/* Counted for every attempt from here on, valid or not: the cooldown
	 * is about serverinfo churn and log volume, not only success. */
	vg_link_nextAllowed[clientNum] = level.time + VG_LINK_COOLDOWN_MS;

	/* All arguments joined, so "ABCD 1234" typed with a blank (which
	 * the engine splits into two arguments) works as well. */
	if (vg_Link_NormalizeCode(ConcatArgs(1), norm) != 0)
	{
		CP(va("print \"%s\n\"", vg_Tr("That is not a valid link code. Copy the 8-character code from your account page on vanguardmod.com, for example: /vg_link ABCD-1234")));
		return;
	}

	vg_Link_CodeHash(norm, c);
	/* g comes from WG_GuidSha256Hex, the function WolfGuard uses for
	 * guid_sha256 (wolfguard/wg_sha256.c); cannot fail here, the GUID
	 * was validated above. */
	if (vg_Link_GuidHash(client->pers.cl_guid, g) != 0)
	{
		return;
	}

	/* Build the new table on a copy first, so a refusal (no room in
	 * serverinfo) leaves the published state untouched. */
	next = vg_link_table;
	vg_Link_TableAdd(&next, c, g, level.time, VG_LINK_LIFETIME_MS);
	if (vg_Link_TableFormat(&next, out, sizeof(out)) < 0 || !vg_link_fits(out))
	{
		CP(va("print \"%s\n\"", vg_Tr("This server cannot take a link request right now (server info is full). Please try again later or on another server.")));
		G_LogPrintf("vg_link: client %d refused, serverinfo full\n", clientNum);
		return;
	}

	vg_link_table = next;
	trap_Cvar_Set("vg_link", out);

	/* Only the code hash, never the code: see the file header. */
	G_LogPrintf("vg_link: client %d requested a link (c=%s)\n", clientNum, c);
	CP(va("print \"%s\n\"", vg_Tr("Link request sent. Reload your account page on vanguardmod.com in about a minute.")));
}

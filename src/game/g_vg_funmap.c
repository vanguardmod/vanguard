/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 *
 * VanguardMod is built on ETLegacy (https://www.etlegacy.com),
 * which is licensed under GPL-3.0-or-later.
 *
 * VanguardMod is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * VanguardMod is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with VanguardMod. If not, see <https://www.gnu.org/licenses/>.
 */

/*
 * g_vg_funmap.c — fun-mode map settings, the game glue ("for mappers").
 *
 * A map can suggest fun settings (a weapon-war map that is always
 * "sniper", a moon map with vg_fun_gravity 200, ...):
 *
 *   1. worldspawn keys in the .bsp entity lump, e.g.
 *          "vg_fun_weaponwar" "sniper"
 *          "vg_fun_gravity"   "400"
 *      collected in SP_worldspawn (vg_FunMap_CollectWorldspawn);
 *   2. a sidecar text file maps/<mapname>.vgfun inside the map's pk3
 *      for maps that cannot be recompiled (same keys, "key value" per
 *      line), read in vg_Fun_Init (vg_FunMap_Finish). It wins over the
 *      worldspawn for the same key.
 *
 * Which keys and values are allowed is decided by the SDK-free core
 * (g_vg_funmap_core.c, unit-tested): only vg_fun_* gameplay
 * sub-settings, never vg_fun, never vg_fun_mapsettings, never a non-fun
 * cvar.
 *
 * How they apply — overrides, not cvar writes
 * -------------------------------------------
 * Every read of a fun setting already goes through one of three doors:
 * the vg_Fun_Get* helpers (qagame), vg_Fun_EffectiveString (the
 * CS_VG_FUN publisher that feeds cgame prediction) and bg_pmove.c's
 * server branch (which calls vg_Fun_EffectiveString too). All three ask
 * vg_FunMap_Lookup first. So a map setting is a temporary override that
 * exists only in this module's table:
 *   - the operator's (archived) cvars are never written, nothing ends
 *     up in etconfig_server.cfg;
 *   - "restore on map change" is automatic: the table is rebuilt from
 *     scratch for every map (and every map_restart);
 *   - cup mode cannot be touched: Lookup answers only while vg_fun is 1
 *     (and the vg_Fun_Get* helpers return the cup default before they
 *     even ask);
 *   - the operator can switch all map settings off at any time with
 *     vg_fun_mapsettings 0 (takes effect on the next frame), and an
 *     explicit change of one cvar during the map beats the map setting
 *     for that cvar (see vg_FunMap_Lookup).
 *
 * Why no mapscript action (e.g. `vg_fun weaponwar sniper` in the
 * .script): ETLegacy's script parser aborts the map load with
 * "unknown action" for any action it does not know, so a map whose
 * script used it would no longer load on stock ETLegacy or any other
 * mod. Worldspawn keys and a sidecar file are silently ignored
 * everywhere else, which is what a map author shipping to every server
 * needs. Documented in docs/VG_FUN_MODE.md "For mappers".
 */

#include "g_local.h"
#include "g_vanguard.h"
#include "g_vg_funmap_core.h"
#include "bg_vg_i18n.h"   /* vg_Tr: the map-settings list is a player text (docs/I18N.md) */

/* The settings of the current map, rebuilt on every G_InitGame. */
static vg_funmap_table_t s_map;

/* Per entry (same index as s_map.entry): the operator's cvar value at
 * map start, and whether the operator overrode the map setting. */
static char     s_baseline[VG_FUNMAP_MAX_ENTRIES][VG_FUNMAP_VALUE_MAX * 2];
static qboolean s_dropped[VG_FUNMAP_MAX_ENTRIES];

/* qtrue once vg_FunMap_Finish took the baselines. Until then Lookup
 * answers "no override": a read during vg_Fun_Init before the baselines
 * exist would otherwise compare against "" and wrongly treat the entry
 * as changed by the operator (and drop it for the whole map). */
static qboolean s_committed;

/* What came from where, for the log line. */
static qboolean s_fromWorldspawn;
static qboolean s_fromSidecar;
static char     s_sidecarPath[MAX_QPATH];

/**
 * @brief Log a rejected worldspawn key or sidecar line. ctx is the
 *        source label ("worldspawn" or the sidecar path). Rejects go to
 *        the console and the game log so a map author testing his map
 *        sees at once why a key did nothing.
 */
static void vg_FunMap_Reject(void *ctx, int line, const char *key, int result)
{
	if (line > 0)
	{
		G_LogPrintf("VG_FunMap: %s line %d: \"%s\" ignored: %s\n",
		            (const char *)ctx, line, key, vg_FunMapCore_ResultName(result));
	}
	else
	{
		G_LogPrintf("VG_FunMap: %s key \"%s\" ignored: %s\n",
		            (const char *)ctx, key, vg_FunMapCore_ResultName(result));
	}
}

void vg_FunMap_CollectWorldspawn(void)
{
	int i;

	/* SP_worldspawn is the first entity of every map (it G_Errors
	 * otherwise), so this is the start of a new map's settings. */
	vg_FunMapCore_Clear(&s_map);
	memset(s_baseline, 0, sizeof(s_baseline));
	memset(s_dropped, 0, sizeof(s_dropped));
	s_fromWorldspawn = qfalse;
	s_fromSidecar    = qfalse;
	s_sidecarPath[0] = '\0';
	s_committed      = qfalse;

	for (i = 0; i < level.numSpawnVars; i++)
	{
		const char *key   = level.spawnVars[i][0];
		const char *value = level.spawnVars[i][1];
		int         result;

		/* Only keys that look like ours are considered at all; every
		 * other worldspawn key (music, gravity, _color, ...) belongs to
		 * the stock code and is none of our business. "vg_fun" alone
		 * falls into this net on purpose, so that a map trying to set
		 * the master switch gets a visible "ignored" line. */
		if (Q_stricmpn(key, "vg_fun", 6) != 0)
		{
			continue;
		}
		result = vg_FunMapCore_Set(&s_map, key, value, VG_FUNMAP_SRC_WORLDSPAWN);
		if (result == VG_FUNMAP_OK || result == VG_FUNMAP_REPLACED)
		{
			s_fromWorldspawn = qtrue;
		}
		else
		{
			vg_FunMap_Reject("worldspawn", 0, key, result);
		}
	}
}

/**
 * @brief Read maps/<mapname>.vgfun into the table, if the map has one.
 *        Files above VG_FUNMAP_FILE_MAX are refused whole: a sidecar is
 *        a handful of lines, anything larger is not one.
 */
static void vg_FunMap_ReadSidecar(void)
{
	fileHandle_t f;
	int          len;
	char         text[VG_FUNMAP_FILE_MAX + 1];

	Com_sprintf(s_sidecarPath, sizeof(s_sidecarPath), "maps/%s.vgfun", level.rawmapname);
	len = trap_FS_FOpenFile(s_sidecarPath, &f, FS_READ);
	if (len < 0 || !f)
	{
		s_sidecarPath[0] = '\0';   /* no sidecar: the normal case */
		return;
	}
	if (len > VG_FUNMAP_FILE_MAX)
	{
		trap_FS_FCloseFile(f);
		G_LogPrintf("VG_FunMap: %s ignored: %d bytes, the limit is %d\n",
		            s_sidecarPath, len, VG_FUNMAP_FILE_MAX);
		s_sidecarPath[0] = '\0';
		return;
	}
	trap_FS_Read(text, len, f);
	trap_FS_FCloseFile(f);
	text[len] = '\0';

	if (vg_FunMapCore_ParseText(&s_map, text, VG_FUNMAP_SRC_SIDECAR, vg_FunMap_Reject, s_sidecarPath) > 0)
	{
		s_fromSidecar = qtrue;
	}
}

/**
 * @brief The vg_fun_* cvars are registered by vg_Fun_Init with their
 *        defaults; a whitelist key without a registration is a typo in
 *        g_vg_funmap_core.c (or a feature that was removed). Warn once
 *        per map start, so it shows up in the first test run.
 */
static void vg_FunMap_CheckWhitelist(void)
{
	int i;

	for (i = 0; i < vg_FunMapCore_WhitelistCount(); i++)
	{
		const char *name = vg_FunMapCore_WhitelistName(i);

		if (!vg_Fun_IsRegistered(name))
		{
			G_Printf("VG_FunMap: warning: whitelisted key %s is not a registered fun cvar\n", name);
		}
	}
}

void vg_FunMap_Finish(void)
{
	char list[MAX_STRING_CHARS];
	char from[MAX_QPATH + 32];
	int  i;

	vg_FunMap_CheckWhitelist();
	vg_FunMap_ReadSidecar();

	if (s_map.count == 0)
	{
		return;   /* the map suggests nothing: no log line at all */
	}

	/* Baseline = the operator's value now, after vg_Fun_Init registered
	 * every cvar. vg_FunMap_Lookup compares against it to notice an
	 * explicit operator change during the map. */
	list[0] = '\0';
	for (i = 0; i < s_map.count; i++)
	{
		trap_Cvar_VariableStringBuffer(s_map.entry[i].key, s_baseline[i], sizeof(s_baseline[i]));
		s_dropped[i] = qfalse;
		s_committed  = qtrue;
		if (list[0])
		{
			Q_strcat(list, sizeof(list), " ");
		}
		Q_strcat(list, sizeof(list), va("%s=%s", s_map.entry[i].key, s_map.entry[i].value));
	}

	from[0] = '\0';
	if (s_fromWorldspawn)
	{
		Q_strcat(from, sizeof(from), "worldspawn");
	}
	if (s_fromSidecar)
	{
		if (from[0])
		{
			Q_strcat(from, sizeof(from), " + ");
		}
		Q_strcat(from, sizeof(from), s_sidecarPath);
	}

	/* One clear line, in console and game log, saying what the map asks
	 * for and whether it is applied - the first thing an operator looks
	 * for when a map plays differently than expected. */
	if (!vg_fun.integer)
	{
		G_LogPrintf("VG_FunMap: map %s suggests %s (from %s) - ignored: cup mode (vg_fun 0)\n",
		            level.rawmapname, list, from);
	}
	else if (!vg_fun_mapsettings.integer)
	{
		G_LogPrintf("VG_FunMap: map %s suggests %s (from %s) - ignored: vg_fun_mapsettings 0\n",
		            level.rawmapname, list, from);
	}
	else
	{
		G_LogPrintf("VG_FunMap: map %s settings applied for this map: %s (from %s)\n",
		            level.rawmapname, list, from);
	}
}

qboolean vg_FunMap_Lookup(const char *cvar_name, char *buf, int bufsize)
{
	char now[VG_FUNMAP_VALUE_MAX * 2];
	int  i;

	/* Fast exits first: this runs for every fun cvar read. */
	if (!s_committed || s_map.count == 0 || !vg_fun.integer || !vg_fun_mapsettings.integer)
	{
		return qfalse;
	}

	for (i = 0; i < s_map.count; i++)
	{
		if (Q_stricmp(s_map.entry[i].key, cvar_name) != 0)
		{
			continue;
		}
		if (s_dropped[i])
		{
			return qfalse;
		}
		/* The operator explicitly changed this cvar during the map
		 * (rcon / console): his intent is newer than the map's, so the
		 * map setting is dropped for the rest of this map. Without this
		 * an operator typing `vg_fun_weaponwar panzer` on a sniper map
		 * would see nothing happen and not know why. */
		trap_Cvar_VariableStringBuffer(s_map.entry[i].key, now, sizeof(now));
		if (strcmp(now, s_baseline[i]) != 0)
		{
			s_dropped[i] = qtrue;
			G_LogPrintf("VG_FunMap: %s changed by the operator (\"%s\"), map setting \"%s\" no longer applies on this map\n",
			            s_map.entry[i].key, now, s_map.entry[i].value);
			return qfalse;
		}
		Q_strncpyz(buf, s_map.entry[i].value, bufsize);
		return qtrue;
	}
	return qfalse;
}

void vg_FunMap_Describe(char *buf, int bufsize)
{
	int i;

	buf[0] = '\0';
	for (i = 0; i < s_map.count; i++)
	{
		const vg_funmap_entry_t *e = &s_map.entry[i];
		char                     value[VG_FUNMAP_VALUE_MAX];
		char                     text[96];

		/* Only what really applies right now (also skips everything in
		 * cup mode, with vg_fun_mapsettings 0 and dropped entries). */
		if (!vg_FunMap_Lookup(e->key, value, sizeof(value)))
		{
			continue;
		}
		/* Readable names for the two settings mappers use most, the
		 * rest as "<name without vg_fun_, '_' as blanks> <value>".
		 * i18n: the two readable ones are vg_Tr segments (the war name
		 * as a nested vg_TrStr: "panzer"/"sniper"/... are already in the
		 * catalogue via VG_N_ in g_vg_funmods.c; any other value simply
		 * stays English). The generic form is a technical cvar name and
		 * stays plain English on purpose (docs/I18N.md "Limits"). The
		 * server console renders segments with vg_TrEnglish. */
		if (!Q_stricmp(e->key, "vg_fun_weaponwar"))
		{
			Q_strncpyz(text, vg_Tr("weapon war %s", vg_TrStr(value)), sizeof(text));
		}
		else if (!Q_stricmp(e->key, "vg_fun_gravity"))
		{
			Q_strncpyz(text, vg_Tr("gravity %s", value), sizeof(text));
		}
		else
		{
			char *c;

			Com_sprintf(text, sizeof(text), "%s %s", e->key + 7, value);
			for (c = text; *c && *c != ' '; c++)
			{
				if (*c == '_')
				{
					*c = ' ';
				}
			}
		}
		if (buf[0])
		{
			Q_strcat(buf, bufsize, ", ");
		}
		Q_strcat(buf, bufsize, text);
	}
}

qboolean vg_FunMap_IgnoredByOperator(void)
{
	return (s_map.count > 0 && vg_fun.integer && !vg_fun_mapsettings.integer) ? qtrue : qfalse;
}

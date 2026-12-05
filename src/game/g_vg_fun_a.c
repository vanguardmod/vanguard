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
 * g_vg_fun_a.c — glue of fun-mode feature group A ("items & classes"):
 * cvar registration, the per-frame cache and the entries of the
 * /vg_funinfo list. The features themselves live in their own files
 * (see g_vg_fun_a.h for the list).
 *
 * Why one glue file per group: several feature groups were developed
 * in parallel. Each group touches the shared files (g_vanguard.c,
 * g_main.c, g_vg_funmods.c) with exactly one call line each —
 * vg_FunA_RegisterCvars, vg_FunA_Refresh, vg_FunA_AddInfo — so merges
 * stay trivial and the group's cvars are all in one place here.
 *
 * Defaults: every toggle defaults to off, every number to the value the
 * feature was designed around. With vg_fun 0 (cup) the vg_Fun_Get*
 * helpers return the cup default given in vg_FunA_Refresh (always
 * "off" / stock) whatever the cvars contain, so nothing here can leak
 * into a cup match.
 */

#include "g_local.h"
#include "g_vanguard.h"
#include "bg_vg_i18n.h"
#include "g_vg_fun_a.h"

static vg_funa_t s_funa;

const vg_funa_t *vg_FunA(void)
{
	return &s_funa;
}

void QDECL vg_FunA_Diag(const char *fmt, ...)
{
	va_list ap;
	char    text[1024];

	if (!g_developer.integer)
	{
		return;
	}
	va_start(ap, fmt);
	Q_vsnprintf(text, sizeof(text), fmt, ap);
	va_end(ap);
	G_Printf("VG_FunA: %s\n", text);
}

/*
 * Registration. Called from vg_Fun_Init (g_vanguard.c) before
 * vg_FunMap_Finish, so the map settings of these keys work (the map
 * layer refuses keys that are not registered) and vg_status lists
 * them. vg_Fun_RegisterCvar is idempotent across map restarts.
 *
 * The range of every number is documented where it is clamped
 * (vg_FunA_Refresh) and in docs/VG_FUN_MODE.md.
 */
void vg_FunA_RegisterCvars(void)
{
	/* #1 drop / give items: /vg_drop [weapon|nade|clip]. _drop is a
	 * bitmask (1 weapon, 2 grenade, 4 clip); the rest tune limits so
	 * the feature cannot flood the map with items. */
	vg_Fun_RegisterCvar("vg_fun_drop",              "0",     CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_drop_weapons",      "1",     CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_drop_cooldown",     "1500",  CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_drop_teamonly",     "10",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_drop_lifetime",     "30",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_drop_nades",        "1",     CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_drop_clips",        "1",     CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_drop_max",          "32",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_drop_perplayer",    "4",     CVAR_ARCHIVE);

	/* #18 any class picks up any weapon. _classes: who may (0 = all);
	 * _weapons: which weapon groups (1 light, 2 rifle-grenade rifles,
	 * 4 scoped, 8 heavy). The stock heavy-weapon caps stay in force. */
	vg_Fun_RegisterCvar("vg_fun_pickany",           "0",     CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_pickany_classes",   "0",     CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_pickany_weapons",   "15",    CVAR_ARCHIVE);

	/* #17 pack throwing: speed multiplier (1.0 = stock = off), maximum
	 * pitch (30 = stock), extra lift, which packs (1 health, 2 ammo). */
	vg_Fun_RegisterCvar("vg_fun_packthrow",         "1.0",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_packthrow_pitch",   "30",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_packthrow_up",      "0",     CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_packthrow_packs",   "3",     CVAR_ARCHIVE);

	/* #11 adrenaline sharing: bitmask of the ways (1 fire at a
	 * teammate, 2 /vg_adrenother, 4 +activate), reach, duration for the
	 * teammate, medic also gets a dose, first-aid XP per share. */
	vg_Fun_RegisterCvar("vg_fun_adrenshare",          "0",     CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_adrenshare_range",    "96",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_adrenshare_duration", "10000", CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_adrenshare_self",     "0",     CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_adrenshare_xp",       "1",     CVAR_ARCHIVE);

	/* #12 take over the class of a dead teammate (+activate on his
	 * body): hold time, which classes, ammo of the new loadout (0 empty,
	 * 1 one clip, 2 full), keep the class after respawn, keep the charge
	 * bar, respect the team_max<class> limits. */
	vg_Fun_RegisterCvar("vg_fun_classsteal",          "0",     CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_classsteal_ms",       "2500",  CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_classsteal_classes",  "0",     CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_classsteal_ammo",     "0",     CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_classsteal_keep",     "1",     CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_classsteal_charge",   "0",     CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_classsteal_limits",   "1",     CVAR_ARCHIVE);

	/* #13 covert ops steal a uniform from behind, victim stays alive:
	 * hold time, reach, width of the "behind" cone, cooldown per thief,
	 * tell the victim, covert-ops XP per steal. */
	vg_Fun_RegisterCvar("vg_fun_livesteal",           "0",     CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_livesteal_ms",        "3000",  CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_livesteal_range",     "64",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_livesteal_cone",      "90",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_livesteal_cooldown",  "10000", CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_livesteal_notify",    "1",     CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_livesteal_xp",        "5",     CVAR_ARCHIVE);
}

/*
 * Once per server frame (G_RunFrame, next to vg_FunMods_Refresh) and
 * once from vg_Fun_Init. The second argument of every vg_Fun_Get* call
 * is the CUP default (vg_fun 0) — "off" for every toggle; the numbers
 * are clamped to their documented ranges so a typo can never produce a
 * negative cooldown, a 0-ms steal or a pack that flies off the map.
 */
void vg_FunA_Refresh(void)
{
	s_funa.drop          = vg_FunACore_ClampInt(vg_Fun_GetInt("vg_fun_drop", 0), 0, 7);
	s_funa.dropWeapons   = vg_FunACore_ClampInt(vg_Fun_GetInt("vg_fun_drop_weapons", 1), 1, 3);
	s_funa.dropCooldown  = vg_FunACore_ClampInt(vg_Fun_GetInt("vg_fun_drop_cooldown", 1500), 250, 60000);
	s_funa.dropTeamOnly  = vg_FunACore_ClampInt(vg_Fun_GetInt("vg_fun_drop_teamonly", 10), 0, 60);
	s_funa.dropLifetime  = vg_FunACore_ClampInt(vg_Fun_GetInt("vg_fun_drop_lifetime", 30), 5, 120);
	s_funa.dropNades     = vg_FunACore_ClampInt(vg_Fun_GetInt("vg_fun_drop_nades", 1), 1, 5);
	s_funa.dropClips     = vg_FunACore_ClampInt(vg_Fun_GetInt("vg_fun_drop_clips", 1), 1, 5);
	s_funa.dropMax       = vg_FunACore_ClampInt(vg_Fun_GetInt("vg_fun_drop_max", 32), 1, 128);
	s_funa.dropPerPlayer = vg_FunACore_ClampInt(vg_Fun_GetInt("vg_fun_drop_perplayer", 4), 1, 16);

	s_funa.pickAny        = vg_Fun_GetInt("vg_fun_pickany", 0) ? qtrue : qfalse;
	s_funa.pickAnyClasses = vg_FunACore_ClampInt(vg_Fun_GetInt("vg_fun_pickany_classes", 0), 0, 31);
	s_funa.pickAnyWeapons = vg_FunACore_ClampInt(vg_Fun_GetInt("vg_fun_pickany_weapons", 15), 1, 15);

	/* 1.0 is "off": the pack hook keeps the stock velocity bit for bit
	 * unless one of the three values differs from stock. */
	s_funa.packScale = vg_FunACore_ClampFloat(vg_Fun_GetFloat("vg_fun_packthrow", 1.0f), 0.5f, 10.0f);
	s_funa.packPitch = vg_FunACore_ClampFloat(vg_Fun_GetFloat("vg_fun_packthrow_pitch", 30.0f), 30.0f, 89.0f);
	s_funa.packUp    = vg_FunACore_ClampFloat(vg_Fun_GetFloat("vg_fun_packthrow_up", 0.0f), 0.0f, 600.0f);
	s_funa.packPacks = vg_FunACore_ClampInt(vg_Fun_GetInt("vg_fun_packthrow_packs", 3), 1, 3);

	s_funa.adrenShare    = vg_FunACore_ClampInt(vg_Fun_GetInt("vg_fun_adrenshare", 0), 0, 7);
	s_funa.adrenRange    = vg_FunACore_ClampInt(vg_Fun_GetInt("vg_fun_adrenshare_range", 96), 32, 512);
	s_funa.adrenDuration = vg_FunACore_ClampInt(vg_Fun_GetInt("vg_fun_adrenshare_duration", 10000), 1000, 30000);
	s_funa.adrenSelf     = vg_Fun_GetInt("vg_fun_adrenshare_self", 0) ? qtrue : qfalse;
	s_funa.adrenXp       = vg_FunACore_ClampFloat(vg_Fun_GetFloat("vg_fun_adrenshare_xp", 1.0f), 0.0f, 10.0f);

	s_funa.classSteal        = vg_Fun_GetInt("vg_fun_classsteal", 0) ? qtrue : qfalse;
	s_funa.classStealMs      = vg_FunACore_ClampInt(vg_Fun_GetInt("vg_fun_classsteal_ms", 2500), 250, 10000);
	s_funa.classStealClasses = vg_FunACore_ClampInt(vg_Fun_GetInt("vg_fun_classsteal_classes", 0), 0, 31);
	s_funa.classStealAmmo    = vg_FunACore_ClampInt(vg_Fun_GetInt("vg_fun_classsteal_ammo", 0), 0, 2);
	s_funa.classStealKeep    = vg_Fun_GetInt("vg_fun_classsteal_keep", 1) ? qtrue : qfalse;
	s_funa.classStealCharge  = vg_Fun_GetInt("vg_fun_classsteal_charge", 0) ? qtrue : qfalse;
	s_funa.classStealLimits  = vg_Fun_GetInt("vg_fun_classsteal_limits", 1) ? qtrue : qfalse;

	s_funa.liveSteal         = vg_Fun_GetInt("vg_fun_livesteal", 0) ? qtrue : qfalse;
	s_funa.liveStealMs       = vg_FunACore_ClampInt(vg_Fun_GetInt("vg_fun_livesteal_ms", 3000), 500, 15000);
	s_funa.liveStealRange    = vg_FunACore_ClampInt(vg_Fun_GetInt("vg_fun_livesteal_range", 64), 32, 128);
	s_funa.liveStealCone     = vg_FunACore_ClampInt(vg_Fun_GetInt("vg_fun_livesteal_cone", 90), 30, 180);
	s_funa.liveStealCooldown = vg_FunACore_ClampInt(vg_Fun_GetInt("vg_fun_livesteal_cooldown", 10000), 0, 120000);
	s_funa.liveStealNotify   = vg_Fun_GetInt("vg_fun_livesteal_notify", 1) ? qtrue : qfalse;
	s_funa.liveStealXp       = vg_FunACore_ClampFloat(vg_Fun_GetFloat("vg_fun_livesteal_xp", 5.0f), 0.0f, 20.0f);
}

/*
 * Entries for the "Active features" list (/vg_funinfo, join line,
 * vg_status). Same rules as vg_FM_BuildActiveList in g_vg_funmods.c:
 * every entry is a vg_Tr segment so the client translates it; the
 * caller renders the list for the server console. buf already holds
 * the pack's entries, so ours are appended with the same ", " glue.
 */
void vg_FunA_AddInfo(char *buf, int size)
{
#define VG_FUNA_ADD(text) \
	do { if (buf[0]) { Q_strcat(buf, size, ", "); } Q_strcat(buf, size, (text)); } while (0)

	if (s_funa.drop)
	{
		VG_FUNA_ADD(vg_Tr("drop items (/vg_drop)"));
	}
	if (s_funa.pickAny)
	{
		VG_FUNA_ADD(vg_Tr("any class picks up any weapon"));
	}
	if (s_funa.packScale != 1.0f || s_funa.packPitch != 30.0f || s_funa.packUp != 0.0f)
	{
		VG_FUNA_ADD(vg_Tr("pack throw x%.1f", (double)s_funa.packScale));
	}
	if (s_funa.adrenShare)
	{
		VG_FUNA_ADD(vg_Tr("medics share adrenaline"));
	}
	if (s_funa.classSteal)
	{
		VG_FUNA_ADD(vg_Tr("take over a dead teammate's class"));
	}
	if (s_funa.liveSteal)
	{
		VG_FUNA_ADD(vg_Tr("steal uniforms from behind"));
	}

#undef VG_FUNA_ADD
}

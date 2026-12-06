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
 * g_vg_fun_venom.c — qagame side of the fun-mode Venom (v0.14.0).
 *
 * How the server knows whether clients can show the gun
 * ----------------------------------------------------
 * The Venom's models, sounds and icons ship inside the mod pk3 (once
 * the owner delivers them), and every client downloads that exact pk3
 * (sv_pure). So "the server can open the files" equals "every client
 * has them": presence is a build/packaging fact, not a per-client
 * question. vg_FunVenom_Init checks the REQUIRED files of the asset
 * contract (bg_vg_venom.c) once per map start with trap_FS_FOpenFile
 * and publishes the result in the read-only cvar
 * vg_fun_venom_available. Until the assets exist the feature is
 * compiled in but every hand-out path refuses with "Venom assets not
 * installed" - no client is ever asked to draw a weapon it has no
 * model for (no default-shader boxes, no missing-sound spam).
 *
 * The check runs at map start only: pk3s cannot change while a map
 * runs (the engine loads them at startup / map change), and a per-frame
 * file probe would cost disk work for nothing.
 *
 * Cup mode: every path goes through vg_FunVenom_Allowed, which is
 * qfalse whenever vg_fun is 0 (vg_Venom_Gate), and the safety net in
 * vg_FunVenom_ClientThink strips the gun from anyone who still holds
 * it. The weapon is in no class table and has no map item, so the stock
 * code can never hand it out by itself.
 *
 * Clean-room: our own design; nothing taken from another mod's rotary
 * gun (see bg_vg_venom.c).
 */

#include "g_local.h"
#include "g_vanguard.h"
#include "g_vg_fun_venom.h"
#include "bg_vg_venom.h"
#include "bg_vg_funwar.h"   /* vg_WW_Parse: Venom war without assets (v0.14.0) */
#include "bg_vg_i18n.h"           /* vg_Tr: translatable player texts (docs/I18N.md) */
#ifdef FEATURE_OMNIBOT
#include "g_etbot_interface.h"   /* Bot_Event_RemoveWeapon / Bot_WeaponGameToBot */
#endif

/* g_client.c, not exported through g_local.h (g_vg_funmods.c and
 * g_lua.c declare it locally the same way). Gives a weapon incl. skill
 * ammo bonus and the Omni-bot "weapon added" event. */
void AddWeaponToPlayer(gclient_t *client, weapon_t weapon, int ammo, int ammoclip, qboolean setcurrent);

/*
 * Map-start state. File-static like the other fun groups' caches
 * (s_fm, s_fd): it is per server process and re-filled by
 * vg_FunVenom_Init on every map start, nothing to attach to level.
 */
static qboolean s_vg_venom_available;

/* The read-only cvar the result is published in (operators, vg_status,
 * the config builder's "is it installed?" hint). */
static vmCvar_t vg_fun_venom_available;

void vg_FunVenom_RegisterCvars(void)
{
	int i;

	/* All tunables from the one settings table, so the names, defaults
	 * and the clamping in bg_vg_venom.c can never drift apart. Archived
	 * like every fun cvar; cup defaults = the table defaults, and in cup
	 * mode nothing reads them because nobody can hold the gun. */
	for (i = 0; i < VG_VENOM_NUM_SETTINGS; i++)
	{
		const vg_venom_setting_def_t *d = vg_Venom_Setting(i);

		vg_Fun_RegisterCvar(d->cvar, d->def, CVAR_ARCHIVE);
	}

	/* Not a setting: the answer of the asset check. CVAR_ROM so an
	 * operator cannot fake it (a "1" without the files would send
	 * clients a weapon they cannot draw); not registered through
	 * vg_Fun_RegisterCvar because it is no fun switch and must not be
	 * a map setting. */
	trap_Cvar_Register(&vg_fun_venom_available, "vg_fun_venom_available", "0", CVAR_ROM);
}

/**
 * @brief trap_FS_FOpenFile as the existence callback of the asset
 *        check. A length > 0 means the file is there (an empty file is
 *        as useless as a missing one).
 */
static int vg_FunVenom_FileExists(const char *path)
{
	fileHandle_t f;
	int          len = trap_FS_FOpenFile(path, &f, FS_READ);

	if (len < 0)
	{
		return 0;
	}
	trap_FS_FCloseFile(f);
	return len > 0 ? 1 : 0;
}

void vg_FunVenom_Init(void)
{
	const char *missing = NULL;

	s_vg_venom_available = vg_Venom_AssetsPresent(vg_FunVenom_FileExists, &missing) ? qtrue : qfalse;
	trap_Cvar_Set("vg_fun_venom_available", s_vg_venom_available ? "1" : "0");
	trap_Cvar_Update(&vg_fun_venom_available);

	/* One line per map start, and only in fun mode where it matters:
	 * a cup server never needs to hear about a fun weapon. Developer
	 * level so a normal fun server's log stays quiet too until someone
	 * asks for the gun (the refusal then names the reason). */
	if (vg_Fun_IsActive() && !s_vg_venom_available)
	{
		G_DPrintf("VG_Fun: Venom disabled, assets not installed (first missing: %s)\n", missing ? missing : "?");
	}
}

qboolean vg_FunVenom_Available(void)
{
	return s_vg_venom_available;
}

qboolean vg_FunVenom_Allowed(void)
{
	return vg_Venom_Gate(vg_Fun_IsActive() ? 1 : 0, s_vg_venom_available ? 1 : 0) == VG_VENOM_OK ? qtrue : qfalse;
}

const char *vg_FunVenom_RefuseText(void)
{
	switch (vg_Venom_Gate(vg_Fun_IsActive() ? 1 : 0, s_vg_venom_available ? 1 : 0))
	{
	case VG_VENOM_NO_FUN:
		return vg_Tr("^3Venom:^7 only available in fun mode (vg_fun 1).");
	case VG_VENOM_NO_ASSETS:
		return vg_Tr("^3Venom:^7 Venom assets not installed. The weapon stays off until its models and sounds are in the mod pk3.");
	default:
		return NULL;
	}
}

int vg_FunVenom_Mode(void)
{
	if (!vg_FunVenom_Allowed())
	{
		return 0;
	}
	return vg_Venom_Clamp(VG_VENOM_MODE, vg_Fun_GetInt("vg_fun_venom", 0));
}

/**
 * @brief Remove the Venom from a client (bits, ammo, current weapon).
 *        Same steps as the stock weapon removal (G_DropWeapon /
 *        et.RemoveWeaponFromPlayer): clear the bit, and if it was in
 *        hand, send EV_WEAPONSWITCHED with weapon 0 so cgame picks the
 *        next best weapon; tell Omni-bot.
 */
static void vg_FunVenom_Strip(gentity_t *ent)
{
	gclient_t *client = ent->client;

	COM_BitClear(client->ps.weapons, WP_VENOM);
	client->ps.ammo[WP_VENOM]                  = 0;
	client->ps.ammoclip[WP_VENOM]              = 0;
	client->ps.stats[STAT_VG_VENOM_SPIN]       = 0;
	client->pmext.weapHeat[WP_VENOM]           = 0;

	if (client->ps.weapon == WP_VENOM)
	{
		client->ps.weapon = 0;
		G_AddEvent(ent, EV_WEAPONSWITCHED, 0);
	}
#ifdef FEATURE_OMNIBOT
	/* The bot knows the Venom under the Thompson's id (see
	 * vg_Bot_VenomResolve); with a real Thompson in the bag that id must
	 * stay, or the bot forgets its own SMG. */
	if (!COM_BitCheck(client->ps.weapons, WP_THOMPSON))
	{
		Bot_Event_RemoveWeapon(client->ps.clientNum, Bot_WeaponGameToBot(WP_VENOM));
	}
#endif
}

qboolean vg_FunVenom_Give(gclient_t *client, qboolean setCurrent)
{
	int clip, ammo;

	if (!vg_FunVenom_Allowed() || !client)
	{
		return qfalse;
	}

	/* Make sure the table holds the configured belt and reserve before
	 * we read them (pmove syncs too, but the spawn runs before the first
	 * pmove of the life). level.time as time base, force = re-read. */
	vg_BG_VenomSync(level.time, 1);
	clip = GetWeaponTableData(WP_VENOM)->maxClip;
	ammo = vg_BG_VenomSetting(VG_VENOM_AMMO);

	/* A respawn must not stack reserve ammo on top of a previous life's
	 * (AddWeaponToPlayer adds to ps.ammo): start from zero. */
	client->ps.ammo[WP_VENOM] = 0;
	AddWeaponToPlayer(client, WP_VENOM, ammo, clip, setCurrent);
	client->ps.stats[STAT_VG_VENOM_SPIN] = 0;
	client->pmext.weapHeat[WP_VENOM]     = 0;
	return qtrue;
}

void vg_FunVenom_SpawnWeapons(gclient_t *client, weapon_t weaponPrimary)
{
	int      mode, rule;
	qboolean isMG;

	mode = vg_FunVenom_Mode();
	if (!mode || !client)
	{
		return;
	}

	isMG = (weaponPrimary == WP_MOBILE_MG42 || weaponPrimary == WP_MOBILE_BROWNING) ? qtrue : qfalse;
	rule = vg_Venom_SpawnRule(mode, client->sess.playerType == PC_SOLDIER ? 1 : 0, isMG ? 1 : 0);

	if (rule == 1)
	{
		/* Replace: the MG and its deployed variant go (the _SET weapon is
		 * the MG's weapAlts, added by AddWeaponToPlayer), their ammo too,
		 * so the bank shows only the Venom. */
		weapon_t set = GetWeaponTableData(weaponPrimary)->weapAlts;

		COM_BitClear(client->ps.weapons, weaponPrimary);
		client->ps.ammo[GetWeaponTableData(weaponPrimary)->ammoIndex]     = 0;
		client->ps.ammoclip[GetWeaponTableData(weaponPrimary)->clipIndex] = 0;
#ifdef FEATURE_OMNIBOT
		Bot_Event_RemoveWeapon(client->ps.clientNum, Bot_WeaponGameToBot(weaponPrimary));
#endif
		if (set)
		{
			COM_BitClear(client->ps.weapons, set);
#ifdef FEATURE_OMNIBOT
			Bot_Event_RemoveWeapon(client->ps.clientNum, Bot_WeaponGameToBot(set));
#endif
		}
		vg_FunVenom_Give(client, qtrue);
	}
	else if (rule == 2)
	{
		/* In addition, and in hand: the point of the insanity switch is
		 * that everyone runs around with the gun. */
		vg_FunVenom_Give(client, qtrue);
	}
}

void vg_FunVenom_ClientThink(gentity_t *ent)
{
	if (!ent->client || !COM_BitCheck(ent->client->ps.weapons, WP_VENOM))
	{
		return;
	}
	if (!vg_FunVenom_Allowed())
	{
		vg_FunVenom_Strip(ent);
	}
}

void vg_FunVenom_AppendConfigstring(char *info, int size)
{
	int  values[VG_VENOM_NUM_SETTINGS];
	char packed[128];
	int  i;

	(void)size;
	/* The effective values (map override first) that bg_pmove.c's server
	 * branch also reads, clamped and packed (bg_vg_venom.c). Published
	 * even when nobody holds the gun: it is ~50 bytes and keeps the
	 * client ready the moment an admin starts a Venom war. */
	for (i = 0; i < VG_VENOM_NUM_SETTINGS; i++)
	{
		char buf[32];

		vg_Fun_EffectiveString(vg_Venom_Setting(i)->cvar, buf, sizeof(buf));
		values[i] = buf[0] ? atoi(buf) : atoi(vg_Venom_Setting(i)->def);
	}
	vg_Venom_PackSettings(values, packed, sizeof(packed));
	Info_SetValueForKey(info, "vgv", packed);

	/* A Venom war without the Venom's assets runs as no war in qagame
	 * (vg_FM_ParseWeaponWar, vg_pm_weaponwar_mode): tell cgame "off"
	 * too, or it would predict the war's reload multiplier. Overwrites
	 * the raw value the key loop just mirrored. */
	{
		char ww[32];

		vg_Fun_EffectiveString("vg_fun_weaponwar", ww, sizeof(ww));
		if (vg_WW_Parse(ww, NULL) == VG_WW_VENOM && !vg_FunVenom_Allowed())
		{
			Info_SetValueForKey(info, "vg_fun_weaponwar", "off");
		}
	}
}

void vg_FunVenom_AddInfo(char *buf, int size)
{
	int mode = vg_FunVenom_Mode();

	if (!mode)
	{
		return;
	}
	if (buf[0])
	{
		Q_strcat(buf, size, ", ");
	}
	Q_strcat(buf, size, mode == 2 ? vg_Tr("Venom for everyone") : vg_Tr("Venom replaces the soldier MG"));
}

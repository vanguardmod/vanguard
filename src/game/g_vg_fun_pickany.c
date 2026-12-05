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
 * g_vg_fun_pickany.c — fun mode #18: any class picks up any weapon
 * (vg_fun_pickany, _classes, _weapons). Natural partner of /vg_drop
 * (g_vg_fun_drop.c): a soldier drops his panzer, the medic takes it.
 *
 * How the stock pickup works: Pickup_Weapon (g_items.c) asks
 * G_CanPickupWeapon, which allows only primaries of the picker's own
 * class (BG_WeaponIsPrimaryForClassAndTeam) and refuses weapons over
 * the heavy-weapon caps (G_IsWeaponDisabled: team_maxRockets,
 * g_heavyWeaponRestriction, ...). On success the picker's current
 * primary — found by G_GetPrimaryWeaponForClient(Soldier), again by
 * looking only at his class's primaries — is dropped in exchange.
 *
 * What this file changes (only while the feature is on):
 *  1. vg_FunPickAny_Allowed: G_CanPickupWeapon's last step also accepts
 *     a weapon that is the primary of ANY class, if the picker's class
 *     is in vg_fun_pickany_classes and the weapon's group is in
 *     vg_fun_pickany_weapons. The cap check runs before us and stays.
 *  2. vg_FunPickAny_HeldPrimary: when the primary-lookup finds none of
 *     the class's own primaries, it falls back to "any class primary he
 *     holds". Without this a medic carrying a panzer would keep it and
 *     ALSO get the next weapon he picks up (two primaries), and on death
 *     the panzer would vanish instead of being dropped.
 *  3. vg_FunPickAny_SpawnFix: a picked-up foreign weapon is stored in
 *     sess.playerWeapon (stock does that for every pickup, it is what
 *     the heavy-weapon caps count). At the next spawn the class cannot
 *     use it, so we reset it to the class default — otherwise the player
 *     would stay counted as "panzer carrier" forever.
 *
 * What it deliberately does not change: XP. Kills with a foreign weapon
 * give the skill of that WEAPON (a medic's panzer kill is heavy-weapons
 * XP), which is how ET routes XP anyway (by means of death, not by
 * class). Charge bars: the panzer/mortar keep their weapon-based charge
 * (soldier charge time), shared with the picker's class tools through
 * classWeaponTime — same as during a panzer weapon war.
 *
 * Clean-room: idea from other mods' "unlock weapons" settings; written
 * from the behaviour description against ETLegacy's pickup code.
 */

#include "g_local.h"
#include "g_vanguard.h"
#include "g_vg_fun_a.h"

qboolean vg_FunA_IsAnyClassPrimary(weapon_t w)
{
	int team, pc, i;

	if (!IS_VALID_WEAPON(w))
	{
		return qfalse;
	}
	for (team = TEAM_AXIS; team <= TEAM_ALLIES; team++)
	{
		for (pc = 0; pc < NUM_PLAYER_CLASSES; pc++)
		{
			bg_playerclass_t *ci = GetPlayerClassesData(team, pc);

			for (i = 0; i < MAX_WEAPS_PER_CLASS && ci->classPrimaryWeapons[i].weapon; i++)
			{
				if (ci->classPrimaryWeapons[i].weapon == w)
				{
					return qtrue;
				}
			}
		}
	}
	return qfalse;
}

/**
 * @brief The vg_fun_pickany_weapons group of a primary weapon.
 */
static int vg_PickAny_Group(weapon_t w)
{
	int      type = GetWeaponTableData(w)->type;
	weapon_t alt  = GetWeaponTableData(w)->weapAlts;
	int      altType = IS_VALID_WEAPON(alt) ? GetWeaponTableData(alt)->type : 0;

	if ((type & (WEAPON_TYPE_PANZER | WEAPON_TYPE_MG | WEAPON_TYPE_MORTAR | WEAPON_TYPE_BEAM))
	    || w == WP_FLAMETHROWER)
	{
		return VG_FUNA_PICK_HEAVY;
	}
	if ((type & WEAPON_TYPE_SCOPED) || (altType & WEAPON_TYPE_SCOPED))
	{
		return VG_FUNA_PICK_SCOPED;
	}
	if (altType & WEAPON_TYPE_RIFLENADE)
	{
		return VG_FUNA_PICK_RIFLENADE;
	}
	return VG_FUNA_PICK_LIGHT;
}

qboolean vg_FunPickAny_Allowed(gentity_t *ent, weapon_t weapon)
{
	const vg_funa_t *fa = vg_FunA();

	if (!fa->pickAny || !ent || !ent->client)
	{
		return qfalse;
	}
	if (!vg_FunACore_ClassAllowed(fa->pickAnyClasses, ent->client->sess.playerType))
	{
		return qfalse;
	}
	/* Only real primaries: never let this turn tools, grenades, pistols
	 * or alt modes (GPG40, scopes, set MGs) into pickups. */
	if (!vg_FunA_IsAnyClassPrimary(weapon))
	{
		return qfalse;
	}
	if (!(fa->pickAnyWeapons & vg_PickAny_Group(weapon)))
	{
		return qfalse;
	}
	/* No diagnostic line here: the cursor-hint code calls this every
	 * frame while a player looks at a weapon (g_main.c). The pickup
	 * itself is logged by the stock "Item:" line. */
	return qtrue;
}

weapon_t vg_FunPickAny_HeldPrimary(gclient_t *client)
{
	weapon_t w;

	if (!vg_FunA()->pickAny || !client)
	{
		return WP_NONE;
	}
	for (w = WP_KNIFE; w < WP_NUM_WEAPONS; w++)
	{
		if (COM_BitCheck(client->ps.weapons, w) && vg_FunA_IsAnyClassPrimary(w))
		{
			return w;
		}
	}
	return WP_NONE;
}

/**
 * @brief Is w a primary of the client's class, for either team?
 */
static qboolean vg_PickAny_IsOwnClassPrimary(gclient_t *client, weapon_t w)
{
	int team, i;

	for (team = TEAM_AXIS; team <= TEAM_ALLIES; team++)
	{
		bg_playerclass_t *ci = GetPlayerClassesData(team, client->sess.playerType);

		for (i = 0; i < MAX_WEAPS_PER_CLASS && ci->classPrimaryWeapons[i].weapon; i++)
		{
			if (ci->classPrimaryWeapons[i].weapon == w)
			{
				return qtrue;
			}
		}
	}
	return qfalse;
}

void vg_FunPickAny_SpawnFix(gclient_t *client)
{
	bg_playerclass_t *ci;

	/* Fun mode only (not just "pickany on"): an admin may switch the
	 * feature off mid-map while players still carry stale values. In
	 * cup mode this never runs, so stock stays byte-identical. */
	if (!vg_Fun_IsActive() || !IS_VALID_WEAPON(client->sess.playerWeapon))
	{
		return;
	}
	if (vg_PickAny_IsOwnClassPrimary(client, (weapon_t)client->sess.playerWeapon))
	{
		return;
	}
	ci = BG_GetPlayerClassInfo(client->sess.sessionTeam, client->sess.playerType);
	vg_FunA_Diag("pickany spawnfix client=%d weapon=%d -> %d", client->ps.clientNum,
	             client->sess.playerWeapon, (int)ci->classPrimaryWeapons[0].weapon);
	client->sess.playerWeapon = ci->classPrimaryWeapons[0].weapon;
	if (client->sess.latchPlayerWeapon == client->sess.playerWeapon)
	{
		return;
	}
	/* latchPlayerWeapon is the limbo-menu choice for the next spawn; a
	 * foreign weapon there is reset too (the caps count it as well). */
	if (IS_VALID_WEAPON(client->sess.latchPlayerWeapon)
	    && !vg_PickAny_IsOwnClassPrimary(client, (weapon_t)client->sess.latchPlayerWeapon))
	{
		client->sess.latchPlayerWeapon = client->sess.playerWeapon;
	}
}

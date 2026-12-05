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
 * g_vg_fun_classsteal.c — fun mode #12: take over the class of a dead
 * teammate (vg_fun_classsteal and friends), plus the hold-to-steal
 * bookkeeping shared with the live uniform steal (g_vg_fun_livesteal.c).
 *
 * Use: hold +activate on the body of a teammate (a body left behind
 * after he went to limbo — the same bodies covert ops steal uniforms
 * from) for vg_fun_classsteal_ms. Then you play his class: new class
 * tools, his primary weapon (the one he had chosen, if your new class
 * may carry it), the class's model and abilities. The body counts as
 * looted afterwards (no second take-over, no uniform for the enemy).
 *
 * Loadout (vg_fun_classsteal_ammo): 0 = the weapons of the new class
 * but empty (the classic "take his weapon, empty clip"), 1 = one clip
 * in each gun but no reserve, 2 = the full spawn loadout. Class tools
 * (syringes, pliers, dynamite, packs, ...) are always there: their use
 * is limited by the charge bar, which starts EMPTY unless
 * vg_fun_classsteal_charge 1 — so a take-over cannot be used to skip
 * the charge time of the new class.
 *
 * vg_fun_classsteal_keep 1 (default) also latches the class, so you
 * respawn as it; 0 = back to your own class at the next spawn.
 * vg_fun_classsteal_limits 1 (default) keeps team_maxMedics & co. in
 * force (the dead teammate still counts for his class until he picks
 * another one in limbo). vg_fun_classsteal_classes restricts which
 * classes can be taken over (bitmask, 0 = all).
 *
 * Why a timed hold with per-client state instead of the stock
 * per-body counter (BODY_VALUE, used by uniform stealing): the stock
 * counter goes up by a fixed step per 50 ms of +activate and keeps
 * its progress when the player looks away; our hold time is a cvar
 * and must be held continuously, so it lives in gclient_t
 * (vgStealTarget/Kind/Start) and restarts whenever the aim leaves the
 * body or the key is released.
 *
 * Clean-room: "class change from a dead teammate" exists in other ET
 * mods; written here from the behaviour description, on top of the
 * stock SetWolfSpawnWeapons / G_IsClassFull / body-queue fields.
 */

#include "g_local.h"
#include "g_vanguard.h"
#include "bg_vg_i18n.h"
#include "g_vg_fun_a.h"

/* g_cmds.c, not exported through g_local.h: the team_max<class> check
 * the limbo menu uses (counts playerType and latchPlayerType). */
qboolean G_IsClassFull(gentity_t *ent, int playerType, team_t team);

/* How often the progress centre-print is refreshed while holding. */
#define VG_STEAL_MSG_MS 250

/**
 * @brief The "you are now a <class>" line. One whole sentence per class
 *        instead of a translated class name inside one sentence: the
 *        bare class names are also msgids of the upstream ETLegacy
 *        catalogue our .po is appended to (cmake/VanguardLocale.cmake),
 *        and a duplicate msgid there is ambiguous. Whole sentences also
 *        let the German text inflect the class name.
 */
static const char *vg_ClassSteal_Msg(int cls, const char *from)
{
	switch (cls)
	{
	case PC_SOLDIER:  return vg_Tr("^7You are now a ^3Soldier^7 (taken over from %s^7)", from);
	case PC_MEDIC:    return vg_Tr("^7You are now a ^3Medic^7 (taken over from %s^7)", from);
	case PC_ENGINEER: return vg_Tr("^7You are now an ^3Engineer^7 (taken over from %s^7)", from);
	case PC_FIELDOPS: return vg_Tr("^7You are now a ^3Field Ops^7 (taken over from %s^7)", from);
	default:          return vg_Tr("^7You are now a ^3Covert Ops^7 (taken over from %s^7)", from);
	}
}

/* ------------------------------------------------------------------ */
/* Shared hold-to-steal state                                         */
/* ------------------------------------------------------------------ */

void vg_FunA_StealReset(gentity_t *ent)
{
	if (ent && ent->client)
	{
		ent->client->vgStealTarget  = 0;
		ent->client->vgStealKind    = 0;
		ent->client->vgStealStart   = 0;
		ent->client->vgStealNextMsg = 0;
	}
}

int vg_FunA_StealProgress(gentity_t *ent, int kind, gentity_t *target, int durationMs)
{
	gclient_t *cl = ent->client;
	int       num = (int)(target - g_entities) + 1;
	int       pct;

	/* A new target or another kind of steal starts from zero. */
	if (cl->vgStealKind != kind || cl->vgStealTarget != num)
	{
		cl->vgStealKind    = kind;
		cl->vgStealTarget  = num;
		cl->vgStealStart   = level.time;
		cl->vgStealNextMsg = 0;
	}

	pct = vg_FunACore_HoldPercent(cl->vgStealStart, level.time, durationMs);
	if (pct < 100 && level.time >= cl->vgStealNextMsg)
	{
		cl->vgStealNextMsg = level.time + VG_STEAL_MSG_MS;
		CP(va("cp \"%s\" 1", kind == VG_FUNA_STEAL_CLASS
		      ? vg_Tr("^7Taking over the class... ^3%d%%", pct)
		      : vg_Tr("^7Stealing the uniform... ^3%d%%", pct)));
	}
	return pct;
}

void vg_FunA_ActivateReleased(gentity_t *ent)
{
	if (ent && ent->client && ent->client->vgStealKind)
	{
		vg_FunA_Diag("steal released client=%d kind=%d", ent->s.number, ent->client->vgStealKind);
		vg_FunA_StealReset(ent);
	}
}

/* ------------------------------------------------------------------ */
/* Class steal                                                        */
/* ------------------------------------------------------------------ */

/**
 * @brief The dead teammate's chosen primary if the new class may carry
 *        it (for the thief's team), else the class's default primary.
 */
static weapon_t vg_ClassSteal_Weapon(gentity_t *ent, gentity_t *body, int cls)
{
	bg_playerclass_t *ci = BG_GetPlayerClassInfo(ent->client->sess.sessionTeam, cls);
	int              owner = body->s.clientNum;
	weapon_t         want  = WP_NONE;
	int              i;

	if (owner >= 0 && owner < MAX_CLIENTS && g_entities[owner].client)
	{
		want = (weapon_t)g_entities[owner].client->sess.playerWeapon;
	}
	for (i = 0; i < MAX_WEAPS_PER_CLASS && ci->classPrimaryWeapons[i].weapon; i++)
	{
		if (ci->classPrimaryWeapons[i].weapon == want)
		{
			return want;
		}
	}
	return ci->classPrimaryWeapons[0].weapon;
}

/**
 * @brief Empty the guns after SetWolfSpawnWeapons gave the full loadout
 *        (vg_fun_classsteal_ammo 0/1). Firearms = weapons with a clip
 *        plus the clip-less launchers; grenades and rifle grenades are
 *        removed too. Class tools keep their stock amounts.
 */
static void vg_ClassSteal_Ammo(gclient_t *cl, int mode)
{
	weapon_t w;

	if (mode >= 2)
	{
		return;
	}
	for (w = WP_KNIFE; w < WP_NUM_WEAPONS; w++)
	{
		const weaponTable_t *wt;

		if (!COM_BitCheck(cl->ps.weapons, w))
		{
			continue;
		}
		wt = GetWeaponTableData(w);
		if (!wt->useAmmo)
		{
			continue;
		}
		if (wt->type & (WEAPON_TYPE_GRENADE | WEAPON_TYPE_RIFLENADE))
		{
			cl->ps.ammoclip[wt->clipIndex] = 0;
			cl->ps.ammo[wt->ammoIndex]     = 0;
			continue;
		}
		if (wt->useClip || (wt->type & (WEAPON_TYPE_PANZER | WEAPON_TYPE_MORTAR | WEAPON_TYPE_BEAM)))
		{
			cl->ps.ammo[wt->ammoIndex] = 0;      /* no reserve in both modes */
			if (mode == 0)
			{
				cl->ps.ammoclip[wt->clipIndex] = 0;
			}
		}
	}
}

/**
 * @brief Switch the thief to the new class. The order matters:
 *        playerType first (SetWolfSpawnWeapons and G_UpdateCharacter
 *        read it), then the loadout, then the userinfo broadcast so the
 *        other clients draw the new class model.
 */
static void vg_ClassSteal_Apply(gentity_t *ent, gentity_t *body, int cls)
{
	const vg_funa_t *fa = vg_FunA();
	gclient_t       *cl = ent->client;
	weapon_t        w   = vg_ClassSteal_Weapon(ent, body, cls);
	int             oldClass = cl->sess.playerType;

	cl->sess.playerType   = cls;
	cl->sess.playerWeapon = w;
	if (fa->classStealKeep)
	{
		cl->sess.latchPlayerType   = cls;
		cl->sess.latchPlayerWeapon = w;
	}

	/* A covert op who takes over another class is no longer disguised
	 * (the disguise is a covert-ops ability). */
	cl->ps.powerups[PW_OPS_DISGUISED] = 0;

	SetWolfSpawnWeapons(cl);
	vg_ClassSteal_Ammo(cl, fa->classStealAmmo);
	if (!fa->classStealCharge)
	{
		cl->ps.classWeaponTime = level.time;   /* bar starts empty */
	}

	G_UpdateCharacter(cl);
	ClientUserinfoChanged(ent->s.number);

	/* Looted: no second take-over, and no uniform for an enemy covert op
	 * (the same marker uniform stealing uses: team + 4). */
	BODY_TEAM(body) += 4;
	body->activator  = ent;

	CP(va("cp \"%s\" 1", vg_ClassSteal_Msg(cls,
	                                      (body->s.clientNum >= 0 && body->s.clientNum < MAX_CLIENTS && g_entities[body->s.clientNum].client)
	                                      ? g_entities[body->s.clientNum].client->pers.netname : "?")));
	G_LogPrintf("VG_ClassSteal: %d %d %d %d\n", ent->s.number, body->s.clientNum, oldClass, cls);
	vg_FunA_Diag("classsteal client=%d from=%d class=%d->%d weapon=%d ammo=%d keep=%d", ent->s.number,
	             body->s.clientNum, oldClass, cls, (int)w, fa->classStealAmmo, fa->classStealKeep);
}

/*
 * Called from Cmd_Activate2_f every frame +activate is held, with the
 * entity the stock corpse trace found (before Do_UniformStealing).
 * qtrue = handled here this frame.
 */
qboolean vg_FunClassSteal_Activate(gentity_t *ent, gentity_t *body)
{
	const vg_funa_t *fa = vg_FunA();
	gclient_t       *cl;
	int             cls, pct;

	if (!fa->classSteal || !ent || !(cl = ent->client))
	{
		return qfalse;
	}

	/* Valid: a teammate's body that has not been looted, alive thief. */
	if (ent->health <= 0 || cl->ps.pm_type != PM_NORMAL
	    || !body || !body->inuse || body->s.eType != ET_CORPSE
	    || BODY_TEAM(body) != cl->sess.sessionTeam)
	{
		if (cl->vgStealKind == VG_FUNA_STEAL_CLASS)
		{
			vg_FunA_StealReset(ent);   /* aim left the body: restart */
		}
		return qfalse;
	}

	cls = BODY_CLASS(body);
	if (cls == cl->sess.playerType || !vg_FunACore_ClassAllowed(fa->classStealClasses, cls))
	{
		/* Same class (nothing to take) or not allowed: leave the body
		 * alone, quietly — every medic walks over teammates' bodies. */
		return qfalse;
	}

	pct = vg_FunA_StealProgress(ent, VG_FUNA_STEAL_CLASS, body, fa->classStealMs);
	if (pct < 100)
	{
		return qtrue;
	}

	vg_FunA_StealReset(ent);
	if (fa->classStealLimits && G_IsClassFull(ent, cls, cl->sess.sessionTeam))
	{
		CP(va("cp \"%s\" 1", vg_Tr("^7Your team already has enough of that class.")));
		return qtrue;
	}
	vg_ClassSteal_Apply(ent, body, cls);
	return qtrue;
}

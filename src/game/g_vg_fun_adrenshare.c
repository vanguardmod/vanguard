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
 * g_vg_fun_adrenshare.c — fun mode #11: a medic gives his adrenaline
 * shot to a living teammate (vg_fun_adrenshare and friends).
 *
 * Three ways, each a bit of vg_fun_adrenshare (combinable):
 *   1  fire   firing the adrenaline syringe while aiming at a teammate
 *             within vg_fun_adrenshare_range gives HIM the dose instead
 *             of the medic (no teammate in reach: the medic, as stock)
 *   2  cmd    /vg_adrenother — bindable; spends the charge bar like the
 *             syringe would, without switching weapons
 *   4  use    +activate on a teammate while the syringe is in hand
 *             (instead of shoving him)
 *
 * Why the "fire" way needs no cgame change: the adrenaline effect is
 * applied on the server only (Weapon_AdrenalineSyringe sets
 * ps.powerups[PW_ADRENALINE]); pmove merely spends the charge bar and
 * plays the animation, which stays the same. The client learns about
 * the powerup through the networked playerState, so the medic simply
 * does not get the stamina effect when he gave the dose away.
 *
 * The teammate gets vg_fun_adrenshare_duration ms (stock self-dose:
 * 10 s), the medic vg_fun_adrenshare_xp first-aid XP per share. With
 * vg_fun_adrenshare_self 1 the medic gets the stock dose as well.
 *
 * Anti-abuse: the charge bar is the limit, as for the stock syringe —
 * the command and +activate spend exactly what a syringe shot costs
 * (same formula as bg_pmove.c, vg_FunACore_ChargeSpend), and nothing is
 * given without enough charge. Stacking: a teammate who already has
 * adrenaline gets his timer extended to the new end, never added up.
 *
 * Clean-room: "adrenaline for others" exists in other mods' medic
 * options; this implementation is written from the behaviour only.
 */

#include "g_local.h"
#include "g_vanguard.h"
#include "bg_vg_i18n.h"
#include "g_vg_fun_a.h"

/* Stock self-dose length (Weapon_AdrenalineSyringe). */
#define VG_ADREN_STOCK_MS 10000

/**
 * @brief The living teammate the medic aims at within the share range,
 *        or NULL. Bodies, wounded players, enemies (also disguised
 *        covert ops: they are enemies) and spectators do not count.
 */
static gentity_t *vg_Adren_Target(gentity_t *ent)
{
	vec3_t    forward, start, end;
	trace_t   tr;
	gentity_t *t;

	AngleVectors(ent->client->ps.viewangles, forward, NULL, NULL);
	VectorCopy(ent->client->ps.origin, start);
	start[2] += ent->client->ps.viewheight;
	VectorMA(start, vg_FunA()->adrenRange, forward, end);

	trap_Trace(&tr, start, NULL, NULL, end, ent->s.number, CONTENTS_SOLID | CONTENTS_BODY);
	if (tr.entityNum < 0 || tr.entityNum >= MAX_CLIENTS)
	{
		return NULL;
	}
	t = &g_entities[tr.entityNum];
	/* PM_FREEZE (admin "freeze") counts as alive: a frozen teammate is
	 * still a valid patient, same rule as the live uniform steal. */
	if (!t->inuse || !t->client || t == ent || t->health <= 0
	    || (t->client->ps.pm_type != PM_NORMAL && t->client->ps.pm_type != PM_FREEZE)
	    || (t->client->ps.pm_flags & PMF_LIMBO)
	    || t->client->sess.sessionTeam != ent->client->sess.sessionTeam)
	{
		return NULL;
	}
	return t;
}

/**
 * @brief Give the dose and do the bookkeeping (message, XP, log).
 */
static void vg_Adren_Give(gentity_t *medic, gentity_t *target, const char *how)
{
	const vg_funa_t *fa  = vg_FunA();
	int             end  = level.time + fa->adrenDuration;

	/* Extend, never add up: a second share while the first still runs
	 * just moves the end, so chaining medics cannot stack minutes. */
	if (target->client->ps.powerups[PW_ADRENALINE] < end)
	{
		target->client->ps.powerups[PW_ADRENALINE] = end;
	}
	if (fa->adrenSelf && medic->client->ps.powerups[PW_ADRENALINE] < level.time + VG_ADREN_STOCK_MS)
	{
		medic->client->ps.powerups[PW_ADRENALINE] = level.time + VG_ADREN_STOCK_MS;
	}

	CPx(target->s.number, va("cp \"%s\" 1", vg_Tr("^7%s^7 gave you adrenaline!", medic->client->pers.netname)));
	CPx(medic->s.number, va("cp \"%s\" 1", vg_Tr("^7Adrenaline given to %s", target->client->pers.netname)));

	if (fa->adrenXp > 0.0f)
	{
		G_AddSkillPoints(medic, SK_FIRST_AID, fa->adrenXp, "adrenaline shared");
	}
	G_LogPrintf("VG_AdrenShare: %d %d %s\n", medic->s.number, target->s.number, how);
	vg_FunA_Diag("adrenshare medic=%d target=%d how=%s until=%d", medic->s.number, target->s.number,
	             how, target->client->ps.powerups[PW_ADRENALINE]);
}

/**
 * @brief Spend one syringe shot of charge, exactly like pmove would for
 *        WP_MEDIC_ADRENALINE. qfalse (and nothing spent) without enough
 *        charge.
 */
static qboolean vg_Adren_SpendCharge(gentity_t *ent)
{
	gclient_t *cl = ent->client;
	int       index, newTime;
	float     coeff;

	index = BG_IsSkillAvailable(cl->sess.skill, GetWeaponTableData(WP_MEDIC_ADRENALINE)->skillBased,
	                            GetWeaponTableData(WP_MEDIC_ADRENALINE)->chargeTimeSkill);
	coeff = GetWeaponTableData(WP_MEDIC_ADRENALINE)->chargeTimeCoeff[index];

	if (!vg_FunACore_ChargeSpend(level.time, cl->ps.classWeaponTime,
	                             level.medicChargeTime[cl->sess.sessionTeam - 1], coeff, &newTime))
	{
		return qfalse;
	}
	cl->ps.classWeaponTime = newTime;
	return qtrue;
}

/**
 * @brief Common gate of the command and +activate ways.
 */
static qboolean vg_Adren_CanShareNow(gentity_t *ent)
{
	gclient_t *cl = ent->client;

	/* Not while playing dead (vg_FunPD_IsDown): a "corpse" cannot jab a
	 * teammate (QA v0.13.0). */
	return (cl && ent->health > 0 && cl->ps.pm_type == PM_NORMAL && !(cl->ps.pm_flags & PMF_LIMBO)
	        && !vg_FunPD_IsDown(ent)
	        && (cl->sess.sessionTeam == TEAM_AXIS || cl->sess.sessionTeam == TEAM_ALLIES)
	        && COM_BitCheck(cl->ps.weapons, WP_MEDIC_ADRENALINE)) ? qtrue : qfalse;
}

/*
 * Way 1, called at the top of Weapon_AdrenalineSyringe (the charge was
 * already spent by pmove). qtrue = given to a teammate, the caller must
 * not apply the self-dose (unless _self, which vg_Adren_Give handles).
 */
qboolean vg_FunAdren_Fire(gentity_t *ent)
{
	gentity_t *t;

	if (!(vg_FunA()->adrenShare & VG_FUNA_ADREN_FIRE) || !ent || !ent->client)
	{
		return qfalse;
	}
	t = vg_Adren_Target(ent);
	if (!t)
	{
		return qfalse;
	}
	vg_Adren_Give(ent, t, "fire");
	return qtrue;
}

/*
 * Way 2: /vg_adrenother.
 */
void vg_FunAdren_Cmd(gentity_t *ent, unsigned int dwCommand, int value)
{
	gentity_t *t;

	(void)dwCommand;
	(void)value;

	if (!ent || !ent->client)
	{
		return;
	}
	if (!(vg_FunA()->adrenShare & VG_FUNA_ADREN_CMD))
	{
		CP(va("print \"%s\n\"", vg_Tr("^7Sharing adrenaline by command is disabled on this server (fun mode feature: vg_fun 1 + vg_fun_adrenshare).")));
		return;
	}
	if (!vg_Adren_CanShareNow(ent))
	{
		CP(va("print \"%s\n\"", vg_Tr("^7Only a living medic with adrenaline can share it.")));
		return;
	}
	t = vg_Adren_Target(ent);
	if (!t)
	{
		CP(va("print \"%s\n\"", vg_Tr("^7Aim at a living teammate close to you.")));
		return;
	}
	if (!vg_Adren_SpendCharge(ent))
	{
		CP(va("print \"%s\n\"", vg_Tr("^7Not enough charge for adrenaline yet.")));
		return;
	}
	vg_Adren_Give(ent, t, "cmd");
}

/*
 * Way 4, called from Cmd_Activate2_f. Only on the fresh press (a held
 * key must not drain the bar shot after shot) and only with the
 * syringe in hand; qtrue = the press was used here, so the stock shove
 * does not push the teammate away at the same time.
 */
qboolean vg_FunAdren_Activate(gentity_t *ent)
{
	gentity_t *t;

	if (!(vg_FunA()->adrenShare & VG_FUNA_ADREN_ACTIVATE) || !ent || !ent->client
	    || ent->client->activateHeld || ent->client->ps.weapon != WP_MEDIC_ADRENALINE
	    || !vg_Adren_CanShareNow(ent))
	{
		return qfalse;
	}
	t = vg_Adren_Target(ent);
	if (!t)
	{
		return qfalse;
	}
	if (!vg_Adren_SpendCharge(ent))
	{
		CP(va("cp \"%s\" 1", vg_Tr("^7Not enough charge for adrenaline yet.")));
		return qtrue;
	}
	vg_Adren_Give(ent, t, "activate");
	return qtrue;
}

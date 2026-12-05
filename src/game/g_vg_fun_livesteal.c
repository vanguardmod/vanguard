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
 * g_vg_fun_livesteal.c — fun mode #13: a covert op steals the uniform
 * of a LIVING enemy by sneaking up from behind (vg_fun_livesteal).
 *
 * Use: as covert ops, stand behind an enemy (within
 * vg_fun_livesteal_range units, inside a cone of vg_fun_livesteal_cone
 * degrees around the direction straight out of his back), aim at him
 * and hold +activate for vg_fun_livesteal_ms. The enemy stays alive;
 * you get his uniform exactly as if you had taken it from his body
 * (the stock disguise: same powerups, same "disguised as" name, same
 * sound and XP route). If he turns round, you step out of the cone or
 * out of reach, or you let go of the key, the steal starts over.
 *
 * Anti-abuse / fairness: default 3 s hold (the catalogue's "feels cheap
 * if too fast"), a cooldown per thief (vg_fun_livesteal_cooldown), no
 * stealing from spawn-shielded players or while carrying an objective
 * (same rule as the stock uniform steal), and the victim is told
 * (vg_fun_livesteal_notify, default on) — without the thief's name, so
 * he has to find the spy himself.
 *
 * While a steal is running, +activate does nothing else (no shove), so
 * the covert op does not push his victim away on the first frame.
 *
 * Server-only: the disguise is the stock one, which every client
 * already understands.
 *
 * Clean-room: "steal a uniform from a living player" is a documented
 * option of another ET mod; this is our own implementation (behind-
 * cone test in g_vg_fun_a_core.c, unit tested) on top of the stock
 * disguise fields used by Do_UniformStealing.
 */

#include "g_local.h"
#include "g_vanguard.h"
#include "bg_vg_i18n.h"
#include "g_vg_fun_a.h"

/**
 * @brief The enemy the covert op could steal from right now, or NULL.
 */
static gentity_t *vg_LiveSteal_Victim(gentity_t *ent)
{
	const vg_funa_t *fa = vg_FunA();
	vec3_t          forward, start, end;
	trace_t         tr;
	gentity_t       *v;

	AngleVectors(ent->client->ps.viewangles, forward, NULL, NULL);
	VectorCopy(ent->client->ps.origin, start);
	start[2] += ent->client->ps.viewheight;
	VectorMA(start, fa->liveStealRange, forward, end);

	trap_Trace(&tr, start, NULL, NULL, end, ent->s.number, CONTENTS_SOLID | CONTENTS_BODY);
	if (tr.entityNum < 0 || tr.entityNum >= MAX_CLIENTS)
	{
		return NULL;
	}
	v = &g_entities[tr.entityNum];
	if (!v->inuse || !v->client || v == ent || v->health <= 0
	    || (v->client->ps.pm_type != PM_NORMAL && v->client->ps.pm_type != PM_FREEZE)
	    || (v->client->sess.sessionTeam != TEAM_AXIS && v->client->sess.sessionTeam != TEAM_ALLIES)
	    || v->client->sess.sessionTeam == ent->client->sess.sessionTeam
	    || v->client->ps.powerups[PW_INVULNERABLE])
	{
		return NULL;
	}
	if (!vg_FunACore_IsBehind(v->client->ps.viewangles[YAW], v->client->ps.origin,
	                          ent->client->ps.origin, (float)fa->liveStealCone))
	{
		return NULL;
	}
	return v;
}

/**
 * @brief Put on the victim's uniform: the same fields, event and XP
 *        route as the stock Do_UniformStealing, just from a living
 *        player instead of a body.
 */
static void vg_LiveSteal_Apply(gentity_t *ent, gentity_t *victim)
{
	const vg_funa_t *fa = vg_FunA();
	gclient_t       *cl = ent->client;
	int             vcls = victim->client->sess.playerType;

	ent->lastTaskAchievedTime = level.time;     /* "task done" hint, as stock */

	cl->ps.powerups[PW_OPS_DISGUISED] = 1;
	cl->ps.powerups[PW_OPS_CLASS_1]   = vcls & 1;
	cl->ps.powerups[PW_OPS_CLASS_2]   = vcls & 2;
	cl->ps.powerups[PW_OPS_CLASS_3]   = vcls & 4;
	cl->disguiseClientNum             = victim->s.number;

	G_AddEvent(ent, EV_DISGUISE_SOUND, 0);
	if (fa->liveStealXp > 0.0f)
	{
		G_AddSkillPoints(ent, SK_MILITARY_INTELLIGENCE_AND_SCOPED_WEAPONS, fa->liveStealXp, "uniform stolen alive");
	}

	CP(va("cp \"%s\" 1", vg_Tr("^7Uniform of %s^7 has been stolen", victim->client->pers.netname)));
	if (fa->liveStealNotify)
	{
		CPx(victim->s.number, va("cp \"%s\" 1", vg_Tr("^1Someone stole your uniform! ^7A spy is among your team.")));
	}

	/* Broadcast the disguise (CS_PLAYERS carries the disguise data the
	 * clients draw), exactly like the stock steal. */
	ClientUserinfoChanged(ent->s.number);

	cl->vgLiveStealNext = level.time + fa->liveStealCooldown;
	G_LogPrintf("VG_LiveSteal: %d %d\n", ent->s.number, victim->s.number);
	vg_FunA_Diag("livesteal thief=%d victim=%d class=%d", ent->s.number, victim->s.number, vcls);
}

/*
 * Called from Cmd_Activate2_f every frame +activate is held (after the
 * body-drag and kick hooks, before the stock shove). qtrue = this frame
 * belongs to a live steal.
 */
qboolean vg_FunLiveSteal_Activate(gentity_t *ent)
{
	const vg_funa_t *fa = vg_FunA();
	gclient_t       *cl;
	gentity_t       *victim;
	int             pct;

	if (!fa->liveSteal || !ent || !(cl = ent->client))
	{
		return qfalse;
	}
	if (cl->sess.playerType != PC_COVERTOPS || ent->health <= 0 || cl->ps.pm_type != PM_NORMAL
	    || cl->ps.powerups[PW_BLUEFLAG] || cl->ps.powerups[PW_REDFLAG])
	{
		return qfalse;
	}

	victim = vg_LiveSteal_Victim(ent);
	if (!victim)
	{
		if (cl->vgStealKind == VG_FUNA_STEAL_LIVE)
		{
			/* He turned round / we lost him: tell the thief why. */
			CP(va("cp \"%s\" 1", vg_Tr("^7Uniform steal interrupted")));
			vg_FunA_StealReset(ent);
		}
		return qfalse;
	}

	if (level.time < cl->vgLiveStealNext)
	{
		/* Cooldown: say so on the press, then let +activate act as
		 * usual (shove) - the key is not "eaten" during the cooldown. */
		if (!cl->activateHeld)
		{
			CP(va("cp \"%s\" 1", vg_Tr("^7You can steal another uniform in %d s",
			                            (cl->vgLiveStealNext - level.time + 999) / 1000)));
		}
		return qfalse;
	}

	pct = vg_FunA_StealProgress(ent, VG_FUNA_STEAL_LIVE, victim, fa->liveStealMs);
	if (pct < 100)
	{
		return qtrue;
	}

	vg_FunA_StealReset(ent);
	vg_LiveSteal_Apply(ent, victim);
	return qtrue;
}

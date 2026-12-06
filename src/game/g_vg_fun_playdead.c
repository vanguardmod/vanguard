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
 * g_vg_fun_playdead.c — fun mode "play dead" (vg_fun_playdead).
 *
 * The player drops into a stock death animation and lies still; enemies
 * may walk past him. Jump, fire or /vg_playdead again gets him up (after
 * vg_fun_playdead_mintime), with the stock revive animation.
 *
 * How the pose is carried
 * -----------------------
 * One networked flag, EF_VG_PLAYDEAD (bg_public.h, the former
 * EF_SPARE0 — the only free eFlags bit inside the 24 bits the engine
 * sends). The server sets and clears it here; it reaches every client
 * through playerState.eFlags (own client) and entityState.eFlags
 * (everybody else). With the flag set:
 *   - bg_pmove.c (shared, so the client predicts the same): no movement,
 *     no jump, no fire, no weapon change, no zoom/lean/prone; the
 *     movement box is the stock corpse box (DEAD_BODYHEIGHT_BBOX), the
 *     view the stock corpse view height; the legs/torso animation is not
 *     overwritten by PM_Footsteps/PM_Weapon, so the death animation the
 *     server started stays on screen.
 *   - g_client.c ClientHitboxMaxZ: shots trace against the stock corpse
 *     height, like for a real body.
 *   - cgame: no first-person weapon, no crosshair, and the weapon in the
 *     hands of the "corpse" is not drawn for others (a real corpse holds
 *     none either).
 * Getting up clears the flag and plays ANIM_ET_REVIVE with
 * PMF_TIME_LOCKPLAYER for vg_fun_playdead_getup ms — exactly what a
 * medic revive does in the stock game (g_weapon.c ReviveEntity).
 *
 * Why the toggle is server-side (client command), not in pmove: lying
 * down needs checks only the server can make (cooldown, objective,
 * class, match pause) and a death animation chosen by the server's
 * animation conditions. The client predicts one command late (it
 * receives the flag with the next snapshot) — the same one-snapshot
 * correction every server-side state change has (knockback, revive);
 * no prediction error remains afterwards because pmove behaves
 * identically on both sides once the flag is known.
 *
 * Getting up by jump/fire is also decided here, BEFORE Pmove of that
 * command: the server clears the flag and sets the stock get-up lock in
 * the same step, so the command that triggered it already moves nobody
 * on either side (locked vs. flagged — both zero the movement).
 *
 * Cup lock: vg_fun_playdead defaults to 0 and vg_Fun_GetInt returns 0
 * with vg_fun 0, so the command refuses and EF_VG_PLAYDEAD is never set;
 * every pmove/cgame branch tests the flag and therefore never runs.
 *
 * Clean-room note: play dead exists in Jaymod, ETPub, NoQuarter and
 * N!tmod (/playdead). Only their public behaviour description was used;
 * the implementation is ours, with stock animations only (no new asset).
 */

#include "g_vg_fun_d.h"
#include "bg_vg_i18n.h"           /* vg_Tr: translatable player texts (docs/I18N.md) */

/**
 * @brief Stand a play-dead player up.
 * @param[in] withAnim qtrue = stock revive animation + movement lock of
 *            vg_fun_playdead_getup ms (normal get-up), qfalse = at once
 *            (death, feature switched off without anim).
 */
static void vg_PD_GetUp(gentity_t *ent, qboolean withAnim, const char *why)
{
	gclient_t *cl = ent->client;
	trace_t   tr;
	vec3_t    maxs;
	int       getupMs = vg_FunD_Cfg()->pdGetupMs;

	if (!(cl->ps.eFlags & EF_VG_PLAYDEAD))
	{
		return;
	}
	cl->ps.eFlags &= ~EF_VG_PLAYDEAD;

	/* Cooldown starts when the player is up again, so a long lie does
	 * not "pre-pay" the next one. */
	cl->vgPlayDeadNextUse = level.time + vg_FunD_Cfg()->pdCooldownSec * 1000;

	if (ent->health <= 0)
	{
		/* Dying: player_die plays the real death animation next. */
		return;
	}

	/* Room to stand? The flagged box was the 24-unit corpse box; if the
	 * standing box does not fit (lying under a table) get up crouched,
	 * the same fallback ReviveEntity uses. PM_CheckDuck then stands the
	 * player up by itself as soon as there is room. */
	VectorCopy(cl->ps.maxs, maxs);
	trap_Trace(&tr, cl->ps.origin, cl->ps.mins, maxs, cl->ps.origin, ent->s.number, MASK_PLAYERSOLID);
	if (tr.allsolid || tr.startsolid)
	{
		cl->ps.pm_flags |= PMF_DUCKED;
	}

	if (withAnim && getupMs > 0)
	{
		/* Stock revive: get-up animation + movement/view lock. pmove's
		 * PM_DropTimers counts pm_time down and clears the lock, on the
		 * server and in the client's prediction alike. */
		BG_AnimScriptEvent(&cl->ps, cl->pers.character->animModelInfo, ANIM_ET_REVIVE, qfalse);
		cl->ps.pm_flags |= PMF_TIME_LOCKPLAYER;
		cl->ps.pm_time   = getupMs;
	}
	else
	{
		/* Instant: drop the death animation timers so PM_Footsteps picks
		 * the idle animation on the very next command. */
		cl->ps.legsTimer  = 0;
		cl->ps.torsoTimer = 0;
	}

	if (g_developer.integer)
	{
		G_Printf("VG_PlayDead: up client=%d why=%s anim=%d after=%dms\n",
		         ent->s.number, why, (withAnim && getupMs > 0) ? 1 : 0,
		         level.time - cl->vgPlayDeadStart);
	}
}

/**
 * @brief Why ent can not lie down now; NULL when he can. The texts are
 *        vg_Tr segments (translated by the client).
 */
static const char *vg_PD_Refusal(gentity_t *ent)
{
	gclient_t           *cl  = ent->client;
	const vg_fund_cfg_t *cfg = vg_FunD_Cfg();

	if (cl->sess.sessionTeam != TEAM_AXIS && cl->sess.sessionTeam != TEAM_ALLIES)
	{
		return vg_Tr("^7You can not play dead as a spectator.");
	}
	if (ent->health <= 0 || cl->ps.pm_type != PM_NORMAL || (cl->ps.pm_flags & PMF_LIMBO))
	{
		return vg_Tr("^7You can only play dead while alive.");
	}
	if (level.match_pause != PAUSE_NONE)
	{
		return vg_Tr("^7Not while the match is paused.");
	}
	if (!vg_FunDCore_ClassAllowed(cfg->pdClasses, cl->sess.playerType))
	{
		return vg_Tr("^7Your class can not play dead on this server.");
	}
	if (cl->vgPlayDeadNextUse > level.time)
	{
		return vg_Tr("^7You can play dead again in %d s.", (cl->vgPlayDeadNextUse - level.time + 999) / 1000);
	}
	if (!cfg->pdObjective && (cl->ps.powerups[PW_REDFLAG] || cl->ps.powerups[PW_BLUEFLAG]))
	{
		return vg_Tr("^7Not while carrying an objective.");
	}
	/* Stance and situation: on the ground, not prone (the prone box and
	 * legs entity would fight the corpse box), not on a ladder, not
	 * swimming, not mounted on an MG/tank/AA gun, not in the stock
	 * get-up lock. */
	if (cl->ps.groundEntityNum == ENTITYNUM_NONE || (cl->ps.pm_flags & PMF_LADDER) || ent->waterlevel > 1)
	{
		return vg_Tr("^7You must stand on the ground to play dead.");
	}
	if ((cl->ps.eFlags & (EF_PRONE | EF_PRONE_MOVING)) || BG_PlayerMounted(cl->ps.eFlags)
	    || cl->ps.persistant[PERS_HWEAPON_USE] || (cl->ps.pm_flags & PMF_TIME_LOCKPLAYER))
	{
		return vg_Tr("^7You can not play dead right now (prone, mounted or getting up).");
	}
	/* Weapon: idle and not cooking a grenade. pmove does not run
	 * PM_Weapon while the flag is set, so a weapon in the middle of a
	 * reload/fire/switch would freeze in that state, and a cooked
	 * grenade would never go off. Scoped rifles and set weapons
	 * (mortar, MG bipod) change the view/stance and are refused too. */
	if (cl->ps.weaponstate != WEAPON_READY || cl->ps.weaponDelay || cl->ps.grenadeTimeLeft
	    || (GetWeaponTableData(cl->ps.weapon)->type & (WEAPON_TYPE_SCOPED | WEAPON_TYPE_SET)))
	{
		return vg_Tr("^7Lower your weapon first (no reload, scope or grenade in hand).");
	}
	return NULL;
}

/**
 * @brief Lie down: set the flag and start a stock death animation.
 */
static void vg_PD_LieDown(gentity_t *ent)
{
	gclient_t *cl = ent->client;
	vec3_t    angles;

	/* Level the view (pitch 0, keep yaw), as player_die does for a real
	 * corpse: pmove freezes the view while the flag is set, and a body
	 * "looking" up or down would look wrong in the third-person model. */
	VectorSet(angles, 0.0f, cl->ps.viewangles[YAW], 0.0f);
	SetClientViewAngle(ent, angles);

	cl->ps.eFlags   |= EF_VG_PLAYDEAD;
	cl->ps.eFlags   &= ~EF_ZOOMING;
	cl->ps.leanf     = 0.0f;
	cl->ps.velocity[0] = 0.0f;
	cl->ps.velocity[1] = 0.0f;
	cl->vgPlayDeadStart = level.time;

	/* The death animation is picked by the stock animation script from
	 * the "enemy position" condition (front / back) — player_die sets it
	 * from the killer; here there is no killer, so a coin flip gives
	 * both the forward and the backward fall. The weapon condition keeps
	 * whatever the player holds. ANIM_ET_DEATH ignores its own legs /
	 * torso timers, so it always starts. */
	BG_UpdateConditionValue(ent->s.number, ANIM_COND_ENEMY_POSITION, 0, qfalse);
	BG_UpdateConditionValue(ent->s.number, ANIM_COND_ENEMY_POSITION,
	                        (rand() & 1) ? POSITION_INFRONT : POSITION_BEHIND, qtrue);
	BG_AnimScriptEvent(&cl->ps, cl->pers.character->animModelInfo, ANIM_ET_DEATH, qfalse);

	CP(va("cpm \"%s\n\"", vg_Tr("^7You are playing dead. Jump or fire to get up.")));

	if (g_developer.integer)
	{
		G_Printf("VG_PlayDead: down client=%d legsAnim=%d torsoAnim=%d\n",
		         ent->s.number, cl->ps.legsAnim & ~ANIM_TOGGLEBIT, cl->ps.torsoAnim & ~ANIM_TOGGLEBIT);
	}
}

void vg_FunPD_Toggle(gentity_t *ent, qboolean fromTest)
{
	const char *why;

	if (!ent->client)
	{
		return;
	}

	if (!vg_FunD_Cfg()->pdOn)
	{
		if (fromTest)
		{
			G_Printf("VG_PlayDead: refused client=%d: feature off\n", ent->s.number);
		}
		CP(va("print \"%s\n\"", vg_Tr("Play dead is disabled on this server (fun mode feature: vg_fun 1 + vg_fun_playdead 1).")));
		return;
	}

	/* Second press: get up, if the minimum time has passed. */
	if (ent->client->ps.eFlags & EF_VG_PLAYDEAD)
	{
		if (vg_FunDCore_PlaydeadState(level.time, ent->client->vgPlayDeadStart,
		                              vg_FunD_Cfg()->pdMinMs, vg_FunD_Cfg()->pdMaxSec) == VG_PD_STAY)
		{
			CP(va("cpm \"%s\n\"", vg_Tr("^7Stay down a moment longer.")));
			return;
		}
		vg_PD_GetUp(ent, qtrue, "command");
		return;
	}

	why = vg_PD_Refusal(ent);
	if (why)
	{
		if (fromTest || g_developer.integer)
		{
			G_Printf("VG_PlayDead: refused client=%d: %s\n", ent->s.number, vg_TrEnglish(why));
		}
		CP(va("cpm \"%s\n\"", why));
		return;
	}
	vg_PD_LieDown(ent);
}

void vg_PlayDead_Cmd(gentity_t *ent, unsigned int dwCommand, int value)
{
	(void)dwCommand;
	(void)value;
	vg_FunPD_Toggle(ent, qfalse);
}

void vg_FunPD_PreMove(gentity_t *ent, usercmd_t *ucmd)
{
	gclient_t     *cl = ent->client;
	vg_pd_state_t st;
	qboolean      pressed;

	if (!(cl->ps.eFlags & EF_VG_PLAYDEAD))
	{
		return;
	}

	/* Things that end the act at once, without the get-up animation:
	 * death (player_die also clears), limbo, spectator. */
	if (ent->health <= 0 || cl->ps.pm_type != PM_NORMAL || cl->sess.sessionTeam == TEAM_SPECTATOR)
	{
		vg_PD_GetUp(ent, qfalse, "state");
		return;
	}
	/* Picked up an objective while lying (touched it): not allowed with
	 * vg_fun_playdead_objective 0, the carrier must be visible. */
	if (!vg_FunD_Cfg()->pdObjective && (cl->ps.powerups[PW_REDFLAG] || cl->ps.powerups[PW_BLUEFLAG]))
	{
		vg_PD_GetUp(ent, qtrue, "objective");
		return;
	}

	st = vg_FunDCore_PlaydeadState(level.time, cl->vgPlayDeadStart,
	                               vg_FunD_Cfg()->pdMinMs, vg_FunD_Cfg()->pdMaxSec);
	if (st == VG_PD_FORCE_GET_UP)
	{
		vg_PD_GetUp(ent, qtrue, "maxtime");
		return;
	}
	if (st != VG_PD_MAY_GET_UP)
	{
		return;
	}

	/* Jump or fire, as a new press (edge against the previous command):
	 * a player who still holds jump/fire from before lying down does
	 * not pop up the moment the minimum time is over. */
	pressed = ((ucmd->upmove > 0 && cl->pers.oldcmd.upmove <= 0)
	           || ((ucmd->buttons & BUTTON_ATTACK) && !(cl->pers.oldcmd.buttons & BUTTON_ATTACK)))
	          ? qtrue : qfalse;
	if (pressed)
	{
		vg_PD_GetUp(ent, qtrue, "button");
	}
}

void vg_FunPD_PlayerDie(gentity_t *ent)
{
	/* Shot while playing dead: the real death follows. No get-up, the
	 * flag just goes so pmove/cgame treat the corpse as a stock corpse. */
	if (ent->client->ps.eFlags & EF_VG_PLAYDEAD)
	{
		ent->client->ps.eFlags &= ~EF_VG_PLAYDEAD;
		if (g_developer.integer)
		{
			G_Printf("VG_PlayDead: died while playing dead client=%d\n", ent->s.number);
		}
	}
}

void vg_FunPD_FeatureOff(void)
{
	int i;

	for (i = 0; i < level.maxclients; i++)
	{
		gentity_t *ent = &g_entities[i];

		if (ent->inuse && ent->client && (ent->client->ps.eFlags & EF_VG_PLAYDEAD))
		{
			vg_PD_GetUp(ent, qtrue, "featureoff");
		}
	}
}

qboolean vg_FunPD_IsDown(gentity_t *ent)
{
	/* Only the flag: it is set exclusively by vg_PD_LieDown (fun mode,
	 * feature on) and cleared on get-up, death, spawn and feature-off, so
	 * no cvar check is needed here and cup mode always gets qfalse. */
	return (ent && ent->client && (ent->client->ps.eFlags & EF_VG_PLAYDEAD)) ? qtrue : qfalse;
}

qboolean vg_FunD_LooksDead(gentity_t *ent)
{
	/* Omni-bot interface (GetEntityFlags): a play-dead enemy is reported
	 * as dead, so bots walk past him like human players are meant to.
	 * Off with vg_fun_playdead_bots 0 (bots then keep shooting, they
	 * "see through" the act). Cup: the flag is never set. */
	return (ent && ent->client && (ent->client->ps.eFlags & EF_VG_PLAYDEAD)
	        && vg_FunD_Cfg()->pdOn && vg_FunD_Cfg()->pdFoolBots) ? qtrue : qfalse;
}

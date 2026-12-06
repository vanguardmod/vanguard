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
 * g_vg_fun_poison.c — fun mode "poison syringes" (vg_fun_poison).
 *
 * A medic who hits a living enemy with his syringe poisons him: the
 * victim loses vg_fun_poison_damage HP every vg_fun_poison_interval ms
 * for vg_fun_poison_duration s (0 = until cured or dead). Health packs,
 * health cabinets and adrenaline cure it (vg_fun_poison_cure bits). A
 * poison kill is credited to the medic.
 *
 * Where it hooks in
 * -----------------
 *   - g_weapon.c Weapon_Syringe: vg_FunD_Syringe runs first. The stock
 *     syringe trace deliberately ignores enemy players (it looks for
 *     wounded team mates behind them), so this file does its own trace
 *     with the same muzzle point (CalcMuzzlePointForActivate) and the
 *     antilag G_HistoricalTrace a revive uses. Only when that trace's
 *     first hit is a living enemy does the poison take the shot;
 *     otherwise the stock revive/heal code runs unchanged.
 *   - g_active.c ClientThink_real (via vg_FunD_PreMove): the ticks.
 *   - g_items.c Pickup_Health, g_trigger.c heal_touch,
 *     g_weapon.c Weapon_AdrenalineSyringe: vg_FunD_PoisonCure.
 *   - player_die (via vg_FunD_PlayerDie): ends the poison.
 * State lives in gclient_t (vgPoison*), so ClientSpawn's memset ends it
 * on every respawn and revive without extra code.
 *
 * Means of death: MOD_SYRINGE, the stock syringe MOD. It already exists
 * in every table that mirrors meansOfDeath_t (bg_misc.c modTable, cgame
 * obituaries, Lua, Omni-bot), so a poison kill prints "<victim> was
 * killed by <medic>" and needs no client change. A new MOD_POISON was
 * rejected for the same reason the goomba stomp reuses MOD_CRUSH
 * (g_vg_funmods.c): the enum is mirrored in all those places. Side
 * effect worth knowing: g_match.c leaves MOD_SYRINGE out of the
 * damage/kill statistics (it was never a damaging MOD), so poison
 * damage does not show in +stats; the kill itself counts in the score.
 *
 * Point-less damage: the ticks call G_Damage with point NULL. The
 * multi-region hitbox gate (g_combat.c) needs a point, so poison always
 * hits — there is no body region to aim at. Consequences: with
 * vg_fun_headshotonly poison does nothing (it is not a head hit), with
 * vg_fun_instagib the first tick kills.
 *
 * Effects: the stock pain feedback (pain sound, red screen flash, view
 * kick) comes with every tick's G_Damage by itself. While the poison
 * runs, the victim's playerState carries STAT_VG_POISONED (bg_public.h)
 * and cgame draws a green screen-edge vignette (cg_vg_poison.c, client
 * cvar cg_vg_poisonVignette; artwork "Poison vignette: wahke"). On top, optional
 * texts (vg_fun_poison_effects) and a slowdown (vg_fun_poison_slow,
 * through ps.speed like hurt speed). Skipped on purpose (catalogue
 * notes): screen turning upside down and "no attack" — frustrating, and
 * "no attack" would need prediction work for little fun.
 *
 * Cup lock: vg_fun_poison defaults to 0 (vg_Fun_GetInt returns 0 with
 * vg_fun 0): vg_FunD_Syringe returns qfalse at once and the stock
 * syringe runs byte-identical; no victim is ever poisoned.
 *
 * Clean-room note: poison syringes exist in ETPub, Jaymod, N!tmod,
 * NoQuarter and silEnT. Only their public behaviour descriptions were
 * used; the code is ours, with stock assets only.
 */

#include "g_vg_fun_d.h"
#include "bg_vg_i18n.h"           /* vg_Tr: translatable player texts (docs/I18N.md) */

/**
 * @brief End the poison of ent (no message).
 */
static void vg_PO_Clear(gentity_t *ent, const char *why)
{
	gclient_t *cl = ent->client;

	if (!cl->vgPoisonAttacker)
	{
		return;
	}
	if (g_developer.integer)
	{
		G_Printf("VG_Poison: end victim=%d attacker=%d why=%s health=%d\n",
		         ent->s.number, cl->vgPoisonAttacker - 1, why, ent->health);
	}
	cl->vgPoisonAttacker = 0;
	cl->vgPoisonEnd      = 0;
	cl->vgPoisonNextTick = 0;
	/* Tell cgame the poison is over: it fades the vignette out
	 * (cg_vg_poison.c). Every end of the poison passes through here
	 * (expiry, cure, death, feature off); ClientSpawn's memset covers
	 * respawn and revive. */
	cl->ps.stats[STAT_PS_FLAGS] &= ~STAT_VG_POISONED;
}

qboolean vg_FunPO_Inject(gentity_t *medic, gentity_t *victim)
{
	const vg_fund_cfg_t *cfg = vg_FunD_Cfg();
	gclient_t           *vc;

	if (!cfg->poOn || !medic->client || !victim->client)
	{
		return qfalse;
	}
	vc = victim->client;

	/* Living, playing enemy without spawn shield. Disguised covert ops
	 * are still enemies (a medic who "sees through" the disguise may
	 * poison him). */
	if (medic->health <= 0 || victim->health <= 0 || victim == medic
	    || vc->ps.pm_type != PM_NORMAL
	    || vc->sess.sessionTeam == TEAM_SPECTATOR
	    || OnSameTeam(medic, victim)
	    || vc->ps.powerups[PW_INVULNERABLE])
	{
		return qfalse;
	}
	/* Anti-spam: one injection per vg_fun_poison_cooldown ms per medic. */
	if (medic->client->vgPoisonNextInject > level.time)
	{
		return qfalse;
	}
	medic->client->vgPoisonNextInject = level.time + cfg->poCooldownMs;

	/* (Re)start the poison: a second injection refreshes the timer and
	 * takes over the credit (the last medic gets the kill). */
	vc->vgPoisonAttacker = medic->s.number + 1;
	/* Who exactly: the slot can change hands and the medic can switch
	 * teams while the poison runs (see the credit check in the tick). */
	vc->vgPoisonAttackerConnect = medic->client->pers.connectTime;
	vc->vgPoisonAttackerTeam    = medic->client->sess.sessionTeam;
	vc->vgPoisonEnd      = cfg->poDurationSec > 0 ? level.time + cfg->poDurationSec * 1000 : 0;
	vc->vgPoisonNextTick = level.time + cfg->poIntervalMs;
	/* Client signal for the poison screen vignette (bg_public.h
	 * STAT_VG_POISONED): the victim's cgame fades it in, and so does
	 * the cgame of everybody spectating him. Cleared in vg_PO_Clear. */
	vc->ps.stats[STAT_PS_FLAGS] |= STAT_VG_POISONED;

	/* Syringe accuracy: an injection is a hit, like a revive. */
	if (g_gamestate.integer == GS_PLAYING)
	{
		medic->client->sess.aWeaponStats[WS_SYRINGE].hits++;
	}

	if (cfg->poEffects & VG_POISON_FX_VICTIM_HINT)
	{
		trap_SendServerCommand(victim - g_entities,
		                       va("cp \"%s\"", vg_Tr("^1You have been poisoned by %s^1! ^7Find a health pack.", medic->client->pers.netname)));
	}
	if (cfg->poEffects & VG_POISON_FX_ATTACKER_MSG)
	{
		trap_SendServerCommand(medic - g_entities,
		                       va("cpm \"%s\n\"", vg_Tr("^7You poisoned %s^7.", vc->pers.netname)));
	}

	if (g_developer.integer)
	{
		G_Printf("VG_Poison: inject medic=%d victim=%d damage=%d interval=%d duration=%d\n",
		         medic->s.number, victim->s.number, cfg->poDamage, cfg->poIntervalMs, cfg->poDurationSec);
	}
	return qtrue;
}

qboolean vg_FunD_Syringe(gentity_t *medic)
{
	const vg_fund_cfg_t *cfg = vg_FunD_Cfg();
	vec3_t              fwd, rt, upv, muzzle, end;
	trace_t             tr;
	gentity_t           *victim;
	int                 clipIndex;

	if (!cfg->poOn || !medic->client)
	{
		return qfalse;     /* stock syringe */
	}

	/* Same muzzle point as the stock syringe, but a trace that does NOT
	 * skip enemies; antilag-corrected like the revive trace. */
	AngleVectors(medic->client->ps.viewangles, fwd, rt, upv);
	CalcMuzzlePointForActivate(medic, fwd, rt, upv, muzzle);
	VectorMA(muzzle, (float)cfg->poRange, fwd, end);
	G_HistoricalTrace(medic, &tr, muzzle, NULL, NULL, end, medic->s.number, MASK_SHOT);

	if (tr.fraction == 1.0f || tr.entityNum < 0 || tr.entityNum >= MAX_CLIENTS)
	{
		return qfalse;     /* no player in front: stock code (revive behind etc.) */
	}
	victim = &g_entities[tr.entityNum];
	if (!victim->client || victim->health <= 0 || OnSameTeam(medic, victim))
	{
		return qfalse;     /* team mate or body: stock revive / heal */
	}

	/* A living enemy: the poison takes this shot. The stock code took
	 * one syringe from the clip before calling Weapon_Syringe and gives
	 * it back on a miss; we do the same when the shot had no effect
	 * (cooldown, spawn shield) or when injections are free. */
	clipIndex = GetWeaponTableData(WP_MEDIC_SYRINGE)->clipIndex;
	if (!vg_FunPO_Inject(medic, victim) || !cfg->poAmmo)
	{
		medic->client->ps.ammoclip[clipIndex] += 1;
	}
	return qtrue;
}

void vg_FunPO_PreMove(gentity_t *ent)
{
	const vg_fund_cfg_t *cfg = vg_FunD_Cfg();
	gclient_t           *cl  = ent->client;
	gentity_t           *attacker;
	int                 dmg;

	if (!cl->vgPoisonAttacker)
	{
		return;
	}
	/* Feature switched off (or the server went back to cup mode on a
	 * map restart, which also respawns everybody): stop silently. */
	if (!cfg->poOn)
	{
		vg_PO_Clear(ent, "featureoff");
		return;
	}
	if (ent->health <= 0 || cl->ps.pm_type != PM_NORMAL)
	{
		vg_PO_Clear(ent, "dead");
		return;
	}
	if (vg_FunDCore_PoisonExpired(level.time, cl->vgPoisonEnd))
	{
		vg_PO_Clear(ent, "expired");
		CP(va("cpm \"%s\n\"", vg_Tr("^7The poison has worn off.")));
		return;
	}
	/* A paused match freezes the poison (vg_FunPO_Frame moves the
	 * timers on, once per server frame). */
	if (level.match_pause != PAUSE_NONE)
	{
		return;
	}
	if (level.time < cl->vgPoisonNextTick)
	{
		return;
	}
	/* Schedule from the planned time, not from now, so the rhythm does
	 * not drift with the client's command rate; but never fall behind
	 * by more than one tick (a lagged client gets no burst of ticks). */
	cl->vgPoisonNextTick += cfg->poIntervalMs;
	if (cl->vgPoisonNextTick <= level.time)
	{
		cl->vgPoisonNextTick = level.time + cfg->poIntervalMs;
	}

	dmg = vg_FunDCore_PoisonTickDamage(ent->health, cfg->poDamage, cfg->poLethal);
	if (dmg <= 0)
	{
		return;
	}

	/* Credit: the medic if he is still on the server, still the same
	 * person in that slot (connect time) and still on the team he
	 * poisoned from; else the world (the poison keeps working, it just
	 * credits nobody). Without the last two checks a newcomer in the
	 * medic's old slot got the kill, and a medic who switched to the
	 * victim's team made the poison death a teamkill (complaint, auto
	 * kick) or, with friendly fire off, harmless (QA review v0.13.0). */
	attacker = &g_entities[cl->vgPoisonAttacker - 1];
	if (!attacker->inuse || !attacker->client
	    || !vg_FunDCore_PoisonCredit(attacker->client->pers.connected == CON_CONNECTED,
	                                 attacker->client->pers.connectTime, cl->vgPoisonAttackerConnect,
	                                 (int)attacker->client->sess.sessionTeam, cl->vgPoisonAttackerTeam))
	{
		attacker = &g_entities[ENTITYNUM_WORLD];
	}

	if (g_developer.integer)
	{
		G_Printf("VG_Poison: tick victim=%d attacker=%d damage=%d health=%d\n",
		         ent->s.number, (int)(attacker - g_entities), dmg, ent->health);
	}
	G_Damage(ent, attacker, attacker, NULL, NULL, dmg, DAMAGE_NO_KNOCKBACK, MOD_SYRINGE);

	if ((cfg->poEffects & VG_POISON_FX_TICK_HINT) && ent->health > 0 && cl->vgPoisonEnd)
	{
		CP(va("cpm \"%s\n\"", vg_Tr("^1Poisoned^7: %d s left.", (cl->vgPoisonEnd - level.time + 999) / 1000)));
	}
}

void vg_FunPO_Frame(void)
{
	int i;

	/* Pause: level.time keeps running while a match is paused, so the
	 * poison end and next tick are pushed by this frame's length, once
	 * per server frame (not per usercmd: ClientThink_real may run
	 * several times per frame for one client). The victim therefore
	 * loses no poison time and takes no damage during the pause. */
	if (level.match_pause == PAUSE_NONE)
	{
		return;
	}
	for (i = 0; i < level.maxclients; i++)
	{
		gclient_t *cl = &level.clients[i];

		if (cl->pers.connected == CON_CONNECTED && cl->vgPoisonAttacker)
		{
			cl->vgPoisonNextTick += level.frameTime;
			if (cl->vgPoisonEnd)
			{
				cl->vgPoisonEnd += level.frameTime;
			}
		}
	}
}

void vg_FunPO_PlayerDie(gentity_t *ent)
{
	vg_PO_Clear(ent, "died");
}

float vg_FunPO_SpeedScale(gentity_t *ent)
{
	if (ent->client->vgPoisonAttacker && vg_FunD_Cfg()->poOn)
	{
		return vg_FunD_Cfg()->poSlow;
	}
	return 1.0f;
}

void vg_FunD_PoisonCure(gentity_t *ent, int source)
{
	if (!ent || !ent->client || !ent->client->vgPoisonAttacker)
	{
		return;
	}
	if (!(vg_FunD_Cfg()->poCure & source))
	{
		return;
	}
	vg_PO_Clear(ent, source == VG_POISON_CURE_HEALTHPACK ? "healthpack"
	            : (source == VG_POISON_CURE_CABINET ? "cabinet" : "adrenaline"));
	CP(va("cpm \"%s\n\"", vg_Tr("^2You have been cured of the poison.")));
}

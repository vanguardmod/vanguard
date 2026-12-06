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
 * g_vg_fun_d.c — glue of the fun-mode feature group "D": play dead,
 * poison syringes, dog tags, hurt speed (health-based slowdown).
 *
 * This file owns:
 *   - the cvar registrations (vg_FunD_RegisterCvars, one call from
 *     vg_Fun_Init),
 *   - the per-frame cache (vg_FunD_Refresh, one call from G_RunFrame),
 *   - the join line / vg_funinfo / vg_status entries (vg_FunD_AddInfo,
 *     one call from vg_FM_BuildActiveList),
 *   - the two per-client hooks that dispatch to the features
 *     (vg_FunD_PreMove from ClientThink_real, vg_FunD_PlayerDie from
 *     player_die),
 *   - the developer test command vg_fund_test (server console / rcon,
 *     only with developer 1) that the headless tests use to drive the
 *     features with bots, which can not send client commands.
 *
 * Why the hooks are so thin: four agents add fun features to the same
 * stock files in parallel. Each stock file gets exactly one call per
 * group; all logic lives in the group's own files (the convention the
 * fun agents agreed on, see the review notes of the v0.13.0 PRs).
 *
 * Cup lock: every value is read through vg_Fun_GetInt/GetFloat, which
 * return the cup default whenever vg_fun is 0. All cup defaults are
 * "off", so on a cup server every hook returns at its first test and
 * the stock code paths run byte-identical.
 */

#include "g_vg_fun_d.h"
#include "bg_vg_i18n.h"           /* vg_Tr: translatable player texts (docs/I18N.md) */

/** The settings of the current server frame, see vg_fund_cfg_t. */
static vg_fund_cfg_t s_fd;

/** Was play dead / dog tags on in the previous frame? Used to clean up
 *  (stand everybody up, remove lying tags) the moment an admin switches
 *  a feature off, instead of leaving players stuck on the floor. */
static qboolean s_fdPrevPlaydead;

const vg_fund_cfg_t *vg_FunD_Cfg(void)
{
	return &s_fd;
}

/* ------------------------------------------------------------------ */
/* Cvars                                                              */
/* ------------------------------------------------------------------ */

void vg_FunD_RegisterCvars(void)
{
	/* Play dead (g_vg_fun_playdead.c). Toggle with the client command
	 * vg_playdead. Getting up: jump, fire or vg_playdead again once
	 * _mintime ms have passed; automatically after _maxtime s.
	 *   _classes    class bitmask like vg_fun_doublejump_classes (0 = all)
	 *   _mintime    ms lying before getting up is allowed (0..10000)
	 *   _maxtime    s until the automatic get-up (0 = never, 0..300)
	 *   _cooldown   s after getting up before the next use (0..120)
	 *   _getup      ms the get-up (stock revive animation) locks
	 *               movement (0 = stand up at once, 0..3000)
	 *   _objective  1 = objective carriers may play dead too
	 *   _bots       1 = Omni-bots treat a play-dead enemy as dead */
	vg_Fun_RegisterCvar("vg_fun_playdead",            "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_playdead_classes",    "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_playdead_mintime",    "1000", CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_playdead_maxtime",    "30",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_playdead_cooldown",   "5",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_playdead_getup",      "1200", CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_playdead_objective",  "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_playdead_bots",       "1",    CVAR_ARCHIVE);

	/* Poison syringes (g_vg_fun_poison.c). A medic's syringe on a
	 * living enemy poisons him: _damage every _interval ms for
	 * _duration s (0 = until cured or dead).
	 *   _lethal    1 = the poison can kill, 0 = it stops at 1 HP
	 *   _cure      bitmask: 1 health packs, 2 health cabinets,
	 *              4 adrenaline (default 7 = all)
	 *   _cooldown  ms per medic between two injections (250..10000)
	 *   _ammo      1 = an injection uses up a syringe (0 = free)
	 *   _range     reach in units (32..128, stock syringe 64)
	 *   _effects   bitmask: 1 hint to the victim, 2 message to the
	 *              medic, 4 popup per tick (default 3)
	 *   _slow      speed factor while poisoned (0.3..1.0, 1 = off) */
	vg_Fun_RegisterCvar("vg_fun_poison",              "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_poison_damage",       "5",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_poison_interval",     "1000", CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_poison_duration",     "10",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_poison_lethal",       "1",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_poison_cure",         "7",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_poison_cooldown",     "1000", CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_poison_ammo",         "1",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_poison_range",        "64",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_poison_effects",      "3",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_poison_slow",         "1.0",  CVAR_ARCHIVE);

	/* Dog tags (g_vg_fun_dogtags.c). A player killed by an enemy drops
	 * a tag; the enemy team collects it ("kill confirmed"), his own team
	 * can deny it.
	 *   _lifetime  s a tag lies around (5..300)
	 *   _max       tags on the map at once, the oldest goes (1..128)
	 *   _xp        battle-sense XP per confirmed tag (0..20)
	 *   _deny      1 = team mates of the victim (and the victim himself,
	 *              decided v0.13.0: walking back is the counter-play) can
	 *              pick it up (deny)
	 *   _revive    1 = reviving the victim removes his tag
	 *   _announce  bitmask: 1 collector, 2 victim, 4 everybody (default 3)
	 *   _anydeath  1 = also drop on suicides, team kills, world deaths */
	vg_Fun_RegisterCvar("vg_fun_dogtags",             "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_dogtags_lifetime",    "30",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_dogtags_max",         "64",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_dogtags_xp",          "1",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_dogtags_deny",        "1",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_dogtags_revive",      "1",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_dogtags_announce",    "3",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_dogtags_anydeath",    "0",    CVAR_ARCHIVE);

	/* Hurt speed (g_vg_fun_hurtspeed.c): below _start % of max health
	 * a player gets slower, linearly down to _floor at 0 HP.
	 *   _classes   class bitmask (0 = all) */
	vg_Fun_RegisterCvar("vg_fun_hurtspeed",           "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_hurtspeed_start",     "50",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_hurtspeed_floor",     "0.6",  CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_hurtspeed_classes",   "0",    CVAR_ARCHIVE);
}

/* ------------------------------------------------------------------ */
/* Per-frame cache                                                    */
/* ------------------------------------------------------------------ */

void vg_FunD_Refresh(void)
{
	s_fd.pdOn          = vg_Fun_GetInt("vg_fun_playdead", 0) ? qtrue : qfalse;
	s_fd.pdClasses     = vg_Fun_GetInt("vg_fun_playdead_classes", 0);
	s_fd.pdMinMs       = vg_FunDCore_ClampInt(vg_Fun_GetInt("vg_fun_playdead_mintime", 1000), 0, 10000);
	s_fd.pdMaxSec      = vg_FunDCore_ClampInt(vg_Fun_GetInt("vg_fun_playdead_maxtime", 30), 0, 300);
	s_fd.pdCooldownSec = vg_FunDCore_ClampInt(vg_Fun_GetInt("vg_fun_playdead_cooldown", 5), 0, 120);
	s_fd.pdGetupMs     = vg_FunDCore_ClampInt(vg_Fun_GetInt("vg_fun_playdead_getup", 1200), 0, 3000);
	s_fd.pdObjective   = vg_Fun_GetInt("vg_fun_playdead_objective", 0) ? qtrue : qfalse;
	s_fd.pdFoolBots    = vg_Fun_GetInt("vg_fun_playdead_bots", 1) ? qtrue : qfalse;

	/* The poison weapon war (vg_fun_weaponwar poison, g_vg_funmods.c)
	 * switches the poison on by itself: a syringe-only war without
	 * poison would be a war nobody can hurt anybody in. Every other
	 * poison setting (damage, interval, cure, ...) still comes from its
	 * own cvars. The war mode is cup-locked like vg_fun_poison. Read
	 * from the funmods cache, which G_RunFrame refreshes just before
	 * this one (vg_FunMods_Refresh, then vg_FunD_Refresh). */
	s_fd.poOn          = (vg_Fun_GetInt("vg_fun_poison", 0) || vg_FunWeaponWar_Mode() == VG_WW_POISON) ? qtrue : qfalse;
	s_fd.poDamage      = vg_FunDCore_ClampInt(vg_Fun_GetInt("vg_fun_poison_damage", 5), 1, 50);
	s_fd.poIntervalMs  = vg_FunDCore_ClampInt(vg_Fun_GetInt("vg_fun_poison_interval", 1000), 250, 5000);
	s_fd.poDurationSec = vg_FunDCore_ClampInt(vg_Fun_GetInt("vg_fun_poison_duration", 10), 0, 120);
	s_fd.poLethal      = vg_Fun_GetInt("vg_fun_poison_lethal", 1) ? qtrue : qfalse;
	s_fd.poCure        = vg_FunDCore_ClampInt(vg_Fun_GetInt("vg_fun_poison_cure", 7), 0, 7);
	s_fd.poCooldownMs  = vg_FunDCore_ClampInt(vg_Fun_GetInt("vg_fun_poison_cooldown", 1000), 250, 10000);
	s_fd.poAmmo        = vg_Fun_GetInt("vg_fun_poison_ammo", 1) ? qtrue : qfalse;
	s_fd.poRange       = vg_FunDCore_ClampInt(vg_Fun_GetInt("vg_fun_poison_range", 64), 32, 128);
	s_fd.poEffects     = vg_FunDCore_ClampInt(vg_Fun_GetInt("vg_fun_poison_effects", 3), 0, 7);
	s_fd.poSlow        = vg_FunDCore_ClampFloat(vg_Fun_GetFloat("vg_fun_poison_slow", 1.0f), 0.3f, 1.0f);

	s_fd.dtOn            = vg_Fun_GetInt("vg_fun_dogtags", 0) ? qtrue : qfalse;
	s_fd.dtLifetimeSec   = vg_FunDCore_ClampInt(vg_Fun_GetInt("vg_fun_dogtags_lifetime", 30), 5, 300);
	s_fd.dtMax           = vg_FunDCore_ClampInt(vg_Fun_GetInt("vg_fun_dogtags_max", 64), 1, 128);
	s_fd.dtXp            = vg_FunDCore_ClampInt(vg_Fun_GetInt("vg_fun_dogtags_xp", 1), 0, 20);
	s_fd.dtDeny          = vg_Fun_GetInt("vg_fun_dogtags_deny", 1) ? qtrue : qfalse;
	s_fd.dtReviveRemoves = vg_Fun_GetInt("vg_fun_dogtags_revive", 1) ? qtrue : qfalse;
	s_fd.dtAnnounce      = vg_FunDCore_ClampInt(vg_Fun_GetInt("vg_fun_dogtags_announce", 3), 0, 7);
	s_fd.dtAnyDeath      = vg_Fun_GetInt("vg_fun_dogtags_anydeath", 0) ? qtrue : qfalse;

	s_fd.hsOn       = vg_Fun_GetInt("vg_fun_hurtspeed", 0) ? qtrue : qfalse;
	s_fd.hsStartPct = vg_FunDCore_ClampInt(vg_Fun_GetInt("vg_fun_hurtspeed_start", 50), 1, 100);
	s_fd.hsFloor    = vg_FunDCore_ClampFloat(vg_Fun_GetFloat("vg_fun_hurtspeed_floor", 0.6f), 0.1f, 1.0f);
	s_fd.hsClasses  = vg_Fun_GetInt("vg_fun_hurtspeed_classes", 0);

	/* Play dead switched off (rcon, or a map_restart into cup mode):
	 * stand everybody up at once, nobody may stay stuck in the pose. */
	if (s_fdPrevPlaydead && !s_fd.pdOn)
	{
		vg_FunPD_FeatureOff();
	}
	s_fdPrevPlaydead = s_fd.pdOn;

	/* Poison: freeze the poison clocks while the match is paused. */
	vg_FunPO_Frame();

	/* Dog tags: removal when switched off, end-of-map ranking. */
	vg_FunDT_Frame();
}

/* ------------------------------------------------------------------ */
/* Hooks called from stock files                                      */
/* ------------------------------------------------------------------ */

void vg_FunD_PreMove(gentity_t *ent, usercmd_t *ucmd)
{
	float scale;

	if (!ent->client)
	{
		return;
	}

	/* Order matters: play dead first (it may stand the player up this
	 * very command), then the poison tick (may kill), then the speed. */
	vg_FunPD_PreMove(ent, ucmd);
	vg_FunPO_PreMove(ent);

	/* Speed: hurt speed and the poison slowdown multiply ps.speed, the
	 * value g_active.c has just set (g_speed x objective speed scale).
	 * Why ps.speed and not bg_pmove.c: ps.speed is a networked
	 * playerState field that cgame's prediction uses as-is (exactly
	 * like ps.gravity for low gravity), and STAT_HEALTH is networked
	 * too, so client and server always compute with the same numbers.
	 * A bg_pmove change would need CS_VG_FUN keys and the same health
	 * on both sides anyway, for no gain. */
	scale = vg_FunHS_SpeedScale(ent) * vg_FunPO_SpeedScale(ent);
	if (scale < 1.0f)
	{
		ent->client->ps.speed = (int)((float)ent->client->ps.speed * scale);
	}
}

void vg_FunD_PlayerDie(gentity_t *self, gentity_t *attacker, int meansOfDeath)
{
	if (!self->client)
	{
		return;
	}
	/* Play dead and poison end with the death in every mode (also if
	 * the feature was switched off meanwhile: the state must not leak
	 * into the corpse). Dog tags only drop when enabled. */
	vg_FunPD_PlayerDie(self);
	vg_FunPO_PlayerDie(self);
	vg_FunDT_PlayerDie(self, attacker, meansOfDeath);
}

/* ------------------------------------------------------------------ */
/* Info                                                               */
/* ------------------------------------------------------------------ */

void vg_FunD_AddInfo(char *buf, int size)
{
	/* Same pattern as VG_FM_ADD in g_vg_funmods.c: ", "-separated vg_Tr
	 * segments, translated by the client. */
#define VG_FD_ADD(text) \
	do { if (buf[0]) { Q_strcat(buf, size, ", "); } Q_strcat(buf, size, (text)); } while (0)

	if (s_fd.pdOn)
	{
		VG_FD_ADD(vg_Tr("play dead (/vg_playdead)"));
	}
	if (s_fd.poOn)
	{
		VG_FD_ADD(vg_Tr("poison syringes %d/%.1fs", s_fd.poDamage, (double)s_fd.poIntervalMs / 1000.0));
	}
	if (s_fd.dtOn)
	{
		VG_FD_ADD(vg_Tr("dog tags (/vg_dogtags)"));
	}
	if (s_fd.hsOn)
	{
		VG_FD_ADD(vg_Tr("wounded are slower (below %d%%, min x%.2f)", s_fd.hsStartPct, (double)s_fd.hsFloor));
	}

#undef VG_FD_ADD
}

/* ------------------------------------------------------------------ */
/* Developer test command                                             */
/* ------------------------------------------------------------------ */

/**
 * @brief Client entity from a console argument, NULL (with a message)
 *        when it is not a connected, spawned client.
 */
static gentity_t *vg_FD_ArgClient(int argn)
{
	char      buf[16];
	int       num;
	gentity_t *ent;

	trap_Argv(argn, buf, sizeof(buf));
	num = atoi(buf);
	if (!buf[0] || num < 0 || num >= level.maxclients)
	{
		G_Printf("vg_fund_test: bad client number \"%s\"\n", buf);
		return NULL;
	}
	ent = &g_entities[num];
	if (!ent->inuse || !ent->client || ent->client->pers.connected != CON_CONNECTED)
	{
		G_Printf("vg_fund_test: client %d not connected\n", num);
		return NULL;
	}
	return ent;
}

/*
 * vg_fund_test — server console / rcon, only with developer 1.
 *
 * Why it exists: the features are triggered by a human (client command
 * vg_playdead, a syringe hit, walking over a tag), but the headless test
 * servers only have Omni-bots, which never send client commands and
 * whose medics only aim syringes at team mates. This command drives the
 * same code paths from rcon so tests/fun_d/smoke.sh can check them. It
 * never bypasses the cup lock or the feature toggles: with vg_fun 0 or
 * the feature off, the actions are refused exactly like for a player.
 *
 *   playdead <cl>             toggle play dead (same checks as the command)
 *   poison <medic> <victim>   inject (no trace / range, rest as a syringe hit)
 *   cure <cl> <bit>           cure source 1/2/4 as if picked up / used
 *   hp <cl> <hp>              set health (for hurt speed), 1..max
 *   kill <attacker> <victim>  1000 damage, knife (dog tag test)
 *   goto <cl> <entnum>        move the client onto an entity (tag pickup)
 *   state <cl>                print play dead / poison / speed / tags
 *                             (+ vgflag: the client signal of the poison)
 *   tags                      list the lying dog tags
 */
void vg_FunD_TestCmd(void)
{
	char      sub[32], buf[16];
	gentity_t *a, *b;

	if (!g_developer.integer)
	{
		G_Printf("vg_fund_test: needs developer 1\n");
		return;
	}

	trap_Argv(1, sub, sizeof(sub));

	if (!Q_stricmp(sub, "playdead"))
	{
		if ((a = vg_FD_ArgClient(2)) != NULL)
		{
			vg_FunPD_Toggle(a, qtrue);
		}
	}
	else if (!Q_stricmp(sub, "poison"))
	{
		if ((a = vg_FD_ArgClient(2)) != NULL && (b = vg_FD_ArgClient(3)) != NULL)
		{
			G_Printf("vg_fund_test: poison %d -> %d: %s\n", a->s.number, b->s.number,
			         vg_FunPO_Inject(a, b) ? "injected" : "refused");
		}
	}
	else if (!Q_stricmp(sub, "cure"))
	{
		if ((a = vg_FD_ArgClient(2)) != NULL)
		{
			trap_Argv(3, buf, sizeof(buf));
			vg_FunD_PoisonCure(a, atoi(buf));
		}
	}
	else if (!Q_stricmp(sub, "hp"))
	{
		if ((a = vg_FD_ArgClient(2)) != NULL && a->health > 0)
		{
			trap_Argv(3, buf, sizeof(buf));
			a->health = vg_FunDCore_ClampInt(atoi(buf), 1, a->client->ps.stats[STAT_MAX_HEALTH]);
			a->client->ps.stats[STAT_HEALTH] = a->health;
			G_Printf("vg_fund_test: client %d health %d\n", a->s.number, a->health);
		}
	}
	else if (!Q_stricmp(sub, "kill"))
	{
		if ((a = vg_FD_ArgClient(2)) != NULL && (b = vg_FD_ArgClient(3)) != NULL && b->health > 0)
		{
			/* point NULL: the multi-region hitbox gate needs a point and
			 * skips this damage, so it always applies. */
			G_Damage(b, a, a, NULL, NULL, 1000, DAMAGE_NO_PROTECTION, MOD_KNIFE);
		}
	}
	else if (!Q_stricmp(sub, "goto"))
	{
		if ((a = vg_FD_ArgClient(2)) != NULL)
		{
			int num;

			trap_Argv(3, buf, sizeof(buf));
			num = atoi(buf);
			if (num >= MAX_CLIENTS && num < level.num_entities && g_entities[num].inuse)
			{
				vec3_t org;

				/* The stock teleport (links the entity, sets the
				 * teleport bit, keeps the view): a raw ps.origin write
				 * let a bot fall through the floor in the first test. */
				VectorCopy(g_entities[num].r.currentOrigin, org);
				org[2] += 40.0f;
				TeleportPlayer(a, org, a->client->ps.viewangles);
				G_Printf("vg_fund_test: client %d moved to entity %d\n", a->s.number, num);
			}
		}
	}
	else if (!Q_stricmp(sub, "state"))
	{
		if ((a = vg_FD_ArgClient(2)) != NULL)
		{
			/* vgflag = STAT_VG_POISONED in the networked playerState
			 * (what the client's poison vignette reads). Printed last,
			 * so the smoke test's older sed patterns still match; it
			 * must always equal "poisoned". */
			G_Printf("vg_fund_test: state client=%d team=%d class=%d health=%d speed=%d playdead=%d poisoned=%d tags=%d denied=%d vgflag=%d\n",
			         a->s.number, a->client->sess.sessionTeam, a->client->sess.playerType, a->health, a->client->ps.speed,
			         (a->client->ps.eFlags & EF_VG_PLAYDEAD) ? 1 : 0,
			         a->client->vgPoisonAttacker ? 1 : 0,
			         a->client->pers.vgDogTags, a->client->pers.vgDogTagsDenied,
			         (a->client->ps.stats[STAT_PS_FLAGS] & STAT_VG_POISONED) ? 1 : 0);
		}
	}
	else if (!Q_stricmp(sub, "tags"))
	{
		vg_FunDT_List();
	}
	else
	{
		G_Printf("usage: vg_fund_test playdead|poison|cure|hp|kill|goto|state|tags ...\n");
	}
}

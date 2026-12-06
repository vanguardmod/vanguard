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
 * g_vg_fun_insanity.c — "chaos server" switches and XP tweaks of the
 * fun mode (group C, v0.13.0), plus the group's shared entry points
 * (cvar registration, per-frame refresh, info list):
 *
 *   instant spawn   vg_fun_instantspawn, _delay, _teams
 *   infinite ammo   vg_fun_infiniteammo (bitmask), _explosives
 *   no charge cost  vg_fun_nocharge, _classes, _reserve
 *   crazy gravity   vg_fun_crazygravity, _min, _max, _interval,
 *                   _warn, _announce, _mindelta
 *   damage XP       vg_fun_damagexp
 *   skill carry     vg_fun_classmod_carry (bitmask)
 *
 * The sprees / killer info / fear features of the same group live in
 * g_vg_fun_sprees.c; their pure rules in g_vg_fun_c_core.c.
 *
 * Cup lock and cache: as in g_vg_funmods.c, every value comes through
 * vg_Fun_Get* (cup default = off whenever vg_fun is 0) once per server
 * frame into s_in; the hooks only read the cache.
 *
 * Prediction (what cgame must know):
 *   - infinite clip (bit 2) skips the ammo use in pmove
 *     (bg_pmove.c, PM_Weapon), so vg_fun_infiniteammo and _explosives
 *     are mirrored into CS_VG_FUN; otherwise the client would predict
 *     an empty clip and an auto-reload the server never does.
 *   - the MG cooldown carry-over (vg_fun_classmod_carry bit 4) changes
 *     the heat in pmove, so that cvar is mirrored too.
 *   - crazy gravity changes ps.gravity (networked, like
 *     vg_fun_gravity), no configstring needed.
 *   - no charge cost resets ps.classWeaponTime on the server every
 *     frame, the same way the stock cheat "nostamina" (FL_NOSTAMINA)
 *     does; cgame follows the networked value. The client may predict
 *     one empty bar for the ~50 ms until the next snapshot, which is
 *     shorter than any charge weapon's own fire delay.
 *   - instant spawn, reserve ammo, damage XP and the server-side
 *     carry-overs are server-only.
 *
 * Anti-abuse: no charge cost and infinite grenades multiply what one
 * player can put into the world (med packs, ammo packs, mines,
 * grenades). ET has 1024 entities and G_Spawn ends the server with
 * "no free entities" when they run out, so both switches pause
 * themselves while fewer than vg_fun_nocharge_reserve entity slots are
 * free (see vg_IN_BudgetLow). The stock team limits (team_maxMines,
 * team_maxAirstrikes, team_maxArtillery, ...) stay in force.
 *
 * Clean-room note: instant spawn, unlimited ammo/charge, crazy gravity
 * and damage XP exist in other ET mods (NoQuarter, N!tmod, Jaymod,
 * ETPub); only their public behaviour descriptions were used.
 */

#include "g_local.h"
#include "g_vanguard.h"
#include "bg_vg_i18n.h"
#include "g_vg_fun_c_core.h"

/* bg_pmove.c: which weapons infinite ammo covers. Shared with pmove so
 * the server refill and the predicted "no ammo use" can never disagree
 * about a weapon. Declared here because bg_public.h is vendored. */
qboolean vg_BG_InfiniteAmmoWeapon(int weapon, int explosives);

/* ------------------------------------------------------------------ */
/* Cache                                                              */
/* ------------------------------------------------------------------ */

/* vg_fun_infiniteammo bits */
#define VG_IA_RESERVE 1   /* reserve ammo stays full (reloads still happen) */
#define VG_IA_CLIP    2   /* the clip never empties (no reload at all)      */

/* vg_fun_classmod_carry bits */
#define VG_CARRY_FLAK   1   /* engineer flak jacket (half explosive damage) */
#define VG_CARRY_SPOT   2   /* field-ops enemy recognition with binoculars  */
#define VG_CARRY_MGCOOL 4   /* soldier MG cooldown (pmove, mirrored)        */

typedef struct
{
	qboolean instantSpawn;
	int      instantDelay;    /* ms in limbo before the spawn, 0..30000    */
	int      instantTeams;    /* 0 both, 1 axis only, 2 allies only        */

	int      infiniteAmmo;    /* VG_IA_* bits                              */
	qboolean infiniteExpl;    /* grenades and rifle grenades as well        */

	qboolean noCharge;
	int      noChargeClasses; /* class bitmask, 0 = all                    */
	int      reserve;         /* free entity slots to keep, 64..512        */

	qboolean crazy;
	int      crazyMin, crazyMax;  /* 100..1600                             */
	int      crazyInterval;       /* seconds, 5..600                       */
	int      crazyWarn;           /* seconds of countdown, 0..10           */
	qboolean crazyAnnounce;
	int      crazyMinDelta;       /* 0..1500                               */

	float damageXp;           /* XP per 100 damage, 0..100, 0 = off        */
	int   carry;              /* VG_CARRY_* bits                           */

	/* derived per frame */
	qboolean budgetLow;       /* fewer than `reserve` entity slots free    */
} vg_insanity_t;

static vg_insanity_t s_in;

/* Crazy gravity state (map-wide). */
static int s_cgValue;      /* current gravity, 0 = feature idle          */
static int s_cgNext;       /* level.time of the next change              */
static int s_cgWarned;     /* last countdown second announced           */

/* Per-slot state. */
static int   s_limboSince[MAX_CLIENTS];                /* first limbo frame, 0 = alive */
static float s_xpAccum[MAX_CLIENTS][SK_NUM_SKILLS];    /* fractional damage XP          */

static int vg_IN_Clamp(int v, int lo, int hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

/* ------------------------------------------------------------------ */
/* Group entry points: register, init, refresh, info                  */
/* ------------------------------------------------------------------ */

void vg_FunC_RegisterCvars(void)
{
	/* Group C (v0.13.0). Every toggle defaults to off; the other values
	 * are the defaults used once a toggle is on, clamped where read
	 * (vg_FunC_SpreesRefresh / vg_FunC_Refresh). All CVAR_ARCHIVE like
	 * the rest of the pack. docs/VG_FUN_MODE.md has the admin view. */

	/* Kill announcements (g_vg_fun_sprees.c). _sprees is a bitmask:
	 * 1 sprees, 2 multikills, 4 first blood, 8 revenge, 16 spree
	 * ended, 32 medic revive sprees (63 = all). The sound cvars name
	 * an optional sound file (sound/....wav/.ogg) per family. */
	vg_Fun_RegisterCvar("vg_fun_sprees",                  "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_sprees_step",             "5",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_sprees_ended_min",        "5",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_sprees_multikill_ms",     "3000", CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_sprees_revive_step",      "5",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_sprees_print",            "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_sprees_maxpersec",        "4",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_sprees_sound_spree",      "",     CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_sprees_sound_multikill",  "",     CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_sprees_sound_firstblood", "",     CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_sprees_sound_revenge",    "",     CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_sprees_sound_ended",      "",     CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_sprees_sound_revive",     "",     CVAR_ARCHIVE);
	/* Killer info: bitmask 1 killer's HP, 2 distance, 4 tell the
	 * killer the distance as well. */
	vg_Fun_RegisterCvar("vg_fun_killerhp",                "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_killerhp_unitspermetre",  "40",   CVAR_ARCHIVE);
	/* Fear: window in ms (0 = off) in which a /kill after enemy damage
	 * is credited to that enemy. */
	vg_Fun_RegisterCvar("vg_fun_fear",                    "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_fear_announce",           "1",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_fear_xp",                 "1",    CVAR_ARCHIVE);
	/* Insanity switches (this file). */
	vg_Fun_RegisterCvar("vg_fun_instantspawn",            "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_instantspawn_delay",      "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_instantspawn_teams",      "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_infiniteammo",            "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_infiniteammo_explosives", "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_nocharge",                "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_nocharge_classes",        "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_nocharge_reserve",        "128",  CVAR_ARCHIVE);
	/* Crazy gravity: a new random player gravity in [_min, _max] every
	 * _interval seconds, announced with a _warn second countdown. */
	vg_Fun_RegisterCvar("vg_fun_crazygravity",            "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_crazygravity_min",        "200",  CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_crazygravity_max",        "1200", CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_crazygravity_interval",   "30",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_crazygravity_warn",       "3",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_crazygravity_announce",   "1",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_crazygravity_mindelta",   "200",  CVAR_ARCHIVE);
	/* XP tweaks: XP per 100 damage dealt to enemies, and class skill
	 * effects that work for every class (bitmask 1 flak jacket, 2
	 * enemy recognition, 4 MG cooldown). */
	vg_Fun_RegisterCvar("vg_fun_damagexp",                "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_classmod_carry",          "0",    CVAR_ARCHIVE);
}

void vg_FunC_Init(void)
{
	/* Map start / map_restart: forget per-map state. Gravity starts
	 * idle; the first crazy change is scheduled by the next refresh. */
	Com_Memset(s_limboSince, 0, sizeof(s_limboSince));
	Com_Memset(s_xpAccum, 0, sizeof(s_xpAccum));
	s_cgValue  = 0;
	s_cgNext   = 0;
	s_cgWarned = 0;
	vg_FunC_SpreesInit();
}

void vg_FunC_ClientDisconnect(int clientNum)
{
	if (clientNum >= 0 && clientNum < MAX_CLIENTS)
	{
		s_limboSince[clientNum] = 0;
		Com_Memset(s_xpAccum[clientNum], 0, sizeof(s_xpAccum[clientNum]));
	}
	vg_FunC_SpreesClientDisconnect(clientNum);
}

/**
 * @brief Count the entity slots in use. Only called while a switch
 *        that can flood the world is on, once per frame (a 1024-entry
 *        walk, far cheaper than one trace).
 */
static int vg_IN_UsedEntities(void)
{
	int i, used = 0;

	for (i = 0; i < level.num_entities; i++)
	{
		if (g_entities[i].inuse)
		{
			used++;
		}
	}
	return used;
}

static void vg_IN_CrazyGravityFrame(void);

void vg_FunC_Refresh(void)
{
	int v;

	s_in.instantSpawn = vg_Fun_GetInt("vg_fun_instantspawn", 0) ? qtrue : qfalse;
	s_in.instantDelay = vg_IN_Clamp(vg_Fun_GetInt("vg_fun_instantspawn_delay", 0), 0, 30000);
	s_in.instantTeams = vg_IN_Clamp(vg_Fun_GetInt("vg_fun_instantspawn_teams", 0), 0, 2);

	s_in.infiniteAmmo = vg_IN_Clamp(vg_Fun_GetInt("vg_fun_infiniteammo", 0), 0, 3);
	s_in.infiniteExpl = vg_Fun_GetInt("vg_fun_infiniteammo_explosives", 0) ? qtrue : qfalse;

	s_in.noCharge        = vg_Fun_GetInt("vg_fun_nocharge", 0) ? qtrue : qfalse;
	s_in.noChargeClasses = vg_IN_Clamp(vg_Fun_GetInt("vg_fun_nocharge_classes", 0), 0, 31);
	s_in.reserve         = vg_IN_Clamp(vg_Fun_GetInt("vg_fun_nocharge_reserve", 128), 64, 512);

	s_in.crazy         = vg_Fun_GetInt("vg_fun_crazygravity", 0) ? qtrue : qfalse;
	s_in.crazyMin      = vg_IN_Clamp(vg_Fun_GetInt("vg_fun_crazygravity_min", 200), 100, 1600);
	s_in.crazyMax      = vg_IN_Clamp(vg_Fun_GetInt("vg_fun_crazygravity_max", 1200), 100, 1600);
	s_in.crazyInterval = vg_IN_Clamp(vg_Fun_GetInt("vg_fun_crazygravity_interval", 30), 5, 600);
	s_in.crazyWarn     = vg_IN_Clamp(vg_Fun_GetInt("vg_fun_crazygravity_warn", 3), 0, 10);
	s_in.crazyAnnounce = vg_Fun_GetInt("vg_fun_crazygravity_announce", 1) ? qtrue : qfalse;
	s_in.crazyMinDelta = vg_IN_Clamp(vg_Fun_GetInt("vg_fun_crazygravity_mindelta", 200), 0, 1500);
	/* A countdown longer than the interval would never end. */
	if (s_in.crazyWarn >= s_in.crazyInterval)
	{
		s_in.crazyWarn = s_in.crazyInterval - 1;
	}

	s_in.damageXp = Com_Clamp(0.0f, 100.0f, vg_Fun_GetFloat("vg_fun_damagexp", 0.0f));
	v             = vg_Fun_GetInt("vg_fun_classmod_carry", 0);
	s_in.carry    = vg_IN_Clamp(v, 0, 7);

	/* Entity budget: only measured while a flooding switch is on. */
	if (s_in.noCharge || ((s_in.infiniteAmmo & VG_IA_CLIP) && s_in.infiniteExpl))
	{
		s_in.budgetLow = (MAX_GENTITIES - vg_IN_UsedEntities() < s_in.reserve) ? qtrue : qfalse;
	}
	else
	{
		s_in.budgetLow = qfalse;
	}

	vg_FunC_SpreesRefresh();
	vg_IN_CrazyGravityFrame();
}

void vg_FunC_AddInfo(char *buf, int size)
{
#define VG_IN_ADD(text) \
	do { if (buf[0]) { Q_strcat(buf, size, ", "); } Q_strcat(buf, size, (text)); } while (0)

	vg_FunC_SpreesAddInfo(buf, size);
	if (s_in.instantSpawn)
	{
		VG_IN_ADD(vg_Tr("instant spawn"));
	}
	if (s_in.infiniteAmmo)
	{
		VG_IN_ADD(vg_Tr("infinite ammo"));
	}
	if (s_in.noCharge)
	{
		VG_IN_ADD(vg_Tr("no charge cost"));
	}
	if (s_in.crazy)
	{
		VG_IN_ADD(vg_Tr("crazy gravity %d-%d", s_in.crazyMin < s_in.crazyMax ? s_in.crazyMin : s_in.crazyMax,
		                s_in.crazyMin < s_in.crazyMax ? s_in.crazyMax : s_in.crazyMin));
	}
	if (s_in.damageXp > 0.0f)
	{
		VG_IN_ADD(vg_Tr("XP for damage"));
	}
	if (s_in.carry)
	{
		VG_IN_ADD(vg_Tr("class skills for all"));
	}
	/* The admin fun commands (g_vg_fun_admin.c): players should know
	 * that admins may slap them here, so it is part of the list. */
	if (vg_FunAdmin_On())
	{
		VG_IN_ADD(vg_Tr("admin fun commands"));
	}
#undef VG_IN_ADD
}

/* ------------------------------------------------------------------ */
/* Instant spawn                                                      */
/* ------------------------------------------------------------------ */

/*
 * Asked by the limbo branch of ClientEndFrame (g_active.c), next to the
 * stock "g_forcerespawn -1" instant respawn, for a player in limbo or
 * following someone. qtrue = respawn now instead of waiting for the
 * team's reinforcement wave.
 *
 * Everything else of the stock path stays: max lives
 * (g_maxlives & co.) and LMS still refuse the respawn after this
 * returns qtrue, the spawn shield applies, and the medic can still
 * revive a wounded player (instant spawn starts only in limbo, i.e.
 * after the player tapped out or was gibbed).
 *
 * _delay: milliseconds in limbo first (0 = next frame), so a server
 * can have "short waves" without the stock wave clock.
 * _teams: 1 = only Axis, 2 = only Allies spawn instantly (handicap
 * for an uneven match), 0 = both.
 *
 * Known cosmetic limit: the client's reinforcement timer still counts
 * down the stock wave; the spawn simply comes earlier.
 */
qboolean vg_FunC_InstantSpawn(gentity_t *ent)
{
	gclient_t *cl;
	int       slot;

	if (!s_in.instantSpawn || !ent || !ent->client)
	{
		return qfalse;
	}
	cl = ent->client;
	if (!(cl->ps.pm_flags & PMF_LIMBO)
	    || (cl->sess.sessionTeam != TEAM_AXIS && cl->sess.sessionTeam != TEAM_ALLIES))
	{
		return qfalse;
	}
	if ((s_in.instantTeams == 1 && cl->sess.sessionTeam != TEAM_AXIS)
	    || (s_in.instantTeams == 2 && cl->sess.sessionTeam != TEAM_ALLIES))
	{
		return qfalse;
	}
	slot = (int)(ent - g_entities);
	if (!s_limboSince[slot])
	{
		s_limboSince[slot] = level.time ? level.time : 1;
	}
	return (level.time - s_limboSince[slot] >= s_in.instantDelay) ? qtrue : qfalse;
}

/* ------------------------------------------------------------------ */
/* Per-client think: infinite ammo, limbo bookkeeping                 */
/* ------------------------------------------------------------------ */

/*
 * Once per ClientThink of a living player (next to the regeneration,
 * paused with the stock timers).
 *
 * Reserve (bit 1): every covered weapon's reserve is set to its
 * maximum for this class and skill (BG_MaxAmmoForWeapon), so reloads
 * never run dry but still take their time.
 * Clip (bit 2): pmove no longer uses ammo (bg_pmove.c); here the clip
 * is topped up once, in case it was not full when the switch came on.
 * Both cover firearms and launchers; grenades and rifle grenades only
 * with vg_fun_infiniteammo_explosives 1 (vg_BG_InfiniteAmmoWeapon).
 * Class tools (syringes, dynamite, mines, packs, smoke) are never
 * covered: their limit is the charge bar (see vg_fun_nocharge).
 */
void vg_FunC_ClientThink(gentity_t *ent)
{
	gclient_t *cl = ent->client;
	weapon_t  w;

	if (!cl)
	{
		return;
	}
	/* Alive again: the next limbo starts a new instant-spawn delay. */
	s_limboSince[ent - g_entities] = 0;

	if (!s_in.infiniteAmmo || ent->health <= 0 || cl->ps.pm_type != PM_NORMAL
	    || (cl->sess.sessionTeam != TEAM_AXIS && cl->sess.sessionTeam != TEAM_ALLIES))
	{
		return;
	}

	for (w = WP_KNIFE; w < WP_NUM_WEAPONS; w++)
	{
		if (!COM_BitCheck(cl->ps.weapons, w) || !vg_BG_InfiniteAmmoWeapon(w, s_in.infiniteExpl))
		{
			continue;
		}
		if (s_in.infiniteAmmo & VG_IA_RESERVE)
		{
			int max = BG_MaxAmmoForWeapon(w, cl->sess.skill, cl->sess.playerType);

			if (cl->ps.ammo[GetWeaponTableData(w)->ammoIndex] < max)
			{
				cl->ps.ammo[GetWeaponTableData(w)->ammoIndex] = max;
			}
		}
		if ((s_in.infiniteAmmo & VG_IA_CLIP) && GetWeaponTableData(w)->maxClip > 0
		    && cl->ps.ammoclip[GetWeaponTableData(w)->clipIndex] < GetWeaponTableData(w)->maxClip
		    && cl->ps.weaponstate != WEAPON_RELOADING)
		{
			cl->ps.ammoclip[GetWeaponTableData(w)->clipIndex] = GetWeaponTableData(w)->maxClip;
		}
	}
}

/*
 * Asked by bg_pmove.c's server branch before it skips the ammo use for
 * an infinite clip with explosives: while the entity budget is low the
 * grenades are used up normally again (see the file comment).
 */
qboolean vg_FunC_EntityBudgetLow(void)
{
	return s_in.budgetLow;
}

/* ------------------------------------------------------------------ */
/* No charge cost                                                     */
/* ------------------------------------------------------------------ */

/*
 * Asked by ClientThink_real after Pmove, at the stock FL_NOSTAMINA
 * reset: qtrue = set ps.classWeaponTime to 0 (bar full) for this
 * player. _classes limits it to some classes (bits 1 soldier, 2 medic,
 * 4 engineer, 8 field ops, 16 covert ops; 0 = all), e.g. 2 = only
 * medics have endless med packs.
 */
qboolean vg_FunC_NoCharge(gentity_t *ent)
{
	int cls;

	if (!s_in.noCharge || s_in.budgetLow || !ent || !ent->client)
	{
		return qfalse;
	}
	cls = ent->client->sess.playerType;
	if (s_in.noChargeClasses && (cls < 0 || cls > 4 || !(s_in.noChargeClasses & (1 << cls))))
	{
		return qfalse;
	}
	return qtrue;
}

/* ------------------------------------------------------------------ */
/* Crazy gravity                                                      */
/* ------------------------------------------------------------------ */

/*
 * Per frame (from vg_FunC_Refresh). On: every _interval seconds a new
 * random player gravity in [_min, _max] (rounded to 10, at least
 * _mindelta away from the previous one, vg_FunC_CrazyGravityPick),
 * with a countdown in the last _warn seconds and an announcement.
 * Paused matches do not change gravity: the timer is pushed back by
 * the paused time.
 *
 * The value replaces the base gravity like vg_fun_gravity does
 * (vg_FunC_GravityBase); vg_fun_lowgrav still scales it. Only players
 * are affected (ps.gravity); grenades, items and bodies keep the map's
 * g_gravity — the same rule as for the other gravity features.
 */
static void vg_IN_CrazyGravityFrame(void)
{
	int left, sec;

	if (!s_in.crazy)
	{
		if (s_cgValue && s_in.crazyAnnounce)
		{
			/* Switched off: tell the players gravity is back to normal. */
			trap_SendServerCommand(-1, va("cpm \"%s\n\"", vg_Tr("^3Crazy gravity is over^7, gravity is back to normal")));
		}
		s_cgValue = 0;
		s_cgNext  = 0;
		return;
	}
	if (level.match_pause != PAUSE_NONE)
	{
		if (s_cgNext)
		{
			s_cgNext += level.frameTime;
		}
		return;
	}

	if (!s_cgNext || level.time >= s_cgNext || s_cgNext - level.time > s_in.crazyInterval * 1000)
	{
		/* First frame with the feature on, the change is due, or the
		 * interval was shortened by the admin: pick now. */
		s_cgValue  = vg_FunC_CrazyGravityPick(s_in.crazyMin, s_in.crazyMax, s_cgValue, s_in.crazyMinDelta, 10, rand(), rand());
		s_cgNext   = level.time + s_in.crazyInterval * 1000;
		s_cgWarned = 0;
		if (s_in.crazyAnnounce)
		{
			trap_SendServerCommand(-1, va("cp \"%s\" 1", vg_Tr("^3Crazy gravity:^7 %d", s_cgValue)));
		}
		G_LogPrintf("VG_CrazyGravity: value=%d next=%d\n", s_cgValue, s_in.crazyInterval);
		return;
	}

	/* Countdown: one popup per second for the last _warn seconds. */
	left = s_cgNext - level.time;
	if (s_in.crazyAnnounce && s_in.crazyWarn > 0 && left <= s_in.crazyWarn * 1000)
	{
		sec = (left + 999) / 1000;
		if (sec != s_cgWarned && sec > 0)
		{
			s_cgWarned = sec;
			trap_SendServerCommand(-1, va("cpm \"%s\n\"", vg_Tr("^3Gravity changes in %d...", sec)));
		}
	}
}

float vg_FunC_GravityBase(float base)
{
	return s_cgValue > 0 ? (float)s_cgValue : base;
}

/* ------------------------------------------------------------------ */
/* Damage XP                                                          */
/* ------------------------------------------------------------------ */

/*
 * Called by G_Damage for every hit right before the health is taken
 * (only with take > 0). Gives the attacker vg_fun_damagexp XP per 100
 * damage dealt to a living ENEMY player, in the skill of the weapon
 * (modTable skillType), on top of the stock kill XP. Only the damage
 * that actually removed health counts (overkill on a 5 HP target gives
 * XP for 5), so gibbing a body or a panzer into a dying player does not
 * farm XP.
 *
 * Paid out in whole points: G_AddSkillPoints sends one reliable
 * "xpgain" command per call, and an SMG hits ~10 times a second; whole
 * points keep that to a trickle. The rest waits in s_xpAccum until the
 * next hit (lost on disconnect/map change, < 1 XP).
 */
void vg_FunC_Damage(gentity_t *targ, gentity_t *attacker, int mod, int take)
{
	int   slot, skill, dealt;
	float *acc;

	if (s_in.damageXp <= 0.0f || take <= 0 || !targ || !attacker || targ == attacker
	    || !targ->client || !attacker->client || targ->health <= 0
	    || OnSameTeam(targ, attacker) || !IS_VALID_MOD(mod))
	{
		return;
	}
	skill = GetMODTableData(mod)->skillType;
	if (skill < 0 || skill >= SK_NUM_SKILLS)
	{
		return;
	}
	dealt = take < targ->health ? take : targ->health;
	slot  = (int)(attacker - g_entities);
	if (slot < 0 || slot >= MAX_CLIENTS)
	{
		return;
	}
	acc   = &s_xpAccum[slot][skill];
	*acc += (float)dealt * s_in.damageXp / 100.0f;
	if (*acc >= 1.0f)
	{
		float whole = (float)(int)*acc;

		*acc -= whole;
		G_AddSkillPoints(attacker, (skillType_t)skill, whole, "damage");
	}
}

/* ------------------------------------------------------------------ */
/* Skill carry-over                                                   */
/* ------------------------------------------------------------------ */

/*
 * The stock game ties three skill rewards to one class even though the
 * skill level itself (XP per skill) belongs to the player:
 *   flak jacket (Explosives & Construction level, engineer only),
 *   enemy recognition with binoculars (Signals level, field ops only),
 *   MG overheat cooldown (Heavy Weapons level, soldier only).
 * vg_fun_classmod_carry lets every class use what its skill levels
 * earned. The skill level is still required; only the class check is
 * lifted. Read by the stock checks in g_combat.c (flak) and
 * g_teammapdata.c (recognition); the MG cooldown is decided in pmove
 * (bg_pmove.c) from the mirrored cvar.
 */
qboolean vg_FunC_CarryFlak(void)
{
	return (s_in.carry & VG_CARRY_FLAK) ? qtrue : qfalse;
}

qboolean vg_FunC_CarrySpot(void)
{
	return (s_in.carry & VG_CARRY_SPOT) ? qtrue : qfalse;
}

/* ------------------------------------------------------------------ */
/* Test tool (rcon, sv_cheats 1 only)                                 */
/* ------------------------------------------------------------------ */

/*
 * rcon "vg_funtest <sub> ..." — makes the group-C features testable on
 * a headless server with bots, where nobody can aim or type /kill:
 *
 *   vg_funtest hurt <victim> <attacker> <damage> [mod]
 *       G_Damage from attacker to victim (slot numbers), as if attacker
 *       had shot him with that means of death (default MOD_MP40). Goes
 *       through the normal damage rules except the spawn shield, so it
 *       feeds kills, sprees, multikills, damage XP and lasthurt (fear).
 *   vg_funtest kill <slot>
 *       the player's /kill (Cmd_Kill_f), so fear can be tested.
 *   vg_funtest show <slot|all>
 *       one line with what the features change: health, limbo,
 *       ps.gravity, age of the charge bar (-1 = full by nocharge),
 *       current weapon, clip and reserve, some XP.
 *   vg_funtest tp <slot> <x> <y> <z> [yaw]
 *       teleport a living player (v0.15.0, for the trip mine rig test:
 *       bots cannot be told to walk into a wire, so the test puts an
 *       enemy / a teammate bot right onto it). The stock
 *       TeleportPlayer, i.e. what a map teleporter does.
 *
 * Why not a dev-only build: the smoke test (tests/fun_c/smoke.sh) runs
 * against the release qagame. Why sv_cheats: these are cheats (damage
 * from nowhere); a live server never runs with sv_cheats 1, and rcon is
 * already full server control anyway. Every use is logged.
 */
/* One machine-readable line of the state the features change. */
static void vg_IN_ShowSlot(int slot)
{
	gclient_t *cl = g_entities[slot].client;
	weapon_t  w   = (weapon_t)cl->ps.weapon;

	/* pos= is appended last (v0.15.0, trip mine rig test) so the
	 * existing parsers in tests/fun_c keep matching. */
	G_Printf("vg_funtest: slot=%d team=%d class=%d health=%d limbo=%d gravity=%d chargeAge=%d weapon=%d clip=%d reserve=%d xp=%.2f pos=%.0f,%.0f,%.0f\n",
	         slot, cl->sess.sessionTeam, cl->sess.playerType, g_entities[slot].health,
	         (cl->ps.pm_flags & PMF_LIMBO) ? 1 : 0, cl->ps.gravity,
	         cl->ps.classWeaponTime == 0 ? -1 : level.time - cl->ps.classWeaponTime, (int)w,
	         (w > WP_NONE && w < WP_NUM_WEAPONS) ? cl->ps.ammoclip[GetWeaponTableData(w)->clipIndex] : -1,
	         (w > WP_NONE && w < WP_NUM_WEAPONS) ? cl->ps.ammo[GetWeaponTableData(w)->ammoIndex] : -1,
	         (double)(cl->sess.skillpoints[SK_BATTLE_SENSE] + cl->sess.skillpoints[SK_LIGHT_WEAPONS]
	                  + cl->sess.skillpoints[SK_HEAVY_WEAPONS]),
	         (double)cl->ps.origin[0], (double)cl->ps.origin[1], (double)cl->ps.origin[2]);
}

void vg_FunC_TestCmd(void)
{
	char sub[16], a1[16], a2[16], a3[16], a4[16];
	int  victim, attacker, dmg, mod;

	if (!trap_Cvar_VariableIntegerValue("sv_cheats"))
	{
		G_Printf("vg_funtest: needs sv_cheats 1 (test tool)\n");
		return;
	}
	trap_Argv(1, sub, sizeof(sub));
	trap_Argv(2, a1, sizeof(a1));
	trap_Argv(3, a2, sizeof(a2));
	trap_Argv(4, a3, sizeof(a3));
	trap_Argv(5, a4, sizeof(a4));

	if (!Q_stricmp(sub, "hurt"))
	{
		victim   = Q_atoi(a1);
		attacker = Q_atoi(a2);
		dmg      = vg_IN_Clamp(Q_atoi(a3), 1, 1000);
		mod      = a4[0] ? Q_atoi(a4) : MOD_MP40;
		if (victim < 0 || victim >= MAX_CLIENTS || attacker < 0 || attacker >= MAX_CLIENTS
		    || !g_entities[victim].inuse || !g_entities[victim].client
		    || !g_entities[attacker].inuse || !g_entities[attacker].client
		    || !IS_VALID_MOD(mod) || g_entities[victim].health <= 0)
		{
			G_Printf("vg_funtest: hurt <victim> <attacker> <damage> [mod]: bad slot, dead victim or bad mod\n");
			return;
		}
		G_LogPrintf("VG_FunTest: hurt victim=%d attacker=%d damage=%d mod=%d\n", victim, attacker, dmg, mod);
		G_Damage(&g_entities[victim], &g_entities[attacker], &g_entities[attacker], NULL, NULL,
		         dmg, DAMAGE_NO_PROTECTION, (meansOfDeath_t)mod);
		G_Printf("vg_funtest: victim %d health now %d\n", victim, g_entities[victim].health);
		return;
	}
	if (!Q_stricmp(sub, "kill"))
	{
		victim = Q_atoi(a1);
		if (victim < 0 || victim >= MAX_CLIENTS || !g_entities[victim].inuse || !g_entities[victim].client)
		{
			G_Printf("vg_funtest: kill <slot>: bad slot\n");
			return;
		}
		G_LogPrintf("VG_FunTest: kill client=%d\n", victim);
		Cmd_Kill_f(&g_entities[victim], 0, 0);
		return;
	}
	if (!Q_stricmp(sub, "show"))
	{
		if (!Q_stricmp(a1, "all"))
		{
			for (victim = 0; victim < MAX_CLIENTS; victim++)
			{
				if (g_entities[victim].inuse && g_entities[victim].client
				    && g_entities[victim].client->pers.connected == CON_CONNECTED)
				{
					vg_IN_ShowSlot(victim);
				}
			}
			return;
		}
		victim = Q_atoi(a1);
		if (victim < 0 || victim >= MAX_CLIENTS || !g_entities[victim].inuse || !g_entities[victim].client)
		{
			G_Printf("vg_funtest: show <slot|all>: bad slot\n");
			return;
		}
		vg_IN_ShowSlot(victim);
		return;
	}
	if (!Q_stricmp(sub, "tp"))
	{
		char   a5[16];
		vec3_t org, ang;

		trap_Argv(6, a5, sizeof(a5));
		victim = Q_atoi(a1);
		if (victim < 0 || victim >= MAX_CLIENTS || !g_entities[victim].inuse || !g_entities[victim].client
		    || g_entities[victim].health <= 0 || !a4[0])
		{
			G_Printf("vg_funtest: tp <slot> <x> <y> <z> [yaw]: bad slot, dead player or missing coordinates\n");
			return;
		}
		VectorSet(org, (float)Q_atof(a2), (float)Q_atof(a3), (float)Q_atof(a4));
		VectorSet(ang, 0.f, a5[0] ? (float)Q_atof(a5) : g_entities[victim].client->ps.viewangles[YAW], 0.f);
		G_LogPrintf("VG_FunTest: tp client=%d pos=(%.0f %.0f %.0f)\n", victim, (double)org[0], (double)org[1], (double)org[2]);
		TeleportPlayer(&g_entities[victim], org, ang);
		return;
	}
	G_Printf("usage: vg_funtest hurt <victim> <attacker> <damage> [mod] | kill <slot> | show <slot|all> | tp <slot> <x> <y> <z> [yaw]   (sv_cheats 1)\n");
}

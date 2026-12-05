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
 * g_vg_funmods.c — the fun-mode feature pack (server side).
 *
 * Features (each its own vg_fun_* cvar, default off, see
 * docs/VG_FUN_MODE.md for the admin view):
 *
 *   shove           vg_fun_shove, _strength, _cooldown
 *   goomba stomp    vg_fun_goomba, _damage
 *   weapon wars     vg_fun_weaponwar (panzer|sniper|rifle|knife),
 *                   _ammo_regen, _damage, _reload
 *   headshot-only   vg_fun_headshotonly
 *   instagib        vg_fun_instagib
 *   infinite sprint vg_fun_infinitesprint   (pmove only: bg_pmove.c)
 *   low gravity     vg_fun_lowgrav (scale), vg_fun_gravity (absolute base)
 *   regeneration    vg_fun_regen_health, _regen_health_delay,
 *                   vg_fun_regen_ammo
 *   knockback       vg_fun_knockback
 *   body dragging   vg_fun_dragbodies
 *
 * Cup lock
 * --------
 * Every value is read through the vg_Fun_Get* helpers (g_vanguard.c),
 * which return the cup default whenever the latched master switch
 * vg_fun is 0. The cup defaults are "off" for every feature, so on a cup
 * server each entry point below is a no-op or returns the stock value,
 * no matter what the sub-cvars contain.
 *
 * Why a per-frame cache
 * ---------------------
 * Several hooks run per client per frame (regeneration, dragging) or per
 * damage event. vg_Fun_Get* registers + updates a vmCvar on every call,
 * so instead vg_FunMods_Refresh() reads all pack cvars once per server
 * frame (G_RunFrame) into s_fm and the hooks only read s_fm. A change
 * made by an admin therefore takes effect on the next server frame.
 *
 * Map settings
 * ------------
 * A map can suggest values for these cvars (worldspawn keys or
 * maps/<mapname>.vgfun, see g_vg_funmap.c). They reach this file through
 * the same vg_Fun_Get* helpers, so nothing here needs to know whether a
 * value came from the operator or from the map; only the info lines
 * below name the map settings separately.
 *
 * Clean-room note
 * ---------------
 * Shove, goomba stomp, weapon wars, instagib & co. exist in other ET
 * mods; only the ideas were taken. Everything here is written on top of
 * our ETLegacy code (G_PushPlayer, G_Damage, SetWolfSpawnWeapons,
 * Add_Ammo, the stock pmove knockback timer) and uses only stock game
 * assets (no new model, sound or texture).
 */

#include "g_local.h"
#include "g_vanguard.h"
#include "bg_vg_i18n.h"           /* vg_Tr: translatable player texts (docs/I18N.md) */
#ifdef FEATURE_OMNIBOT
#include "g_etbot_interface.h"   /* Bot_Event_RemoveWeapon (weapon wars) */
#endif

/* g_client.c, not exported through g_local.h (g_lua.c declares it
 * locally the same way). Gives a weapon incl. skill ammo bonus and the
 * Omni-bot "weapon added" event. */
void AddWeaponToPlayer(gclient_t *client, weapon_t weapon, int ammo, int ammoclip, qboolean setcurrent);

/* ------------------------------------------------------------------ */
/* Tunables that are deliberately not cvars                           */
/* ------------------------------------------------------------------ */

/* Goomba: minimum downward speed (units/s) at the moment of landing on
 * the head. 300 u/s is a drop of ~56 units at g_gravity 800; below it,
 * stepping off a crate onto a crouching player would already "stomp".
 * It must stay ABOVE VG_GOOMBA_BOUNCE: the bounce lands back on the
 * same head at about the bounce speed, and with a lower gate the rig
 * showed an endless stomp chain (26 damage every ~0.7 s) for as long as
 * the victim stood still. */
#define VG_GOOMBA_MIN_SPEED      300.0f
/* Goomba: damage = fall speed / 10 * vg_fun_goomba_damage, so a drop of
 * ~100 units (400 u/s) deals 40 and ~400 units (800 u/s) deals 80. */
#define VG_GOOMBA_SPEED_DIVISOR  10.0f
/* Goomba: upward velocity given to the stomper (the classic bounce). The
 * stock ground-jump velocity, so it feels like a normal jump. */
#define VG_GOOMBA_BOUNCE         270.0f

/* Dragging: reach of the first grab (same as the stock +activate range
 * CH_ACTIVATE_DIST, so "use" reaches exactly as far as for doors). */
#define VG_DRAG_GRAB_DIST        CH_ACTIVATE_DIST
/* Dragging: the body is let go when it ends up farther away than this
 * (stuck behind a corner, fell down a ledge, the medic teleported). */
#define VG_DRAG_KEEP_DIST        160.0f
/* Dragging: where the body is pulled to, in front of the medic. */
#define VG_DRAG_HOLD_DIST        48.0f
/* Dragging: proportional gain (1/s) and speed cap (units/s) of the pull.
 * 400 keeps up with a sprinting medic; the stock dead-body friction in
 * PM_DeadMove brakes the body again as soon as the medic stops. */
#define VG_DRAG_GAIN             8.0f
#define VG_DRAG_MAX_SPEED        400.0f

/* ------------------------------------------------------------------ */
/* Cache                                                              */
/* ------------------------------------------------------------------ */

/**
 * @brief The pack's cvar values as of the current server frame, already
 *        clamped to their documented ranges. Filled by vg_FunMods_Refresh.
 */
typedef struct
{
	qboolean shove;            /* vg_fun_shove                                  */
	int shoveStrength;         /* push speed in units/s, 50..2000               */
	int shoveCooldown;         /* ms between two shoves of one player, 100..5000 */

	qboolean goomba;           /* vg_fun_goomba                                 */
	float goombaDamage;        /* multiplier, 0.1..10                           */

	vg_weaponwar_t weaponWar;  /* parsed vg_fun_weaponwar                       */
	int warAmmoRegen;          /* seconds, 0 = fall back to regenAmmo, 0..300   */
	float warDamage;           /* multiplier, 0.1..10                           */

	qboolean headshotOnly;     /* vg_fun_headshotonly                           */
	qboolean instagib;         /* vg_fun_instagib                               */
	qboolean infiniteSprint;   /* vg_fun_infinitesprint (info only here)        */

	float lowGrav;             /* gravity scale, 0.1..1.0, 1.0 = off            */
	int gravity;               /* player base gravity, 100..1600, 0 = off       */
	int regenHealth;           /* HP per second, 0..100, 0 = off                */
	int regenHealthDelay;      /* seconds without damage first, 0..60           */
	int regenAmmo;             /* seconds per clip, 0..300, 0 = off             */
	float knockback;           /* multiplier, 0..10, 1.0 = off                  */
	qboolean dragBodies;       /* vg_fun_dragbodies                             */
} vg_funmods_t;

static vg_funmods_t s_fm;

/**
 * @brief Clamp helpers (Com_Clamp works on floats only).
 */
static int vg_FM_ClampInt(int v, int lo, int hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

/**
 * @brief Turn the vg_fun_weaponwar string into the mode enum. Unknown
 *        values (typos) count as off, and the admin gets one hint per
 *        change in the server console so a typo does not go unnoticed.
 */
static vg_weaponwar_t vg_FM_ParseWeaponWar(const char *s)
{
	static char lastWarned[32] = "";

	/* "off" / "none" are explicit spellings of "no weapon war": a map
	 * setting cannot be empty (g_vg_funmap_core.c refuses empty values),
	 * so a map that wants to switch a server-wide weapon war off for
	 * itself writes "off". Accepted silently, without the typo hint. */
	if (!s[0] || !Q_stricmp(s, "off") || !Q_stricmp(s, "none"))
	{
		return VG_WW_NONE;
	}
	if (!Q_stricmp(s, "panzer"))
	{
		return VG_WW_PANZER;
	}
	if (!Q_stricmp(s, "sniper"))
	{
		return VG_WW_SNIPER;
	}
	if (!Q_stricmp(s, "rifle"))
	{
		return VG_WW_RIFLE;
	}
	if (!Q_stricmp(s, "knife"))
	{
		return VG_WW_KNIFE;
	}

	if (Q_stricmp(s, lastWarned))
	{
		G_Printf("VG_Fun: unknown vg_fun_weaponwar \"%s\" (use panzer, sniper, rifle, knife or \"\") - weapon war off\n", s);
		Q_strncpyz(lastWarned, s, sizeof(lastWarned));
	}
	return VG_WW_NONE;
}

void vg_FunMods_Refresh(void)
{
	char ww[32];

	s_fm.shove         = vg_Fun_GetInt("vg_fun_shove", 0) ? qtrue : qfalse;
	s_fm.shoveStrength = vg_FM_ClampInt(vg_Fun_GetInt("vg_fun_shove_strength", 300), 50, 2000);
	s_fm.shoveCooldown = vg_FM_ClampInt(vg_Fun_GetInt("vg_fun_shove_cooldown", 500), 100, 5000);

	s_fm.goomba       = vg_Fun_GetInt("vg_fun_goomba", 0) ? qtrue : qfalse;
	s_fm.goombaDamage = Com_Clamp(0.1f, 10.0f, vg_Fun_GetFloat("vg_fun_goomba_damage", 1.0f));

	vg_Fun_GetString("vg_fun_weaponwar", "", ww, sizeof(ww));
	s_fm.weaponWar    = vg_FM_ParseWeaponWar(ww);
	s_fm.warAmmoRegen = vg_FM_ClampInt(vg_Fun_GetInt("vg_fun_weaponwar_ammo_regen", 0), 0, 300);
	s_fm.warDamage    = Com_Clamp(0.1f, 10.0f, vg_Fun_GetFloat("vg_fun_weaponwar_damage", 1.0f));

	s_fm.headshotOnly   = vg_Fun_GetInt("vg_fun_headshotonly", 0) ? qtrue : qfalse;
	s_fm.instagib       = vg_Fun_GetInt("vg_fun_instagib", 0) ? qtrue : qfalse;
	s_fm.infiniteSprint = vg_Fun_GetInt("vg_fun_infinitesprint", 0) ? qtrue : qfalse;

	/* Low gravity only lowers: values >= 1.0 (and cup mode) are "off". */
	s_fm.lowGrav          = Com_Clamp(0.1f, 1.0f, vg_Fun_GetFloat("vg_fun_lowgrav", 1.0f));
	/* Absolute player gravity: 0 or less = off (g_gravity applies), any
	 * other value is clamped to 100..1600. Below 100 players would float
	 * off for many seconds per jump; above 1600 a normal jump barely
	 * leaves the ground and ps.gravity is a 16-bit network field. */
	s_fm.gravity = vg_Fun_GetInt("vg_fun_gravity", 0);
	if (s_fm.gravity > 0)
	{
		s_fm.gravity = vg_FM_ClampInt(s_fm.gravity, 100, 1600);
	}
	else
	{
		s_fm.gravity = 0;
	}
	s_fm.regenHealth      = vg_FM_ClampInt(vg_Fun_GetInt("vg_fun_regen_health", 0), 0, 100);
	s_fm.regenHealthDelay = vg_FM_ClampInt(vg_Fun_GetInt("vg_fun_regen_health_delay", 5), 0, 60);
	s_fm.regenAmmo        = vg_FM_ClampInt(vg_Fun_GetInt("vg_fun_regen_ammo", 0), 0, 300);
	s_fm.knockback        = Com_Clamp(0.0f, 10.0f, vg_Fun_GetFloat("vg_fun_knockback", 1.0f));
	s_fm.dragBodies       = vg_Fun_GetInt("vg_fun_dragbodies", 0) ? qtrue : qfalse;
}

vg_weaponwar_t vg_FunWeaponWar_Mode(void)
{
	return s_fm.weaponWar;
}

/* ------------------------------------------------------------------ */
/* Shove                                                              */
/* ------------------------------------------------------------------ */

/*
 * ETLegacy already has a shove: +activate on a player in front of you
 * (Cmd_Activate2_f -> G_PushPlayer, strength g_shove, default 60 = 300
 * units/s, fixed 500 ms cooldown). It already refuses spawn-shielded
 * victims, lagged-out players, players on an MG and frozen players, and
 * a fall death after a shove is credited to the shover as MOD_SHOVE
 * ("was thrown to his doom by"). The fun feature therefore does not
 * re-implement the push; it only changes the parameters and the rules:
 *
 *   - works even when the admin set g_shove 0 (the toggle is the opt-in),
 *   - push speed  = vg_fun_shove_strength (units/s, default 300 = stock),
 *   - cooldown    = vg_fun_shove_cooldown (ms, default 500 = stock),
 *   - a spawn-shielded player cannot shove ENEMIES. Decision: the stock
 *     code protects shielded victims, but nothing stops a shielded player
 *     from walking out and pushing enemies off ledges while he cannot be
 *     shot back. Pushing teammates (unsticking them from the spawn exit)
 *     stays allowed.
 *
 * No damage is dealt by the shove itself; the push goes through the
 * victim's playerState velocity with PMF_TIME_KNOCKBACK (stock code), so
 * client prediction rebases on the next snapshot like for any knockback.
 */
int vg_FunShove_Mode(gentity_t *shover, gentity_t *victim, int *velocity, int *cooldownMs)
{
	if (!s_fm.shove)
	{
		return VG_SHOVE_STOCK;
	}

	if (shover->client && shover->client->ps.powerups[PW_INVULNERABLE]
	    && victim->client && !OnSameTeam(shover, victim))
	{
		return VG_SHOVE_BLOCK;
	}

	*velocity   = s_fm.shoveStrength;
	*cooldownMs = s_fm.shoveCooldown;
	return VG_SHOVE_FUN;
}

/* ------------------------------------------------------------------ */
/* Goomba stomp                                                       */
/* ------------------------------------------------------------------ */

/*
 * Detection: player capsules are solid for each other (MASK_PLAYERSOLID
 * contains CONTENTS_BODY), so a player falling onto another one lands on
 * him and pmove reports the victim as groundEntityNum. ClientThink_real
 * remembers the ground entity and the vertical velocity from before
 * Pmove; a stomp is the transition "airborne -> standing on a living
 * enemy" with enough downward speed. Standing on a head afterwards does
 * nothing more (the stomper is no longer airborne before the next
 * Pmove), so one landing = one stomp.
 *
 * Means of death: MOD_CRUSH. It already exists in every table that
 * mirrors meansOfDeath_t (bg_misc.c modTable, cgame obituaries with the
 * "crushed" icon, Lua constants, Omni-bot, stats), prints "<victim> was
 * killed by <stomper>" and gives no weapon XP (SK_NUM_SKILLS) and no
 * weapon-stat line (WS_MAX), which suits a non-weapon kill. MOD_FALLING
 * was rejected: player_die rewrites it to MOD_SHOVE when the VICTIM was
 * shoved recently, which would credit the wrong player. A new MOD_* was
 * rejected because the enum is mirrored in all of the places above
 * (and in the stock client's cgame, which would print garbage for an
 * unknown value).
 *
 * The bounce changes the stomper's velocity on the server only; the
 * client predicts the landing and is corrected by the next snapshot, the
 * same as for an explosion's knockback (a short, one-off correction).
 */
void vg_FunGoomba_Check(gentity_t *ent, int preGroundEntityNum, float preVelocityZ)
{
	gentity_t *victim;
	float     speed;
	int       damage;
	vec3_t    point;
	int       groundNum;

	if (!s_fm.goomba || !ent->client || ent->health <= 0)
	{
		return;
	}

	groundNum = ent->client->ps.groundEntityNum;

	/* Only the landing moment: airborne before this Pmove, standing on a
	 * client now. */
	if (preGroundEntityNum != ENTITYNUM_NONE || groundNum < 0 || groundNum >= MAX_CLIENTS)
	{
		return;
	}

	speed = -preVelocityZ;
	if (speed < VG_GOOMBA_MIN_SPEED)
	{
		return;
	}

	victim = &g_entities[groundNum];
	/* Victim must be a living, playing enemy. PM_FREEZE (admin "freeze")
	 * counts as playing: a frozen player can be shot too. */
	if (!victim->inuse || !victim->client || victim == ent || victim->health <= 0
	    || (victim->client->ps.pm_type != PM_NORMAL && victim->client->ps.pm_type != PM_FREEZE)
	    || victim->client->sess.sessionTeam == TEAM_SPECTATOR
	    || OnSameTeam(ent, victim))
	{
		/* Teammates are simply stood on, as in the stock game. */
		return;
	}

	damage = (int)((speed / VG_GOOMBA_SPEED_DIVISOR) * s_fm.goombaDamage);
	if (damage < 1)
	{
		damage = 1;
	}

	/* Impact point: top of the victim's box (his head). dir NULL =
	 * no knockback for the victim; G_Damage handles warmup damage rules,
	 * spawn shield, friendly fire and the kill credit. */
	VectorCopy(victim->r.currentOrigin, point);
	point[2] += victim->r.maxs[2];
	G_Damage(victim, ent, ent, NULL, point, damage, 0, MOD_CRUSH);

	/* Classic bounce off the head. */
	ent->client->ps.velocity[2] = VG_GOOMBA_BOUNCE;

	if (g_developer.integer)
	{
		G_Printf("VG_Goomba: stomper=%d victim=%d speed=%.0f damage=%d\n",
		         (int)(ent - g_entities), groundNum, (double)speed, damage);
	}
}

/* ------------------------------------------------------------------ */
/* Weapon wars                                                        */
/* ------------------------------------------------------------------ */

/**
 * @brief The Axis-side weapon of the war mode (WP_NONE for knife/off).
 *        The Allied one is its weapEquiv in the weapon table, the same
 *        mapping the stock code uses when weapons change teams.
 */
static weapon_t vg_FM_WarWeaponAxis(vg_weaponwar_t mode)
{
	switch (mode)
	{
	case VG_WW_PANZER: return WP_PANZERFAUST;   /* Allies: WP_BAZOOKA                      */
	case VG_WW_SNIPER: return WP_K43;           /* Allies: WP_GARAND (scope = weapAlts)    */
	case VG_WW_RIFLE:  return WP_KAR98;         /* Allies: WP_CARBINE (no rifle grenades)  */
	default:           return WP_NONE;
	}
}

/**
 * @brief The war weapon for a team, WP_NONE for knife war / off.
 */
static weapon_t vg_FM_WarWeapon(vg_weaponwar_t mode, team_t team)
{
	weapon_t w = vg_FM_WarWeaponAxis(mode);

	if (w != WP_NONE && team == TEAM_ALLIES)
	{
		w = GetWeaponTableData(w)->weapEquiv;
	}
	return w;
}

/**
 * @brief Starting ammo for a weapon, taken from the class table of the
 *        class that normally carries it (e.g. the soldier's panzer
 *        entry), so a weapon war gives the same ammo as the stock game.
 *        Falls back to one clip in the weapon and two in reserve.
 */
static void vg_FM_StartingAmmo(weapon_t w, team_t team, int *ammo, int *clip)
{
	int pc, i;

	for (pc = 0; pc < NUM_PLAYER_CLASSES; pc++)
	{
		bg_playerclass_t *ci = GetPlayerClassesData(team, pc);

		for (i = 0; i < MAX_WEAPS_PER_CLASS && ci->classPrimaryWeapons[i].weapon; i++)
		{
			if (ci->classPrimaryWeapons[i].weapon == w)
			{
				*ammo = ci->classPrimaryWeapons[i].startingAmmo;
				*clip = ci->classPrimaryWeapons[i].startingClip;
				return;
			}
		}
	}

	*clip = GetWeaponTableData(w)->maxClip;
	*ammo = 2 * GetWeaponTableData(w)->maxClip;
}

/**
 * @brief Class items a weapon war keeps: the tools that make objectives,
 *        revives and resupply possible, so every map stays playable.
 *        Everything that kills on its own (grenades, pistols, landmines,
 *        satchels, rifle grenades, smoke/airstrike markers, binoculars =
 *        artillery) is left out — "only that weapon (+ knife)".
 */
static qboolean vg_FM_WarKeepsItem(weapon_t w)
{
	switch (w)
	{
	case WP_PLIERS:            /* engineer: build / defuse          */
	case WP_DYNAMITE:          /* engineer: destroy objectives      */
	case WP_MEDIC_SYRINGE:     /* medic: revive                     */
	case WP_MEDIC_ADRENALINE:  /* medic: adrenaline                 */
	case WP_MEDKIT:            /* medic: health packs               */
	case WP_AMMO:              /* field ops: ammo packs (war ammo)  */
		return qtrue;
	default:
		return qfalse;
	}
}

/*
 * Called by SetWolfSpawnWeapons after it cleared all weapons and gave
 * the knife. Gives the war weapon (current weapon) and the kept class
 * items, then the caller returns: no grenade, primary, secondary.
 *
 * Classes stay selectable as usual: the class still decides the tools
 * (pliers, syringe, ...), health, charge bars and skills; only the
 * firearm is replaced. Panzer for a non-soldier works because the
 * panzer's charge-bar check in pmove keys off the weapon (soldier charge
 * time, g_soldierChargeTime), not off the class; it shares that bar
 * (classWeaponTime) with the class tools, so e.g. a medic firing the
 * panzer has to wait for the bar before the next med pack.
 *
 * Bots: AddWeaponToPlayer sends the Omni-bot "weapon added" event for
 * the war weapon; Bot_Event_ResetWeapons already ran at the start of
 * SetWolfSpawnWeapons. Bots then pick from what they actually hold.
 */
qboolean vg_FunWeaponWar_SpawnWeapons(gclient_t *client)
{
	team_t           team = client->sess.sessionTeam;
	bg_playerclass_t *classInfo;
	weapon_t         w;
	int              i, ammo, clip;

	if (s_fm.weaponWar == VG_WW_NONE || (team != TEAM_AXIS && team != TEAM_ALLIES))
	{
		return qfalse;
	}

	w = vg_FM_WarWeapon(s_fm.weaponWar, team);
	if (w != WP_NONE)
	{
		vg_FM_StartingAmmo(w, team, &ammo, &clip);
		AddWeaponToPlayer(client, w, ammo, clip, qtrue);

		/* The rifle war gives the plain rifle: AddWeaponToPlayer also set
		 * its alternative (the rifle-grenade launcher). Take that bit away
		 * again — without the GPG40/M7 entry it would have no grenades
		 * anyway, and rifle grenades are exactly what "rifle only" is
		 * meant to exclude. The sniper war keeps its weapAlts (the scope),
		 * which is the same rifle, not another weapon. */
		if (s_fm.weaponWar == VG_WW_RIFLE && GetWeaponTableData(w)->weapAlts)
		{
			COM_BitClear(client->ps.weapons, GetWeaponTableData(w)->weapAlts);
#ifdef FEATURE_OMNIBOT
			Bot_Event_RemoveWeapon(client->ps.clientNum, Bot_WeaponGameToBot(GetWeaponTableData(w)->weapAlts));
#endif
		}
	}

	/* Class tools, with the same skill gating as the stock loop. */
	classInfo = BG_GetPlayerClassInfo(team, client->sess.playerType);
	for (i = 0; i < MAX_WEAPS_PER_CLASS && classInfo->classMiscWeapons[i].weapon; i++)
	{
		bg_weaponclass_t *wc = &classInfo->classMiscWeapons[i];

		if (!vg_FM_WarKeepsItem(wc->weapon))
		{
			continue;
		}
		if (BG_IsSkillAvailable(client->sess.skill, wc->skill, wc->minSkillLevel)
		    && client->sess.skill[wc->skill] >= wc->minSkillLevel)
		{
			AddWeaponToPlayer(client, wc->weapon, wc->startingAmmo, wc->startingClip, qfalse);
		}
	}

	return qtrue;
}

/**
 * @brief Does this means of death belong to the current war weapon?
 *        Used for the weapon-war damage multiplier. Compares the
 *        weapon shown for the MOD (modTable weaponIcon), so the scoped
 *        and unscoped rifle and both teams' variants all match.
 */
static qboolean vg_FM_IsWarMod(int mod)
{
	weapon_t w;

	if (!IS_VALID_MOD(mod))
	{
		return qfalse;
	}
	w = GetMODTableData(mod)->weaponIcon;

	switch (s_fm.weaponWar)
	{
	case VG_WW_PANZER:
		return (w == WP_PANZERFAUST || w == WP_BAZOOKA) ? qtrue : qfalse;
	case VG_WW_SNIPER:
		return (w == WP_K43 || w == WP_K43_SCOPE || w == WP_GARAND || w == WP_GARAND_SCOPE) ? qtrue : qfalse;
	case VG_WW_RIFLE:
		return (w == WP_KAR98 || w == WP_CARBINE) ? qtrue : qfalse;
	case VG_WW_KNIFE:
		/* MOD_BACKSTAB has no weapon icon of its own. Thrown knives
		 * (vg_fun_throwknives) use MOD_KNIFE too and are scaled as well. */
		return (w == WP_KNIFE || w == WP_KNIFE_KABAR || mod == MOD_BACKSTAB) ? qtrue : qfalse;
	default:
		return qfalse;
	}
}

/* ------------------------------------------------------------------ */
/* Damage rules                                                       */
/* ------------------------------------------------------------------ */

/**
 * @brief Player-on-player damage that the damage rules apply to: a real
 *        attacking player hitting another player. Excludes self damage,
 *        world/mover damage (falling, crushers, triggers: attacker is not
 *        a client) and the administrative MODs that use G_Damage to kill.
 */
static qboolean vg_FM_IsPvpHit(gentity_t *targ, gentity_t *attacker, int mod)
{
	if (!targ || !attacker || !targ->client || !attacker->client || targ == attacker)
	{
		return qfalse;
	}
	switch (mod)
	{
	case MOD_SWITCHTEAM:
	case MOD_SUICIDE:
	case MOD_SWAP_PLACES:
	case MOD_TELEFRAG:
		return qfalse;
	default:
		return qtrue;
	}
}

int vg_FunDamage_Scale(gentity_t *targ, gentity_t *attacker, int mod, int take)
{
	/* Weapon-war damage multiplier: only hits on other players with the
	 * war weapon. Self damage (panzer jumping) stays stock. */
	if (s_fm.weaponWar != VG_WW_NONE && s_fm.warDamage != 1.0f
	    && vg_FM_IsPvpHit(targ, attacker, mod) && vg_FM_IsWarMod(mod))
	{
		take = (int)(take * s_fm.warDamage);
		if (take < 1)
		{
			take = 1;
		}
	}
	return take;
}

/*
 * Called in G_Damage right after the hit region is known (HR_HEAD for a
 * headshot, from the multi-region capsules or the legacy head box).
 *
 * Headshot-only: player-on-player damage that did not hit the head does
 * nothing (no damage, no knockback). Consequence, on purpose: explosives,
 * flamethrower, knife and every other weapon that can not headshot deal
 * no damage to players either. Damage to objectives/constructibles, world
 * damage (falling) and self damage are unaffected. The goomba stomp
 * (MOD_CRUSH) counts as a head hit — it literally lands on the head.
 *
 * Instagib: any damage of at least 1 from an ENEMY player is lethal: the
 * damage is raised to the target's remaining health, so he goes down
 * (wounded, revivable by a medic — the normal ET "kill"). Hits that
 * already deal more stay as they are (a panzer may still gib). Team
 * damage is not raised. Note: also a far grenade splash of 1 HP kills.
 *
 * Both combine: with both on, only enemy headshots count and they kill.
 */
int vg_FunDamage_Final(gentity_t *targ, gentity_t *attacker, int mod, int take, int hr, int *knockback)
{
	if (!vg_FM_IsPvpHit(targ, attacker, mod))
	{
		return take;
	}

	if (s_fm.headshotOnly && hr != HR_HEAD && mod != MOD_CRUSH)
	{
		if (knockback)
		{
			*knockback = 0;
		}
		return 0;
	}

	if (s_fm.instagib && take > 0 && !OnSameTeam(targ, attacker) && take < targ->health)
	{
		take = targ->health;
	}

	return take;
}

/*
 * Knockback multiplier on g_knockback, applied in G_Damage to all
 * knockback (bullets, explosions, own rocket jumps). 0 = no knockback at
 * all. The explosive knockback envelope (G_ClampExplosiveKnockbackVelocity)
 * is widened by the same factor when it is above 1, otherwise the clamp
 * would eat the whole effect for explosions.
 */
float vg_FunKnockback_Scale(void)
{
	return s_fm.knockback;
}

/*
 * Low gravity. Decision: instead of changing the global g_gravity (which
 * would need a save/restore dance on every unset, map change and crash,
 * and would also change items, corpses and grenades), qagame scales the
 * per-player gravity right where the stock code copies g_gravity into
 * ps.gravity (ClientThink_real). g_gravity itself is never written, so
 * there is nothing to restore: unset the cvar (or vg_fun 0) and the next
 * frame uses g_gravity unchanged. ps.gravity is a networked playerState
 * field, so cgame predicts with exactly the same value (no configstring
 * entry needed). Grenades, items and bodies keep normal gravity.
 */
float vg_FunLowGrav_Scale(void)
{
	return s_fm.lowGrav;
}

/*
 * Free gravity (vg_fun_gravity). Same approach as low gravity above: only
 * the per-player ps.gravity changes, g_gravity is never written, so
 * grenades, items and bodies keep the map's gravity and nothing needs
 * restoring. Precedence with low gravity: vg_fun_gravity replaces
 * g_gravity as the *base*, vg_fun_lowgrav still scales that base
 * (g_active.c multiplies). So "gravity 400" alone gives 400, plus
 * "lowgrav 0.5" gives 200. Kept as two cvars because lowgrav is the
 * simple relative switch that works on every map, while gravity is the
 * absolute value a moon map wants regardless of the server's g_gravity.
 */
float vg_FunGravity_Base(float stockGravity)
{
	return s_fm.gravity > 0 ? (float)s_fm.gravity : stockGravity;
}

/* ------------------------------------------------------------------ */
/* Regeneration                                                       */
/* ------------------------------------------------------------------ */

/**
 * @brief Give one clip of reserve ammo for every firearm the player
 *        holds (each ammo type once: the K43 and its scope share it).
 *        Firearms = clip weapons plus the clip-less launchers (panzer /
 *        bazooka, mortar, flamethrower), for which "one clip" is the
 *        table's maxClip (one rocket, one shell, ...). Add_Ammo caps at
 *        the class/skill maximum. Grenades, rifle grenades, syringes,
 *        dynamite, mines and other items are not regenerated: those are
 *        resupplied by medics/field ops as usual.
 */
static void vg_FM_AddClips(gentity_t *ent)
{
	qboolean done[MAX_WEAPONS];
	weapon_t w;

	Com_Memset(done, 0, sizeof(done));

	for (w = WP_KNIFE; w < WP_NUM_WEAPONS; w++)
	{
		weapon_t ammoIdx;

		if (!COM_BitCheck(ent->client->ps.weapons, w))
		{
			continue;
		}
		if (!GetWeaponTableData(w)->useAmmo
		    || (GetWeaponTableData(w)->type & (WEAPON_TYPE_GRENADE | WEAPON_TYPE_RIFLENADE)))
		{
			continue;
		}
		if (!GetWeaponTableData(w)->useClip
		    && !(GetWeaponTableData(w)->type & (WEAPON_TYPE_PANZER | WEAPON_TYPE_MORTAR | WEAPON_TYPE_BEAM)))
		{
			continue;   /* clip-less item, not a launcher */
		}
		ammoIdx = GetWeaponTableData(w)->ammoIndex;
		if (done[ammoIdx])
		{
			continue;
		}
		done[ammoIdx] = qtrue;
		if (Add_Ammo(ent, w, GetWeaponTableData(w)->maxClip, qfalse) && g_developer.integer)
		{
			/* Diagnostic (developer 1): one line per refilled ammo type. */
			G_Printf("VG_Regen: ammo client=%d weapon=%d reserve=%d\n",
			         (int)(ent - g_entities), (int)w, ent->client->ps.ammo[ammoIdx]);
		}
	}
}

/*
 * Health: +vg_fun_regen_health HP per second up to the maximum, once the
 * player has taken no damage for vg_fun_regen_health_delay seconds
 * (lasthurt_time is set by G_Damage for every hit). Stacks with the
 * medic's own stock regeneration.
 *
 * Ammo: one clip per ammo type every vg_fun_regen_ammo seconds; during a
 * weapon war vg_fun_weaponwar_ammo_regen overrides that interval when it
 * is not 0. The first refill comes one interval after the spawn.
 *
 * Both stop for dead/wounded players and while the match is paused (the
 * caller only runs this when level.match_pause == PAUSE_NONE).
 */
void vg_FunMods_ClientThink(gentity_t *ent)
{
	gclient_t *client = ent->client;
	int       ammoInterval;

	if (!client || ent->health <= 0 || client->ps.pm_type != PM_NORMAL
	    || (client->ps.pm_flags & PMF_LIMBO)
	    || client->sess.sessionTeam == TEAM_SPECTATOR)
	{
		return;
	}

	if (s_fm.regenHealth > 0)
	{
		int calmUntil = client->lasthurt_time + s_fm.regenHealthDelay * 1000;

		if (level.time < calmUntil)
		{
			/* hurt recently: first tick exactly when the delay ends */
			client->vgRegenHealthNext = calmUntil;
		}
		else if (level.time >= client->vgRegenHealthNext
		         && ent->health < client->ps.stats[STAT_MAX_HEALTH])
		{
			ent->health += s_fm.regenHealth;
			if (ent->health > client->ps.stats[STAT_MAX_HEALTH])
			{
				ent->health = client->ps.stats[STAT_MAX_HEALTH];
			}
			client->ps.stats[STAT_HEALTH] = ent->health;
			client->vgRegenHealthNext     = level.time + 1000;
		}
	}

	ammoInterval = s_fm.regenAmmo;
	if (s_fm.weaponWar != VG_WW_NONE && s_fm.warAmmoRegen > 0)
	{
		ammoInterval = s_fm.warAmmoRegen;
	}

	if (ammoInterval > 0)
	{
		if (!client->vgRegenAmmoNext)
		{
			client->vgRegenAmmoNext = level.time + ammoInterval * 1000;
		}
		else if (level.time >= client->vgRegenAmmoNext)
		{
			vg_FM_AddClips(ent);
			client->vgRegenAmmoNext = level.time + ammoInterval * 1000;
		}
	}
	else
	{
		client->vgRegenAmmoNext = 0;
	}
}

/* ------------------------------------------------------------------ */
/* Body dragging                                                      */
/* ------------------------------------------------------------------ */

/**
 * @brief Can this medic drag that entity? Only WOUNDED teammates: a
 *        player who is down (PM_DEAD, health <= 0) but not yet in limbo,
 *        i.e. still revivable — which is the point of dragging him into
 *        cover. Bodies left behind after limbo ("corpse" entities) are
 *        not draggable: they can not be revived, and covert ops use them
 *        for uniform stealing via the same +activate key.
 */
static qboolean vg_FM_Draggable(gentity_t *medic, gentity_t *body)
{
	if (!body || !body->inuse || !body->client || body == medic)
	{
		return qfalse;
	}
	if (body->health > 0 || body->client->ps.pm_type != PM_DEAD
	    || (body->client->ps.pm_flags & PMF_LIMBO))
	{
		return qfalse;
	}
	return (body->client->sess.sessionTeam == medic->client->sess.sessionTeam) ? qtrue : qfalse;
}

/*
 * A medic holding +activate on a wounded teammate drags him: every frame
 * the body's velocity is set towards a point VG_DRAG_HOLD_DIST in front
 * of the medic (proportional pull, capped). The wounded player's own
 * pmove (PM_DEAD still moves with velocity, with stairs/step handling)
 * does the actual movement and collision; PMF_TIME_KNOCKBACK switches off
 * ground friction for that short moment, exactly like stock knockback.
 *
 * Grab: only on a fresh +activate press, aimed at the body within the
 * normal use range. Hold: keep the key down; the drag stops when the key
 * is released, the body is revived/goes to limbo/gibs, or ends up more
 * than VG_DRAG_KEEP_DIST away.
 *
 * Bots: Omni-bot medics never drag (they would need a script for it);
 * wounded bots can be dragged like anyone.
 */
qboolean vg_FunDrag_Activate(gentity_t *ent)
{
	gclient_t *client = ent->client;
	gentity_t *body   = NULL;
	vec3_t    forward, eye, end, want, pull;
	float     len;

	if (!s_fm.dragBodies || !client || client->sess.playerType != PC_MEDIC
	    || ent->health <= 0 || client->ps.pm_type != PM_NORMAL)
	{
		if (client)
		{
			client->vgDragTarget = 0;
		}
		return qfalse;
	}

	/* Keep holding the current body while it stays valid and close. */
	if (client->vgDragTarget > 0)
	{
		body = &g_entities[client->vgDragTarget - 1];
		if (!vg_FM_Draggable(ent, body)
		    || Distance(body->client->ps.origin, client->ps.origin) > VG_DRAG_KEEP_DIST)
		{
			body                 = NULL;
			client->vgDragTarget = 0;
		}
	}

	AngleVectors(client->ps.viewangles, forward, NULL, NULL);

	/* New grab only on the press itself (activateHeld is still qfalse in
	 * that frame, G_RunClient sets it after calling Cmd_Activate2_f). */
	if (!body && !client->activateHeld)
	{
		trace_t tr;

		VectorCopy(client->ps.origin, eye);
		eye[2] += client->ps.viewheight;
		VectorMA(eye, VG_DRAG_GRAB_DIST, forward, end);
		trap_Trace(&tr, eye, NULL, NULL, end, ent->s.number, CONTENTS_SOLID | CONTENTS_BODY | CONTENTS_CORPSE);

		if (tr.entityNum < MAX_CLIENTS && vg_FM_Draggable(ent, &g_entities[tr.entityNum]))
		{
			body                 = &g_entities[tr.entityNum];
			client->vgDragTarget = tr.entityNum + 1;
			trap_SendServerCommand(ent - g_entities,
			                       va("cpm \"%s\n\"", vg_Tr("^7Dragging %s^7 - hold +activate", body->client->pers.netname)));  /* i18n */
			if (g_developer.integer)
			{
				G_Printf("VG_Drag: grab medic=%d body=%d\n", (int)(ent - g_entities), tr.entityNum);
			}
		}
	}

	if (!body)
	{
		return qfalse;
	}

	/* Target point on the medic's horizontal view direction. */
	forward[2] = 0;
	VectorNormalize(forward);
	VectorMA(client->ps.origin, VG_DRAG_HOLD_DIST, forward, want);
	VectorSubtract(want, body->client->ps.origin, pull);
	pull[2] = 0;
	VectorScale(pull, VG_DRAG_GAIN, pull);

	len = VectorLength(pull);
	if (len > VG_DRAG_MAX_SPEED)
	{
		VectorScale(pull, VG_DRAG_MAX_SPEED / len, pull);
	}

	/* Horizontal only; gravity keeps the body on the floor. */
	body->client->ps.velocity[0] = pull[0];
	body->client->ps.velocity[1] = pull[1];
	body->client->ps.pm_time     = 100;
	body->client->ps.pm_flags   |= PMF_TIME_KNOCKBACK;

	return qtrue;
}

void vg_FunDrag_Release(gentity_t *ent)
{
	if (ent->client)
	{
		/* Diagnostic: where the body ended up (developer 1 only). */
		if (g_developer.integer && ent->client->vgDragTarget > 0)
		{
			gentity_t *body = &g_entities[ent->client->vgDragTarget - 1];

			if (body->client)
			{
				G_Printf("VG_Drag: release medic=%d body=%d pos=(%.0f %.0f %.0f)\n",
				         (int)(ent - g_entities), ent->client->vgDragTarget - 1,
				         (double)body->client->ps.origin[0], (double)body->client->ps.origin[1],
				         (double)body->client->ps.origin[2]);
			}
		}
		ent->client->vgDragTarget = 0;
	}
}

/* ------------------------------------------------------------------ */
/* Info: vg_status section, vg_funinfo command, join notice           */
/* ------------------------------------------------------------------ */

/**
 * @brief Name of the weapon-war mode for the info lines.
 */
static const char *vg_FM_WarName(vg_weaponwar_t mode)
{
	/* VG_N_ marks the names for the .pot; the caller sends them with
	 * vg_TrStr so they are translated as well (docs/I18N.md). */
	switch (mode)
	{
	case VG_WW_PANZER: return VG_N_("panzer");
	case VG_WW_SNIPER: return VG_N_("sniper");
	case VG_WW_RIFLE:  return VG_N_("rifle");
	case VG_WW_KNIFE:  return VG_N_("knife");
	default:           return VG_N_("off");
	}
}

/**
 * @brief Build the list of active fun features (all of them: the older
 *        double-jump, fast-reload and throwing knives too, so players see
 *        one complete list) into buf, ", "-separated; empty when none.
 *        i18n: every entry is a vg_Tr segment, so the whole list is
 *        translated by the client; vg_TrEnglish renders it for the
 *        server console (docs/I18N.md).
 */
static void vg_FM_BuildActiveList(char *buf, int size)
{
	float fr;

	buf[0] = '\0';

#define VG_FM_ADD(text) \
	do { if (buf[0]) { Q_strcat(buf, size, ", "); } Q_strcat(buf, size, (text)); } while (0)

	if (vg_Fun_GetInt("vg_fun_doublejump", 0))
	{
		VG_FM_ADD(vg_Tr("double jump"));
	}
	fr = vg_Fun_GetFloat("vg_fun_fastreload_multiplier", 1.0f);
	if (fr < 1.0f)
	{
		VG_FM_ADD(vg_Tr("fast reload x%.2f", (double)Com_Clamp(0.1f, 1.0f, fr)));
	}
	if (vg_Fun_GetInt("vg_fun_throwknives", 0))
	{
		VG_FM_ADD(vg_Tr("throwing knives"));
	}
	if (s_fm.shove)
	{
		VG_FM_ADD(vg_Tr("shove (%d)", s_fm.shoveStrength));
	}
	if (s_fm.goomba)
	{
		VG_FM_ADD(vg_Tr("goomba stomp x%.1f", (double)s_fm.goombaDamage));
	}
	if (s_fm.weaponWar != VG_WW_NONE)
	{
		VG_FM_ADD(vg_Tr("weapon war: %s", vg_TrStr(vg_FM_WarName(s_fm.weaponWar))));
	}
	if (s_fm.headshotOnly)
	{
		VG_FM_ADD(vg_Tr("headshots only"));
	}
	if (s_fm.instagib)
	{
		VG_FM_ADD(vg_Tr("instagib"));
	}
	if (s_fm.infiniteSprint)
	{
		VG_FM_ADD(vg_Tr("infinite sprint"));
	}
	if (s_fm.gravity > 0)
	{
		VG_FM_ADD(vg_Tr("gravity %d", s_fm.gravity));
	}
	if (s_fm.lowGrav < 1.0f)
	{
		VG_FM_ADD(vg_Tr("low gravity x%.2f", (double)s_fm.lowGrav));
	}
	if (s_fm.regenHealth > 0)
	{
		VG_FM_ADD(vg_Tr("health regen %d/s", s_fm.regenHealth));
	}
	if (s_fm.regenAmmo > 0 || (s_fm.weaponWar != VG_WW_NONE && s_fm.warAmmoRegen > 0))
	{
		VG_FM_ADD(vg_Tr("ammo regen"));
	}
	if (s_fm.knockback != 1.0f)
	{
		VG_FM_ADD(vg_Tr("knockback x%.1f", (double)s_fm.knockback));
	}
	if (s_fm.dragBodies)
	{
		VG_FM_ADD(vg_Tr("medics drag bodies"));
	}
	/* Fun group D: play dead, poison, dog tags, hurt speed (g_vg_fun_d.c). */
	vg_FunD_AddInfo(buf, size);
	/* Explosives & projectiles group (g_vg_fun_explosives.c). */
	vg_FunB_AddInfo(buf, size);

	/* Group C fun features (g_vg_fun_insanity.c / _sprees.c). */
	vg_FunC_AddInfo(buf, size);
	/* Fun group A (items & classes): appends its own entries. */
	vg_FunA_AddInfo(buf, size);

#undef VG_FM_ADD
}

void vg_FunMods_PrintActive(gentity_t *ent)
{
	char list[MAX_STRING_CHARS];
	char mapList[MAX_STRING_CHARS];

	vg_FM_BuildActiveList(list, sizeof(list));
	/* Map settings that apply right now (already included in the active
	 * list above, because they come through the same helpers); named
	 * separately so players and admins see that the map chose them. */
	vg_FunMap_Describe(mapList, sizeof(mapList));

	if (!ent)
	{
		/* Server console: plain English, segments rendered. */
		G_Printf("^7  Active features:  %s\n", list[0] ? vg_TrEnglish(list) : "(none)");
		if (mapList[0])
		{
			/* mapList holds vg_Tr segments too (vg_FunMap_Describe). */
			G_Printf("^7  Map settings:     %s (%s)\n", vg_TrEnglish(mapList), level.rawmapname);
		}
		else if (vg_FunMap_IgnoredByOperator())
		{
			G_Printf("^7  Map settings:     ignored (vg_fun_mapsettings 0)\n");
		}
		return;
	}

	if (!vg_Fun_IsActive())
	{
		CP(va("print \"%s\n\"", vg_Tr("^7Fun mode is off on this server (cup rules, vg_fun 0).")));
		return;
	}
	/* i18n: the list holds vg_Tr segments; as a %s argument they are
	 * nested segments, which the cgame translates too. */
	CP(va("print \"%s\n\"", vg_Tr("^7Fun mode is on. Active features: ^3%s", list[0] ? list : vg_TrStr("none"))));
	/* Map settings line(s), translated the same way: the map name is a
	 * plain value, mapList consists of nested segments. */
	if (mapList[0])
	{
		CP(va("print \"%s\n\"", vg_Tr("^7Set by this map (%s): ^3%s", level.rawmapname, mapList)));
	}
	else if (vg_FunMap_IgnoredByOperator())
	{
		CP(va("print \"%s\n\"", vg_Tr("^7This map suggests fun settings, but the server ignores them (vg_fun_mapsettings 0).")));
	}
}

void vg_FunInfo_Cmd(gentity_t *ent, unsigned int dwCommand, int value)
{
	(void)dwCommand;
	(void)value;
	vg_FunMods_PrintActive(ent);
}

void vg_FunMods_ClientBegin(gentity_t *ent)
{
	char list[MAX_STRING_CHARS];
	char mapList[MAX_STRING_CHARS];

	if (!vg_Fun_IsActive() || (ent->r.svFlags & SVF_BOT))
	{
		return;
	}
	vg_FM_BuildActiveList(list, sizeof(list));
	if (!list[0])
	{
		return;
	}
	vg_FunMap_Describe(mapList, sizeof(mapList));
	if (mapList[0])
	{
		/* e.g. "Fun mode: weapon war: sniper (map: weapon war sniper)" -
		 * tells the joining player the map, not the server, chose it.
		 * Translated like /vg_funinfo above (both lists are segments). */
		CP(va("print \"%s\n\"", vg_Tr("^7Fun mode: ^3%s^7 (map: ^3%s^7; details: /vg_funinfo)", list, mapList)));
		return;
	}
	/* The fun-mode join line; translated like /vg_funinfo above. */
	CP(va("print \"%s\n\"", vg_Tr("^7Fun mode: ^3%s^7 (details: /vg_funinfo)", list)));
}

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
 * g_vg_fun_explosives.c — fun mode, group "explosives & projectiles"
 * (server side only, no cgame change).
 *
 * Features (each its own vg_fun_* family, default off, cup-locked,
 * map-overridable; admin view in docs/VG_FUN_MODE.md):
 *
 *   grenade kicking     vg_fun_kick (bitmask 0..127, bit 64 = armed
 *                       dynamite), _force, _lift, _range,
 *                       _angle, _cooldown, _owner, _classes, _teams
 *   party panzer        vg_fun_partypanzer, _pattern, _spread, _damage,
 *                       _max, _maxlive, _cooldown, _teams
 *   medpack panzer      vg_fun_panzer_suicides, _medpack_count,
 *                       _medpack_speed
 *   rocket physics      vg_fun_rocket_speed, _gravity, _guided,
 *                       _guided_speed, _turnrate, _steer_delay,
 *                       _homing_range, _homing_angle, _homing_warn,
 *                       _maxsteered
 *   shootable missiles  vg_fun_vulnerable (bitmask), _health, _size,
 *                       _splash, _team, _credit, _delay
 *   dynamite            vg_fun_dynamite_time, _chain, _chain_radius,
 *                       _chain_delay, _chain_unarmed, _chain_team
 *
 * Cup lock and cache
 * ------------------
 * Same contract as g_vg_funmods.c: every value is read through the
 * vg_Fun_Get* helpers (cup default = "off"/stock whenever vg_fun is 0,
 * map settings from g_vg_funmap.c included) once per server frame into
 * s_fb by vg_FunB_Refresh; the hooks below only read s_fb. Every number
 * is clamped to its documented range right there, so a typo in a cvar
 * or a map's .vgfun can never produce a nonsense value.
 *
 * Hooks into stock code (one line each, all no-ops when off):
 *   g_cmds.c    Cmd_Activate2_f      vg_FunB_KickActivate
 *   g_weapon.c  FireWeapon           vg_FunB_WeaponFired
 *               G_ArmDynamite        vg_FunB_DynamiteFuseMs / _Notice
 *               Bullet_Fire_Extended vg_FunB_Bullet
 *   g_combat.c  player_die           vg_FunB_PlayerDie
 *               G_RadiusDamage,
 *               etpro_RadiusDamage   vg_FunB_Explosion
 *
 * Anti-abuse (ET has 1024 entities and every missile is broadcast):
 * the party panzer has a per-shot cap (<= 25), a global cap on live
 * rockets and an optional per-player cooldown; steered rockets have a
 * global cap (beyond it rockets fly straight); kicks have a per-player
 * cooldown; detonations caused by this file are always deferred to a
 * later think, so chains of explosions can never recurse.
 *
 * Clean-room note
 * ---------------
 * Grenade kicking, party panzers, guided/homing rockets, shootable
 * projectiles and dynamite chaining exist in other ET mods (see the
 * fun-feature catalogue in vanguard-dev research); only the behaviour
 * descriptions were used. Everything here is written on top of our
 * ETLegacy code (fire_missile, G_ExplodeMissile, LaunchItem, the stock
 * trajectory system) and uses only stock game assets.
 */

#include "g_local.h"
#include "g_vanguard.h"
#include "bg_vg_i18n.h"                 /* vg_Tr: translatable player texts (docs/I18N.md) */
#include "g_vg_fun_explosives_core.h"   /* SDK-free maths, unit-tested */

/* ------------------------------------------------------------------ */
/* Bits and constants                                                 */
/* ------------------------------------------------------------------ */

/* vg_fun_kick bitmask: which projectiles can be kicked. */
#define VG_KICK_GRENADE   1    /* hand grenades (both teams)            */
#define VG_KICK_RIFLENADE 2    /* rifle grenades (GPG40 / M7)           */
#define VG_KICK_SMOKE     4    /* covert ops smoke grenade              */
#define VG_KICK_AIRSTRIKE 8    /* field ops airstrike marker canister   */
#define VG_KICK_DYNAMITE  16   /* dynamite that is NOT armed            */
#define VG_KICK_SATCHEL   32   /* covert ops satchel charge             */
/* v0.13.0 QA fix: armed dynamite has its own opt-in bit, NOT part of
 * the old "everything" value 63. Kicking an armed dynamite can move it
 * into or out of an objective's field after the planted / defused flow
 * ran (see vg_FB_KickUnplant), so servers must ask for it explicitly. */
#define VG_KICK_DYNARMED  64   /* armed dynamite (may bypass objective announcements) */

/* vg_fun_vulnerable bitmask: which projectiles can be shot down. */
#define VG_VULN_ROCKET    1    /* panzerfaust / bazooka rocket          */
#define VG_VULN_GRENADE   2    /* hand grenades                         */
#define VG_VULN_RIFLENADE 4    /* rifle grenades                        */
#define VG_VULN_AIRSTRIKE 8    /* airstrike marker before the call      */
#define VG_VULN_SATCHEL   16   /* satchel charges                       */
#define VG_VULN_DYNAMITE  32   /* dynamite that is NOT armed            */
#define VG_VULN_DYNARMED  64   /* armed dynamite (can blow objectives)  */
#define VG_VULN_MORTAR    128  /* mortar shells                         */

/* gentity_t.vgFunBFlags (g_local.h). */
#define VG_FB_STEER   1    /* guided / homing: steered every frame        */
#define VG_FB_GRAV    2    /* vg_fun_rocket_gravity applies               */
#define VG_FB_HPINIT  4    /* vgFunBHp was initialised                    */
#define VG_FB_DOOMED  8    /* a detonation is scheduled: leave it alone   */
#define VG_FB_WARNED  16   /* homing target got its lock-on warning       */
#define VG_FB_PARTY   32   /* rocket of a party-panzer pattern            */

/* Stock rocket speed (weapon_antitank_fire scales its direction by it)
 * and lifetime (the panzer row of weapFireTable: nextThink 20000). */
#define VG_FB_STOCK_ROCKET_SPEED 2500.0f
#define VG_FB_STOCK_ROCKET_LIFE  20000

/* Kick reach geometry (see vg_FunB_KickActivate): largest height gap
 * between the player's origin (hip height) and the projectile — covers
 * a grenade on the floor (~24-40 below) and one on a low step — and the
 * horizontal distance under which a projectile counts as "at the feet"
 * whatever the facing. */
#define VG_KICK_MAX_DZ 64.0f
#define VG_KICK_UNDER  16.0f

/* Rocket physics step: longest step integrated at once (ms). After a
 * pause or a hitch the rocket must not "jump" by a huge dt. */
#define VG_FB_MAX_STEP_MS 100

/* Antilag window for bullets vs projectiles (ms): a bullet tests the
 * projectile where the shooter SAW it (his command time), but never
 * further back than this, like the stock antilag's own limit. */
#define VG_FB_ANTILAG_MAX_MS 400

/* Default party pattern: an X of 9 rockets. One macro for both the
 * registration and the read: vg_Fun_GetString registers the cvar with
 * the default it is given, and two different defaults for one cvar make
 * the engine print "given initial values" on every frame. */
#define VG_FB_DEFAULT_PATTERN "10001/01010/00100/01010/10001"

/* Length of the guided-rocket aim trace (the shooter's crosshair). */
#define VG_FB_AIM_TRACE 8192.0f

/* ------------------------------------------------------------------ */
/* Cache                                                              */
/* ------------------------------------------------------------------ */

/**
 * @brief The group's cvar values as of the current server frame, already
 *        clamped. Filled by vg_FunB_Refresh. Ranges are documented next
 *        to each read below and in docs/VG_FUN_MODE.md.
 */
typedef struct
{
	/* grenade kicking */
	int   kick;              /* VG_KICK_* mask, 0 = off                   */
	float kickForce;         /* horizontal kick speed u/s                 */
	float kickLift;          /* extra upward speed u/s                    */
	float kickRange;         /* reach from the body (origin) in units     */
	float kickAngle;         /* half-angle of the horizontal cone, deg    */
	int   kickCooldown;      /* ms between two kicks of one player        */
	int   kickOwner;         /* 0 keep, 1 kicker, 2 kicker if enemy's     */
	int   kickClasses;       /* class bitmask, 0 = all                    */
	int   kickTeams;         /* 1 own team's, 2 enemy's, 3 both           */

	/* party panzer */
	qboolean party;
	float    partySpread;    /* degrees per grid step                     */
	float    partyDamage;    /* damage multiplier of pattern rockets      */
	int      partyMax;       /* rockets per shot cap, 1..25               */
	int      partyMaxLive;   /* live rockets on the map cap               */
	int      partyCooldown;  /* ms between two patterns of one player     */
	int      partyTeams;     /* 1 axis, 2 allies, 3 both                  */
	char     partyPatternText[64];
	vg_fbc_cell_t partyCells[VG_FBC_PATTERN_MAX_CELLS];
	int      partyCellCount; /* 0 = invalid pattern (single rocket)       */

	/* medpack panzer */
	int   panzerSuicides;    /* self-kills before the switch, 0 = off     */
	int   medpackCount;      /* packs per shot                            */
	float medpackSpeed;      /* launch speed u/s                          */

	/* rocket physics */
	float rocketSpeed;       /* u/s, 0 = stock 2500                       */
	float rocketGravity;     /* u/s^2, 0 = off (straight line)            */
	int   rocketGuided;      /* 0 off, 1 guided, 2 homing                 */
	float rocketGuidedSpeed; /* u/s of steered rockets, 0 = rocketSpeed   */
	float rocketTurnRate;    /* deg/s                                     */
	int   rocketSteerDelay;  /* ms of straight flight before steering     */
	float homingRange;       /* units                                     */
	float homingAngle;       /* half-angle of the seeker cone, degrees    */
	qboolean homingWarn;     /* centre-print to the locked target         */
	int   maxSteered;        /* steered rockets on the map cap            */

	/* shootable projectiles */
	int   vuln;              /* VG_VULN_* mask, 0 = off                   */
	int   vulnHealth;        /* hit points of a projectile                */
	float vulnSize;          /* hit radius for bullets in units           */
	qboolean vulnSplash;     /* explosions damage projectiles too         */
	qboolean vulnTeam;       /* 1 = own team's projectiles can be hit too */
	qboolean vulnCredit;     /* 1 = the shooter gets the kills            */
	int   vulnDelay;         /* ms from "destroyed" to the explosion      */

	/* dynamite */
	int   dynaTime;          /* fuse in seconds, 0 = stock 30             */
	int   dynaChain;         /* 0 off, 1 dynamite sets off, 2 any blast   */
	float dynaChainRadius;   /* units, 0 = the blast's own splash radius  */
	int   dynaChainDelay;    /* ms between blast and chained explosion    */
	qboolean dynaChainUnarmed; /* unarmed dynamite chains too             */
	int   dynaChainTeam;     /* 0 any, 1 same team only, 2 enemy only     */
} vg_funb_t;

static vg_funb_t s_fb;

/* qtrue once vg_FB_UpdatePattern parsed s_fb.partyPatternText (any text,
 * also an empty one). Statics start at qfalse and the game module is
 * reloaded on every map load, so each map parses (and warns) once. */
static qboolean s_fbPatternParsed = qfalse;

/** @brief Clamp helper for ints (Com_Clamp works on floats). */
static int vg_FB_ClampInt(int v, int lo, int hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

/**
 * @brief "0 = off/stock, otherwise clamp" for the float values whose 0
 *        means "use the stock behaviour" (rocket speed, gravity, ...).
 */
static float vg_FB_ZeroOrClamp(float v, float lo, float hi)
{
	if (v <= 0.0f)
	{
		return 0.0f;
	}
	return Com_Clamp(lo, hi, v);
}

/* ------------------------------------------------------------------ */
/* Registration, refresh, info                                        */
/* ------------------------------------------------------------------ */

void vg_FunB_RegisterCvars(void)
{
	/* Fun: explosives & projectiles (this file). Every toggle defaults
	 * to off / stock (0, or the stock value where a number is shown), so
	 * vg_fun 1 alone changes nothing. vg_fun 0 locks all of them to
	 * these cup defaults through vg_Fun_GetInt/GetFloat/GetString. The
	 * non-toggle values are the fun-mode defaults used once the toggle
	 * is on; their ranges are clamped in vg_FunB_Refresh. None of them
	 * is mirrored into CS_VG_FUN: everything is server-side (missile
	 * trajectories reach cgame through the normal entity state). */

	/* Grenade kicking (+activate on a grenade / canister). */
	vg_Fun_RegisterCvar("vg_fun_kick",                   "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_kick_force",             "500",  CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_kick_lift",              "200",  CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_kick_range",             "80",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_kick_angle",             "30",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_kick_cooldown",          "1000", CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_kick_owner",             "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_kick_classes",           "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_kick_teams",             "3",    CVAR_ARCHIVE);

	/* Party panzer: one shot fires a pattern of rockets. */
	vg_Fun_RegisterCvar("vg_fun_partypanzer",            "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_partypanzer_pattern",    VG_FB_DEFAULT_PATTERN, CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_partypanzer_spread",     "3",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_partypanzer_damage",     "1.0",  CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_partypanzer_max",        "9",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_partypanzer_maxlive",    "60",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_partypanzer_cooldown",   "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_partypanzer_teams",      "3",    CVAR_ARCHIVE);

	/* Medpack panzer: after N panzer self-kills the panzer fires packs. */
	vg_Fun_RegisterCvar("vg_fun_panzer_suicides",        "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_panzer_medpack_count",   "1",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_panzer_medpack_speed",   "900",  CVAR_ARCHIVE);

	/* Rocket physics (panzerfaust / bazooka). */
	vg_Fun_RegisterCvar("vg_fun_rocket_speed",           "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_rocket_gravity",         "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_rocket_guided",          "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_rocket_guided_speed",    "1200", CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_rocket_turnrate",        "120",  CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_rocket_steer_delay",     "150",  CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_rocket_homing_range",    "2000", CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_rocket_homing_angle",    "60",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_rocket_homing_warn",     "1",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_rocket_maxsteered",      "16",   CVAR_ARCHIVE);

	/* Shootable projectiles. */
	vg_Fun_RegisterCvar("vg_fun_vulnerable",             "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_vulnerable_health",      "20",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_vulnerable_size",        "12",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_vulnerable_splash",      "1",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_vulnerable_team",        "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_vulnerable_credit",      "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_vulnerable_delay",       "100",  CVAR_ARCHIVE);

	/* Dynamite fuse and chain reaction. */
	vg_Fun_RegisterCvar("vg_fun_dynamite_time",          "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_dynamite_chain",         "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_dynamite_chain_radius",  "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_dynamite_chain_delay",   "300",  CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_dynamite_chain_unarmed", "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_dynamite_chain_team",    "0",    CVAR_ARCHIVE);
}

/**
 * @brief Re-parse the party-panzer pattern when its text changed. An
 *        invalid pattern is reported once per change in the server
 *        console (like an unknown vg_fun_weaponwar) and then fires a
 *        single rocket, so a typo never breaks the panzer.
 */
static void vg_FB_UpdatePattern(const char *text)
{
	int dropped = 0;

	/* Parse once per change of the text. The "already parsed" state is
	 * its own flag: the old test "same text AND text not empty" treated
	 * an EMPTY pattern as "never parsed", so `vg_fun_partypanzer_pattern
	 * ""` re-parsed and printed the invalid-pattern warning on every
	 * server frame (20 lines/s in the console and log; found by the
	 * v0.13.0 QA soak). Empty is just another invalid text now: warned
	 * about once, single rocket. The decision is the unit-tested
	 * vg_FBC_PatternNeedsParse (g_vg_fun_explosives_core.c). */
	if (!vg_FBC_PatternNeedsParse(s_fbPatternParsed, s_fb.partyPatternText, text))
	{
		return;
	}
	s_fbPatternParsed = qtrue;
	Q_strncpyz(s_fb.partyPatternText, text, sizeof(s_fb.partyPatternText));
	s_fb.partyCellCount = vg_FBC_ParsePattern(text, s_fb.partyCells, VG_FBC_PATTERN_MAX_CELLS, &dropped);
	if (!s_fb.partyCellCount)
	{
		G_Printf("VG_Fun: invalid vg_fun_partypanzer_pattern \"%s\" (rows of 0/1, up to 5x5, rows separated by / or +) - single rocket\n", text);
	}
}

void vg_FunB_Refresh(void)
{
	char pattern[64];

	/* Kick: bitmask 0..63; force 100..2000 u/s; lift 0..1000 u/s; range
	 * 32..160 units (stock +activate reach is 96); cone 5..90 degrees;
	 * cooldown 100..10000 ms; owner 0..2; classes 0..31; teams 1..3. */
	/* 0..127 since the armed-dynamite bit 64 (v0.13.0 QA fix). */
	s_fb.kick         = vg_FB_ClampInt(vg_Fun_GetInt("vg_fun_kick", 0), 0, 127);
	s_fb.kickForce    = Com_Clamp(100.0f, 2000.0f, vg_Fun_GetFloat("vg_fun_kick_force", 500.0f));
	s_fb.kickLift     = Com_Clamp(0.0f, 1000.0f, vg_Fun_GetFloat("vg_fun_kick_lift", 200.0f));
	s_fb.kickRange    = Com_Clamp(32.0f, 160.0f, vg_Fun_GetFloat("vg_fun_kick_range", 80.0f));
	s_fb.kickAngle    = Com_Clamp(5.0f, 90.0f, vg_Fun_GetFloat("vg_fun_kick_angle", 30.0f));
	s_fb.kickCooldown = vg_FB_ClampInt(vg_Fun_GetInt("vg_fun_kick_cooldown", 1000), 100, 10000);
	s_fb.kickOwner    = vg_FB_ClampInt(vg_Fun_GetInt("vg_fun_kick_owner", 0), 0, 2);
	s_fb.kickClasses  = vg_FB_ClampInt(vg_Fun_GetInt("vg_fun_kick_classes", 0), 0, 31);
	s_fb.kickTeams    = vg_FB_ClampInt(vg_Fun_GetInt("vg_fun_kick_teams", 3), 1, 3);

	/* Party panzer: spread 0.5..20 degrees; damage x0..2 (0 = harmless
	 * fireworks); max 1..25 rockets; maxlive 10..300; cooldown
	 * 0..60000 ms; teams 1..3. */
	s_fb.party         = vg_Fun_GetInt("vg_fun_partypanzer", 0) ? qtrue : qfalse;
	s_fb.partySpread   = Com_Clamp(0.5f, 20.0f, vg_Fun_GetFloat("vg_fun_partypanzer_spread", 3.0f));
	s_fb.partyDamage   = Com_Clamp(0.0f, 2.0f, vg_Fun_GetFloat("vg_fun_partypanzer_damage", 1.0f));
	s_fb.partyMax      = vg_FB_ClampInt(vg_Fun_GetInt("vg_fun_partypanzer_max", 9), 1, VG_FBC_PATTERN_MAX_CELLS);
	s_fb.partyMaxLive  = vg_FB_ClampInt(vg_Fun_GetInt("vg_fun_partypanzer_maxlive", 60), 10, 300);
	s_fb.partyCooldown = vg_FB_ClampInt(vg_Fun_GetInt("vg_fun_partypanzer_cooldown", 0), 0, 60000);
	s_fb.partyTeams    = vg_FB_ClampInt(vg_Fun_GetInt("vg_fun_partypanzer_teams", 3), 1, 3);
	vg_Fun_GetString("vg_fun_partypanzer_pattern", VG_FB_DEFAULT_PATTERN, pattern, sizeof(pattern));
	vg_FB_UpdatePattern(pattern);

	/* Medpack panzer: 0..50 self-kills; 1..5 packs; 200..2500 u/s. */
	s_fb.panzerSuicides = vg_FB_ClampInt(vg_Fun_GetInt("vg_fun_panzer_suicides", 0), 0, 50);
	s_fb.medpackCount   = vg_FB_ClampInt(vg_Fun_GetInt("vg_fun_panzer_medpack_count", 1), 1, 5);
	s_fb.medpackSpeed   = Com_Clamp(200.0f, 2500.0f, vg_Fun_GetFloat("vg_fun_panzer_medpack_speed", 900.0f));

	/* Rocket physics: speed 0 or 300..6000 u/s (below 300 a rocket
	 * hangs in the air, above 6000 it crosses a map in one second and
	 * tunnels through thin brushes); gravity 0 or 50..3000 u/s^2 (800 =
	 * the stock g_gravity); guided 0..2; guided speed 0 or 300..6000;
	 * turn rate 10..720 deg/s; steer delay 0..2000 ms; homing range
	 * 200..8000; homing cone 5..180 degrees; maxsteered 1..64. */
	s_fb.rocketSpeed       = vg_FB_ZeroOrClamp(vg_Fun_GetFloat("vg_fun_rocket_speed", 0.0f), 300.0f, 6000.0f);
	s_fb.rocketGravity     = vg_FB_ZeroOrClamp(vg_Fun_GetFloat("vg_fun_rocket_gravity", 0.0f), 50.0f, 3000.0f);
	s_fb.rocketGuided      = vg_FB_ClampInt(vg_Fun_GetInt("vg_fun_rocket_guided", 0), 0, 2);
	s_fb.rocketGuidedSpeed = vg_FB_ZeroOrClamp(vg_Fun_GetFloat("vg_fun_rocket_guided_speed", 1200.0f), 300.0f, 6000.0f);
	s_fb.rocketTurnRate    = Com_Clamp(10.0f, 720.0f, vg_Fun_GetFloat("vg_fun_rocket_turnrate", 120.0f));
	s_fb.rocketSteerDelay  = vg_FB_ClampInt(vg_Fun_GetInt("vg_fun_rocket_steer_delay", 150), 0, 2000);
	s_fb.homingRange       = Com_Clamp(200.0f, 8000.0f, vg_Fun_GetFloat("vg_fun_rocket_homing_range", 2000.0f));
	s_fb.homingAngle       = Com_Clamp(5.0f, 180.0f, vg_Fun_GetFloat("vg_fun_rocket_homing_angle", 60.0f));
	s_fb.homingWarn        = vg_Fun_GetInt("vg_fun_rocket_homing_warn", 1) ? qtrue : qfalse;
	s_fb.maxSteered        = vg_FB_ClampInt(vg_Fun_GetInt("vg_fun_rocket_maxsteered", 16), 1, 64);

	/* Shootable projectiles: mask 0..255; health 1..500; size 2..64
	 * units; delay 0..2000 ms. */
	s_fb.vuln       = vg_FB_ClampInt(vg_Fun_GetInt("vg_fun_vulnerable", 0), 0, 255);
	s_fb.vulnHealth = vg_FB_ClampInt(vg_Fun_GetInt("vg_fun_vulnerable_health", 20), 1, 500);
	s_fb.vulnSize   = Com_Clamp(2.0f, 64.0f, vg_Fun_GetFloat("vg_fun_vulnerable_size", 12.0f));
	s_fb.vulnSplash = vg_Fun_GetInt("vg_fun_vulnerable_splash", 1) ? qtrue : qfalse;
	s_fb.vulnTeam   = vg_Fun_GetInt("vg_fun_vulnerable_team", 0) ? qtrue : qfalse;
	s_fb.vulnCredit = vg_Fun_GetInt("vg_fun_vulnerable_credit", 0) ? qtrue : qfalse;
	s_fb.vulnDelay  = vg_FB_ClampInt(vg_Fun_GetInt("vg_fun_vulnerable_delay", 100), 0, 2000);

	/* Dynamite: fuse 0 or 5..120 s; chain 0..2; radius 0 or 32..2000;
	 * delay 0..5000 ms; team 0..2. */
	s_fb.dynaTime = vg_Fun_GetInt("vg_fun_dynamite_time", 0);
	s_fb.dynaTime = s_fb.dynaTime > 0 ? vg_FB_ClampInt(s_fb.dynaTime, 5, 120) : 0;
	s_fb.dynaChain        = vg_FB_ClampInt(vg_Fun_GetInt("vg_fun_dynamite_chain", 0), 0, 2);
	s_fb.dynaChainRadius  = vg_FB_ZeroOrClamp(vg_Fun_GetFloat("vg_fun_dynamite_chain_radius", 0.0f), 32.0f, 2000.0f);
	s_fb.dynaChainDelay   = vg_FB_ClampInt(vg_Fun_GetInt("vg_fun_dynamite_chain_delay", 300), 0, 5000);
	s_fb.dynaChainUnarmed = vg_Fun_GetInt("vg_fun_dynamite_chain_unarmed", 0) ? qtrue : qfalse;
	s_fb.dynaChainTeam    = vg_FB_ClampInt(vg_Fun_GetInt("vg_fun_dynamite_chain_team", 0), 0, 2);
}

void vg_FunB_AddInfo(char *buf, int size)
{
	/* Same style as vg_FM_BuildActiveList: every entry a vg_Tr segment,
	 * so the client translates the whole list (docs/I18N.md). */
#define VG_FB_ADD(text) \
	do { if (buf[0]) { Q_strcat(buf, size, ", "); } Q_strcat(buf, size, (text)); } while (0)

	if (s_fb.kick)
	{
		VG_FB_ADD(vg_Tr("grenade kicking"));
	}
	if (s_fb.party)
	{
		VG_FB_ADD(vg_Tr("party panzer (%d rockets)", s_fb.partyCellCount ? (s_fb.partyCellCount < s_fb.partyMax ? s_fb.partyCellCount : s_fb.partyMax) : 1));
	}
	if (s_fb.panzerSuicides > 0)
	{
		VG_FB_ADD(vg_Tr("medpack panzer after %d self-kills", s_fb.panzerSuicides));
	}
	if (s_fb.rocketSpeed > 0.0f)
	{
		VG_FB_ADD(vg_Tr("rocket speed %d", (int)s_fb.rocketSpeed));
	}
	if (s_fb.rocketGravity > 0.0f)
	{
		VG_FB_ADD(vg_Tr("rocket gravity %d", (int)s_fb.rocketGravity));
	}
	if (s_fb.rocketGuided == 1)
	{
		VG_FB_ADD(vg_Tr("guided rockets"));
	}
	else if (s_fb.rocketGuided == 2)
	{
		VG_FB_ADD(vg_Tr("homing rockets"));
	}
	if (s_fb.vuln)
	{
		VG_FB_ADD(vg_Tr("shootable projectiles"));
	}
	if (s_fb.dynaTime > 0)
	{
		VG_FB_ADD(vg_Tr("dynamite fuse %d s", s_fb.dynaTime));
	}
	if (s_fb.dynaChain)
	{
		VG_FB_ADD(vg_Tr("dynamite chain reaction"));
	}

#undef VG_FB_ADD
}

/* ------------------------------------------------------------------ */
/* Shared helpers                                                     */
/* ------------------------------------------------------------------ */

/** @brief Panzerfaust or bazooka rocket? */
static qboolean vg_FB_IsRocket(const gentity_t *m)
{
	return (m->s.weapon == WP_PANZERFAUST || m->s.weapon == WP_BAZOOKA) ? qtrue : qfalse;
}

/** @brief Armed dynamite: the stock code marks it by its think function
 *         (G_ArmDynamite sets G_ExplodeMissile, DynaFree tests it). */
static qboolean vg_FB_DynamiteArmed(const gentity_t *m)
{
	return (m->s.weapon == WP_DYNAMITE && m->think == G_ExplodeMissile) ? qtrue : qfalse;
}

/** @brief Class bitmask check (0 = all), same meaning as
 *         vg_fun_doublejump_classes: bit (1 << PC_*). */
static qboolean vg_FB_ClassAllowed(const gclient_t *client, int mask)
{
	if (!mask)
	{
		return qtrue;
	}
	return (mask & (1 << client->sess.playerType)) ? qtrue : qfalse;
}

/** @brief Team bitmask check: 1 axis, 2 allies. */
static qboolean vg_FB_TeamAllowed(int team, int mask)
{
	if (team == TEAM_AXIS)
	{
		return (mask & 1) ? qtrue : qfalse;
	}
	if (team == TEAM_ALLIES)
	{
		return (mask & 2) ? qtrue : qfalse;
	}
	return qfalse;
}

/**
 * @brief Is there a straight line without world geometry between a and
 *        b? Players and other missiles do not block (MASK_SOLID only),
 *        the ignored entity is the projectile itself.
 */
static qboolean vg_FB_ClearLine(const vec3_t a, const vec3_t b, int ignore)
{
	trace_t tr;

	trap_Trace(&tr, a, NULL, NULL, b, ignore, MASK_SOLID);
	return (tr.fraction >= 1.0f || tr.entityNum == ignore) ? qtrue : qfalse;
}

/**
 * @brief Schedule a projectile's explosion delayMs from now. Never
 *        explodes synchronously: the callers run inside damage loops
 *        (G_RadiusDamage, bullet traces), and a nested explosion there
 *        would recurse and walk freed entities. The stock think does the
 *        rest (G_ExplodeMissile: splash, event, objective scoring for
 *        planted dynamite, freeing).
 *
 * @param attacker who destroyed it, for vg_fun_vulnerable_credit (NULL
 *                 for chain reactions: the owner keeps the kills)
 */
static void vg_FB_Detonate(gentity_t *m, gentity_t *attacker, int delayMs)
{
	int when = level.time + delayMs;

	m->vgFunBFlags |= VG_FB_DOOMED;

	if (m->s.weapon == WP_SMOKE_MARKER)
	{
		/* Airstrike canister: only cancel the strike while it has not
		 * been called yet (the stock "thrower went spectator" cancel:
		 * no damage, pop next think). Once the planes are on their way
		 * the canister is only smoke; destroying it changes nothing. */
		if (m->think == weapon_checkAirStrikeThink)
		{
			m->splashDamage = 0;
			m->think        = G_ExplodeMissile;
			m->nextthink    = when;
		}
		return;
	}

	if (m->s.weapon == WP_DYNAMITE && !vg_FB_DynamiteArmed(m))
	{
		/* Unarmed dynamite: G_ExplodeMissile is fine, but DynaFree (its
		 * free callback) would treat it as armed once its think is
		 * G_ExplodeMissile and fire "defused" map-script events for
		 * nearby constructibles. It was never armed, so no tidy-up. */
		m->free = NULL;
	}
	else if (m->think == G_ExplodeMissile && m->nextthink > 0 && m->nextthink <= when)
	{
		return;   /* already due earlier (e.g. armed dynamite about to blow) */
	}

	/* vg_fun_vulnerable_credit 1: the shooter takes the projectile over.
	 * Owner, parent AND team move together, like a kicked grenade
	 * (vg_FunB_KickActivate): G_Damage and player_die decide friendly
	 * fire / teamkills from the attacker's team OR the inflictor's
	 * s.teamNum, so moving only the parent made a destroyed enemy
	 * grenade hurt nobody with friendly fire off and logged every kill
	 * as a teamkill with it on (QA review v0.13.0).
	 * Dynamite never changes hands: its team decides which objective it
	 * destroys (G_ExplodeMissile), and a defender shooting armed enemy
	 * dynamite on his own objective must neither get the destruction XP
	 * nor turn it into his team's charge. The airstrike canister returned
	 * above (no damage, nothing to credit). Only reached when this hit
	 * really schedules the detonation, so a grenade already about to go
	 * off is not "stolen". */
	if (attacker && attacker->client && s_fb.vulnCredit && m->s.weapon != WP_DYNAMITE)
	{
		m->parent        = attacker;
		m->r.ownerNum    = attacker->s.number;
		m->s.teamNum     = attacker->client->sess.sessionTeam;
	}

	m->think     = G_ExplodeMissile;
	m->nextthink = when;
}

/* ------------------------------------------------------------------ */
/* Grenade kicking                                                    */
/* ------------------------------------------------------------------ */

/** @brief VG_KICK_* bit of a projectile, 0 = not kickable at all. */
static int vg_FB_KickBit(const gentity_t *m)
{
	switch (m->s.weapon)
	{
	case WP_GRENADE_LAUNCHER:
	case WP_GRENADE_PINEAPPLE:
		return VG_KICK_GRENADE;
	case WP_GPG40:
	case WP_M7:
		return VG_KICK_RIFLENADE;
	case WP_SMOKE_BOMB:
		return VG_KICK_SMOKE;
	case WP_SMOKE_MARKER:
		return VG_KICK_AIRSTRIKE;
	case WP_DYNAMITE:
		/* Armed and unarmed dynamite need different bits (bit 64 is
		 * the opt-in for armed dynamite, see VG_KICK_DYNARMED). The
		 * values match vg_FBC_DynamiteKickBit, which the unit test
		 * covers. */
		return vg_FBC_DynamiteKickBit(vg_FB_DynamiteArmed(m) ? 1 : 0);
	case WP_SATCHEL:
		return VG_KICK_SATCHEL;
	default:
		return 0;
	}
}

/*
 * vg_FB_KickUnplant - undo the "planted" state of an armed dynamite
 * that is being kicked (only reachable with vg_fun_kick bit 64).
 *
 * Why (v0.13.0 QA): the stock code decides at ARMING time whether a
 * dynamite is "planted" on an objective (G_DynamitePlantedAnnoucement:
 * etpro_misc_1 bit 1, "dynamited" script event, popup). Only a planted
 * dynamite can destroy an objective when it explodes, and only a
 * defuse sends the "defused" event back. A kick moves the dynamite
 * without either flow: it could carry the planted state into another
 * objective's field (objective destroyed without its own "planted"
 * announcement), or leave the field while the script still counts it
 * as planted.
 *
 * Rule: a kick ends the plant. We send the same "defused" events and
 * popup a stock defuse sends for that spot (trigger_objective_info
 * with a func_explosive target, else a dynamitable constructible in
 * splash range), clear the planted flag and the free callback. The
 * kicked dynamite still explodes and hurts players, but it can no
 * longer destroy any objective: G_ExplodeMissile's objective block
 * needs the planted flag, and G_Damage refuses unplanted dynamite on
 * constructibles (bani fix #238) and on explosives that belong to an
 * objective (targ->parent check). No skill points and no
 * "Dynamite_Diffuse" log line (nobody defused it); we log our own
 * "VG_Kick: unplant" line instead.
 */
static void vg_FB_KickUnplant(gentity_t *m, gentity_t *kicker)
{
	int        entityList[MAX_GENTITIES];
	int        num, i;
	vec3_t     org, mins, maxs;
	const char *teamStr;
	int        kickTeam = kicker->client->sess.sessionTeam;

	if (!vg_FBC_KickUnplants(vg_FB_DynamiteArmed(m) ? 1 : 0, (m->etpro_misc_1 & 1) ? 1 : 0))
	{
		/* Armed but never planted (or not armed): no script has seen it.
		 * Clear the free callback anyway: DynaFree would otherwise send
		 * "defused" for constructibles near wherever it lands. */
		if (m->s.weapon == WP_DYNAMITE && vg_FB_DynamiteArmed(m))
		{
			m->free = NULL;
		}
		return;
	}

	/* Same team word the stock defuse passes: the one who ended it. */
	teamStr = kickTeam == TEAM_AXIS ? "axis" : "allies";

	/* 1. Objective trigger field around the dynamite (stock defuse: the
	 *    dynamite's hitbox, a trigger_objective_info that targets a
	 *    func_explosive, not disabled). */
	VectorCopy(m->r.currentOrigin, org);
	SnapVector(org);
	VectorAdd(org, GetWeaponFireTableData(m->s.weapon)->hitBox[0], mins);
	VectorAdd(org, GetWeaponFireTableData(m->s.weapon)->hitBox[1], maxs);
	num = trap_EntitiesInBox(mins, maxs, entityList, MAX_GENTITIES);
	for (i = 0; i < num; i++)
	{
		gentity_t *hit = &g_entities[entityList[i]];
		gentity_t *pm;

		if (!(hit->r.contents & CONTENTS_TRIGGER) || hit->s.eType != ET_OID_TRIGGER
		    || !(hit->spawnflags & (AXIS_OBJECTIVE | ALLIED_OBJECTIVE)) || (hit->spawnflags & 128)
		    || !hit->target_ent || hit->target_ent->s.eType != ET_EXPLOSIVE)
		{
			continue;
		}
		G_Script_ScriptEvent(hit->target_ent, "defused", teamStr);
		pm                = G_PopupMessage(PM_DYNAMITE);
		pm->s.effect2Time = 1;     /* 1 = defused */
		pm->s.effect3Time = hit->s.teamNum;
		pm->s.teamNum     = kickTeam;
		G_LogPrintf("VG_Kick: unplant %d %d %s\n", (int)(kicker - g_entities), m->s.number,
		            hit->parent ? hit->parent->track : hit->track);
		goto done;
	}

	/* 2. Otherwise a dynamitable constructible in splash range (stock
	 *    defuse's second loop). */
	VectorCopy(m->r.currentOrigin, org);
	org[2] += 4;
	G_TempTraceIgnorePlayersAndBodies();
	num = EntsThatRadiusCanDamage(org, m->splashRadius, entityList);
	G_ResetTempTraceIgnoreEnts();
	for (i = 0; i < num; i++)
	{
		gentity_t *hit = &g_entities[entityList[i]];
		gentity_t *pm;

		if (hit->s.eType != ET_CONSTRUCTIBLE || (hit->spawnflags & CONSTRUCTIBLE_INVULNERABLE)
		    || hit->constructibleStats.weaponclass < 1)
		{
			continue;
		}
		G_Script_ScriptEvent(hit, "defused", teamStr);
		pm                = G_PopupMessage(PM_DYNAMITE);
		pm->s.effect2Time = 1;
		pm->s.effect3Time = hit->parent ? hit->parent->s.teamNum : hit->s.teamNum;
		pm->s.teamNum     = kickTeam;
		G_LogPrintf("VG_Kick: unplant %d %d %s\n", (int)(kicker - g_entities), m->s.number,
		            hit->track ? hit->track : "constructible");
		break;
	}

done:
	/* The plant is over: no objective destruction from this dynamite
	 * any more, and no second "defused" from DynaFree when it is freed. */
	m->etpro_misc_1 &= ~1;
	m->free          = NULL;
}

/*
 * +activate on a grenade / canister lying (or flying) in front of the
 * player kicks it away: within vg_fun_kick_range units of the body,
 * inside a horizontal cone of +-vg_fun_kick_angle degrees around the
 * facing direction, at most VG_KICK_MAX_DZ above/below, with no wall in
 * between; the nearest such projectile is kicked. Called from Cmd_Activate2_f on the FRESH press
 * only (the caller checks activateHeld), after body dragging and before
 * the stock shove and uniform stealing, so holding +activate never
 * kicks twice and a medic dragging a body never kicks.
 *
 * Shove keeps priority for players: when a player stands on the
 * activate line closer than the projectile, this returns qfalse and the
 * stock code shoves him (the existing vg_fun_shove behaviour is
 * untouched). Agreed dispatch order with the items group:
 *   drag -> kick (this) -> live uniform steal / items -> stock.
 *
 * Kick physics: the projectile gets a fresh TR_GRAVITY trajectory from
 * where it is, along the view direction (pitch clamped so looking down
 * gives a flat kick and looking up at most a 60 degree lob) times
 * vg_fun_kick_force, plus vg_fun_kick_lift upwards. The stock missile
 * code then bounces / explodes it as usual (grenade fuse keeps running,
 * armed dynamite keeps ticking).
 *
 * Owner: by default the projectile keeps its owner (kills stay with the
 * thrower). vg_fun_kick_owner 1 hands it to the kicker, 2 only when it
 * was an enemy's (kick it back and the kill is yours). Dynamite and
 * satchels never change owner: their team decides who may defuse /
 * detonate them, and handing an armed dynamite to the other team would
 * make it undefusable for its own engineers.
 *
 * Bots never kick (Omni-bot has no idea of the feature; a bot pressing
 * use at a door next to a grenade must not punt it).
 */
qboolean vg_FunB_KickActivate(gentity_t *ent)
{
	gclient_t *client = ent->client;
	gentity_t *best   = NULL;
	float     bestDist = 0.0f;
	vec3_t    forward, flatFwd, foot, angles, vel;
	int       i, team;

	if (!s_fb.kick || !client || ent->health <= 0 || client->ps.pm_type != PM_NORMAL
	    || (ent->r.svFlags & SVF_BOT))
	{
		return qfalse;
	}
	team = client->sess.sessionTeam;
	if ((team != TEAM_AXIS && team != TEAM_ALLIES) || !vg_FB_ClassAllowed(client, s_fb.kickClasses)
	    || level.time < client->vgKickNextTime)
	{
		return qfalse;
	}

	/* Reach is measured from the body (ps.origin, about hip height), not
	 * from the eyes, and the cone is horizontal (where the player faces):
	 * a grenade lies at the feet, ~60 units below the eyes, and a
	 * view-cone test from the eyes would make the player stare straight
	 * down to kick it. The rig test showed exactly that (dist 66 but
	 * 75 degrees below the crosshair). Height difference is limited
	 * separately (VG_KICK_MAX_DZ). */
	VectorCopy(client->ps.origin, foot);
	AngleVectors(client->ps.viewangles, forward, NULL, NULL);
	VectorSet(flatFwd, forward[0], forward[1], 0.0f);
	if (VectorNormalize(flatFwd) <= 0.0f)
	{
		/* Looking exactly straight up/down: take the yaw alone. */
		vec3_t yawOnly;

		VectorSet(yawOnly, 0.0f, client->ps.viewangles[YAW], 0.0f);
		AngleVectors(yawOnly, flatFwd, NULL, NULL);
	}

	for (i = MAX_CLIENTS; i < level.num_entities; i++)
	{
		gentity_t *m = &g_entities[i];
		float     dist;
		qboolean  own;

		if (!m->inuse || m->s.eType != ET_MISSILE || !(vg_FB_KickBit(m) & s_fb.kick)
		    || (m->vgFunBFlags & VG_FB_DOOMED))
		{
			continue;
		}
		own = (m->s.teamNum == team) ? qtrue : qfalse;
		if ((own && !(s_fb.kickTeams & 1)) || (!own && !(s_fb.kickTeams & 2)))
		{
			continue;
		}
		{
			vec3_t flat;

			/* Projectile projected onto the player's hip height for the
			 * horizontal cone + reach test; the height gap is checked
			 * on its own. A projectile almost straight below/above
			 * (closer than VG_KICK_UNDER horizontally) always counts. */
			VectorCopy(m->r.currentOrigin, flat);
			flat[2] = foot[2];
			if (Q_fabs(m->r.currentOrigin[2] - foot[2]) > VG_KICK_MAX_DZ)
			{
				continue;
			}
			if (Distance(flat, foot) <= VG_KICK_UNDER)
			{
				dist = Distance(flat, foot);
			}
			else if (!vg_FBC_InViewCone(foot, flatFwd, flat, s_fb.kickAngle, s_fb.kickRange, &dist))
			{
				dist = -1.0f;
			}
		}
		if (dist < 0.0f)
		{
			if (g_developer.integer && Distance(foot, m->r.currentOrigin) < 300.0f)
			{
				/* Diagnostic: a kickable thing nearby, but out of reach
				 * or outside the view cone (developer 1 only). */
				G_Printf("VG_Kick: candidate %d weapon=%d at (%.0f %.0f %.0f) dist=%.0f not in cone/range\n", m->s.number,
				         m->s.weapon, (double)m->r.currentOrigin[0], (double)m->r.currentOrigin[1],
				         (double)m->r.currentOrigin[2], (double)Distance(foot, m->r.currentOrigin));
			}
			continue;
		}
		if (best && dist >= bestDist)
		{
			continue;
		}
		if (!vg_FB_ClearLine(foot, m->r.currentOrigin, m->s.number))
		{
			continue;   /* behind a wall or a door */
		}
		best     = m;
		bestDist = dist;
	}

	if (!best)
	{
		if (g_developer.integer)
		{
			/* Diagnostic: why a press did not kick (developer 1 only). */
			G_Printf("VG_Kick: nothing kickable in view client=%d at=(%.0f %.0f %.0f)\n", (int)(ent - g_entities),
			         (double)foot[0], (double)foot[1], (double)foot[2]);
		}
		return qfalse;
	}

	/* A player closer on the activate line gets shoved instead. */
	{
		trace_t tr;
		vec3_t  end;

		VectorMA(foot, bestDist, flatFwd, end);
		trap_Trace(&tr, foot, NULL, NULL, end, ent->s.number, CONTENTS_BODY);
		if (tr.fraction < 1.0f && tr.entityNum >= 0 && tr.entityNum < MAX_CLIENTS)
		{
			return qfalse;
		}
	}

	/* Armed dynamite (bit 64): the kick ends its plant first, see
	 * vg_FB_KickUnplant (planted / defused flow stays consistent). */
	if (best->s.weapon == WP_DYNAMITE)
	{
		vg_FB_KickUnplant(best, ent);
	}

	VectorCopy(client->ps.viewangles, angles);
	if (angles[PITCH] > 0.0f)
	{
		angles[PITCH] = 0.0f;     /* looking down: flat kick along the floor */
	}
	else if (angles[PITCH] < -60.0f)
	{
		angles[PITCH] = -60.0f;   /* looking up: at most a steep lob */
	}
	AngleVectors(angles, forward, NULL, NULL);
	VectorScale(forward, s_fb.kickForce, vel);
	vel[2] += s_fb.kickLift;

	/* Fresh trajectory from the current spot. One unit up so a resting
	 * grenade does not start inside the floor it lies on. */
	VectorCopy(best->r.currentOrigin, best->s.pos.trBase);
	best->s.pos.trBase[2]  += 1.0f;
	best->s.pos.trType      = TR_GRAVITY;
	best->s.pos.trTime      = level.time;
	VectorCopy(vel, best->s.pos.trDelta);
	SnapVector(best->s.pos.trDelta);
	best->s.groundEntityNum = ENTITYNUM_NONE;
	/* G_RunMissile drops CONTENTS_BODY from a resting projectile's clip
	 * mask; a kicked one bounces off players again like a thrown one. */
	best->clipmask = GetWeaponFireTableData(best->s.weapon)->clipMask;

	if (best->s.weapon != WP_DYNAMITE && best->s.weapon != WP_SATCHEL
	    && (s_fb.kickOwner == 1 || (s_fb.kickOwner == 2 && best->s.teamNum != team)))
	{
		/* New owner: parent = kill credit, ownerNum = the missile trace
		 * ignores him, teamNum = friendly-fire rules and smoke colour
		 * (G_Damage compares the victim's team with the inflictor's). */
		best->parent     = ent;
		best->r.ownerNum = ent->s.number;
		best->s.teamNum  = team;
	}

	/* The stock bounce sound of that projectile (cgame plays its
	 * missileBouncingSound for EV_GRENADE_BOUNCE). */
	G_AddEvent(best, EV_GRENADE_BOUNCE, 0);
	trap_LinkEntity(best);

	client->vgKickNextTime = level.time + s_fb.kickCooldown;

	/* Always logged, like the stock "Shove:" line (log analysis, tests). */
	G_LogPrintf("Kick: %d %d %d\n", (int)(ent - g_entities), best->s.number, best->s.weapon);
	return qtrue;
}

/* ------------------------------------------------------------------ */
/* Rocket physics                                                     */
/* ------------------------------------------------------------------ */

/** @brief Number of live steered rockets (for vg_fun_rocket_maxsteered). */
static int vg_FB_CountSteered(void)
{
	int i, n = 0;

	for (i = MAX_CLIENTS; i < level.num_entities; i++)
	{
		const gentity_t *m = &g_entities[i];

		if (m->inuse && m->s.eType == ET_MISSILE && (m->vgFunBFlags & VG_FB_STEER))
		{
			n++;
		}
	}
	return n;
}

/**
 * @brief Where a guided rocket wants to go: the point under the
 *        shooter's crosshair. qfalse when the shooter can no longer
 *        guide it (dead, in limbo, gone): the rocket then flies on
 *        straight, like a stock rocket.
 */
static qboolean vg_FB_GuidedAim(gentity_t *m, vec3_t aim)
{
	gentity_t *p = m->parent;
	vec3_t    eye, fwd, end;
	trace_t   tr;

	if (!p || !p->inuse || !p->client || p->health <= 0
	    || p->client->pers.connected != CON_CONNECTED
	    || (p->client->ps.pm_flags & PMF_LIMBO))
	{
		return qfalse;
	}
	VectorCopy(p->client->ps.origin, eye);
	eye[2] += p->client->ps.viewheight;
	AngleVectors(p->client->ps.viewangles, fwd, NULL, NULL);
	VectorMA(eye, VG_FB_AIM_TRACE, fwd, end);
	trap_Trace(&tr, eye, NULL, NULL, end, p->s.number, MASK_SHOT);
	VectorCopy(tr.endpos, aim);
	return qtrue;
}

/** @brief Can this player be a homing target of the rocket? */
static qboolean vg_FB_HomingCandidate(const gentity_t *m, const gentity_t *t)
{
	if (!t->inuse || !t->client || t->health <= 0
	    || t->client->ps.pm_type != PM_NORMAL
	    || (t->client->ps.pm_flags & PMF_LIMBO)
	    || (t->client->sess.sessionTeam != TEAM_AXIS && t->client->sess.sessionTeam != TEAM_ALLIES)
	    || t->client->sess.sessionTeam == m->s.teamNum)
	{
		return qfalse;
	}
	/* Spawn-shielded players take no damage anyway; a disguised covert
	 * ops looks like a teammate to the seeker (the disguise is the
	 * whole point of that class). */
	if (t->client->ps.powerups[PW_INVULNERABLE] || t->client->ps.powerups[PW_OPS_DISGUISED])
	{
		return qfalse;
	}
	return qtrue;
}

/**
 * @brief Homing: keep the current lock while the target stays valid,
 *        in range and visible; otherwise lock the enemy with the
 *        smallest angle off the flight direction inside the seeker
 *        cone. Returns qfalse when there is nothing to home on.
 */
static qboolean vg_FB_HomingAim(gentity_t *m, const vec3_t pos, const vec3_t dir, vec3_t aim)
{
	gentity_t *t;
	int       i, bestNum = -1;
	float     bestCos  = -2.0f;
	float     cosLimit = (float)cos(DEG2RAD(s_fb.homingAngle));

	if (m->vgFunBTarget > 0)
	{
		t = &g_entities[m->vgFunBTarget - 1];
		if (vg_FB_HomingCandidate(m, t)
		    && Distance(pos, t->r.currentOrigin) <= s_fb.homingRange
		    && vg_FB_ClearLine(pos, t->r.currentOrigin, m->s.number))
		{
			VectorCopy(t->r.currentOrigin, aim);
			return qtrue;
		}
		m->vgFunBTarget = 0;
	}

	for (i = 0; i < level.maxclients; i++)
	{
		vec3_t to;
		float  dist, c;

		t = &g_entities[i];
		if (!vg_FB_HomingCandidate(m, t))
		{
			continue;
		}
		VectorSubtract(t->r.currentOrigin, pos, to);
		dist = VectorNormalize(to);
		if (dist > s_fb.homingRange)
		{
			continue;
		}
		c = DotProduct(to, dir);
		if (c < cosLimit || c <= bestCos)
		{
			continue;
		}
		if (!vg_FB_ClearLine(pos, t->r.currentOrigin, m->s.number))
		{
			continue;
		}
		bestCos = c;
		bestNum = i;
	}

	if (bestNum < 0)
	{
		return qfalse;
	}

	m->vgFunBTarget = bestNum + 1;
	t               = &g_entities[bestNum];
	VectorCopy(t->r.currentOrigin, aim);

	if (s_fb.homingWarn && !(m->vgFunBFlags & VG_FB_WARNED) && !(t->r.svFlags & SVF_BOT))
	{
		/* Once per rocket: the target hears about it, the shooter sees
		 * the rocket turn. */
		m->vgFunBFlags |= VG_FB_WARNED;
		CPx(bestNum, va("cp \"%s\" 1", vg_Tr("^1Homing rocket locked on you!")));
	}
	if (g_developer.integer)
	{
		G_Printf("VG_Rocket: homing lock rocket=%d target=%d\n", m->s.number, bestNum);
	}
	return qtrue;
}

/*
 * Think of a rocket with vg_fun_rocket_gravity and/or guided/homing.
 * Replaces the stock 20 s G_ExplodeMissile think; vgFunBExpire counts
 * the remaining lifetime down instead (by the clamped step, so a match
 * pause does not eat it).
 *
 * Every frame: evaluate where the rocket is now, adjust its velocity
 * (steering = turn-rate limited rotation of the direction, speed kept;
 * gravity = v.z -= g * dt) and start a new TR_LINEAR segment from here.
 * cgame interpolates TR_LINEAR between snapshots and orients the rocket
 * model along trDelta, so clients see a smooth curve without any cgame
 * change. Cost: one entity-state delta per rocket per frame, which the
 * maxsteered cap bounds.
 */
static void vg_FB_RocketThink(gentity_t *m)
{
	vec3_t pos, vel, dir, aim;
	float  speed, dt;
	int    stepMs;

	stepMs = level.time - m->vgFunBLastTime;
	if (stepMs <= 0)
	{
		stepMs = 1;
	}
	else if (stepMs > VG_FB_MAX_STEP_MS)
	{
		stepMs = VG_FB_MAX_STEP_MS;
	}
	m->vgFunBLastTime = level.time;
	m->vgFunBExpire  -= stepMs;
	if (m->vgFunBExpire <= 0)
	{
		G_ExplodeMissile(m);
		return;
	}
	dt = stepMs * 0.001f;

	BG_EvaluateTrajectory(&m->s.pos, level.time, pos, qfalse, m->s.effect2Time);
	VectorCopy(m->s.pos.trDelta, vel);
	speed = VectorLength(vel);

	if ((m->vgFunBFlags & VG_FB_STEER) && level.time - m->spawnTime >= s_fb.rocketSteerDelay && speed > 0.0f)
	{
		qboolean haveAim = qfalse;

		VectorScale(vel, 1.0f / speed, dir);
		if (s_fb.rocketGuided == 1)
		{
			haveAim = vg_FB_GuidedAim(m, aim);
		}
		else if (s_fb.rocketGuided == 2)
		{
			haveAim = vg_FB_HomingAim(m, pos, dir, aim);
		}
		/* An admin switching vg_fun_rocket_guided off mid-flight (or cup
		 * mode via map change, which frees the rocket anyway) simply
		 * stops the steering: haveAim stays qfalse. */
		if (haveAim)
		{
			vec3_t want;

			VectorSubtract(aim, pos, want);
			vg_FBC_Steer(dir, want, DEG2RAD(s_fb.rocketTurnRate) * dt, dir);
			VectorScale(dir, speed, vel);
		}
	}

	if (m->vgFunBFlags & VG_FB_GRAV)
	{
		vel[2] -= s_fb.rocketGravity * dt;
	}

	VectorCopy(pos, m->s.pos.trBase);
	m->s.pos.trTime = level.time;
	VectorCopy(vel, m->s.pos.trDelta);
	SnapVector(m->s.pos.trDelta);

	m->nextthink = level.time + 1;   /* every server frame */
}

/**
 * @brief Speed, gravity and steering for a freshly fired rocket (also
 *        every rocket of a party pattern).
 */
static void vg_FB_ApplyRocketPhysics(gentity_t *m, qboolean *steerSlotsLeft)
{
	qboolean steer = (s_fb.rocketGuided && *steerSlotsLeft) ? qtrue : qfalse;
	float    speed = steer && s_fb.rocketGuidedSpeed > 0.0f ? s_fb.rocketGuidedSpeed : s_fb.rocketSpeed;
	vec3_t   dir;

	if (speed > 0.0f && VectorNormalize2(m->s.pos.trDelta, dir) > 0.0f)
	{
		VectorScale(dir, speed, m->s.pos.trDelta);
		SnapVector(m->s.pos.trDelta);
	}

	if (!steer && s_fb.rocketGravity <= 0.0f)
	{
		return;   /* speed only: the stock TR_LINEAR flight does the rest */
	}

	m->vgFunBFlags   |= (steer ? VG_FB_STEER : 0) | (s_fb.rocketGravity > 0.0f ? VG_FB_GRAV : 0);
	m->vgFunBExpire   = VG_FB_STOCK_ROCKET_LIFE;
	m->vgFunBLastTime = level.time;
	m->think          = vg_FB_RocketThink;
	m->nextthink      = level.time + 1;

	if (steer && vg_FB_CountSteered() >= s_fb.maxSteered)
	{
		/* This one already counts itself; the next rocket flies straight. */
		*steerSlotsLeft = qfalse;
	}
}

/* ------------------------------------------------------------------ */
/* Party panzer / medpack panzer                                      */
/* ------------------------------------------------------------------ */

/** @brief Live panzer/bazooka rockets on the map. */
static int vg_FB_CountRockets(void)
{
	int i, n = 0;

	for (i = MAX_CLIENTS; i < level.num_entities; i++)
	{
		const gentity_t *m = &g_entities[i];

		if (m->inuse && m->s.eType == ET_MISSILE && vg_FB_IsRocket(m))
		{
			n++;
		}
	}
	return n;
}

/**
 * @brief Medpack panzer: replace the rocket by med packs thrown along
 *        the aim. The packs are the stock medic packs (LaunchItem with
 *        the health item, G_MagicSink after 30 s), so pickup, healing
 *        and sinking behave exactly like a medic's. Several packs fan
 *        out 6 degrees apart.
 * @return the first pack (reported to Omni-bot like the medic's throw)
 */
static gentity_t *vg_FB_FireMedpacks(gentity_t *ent, gentity_t *rocket)
{
	gentity_t *first = NULL;
	vec3_t    start;
	int       i;

	VectorCopy(rocket->s.pos.trBase, start);
	G_FreeEntity(rocket);   /* never linked yet: freeing it is invisible */

	for (i = 0; i < s_fb.medpackCount; i++)
	{
		vec3_t    angles, dir, vel;
		gentity_t *pack;

		VectorCopy(ent->client->ps.viewangles, angles);
		angles[YAW] += ((float)i - (float)(s_fb.medpackCount - 1) * 0.5f) * 6.0f;
		AngleVectors(angles, dir, NULL, NULL);
		VectorScale(dir, s_fb.medpackSpeed, vel);
		vel[2] += 50.0f;   /* small lob like the medic's own throw */

		pack            = LaunchItem(BG_GetItem(ITEM_HEALTH), start, vel, ent->s.number);
		pack->think     = G_MagicSink;
		pack->nextthink = level.time + 30000;
		pack->parent    = ent;
		if (!first)
		{
			first = pack;
		}
	}
	if (g_developer.integer)
	{
		G_Printf("VG_Panzer: medpacks client=%d count=%d\n", (int)(ent - g_entities), s_fb.medpackCount);
	}
	return first;
}

/*
 * Called by FireWeapon after the weapon's fire function. For a
 * panzerfaust / bazooka shot, in this order:
 *
 *   1. Medpack panzer: after vg_fun_panzer_suicides panzer self-kills
 *      on this map the rocket becomes med packs (no party, no physics).
 *   2. Party panzer: the stock rocket becomes the first rocket of the
 *      pattern, the others are spawned with fire_missile from the same
 *      muzzle point, each turned by its grid offset times
 *      vg_fun_partypanzer_spread. Capped by vg_fun_partypanzer_max per
 *      shot and by vg_fun_partypanzer_maxlive live rockets on the map;
 *      within vg_fun_partypanzer_cooldown of the last pattern the shot
 *      is a single stock rocket.
 *   3. Rocket physics on every rocket of the shot.
 *
 * The extra rockets cost no extra ammo or charge (the stock shot paid
 * for one); bots fire party patterns too (they just see one rocket).
 */
gentity_t *vg_FunB_WeaponFired(gentity_t *ent, gentity_t *shot)
{
	gentity_t *rockets[VG_FBC_PATTERN_MAX_CELLS];
	int       count = 1, i;
	qboolean  steerSlots;

	if (!shot || !ent || !ent->client || !shot->inuse || shot->s.eType != ET_MISSILE || !vg_FB_IsRocket(shot))
	{
		return shot;
	}

	if (s_fb.panzerSuicides > 0 && ent->client->pers.vgPanzerSuicides >= s_fb.panzerSuicides)
	{
		return vg_FB_FireMedpacks(ent, shot);
	}

	rockets[0] = shot;

	if (s_fb.party && s_fb.partyCellCount > 1
	    && vg_FB_TeamAllowed(ent->client->sess.sessionTeam, s_fb.partyTeams)
	    && level.time >= ent->client->vgPartyNextTime)
	{
		int   want   = s_fb.partyCellCount < s_fb.partyMax ? s_fb.partyCellCount : s_fb.partyMax;
		int   budget = s_fb.partyMaxLive - vg_FB_CountRockets();   /* the shot counts already */
		float speed  = VectorLength(shot->s.pos.trDelta);

		if (want - 1 > budget)
		{
			want = budget + 1;
		}
		if (speed <= 0.0f)
		{
			speed = VG_FB_STOCK_ROCKET_SPEED;
		}

		for (i = 0; i < want; i++)
		{
			vec3_t    angles, dir;
			gentity_t *r;

			VectorCopy(ent->client->ps.viewangles, angles);
			angles[PITCH] += s_fb.partyCells[i].pitchSteps * s_fb.partySpread;
			angles[YAW]   += s_fb.partyCells[i].yawSteps * s_fb.partySpread;
			AngleVectors(angles, dir, NULL, NULL);
			VectorScale(dir, speed, dir);

			if (i == 0)
			{
				r = shot;
				VectorCopy(dir, r->s.pos.trDelta);
				SnapVector(r->s.pos.trDelta);
			}
			else
			{
				r = fire_missile(ent, shot->s.pos.trBase, dir, shot->s.weapon);
				/* fire_missile sets the stock prestep time (now + prestep);
				 * use the exact same start as the original rocket so the
				 * pattern leaves the muzzle as one volley. */
				r->s.pos.trTime = shot->s.pos.trTime;
			}
			r->damage        = (int)(r->damage * s_fb.partyDamage);
			r->splashDamage  = (int)(r->splashDamage * s_fb.partyDamage);
			r->vgFunBFlags  |= VG_FB_PARTY;
			rockets[i]       = r;
		}
		count = want;
		ent->client->vgPartyNextTime = level.time + s_fb.partyCooldown;

		if (g_developer.integer)
		{
			G_Printf("VG_Panzer: party client=%d rockets=%d\n", (int)(ent - g_entities), count);
		}
	}

	if (s_fb.rocketSpeed > 0.0f || s_fb.rocketGravity > 0.0f || s_fb.rocketGuided)
	{
		steerSlots = vg_FB_CountSteered() < s_fb.maxSteered ? qtrue : qfalse;
		for (i = 0; i < count; i++)
		{
			vg_FB_ApplyRocketPhysics(rockets[i], &steerSlots);
		}
	}
	return shot;
}

/*
 * player_die hook, called while the victim is still alive (pm_type not
 * PM_DEAD yet; a later call for gibbing a body is ignored). Counts
 * panzer self-kills for the medpack panzer; on reaching the limit the
 * player is told once. Counting runs only while the feature is on, so
 * switching it on mid-map starts from zero for everyone.
 */
void vg_FunB_PlayerDie(gentity_t *self, gentity_t *attacker, int meansOfDeath)
{
	if (s_fb.panzerSuicides <= 0 || !self || !self->client || attacker != self
	    || self->client->ps.pm_type == PM_DEAD
	    || (meansOfDeath != MOD_PANZERFAUST && meansOfDeath != MOD_BAZOOKA))
	{
		return;
	}
	self->client->pers.vgPanzerSuicides++;
	if (self->client->pers.vgPanzerSuicides == s_fb.panzerSuicides && !(self->r.svFlags & SVF_BOT))
	{
		CPx(self->s.number, va("cp \"%s\" 1", vg_Tr("^3Too many panzer self-kills: your panzer now fires med packs!")));
	}
	if (g_developer.integer)
	{
		G_Printf("VG_Panzer: selfkill client=%d count=%d\n", self->s.number, self->client->pers.vgPanzerSuicides);
	}
}

/* ------------------------------------------------------------------ */
/* Shootable projectiles                                              */
/* ------------------------------------------------------------------ */

/** @brief VG_VULN_* bit of a projectile in its current state. */
static int vg_FB_VulnBit(const gentity_t *m)
{
	switch (m->s.weapon)
	{
	case WP_PANZERFAUST:
	case WP_BAZOOKA:
		return VG_VULN_ROCKET;
	case WP_GRENADE_LAUNCHER:
	case WP_GRENADE_PINEAPPLE:
		return VG_VULN_GRENADE;
	case WP_GPG40:
	case WP_M7:
		return VG_VULN_RIFLENADE;
	case WP_SMOKE_MARKER:
		/* Only before the strike is called: afterwards it is smoke. */
		return m->think == weapon_checkAirStrikeThink ? VG_VULN_AIRSTRIKE : 0;
	case WP_SATCHEL:
		return VG_VULN_SATCHEL;
	case WP_DYNAMITE:
		return vg_FB_DynamiteArmed(m) ? VG_VULN_DYNARMED : VG_VULN_DYNAMITE;
	case WP_MORTAR_SET:
	case WP_MORTAR2_SET:
		return VG_VULN_MORTAR;
	default:
		return 0;
	}
}

/**
 * @brief May attacker damage projectile m under vg_fun_vulnerable_team?
 *        Damage from the world or a non-player (e.g. an exploding
 *        func_explosive) always counts.
 */
static qboolean vg_FB_VulnTeamOk(const gentity_t *m, const gentity_t *attacker)
{
	if (s_fb.vulnTeam || !attacker || !attacker->client)
	{
		return qtrue;
	}
	return attacker->client->sess.sessionTeam != m->s.teamNum ? qtrue : qfalse;
}

/** @brief Apply damage to a projectile; schedule its explosion at 0 HP. */
static void vg_FB_DamageProjectile(gentity_t *m, gentity_t *attacker, int damage, const char *how)
{
	if (!(m->vgFunBFlags & VG_FB_HPINIT))
	{
		m->vgFunBHp     = s_fb.vulnHealth;
		m->vgFunBFlags |= VG_FB_HPINIT;
	}
	m->vgFunBHp -= damage;
	if (g_developer.integer)
	{
		G_Printf("VG_Vuln: %s hit missile=%d weapon=%d team=%d owner=%d by=%d byteam=%d damage=%d hp=%d\n", how,
		         m->s.number, m->s.weapon, m->s.teamNum, m->parent ? (int)(m->parent - g_entities) : -1,
		         attacker ? (int)(attacker - g_entities) : -1,
		         (attacker && attacker->client) ? attacker->client->sess.sessionTeam : -1, damage, m->vgFunBHp);
	}
	if (m->vgFunBHp <= 0)
	{
		G_LogPrintf("Projectile_Destroyed: %d %d %d\n", attacker ? (int)(attacker - g_entities) : ENTITYNUM_WORLD, m->s.number, m->s.weapon);
		vg_FB_Detonate(m, attacker, s_fb.vulnDelay);
	}
}

/*
 * A bullet flew from start to end (where the stock trace stopped: a
 * wall, a player, or the full range). Projectiles have no collision
 * volume for bullets (rockets/grenades are CONTENTS_NONE, giving them
 * one would make other missiles collide with them), so the hit is a
 * ray-vs-sphere test of radius vg_fun_vulnerable_size against every
 * shootable projectile; the nearest one on the segment takes the
 * bullet's damage. The bullet itself is not stopped (it already hit
 * whatever the stock trace found).
 *
 * Antilag: the shooter aimed at the projectile where HIS client drew it,
 * i.e. at his command time, which lags the server by ping +
 * interpolation. Projectiles follow a known trajectory, so it is
 * evaluated at that time (at most VG_FB_ANTILAG_MAX_MS back) instead of
 * using the current server position — without this a 2500 u/s rocket
 * would be ~250 units ahead of the crosshair at 100 ms.
 */
void vg_FunB_Bullet(gentity_t *attacker, const float *start, const float *end, int damage)
{
	gentity_t *best    = NULL;
	float     bestFrac = 2.0f;
	int       i, t = level.time;

	if (!s_fb.vuln || damage <= 0)
	{
		return;
	}
	if (attacker && attacker->client && g_antilag.integer && !(attacker->r.svFlags & SVF_BOT))
	{
		t = attacker->client->pers.cmd.serverTime;
		if (t > level.time)
		{
			t = level.time;
		}
		else if (t < level.time - VG_FB_ANTILAG_MAX_MS)
		{
			t = level.time - VG_FB_ANTILAG_MAX_MS;
		}
	}

	for (i = MAX_CLIENTS; i < level.num_entities; i++)
	{
		gentity_t *m = &g_entities[i];
		vec3_t    pos;
		float     frac;

		if (!m->inuse || m->s.eType != ET_MISSILE || (m->vgFunBFlags & VG_FB_DOOMED)
		    || !(vg_FB_VulnBit(m) & s_fb.vuln) || !vg_FB_VulnTeamOk(m, attacker))
		{
			continue;
		}
		if (t != level.time && m->s.pos.trType != TR_STATIONARY)
		{
			BG_EvaluateTrajectory(&m->s.pos, t, pos, qfalse, m->s.effect2Time);
		}
		else
		{
			VectorCopy(m->r.currentOrigin, pos);
		}
		if (vg_FBC_SegmentHitsSphere(start, end, pos, s_fb.vulnSize, &frac) && frac < bestFrac)
		{
			best     = m;
			bestFrac = frac;
		}
	}

	if (best)
	{
		vg_FB_DamageProjectile(best, attacker, damage, "bullet");
	}
}

/* ------------------------------------------------------------------ */
/* Explosions: dynamite chain + splash vs projectiles                 */
/* ------------------------------------------------------------------ */

/*
 * Called at the start of every radius damage (G_RadiusDamage, and the
 * world pass of etpro_RadiusDamage for planted dynamite / satchels).
 * inflictor is the exploding entity (G_ExplodeMissile already made it
 * ET_GENERAL, G_MissileImpact not yet — it is skipped either way).
 *
 * Dynamite chain (vg_fun_dynamite_chain): 1 = an exploding dynamite
 * sets off other dynamite, 2 = any explosion does. Armed dynamite is
 * always eligible, unarmed only with vg_fun_dynamite_chain_unarmed 1.
 * Radius: vg_fun_dynamite_chain_radius, 0 = the blast's own splash
 * radius. A wall between blocks the chain. Team filter relative to the
 * exploding entity's team (s.teamNum). The chained dynamite explodes
 * vg_fun_dynamite_chain_delay ms later through its normal think, so an
 * armed one on an objective destroys it exactly as if its fuse had run
 * out (stock scoring, map scripts, announcements). The owner keeps the
 * credit.
 *
 * Splash vs projectiles (vg_fun_vulnerable + _splash): every shootable
 * projectile within the radius and in line of sight takes linear
 * fall-off damage like a player would.
 */
void vg_FunB_Explosion(const float *origin, gentity_t *inflictor, gentity_t *attacker, float damage, float radius)
{
	qboolean doChain = s_fb.dynaChain ? qtrue : qfalse;
	qboolean doVuln  = (s_fb.vuln && s_fb.vulnSplash) ? qtrue : qfalse;
	qboolean fromDyn = (inflictor && inflictor->s.weapon == WP_DYNAMITE) ? qtrue : qfalse;
	int      blastTeam = inflictor ? inflictor->s.teamNum : TEAM_FREE;
	float    chainRadius;
	vec3_t   o;
	int      i;

	if (!doChain && !doVuln)
	{
		return;
	}
	if (doChain && s_fb.dynaChain == 1 && !fromDyn)
	{
		doChain = qfalse;
	}
	if (!doChain && !doVuln)
	{
		return;
	}

	VectorCopy(origin, o);
	chainRadius = s_fb.dynaChainRadius > 0.0f ? s_fb.dynaChainRadius : radius;

	for (i = MAX_CLIENTS; i < level.num_entities; i++)
	{
		gentity_t *m = &g_entities[i];
		vec3_t    mpos;
		float     dist;

		if (!m->inuse || m == inflictor || m->s.eType != ET_MISSILE || (m->vgFunBFlags & VG_FB_DOOMED))
		{
			continue;
		}
		VectorCopy(m->r.currentOrigin, mpos);
		mpos[2] += 4.0f;   /* resting dynamite / grenades sit on the floor */
		dist     = Distance(o, mpos);

		if (doChain && m->s.weapon == WP_DYNAMITE
		    && (vg_FB_DynamiteArmed(m) || s_fb.dynaChainUnarmed)
		    && dist <= chainRadius)
		{
			qboolean teamOk = qtrue;

			if (s_fb.dynaChainTeam == 1)
			{
				teamOk = (m->s.teamNum == blastTeam) ? qtrue : qfalse;
			}
			else if (s_fb.dynaChainTeam == 2)
			{
				teamOk = (m->s.teamNum != blastTeam) ? qtrue : qfalse;
			}
			if (teamOk && vg_FB_ClearLine(o, mpos, m->s.number))
			{
				if (g_developer.integer)
				{
					G_Printf("VG_Dyna: chain dynamite=%d armed=%d dist=%.0f delay=%d\n", m->s.number,
					         vg_FB_DynamiteArmed(m) ? 1 : 0, (double)dist, s_fb.dynaChainDelay);
				}
				G_LogPrintf("Dynamite_Chain: %d %d\n", inflictor ? inflictor->s.number : ENTITYNUM_WORLD, m->s.number);
				vg_FB_Detonate(m, NULL, s_fb.dynaChainDelay);
				continue;
			}
		}

		if (doVuln && dist < radius && (vg_FB_VulnBit(m) & s_fb.vuln) && vg_FB_VulnTeamOk(m, attacker))
		{
			int take = (int)vg_FBC_SplashFalloff(damage, radius, dist);

			if (take > 0 && vg_FB_ClearLine(o, mpos, m->s.number))
			{
				vg_FB_DamageProjectile(m, attacker, take, "splash");
			}
		}
	}
}

/* ------------------------------------------------------------------ */
/* Dynamite fuse                                                      */
/* ------------------------------------------------------------------ */

/*
 * vg_fun_dynamite_time: the fuse G_ArmDynamite gives an armed dynamite.
 * Only the server timer changes; the cgame's pulsing light still speeds
 * up as for 30 s (cosmetic), and Omni-bot keeps its own 30 s estimate.
 * Map scripts get the same "dynamited" / "destroyed" events, only
 * sooner or later.
 */
int vg_FunB_DynamiteFuseMs(int stockMs)
{
	return s_fb.dynaTime > 0 ? s_fb.dynaTime * 1000 : stockMs;
}

qboolean vg_FunB_DynamiteNotice(gentity_t *ent, int fuseMs)
{
	if (s_fb.dynaTime <= 0 || !ent)
	{
		return qfalse;   /* stock text "armed with a 30 second timer" */
	}
	CPx(ent->s.number, va("cp \"%s\" 1", vg_Tr("Dynamite is now armed with a %d second timer!", fuseMs / 1000)));
	return qtrue;
}

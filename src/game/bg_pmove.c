/*
 * Wolfenstein: Enemy Territory GPL Source Code
 * Copyright (C) 1999-2010 id Software LLC, a ZeniMax Media company.
 *
 * ET: Legacy
 * Copyright (C) 2012-2024 ET:Legacy team <mail@etlegacy.com>
 *
 * VanguardMod
 * Copyright (C) 2026 wahke
 * Copyright (C) 2026 VanguardMod Project Contributors
 *
 * This file is part of ET: Legacy - http://www.etlegacy.com
 *
 * ET: Legacy is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * ET: Legacy is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with ET: Legacy. If not, see <http://www.gnu.org/licenses/>.
 *
 * In addition, Wolfenstein: Enemy Territory GPL Source Code is also
 * subject to certain additional terms. You should have received a copy
 * of these additional terms immediately following the terms and conditions
 * of the GNU General Public License which accompanied the source code.
 * If not, please request a copy in writing from id Software at the address below.
 *
 * id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * @file bg_pmove.c
 * @brief Both games player movement code
 *
 * Takes a playerstate and a usercmd as input and returns a modifed playerstate.
 */

#ifdef CGAMEDLL
#include "../cgame/cg_local.h"
#else
#include "../qcommon/q_shared.h"
#include "bg_public.h"
#endif // CGAMEDLL

#include "bg_local.h"
/* VanguardMod v0.14.0: spin rules and settings of the fun-mode Venom. */
#include "bg_vg_venom.h"
#include "bg_vg_tripmine.h"   /* VanguardMod: trip mine charge cost (v0.15.0) */
#ifndef CGAMEDLL
/* qagame only (g_vg_fun_venom.c): fun mode + assets present. cgame has
 * no such check; it reads the result through CS_VG_FUN. */
qboolean vg_FunVenom_Allowed(void);
#endif
#include "bg_vg_funwar.h"   /* VanguardMod: weapon-war mode table (shared with qagame) */

typedef enum
{
	PRONEDELAY_TOGGLE = BIT(0),
	PRONEDELAY_JUMP   = BIT(1)
} pronedelayFlags;

#ifdef CGAMEDLL
#define PM_FIXEDPHYSICS         cgs.fixedphysics
#define PM_FIXEDPHYSICSFPS      cgs.fixedphysicsfps
#define PM_PRONEDELAY           cgs.pronedelay

#else
extern vmCvar_t g_fixedphysics;
extern vmCvar_t g_fixedphysicsfps;
extern vmCvar_t g_pronedelay;

#define PM_FIXEDPHYSICS         g_fixedphysics.integer
#define PM_FIXEDPHYSICSFPS      g_fixedphysicsfps.integer
#define PM_PRONEDELAY           g_pronedelay.integer

#endif

#define AIMSPREAD_MAXSPREAD 255
#define MAX_AIMSPREAD_TIME 1000
#define EXTENDEDPRONE_TIME 400
#define PM_JUMP_DELAY 850

/* VanguardMod v0.7.2 (Phase 12 double-jump): cvar reader for shared
 * pmove code. bg_pmove.c is compiled into BOTH cgame (prediction)
 * and qagame (server-authoritative); cgame syscalls don't expose
 * trap_Cvar_VariableIntegerValue, but trap_Cvar_VariableStringBuffer
 * IS in both (cg_syscalls.c:120, g_syscalls.c). This helper reads
 * an integer cvar via the string-buffer trap so PM_CheckJump can
 * gate on vg_fun_doublejump_* identically on client + server,
 * preserving prediction parity. Cost: ~one trap call per cvar read
 * per jump-press; PM_CheckJump runs at most once per pmove tick
 * (PMF_JUMP_HELD gate), so overhead is negligible.
 *
 * trap_Cvar_VariableStringBuffer is declared in cg_local.h (already
 * #included for CGAMEDLL) and g_local.h (NOT included by bg_pmove.c
 * in the GAMEDLL build — only q_shared.h + bg_public.h are pulled
 * in there). Forward-declare here so both build modes link cleanly,
 * mirroring the existing trap_SnapVector pattern at line ~5044.
 *
 * Audit: docs/notes/PHASE_12_DOUBLEJUMP_RECON.md §2. */
#ifndef CGAMEDLL
void trap_Cvar_VariableStringBuffer(const char *varName, char *buffer, int bufsize);
/* VanguardMod fun-mode map settings: the server branch reads the
 * *effective* value (a map's override such as vg_fun_doublejump 1 from
 * worldspawn / maps/<mapname>.vgfun, otherwise the raw cvar). Defined in
 * g_vanguard.c, declared here because bg_pmove.c does not include
 * g_vanguard.h; keep the signature in sync. It is the same value
 * vg_Fun_UpdateConfigstring publishes in CS_VG_FUN, so cgame (which
 * reads the configstring below) predicts exactly what the server does. */
void vg_Fun_EffectiveString(const char *cvar_name, char *buf, int bufsize);
#endif

static int vg_pm_cvar_int(const char *name, int default_value)
{
	char buf[64];

#ifdef CGAMEDLL
	/* VanguardMod v0.7.2.5: cgame's local cvar pool never receives the
	 * server's vg_fun_* values, so prediction used the defaults and the
	 * server had to correct every double-jump. Read the server-published
	 * CS_VG_FUN configstring instead. Keys missing from it (older server,
	 * or server-only cvars like vanguard_dev) fall back to default_value. */
	Q_strncpyz(buf, Info_ValueForKey(CG_ConfigString(CS_VG_FUN), name), sizeof(buf));
#else
	/* Effective value incl. map settings, see the declaration above. */
	vg_Fun_EffectiveString(name, buf, sizeof(buf));
#endif
	if (buf[0] == '\0')
	{
		return default_value;
	}
	return atoi(buf);
}

/**
 * @brief vg_pm_fun_float
 *
 * VanguardMod v0.7.3: vg_fun-gated float read for bg_pmove tunables.
 * Returns cup_default unless vg_fun is 1 and the cvar holds a value, so
 * cup-orthodox servers stay byte-identical to upstream whatever the
 * sub-cvars contain (same contract as vg_Fun_GetFloat in qagame).
 */
static float vg_pm_fun_float(const char *name, float cup_default)
{
	char buf[64];

	if (!vg_pm_cvar_int("vg_fun", 0))
	{
		return cup_default;
	}
#ifdef CGAMEDLL
	Q_strncpyz(buf, Info_ValueForKey(CG_ConfigString(CS_VG_FUN), name), sizeof(buf));
#else
	/* Effective value incl. map settings, see the declaration above. */
	vg_Fun_EffectiveString(name, buf, sizeof(buf));
#endif
	if (buf[0] == '\0')
	{
		return cup_default;
	}
	return Q_atof(buf);
}

/**
 * @brief vg_pm_fun_on
 *
 * VanguardMod fun-mode pack: is the integer toggle `name` on? Same
 * contract as the other vg_pm_* readers: always qfalse unless vg_fun is
 * 1, server reads the cvar, cgame reads CS_VG_FUN.
 */
static qboolean vg_pm_fun_on(const char *name)
{
	return (vg_pm_cvar_int("vg_fun", 0) && vg_pm_cvar_int(name, 0)) ? qtrue : qfalse;
}

/**
 * @brief vg_pm_weaponwar_mode
 *
 * VanguardMod fun-mode pack: which weapon war runs (vg_fun_weaponwar),
 * VG_WW_NONE for none. Parsed with the same table qagame uses
 * (bg_vg_funwar.c vg_WW_Parse), so both sides accept exactly the same
 * words — before v0.14.0 this was a second hand-written list that had
 * to be kept in sync with g_vg_funmods.c; a typo there made cgame
 * predict a war the server did not run. cgame reads the raw value from
 * CS_VG_FUN.
 */
static vg_weaponwar_t vg_pm_weaponwar_mode(void)
{
	char buf[64];

	if (!vg_pm_cvar_int("vg_fun", 0))
	{
		return VG_WW_NONE;
	}
#ifdef CGAMEDLL
	Q_strncpyz(buf, Info_ValueForKey(CG_ConfigString(CS_VG_FUN), "vg_fun_weaponwar"), sizeof(buf));
#else
	/* Effective value incl. map settings, see the declaration above. */
	vg_Fun_EffectiveString("vg_fun_weaponwar", buf, sizeof(buf));
	/* v0.14.0: a Venom war without the Venom's assets runs as no war in
	 * qagame (g_vg_funmods.c vg_FM_ParseWeaponWar); cgame gets "off" in
	 * CS_VG_FUN for that case (vg_FunVenom_AppendConfigstring), so both
	 * sides agree on the war reload multiplier. */
	{
		vg_weaponwar_t vgMode = vg_WW_Parse(buf, NULL);

		return (vgMode == VG_WW_VENOM && !vg_FunVenom_Allowed()) ? VG_WW_NONE : vgMode;
	}
#endif
	/* "off"/"none" and unknown words are VG_WW_NONE, as in qagame. */
	return vg_WW_Parse(buf, NULL);
}

/**
 * @brief Is a weapon war running? (see vg_pm_weaponwar_mode)
 */
static qboolean vg_pm_weaponwar_on(void)
{
	return vg_pm_weaponwar_mode() != VG_WW_NONE ? qtrue : qfalse;
}

/**
 * @brief Does the running war have this table flag (VG_WWF_*)?
 */
static qboolean vg_pm_weaponwar_flag(int flag)
{
	const vg_ww_mode_t *m = vg_WW_Mode(vg_pm_weaponwar_mode());

	return (m && (m->flags & flag)) ? qtrue : qfalse;
}

/**
 * @brief vg_BG_InfiniteAmmoWeapon
 *
 * VanguardMod fun mode, group C (vg_fun_infiniteammo): which weapons
 * "infinite ammo" covers. Firearms (clip weapons) and the clip-less
 * launchers (panzer/bazooka, mortar, flamethrower); grenades and rifle
 * grenades only when `explosives` is set. Never the class tools
 * (syringe, adrenaline, pliers, dynamite, landmines, satchel, smoke,
 * packs, binoculars): those are limited by the charge bar, which has
 * its own switch (vg_fun_nocharge). The same selection as the ammo
 * regeneration of g_vg_funmods.c, plus the explosives option.
 *
 * Not static: qagame's g_vg_fun_insanity.c uses it for the reserve
 * refill, so the predicted "no ammo use" here and the server refill can
 * never disagree about a weapon.
 */
qboolean vg_BG_InfiniteAmmoWeapon(int weapon, int explosives)
{
	if (weapon <= WP_NONE || weapon >= WP_NUM_WEAPONS || !GetWeaponTableData(weapon)->useAmmo)
	{
		return qfalse;
	}
	if (GetWeaponTableData(weapon)->type & (WEAPON_TYPE_GRENADE | WEAPON_TYPE_RIFLENADE))
	{
		/* Smoke markers, airstrike canisters and the like are typed as
		 * grenades but belong to a class charge; only the hand grenades
		 * proper and the rifle grenades count as "explosives" here. */
		if (!explosives)
		{
			return qfalse;
		}
		return (weapon == WP_GRENADE_LAUNCHER || weapon == WP_GRENADE_PINEAPPLE
		        || (GetWeaponTableData(weapon)->type & WEAPON_TYPE_RIFLENADE)) ? qtrue : qfalse;
	}
	if (GetWeaponTableData(weapon)->useClip)
	{
		return qtrue;
	}
	return (GetWeaponTableData(weapon)->type & (WEAPON_TYPE_PANZER | WEAPON_TYPE_MORTAR | WEAPON_TYPE_BEAM)) ? qtrue : qfalse;
}

#ifndef CGAMEDLL
/* g_vg_fun_insanity.c: too few free entity slots for endless grenades. */
qboolean vg_FunC_EntityBudgetLow(void);
#endif

/**
 * @brief vg_pm_infinite_clip
 *
 * VanguardMod fun mode, group C: does firing the current weapon skip
 * the ammo use (vg_fun_infiniteammo bit 2 = the clip never empties)?
 * Both sides read the cvars the same way (server: cvar incl. map
 * setting, cgame: CS_VG_FUN), so cgame predicts the full clip. The
 * server additionally uses grenades up normally while its entity
 * budget is low (anti-crash, see g_vg_fun_insanity.c); the client then
 * mispredicts for one snapshot, which is harmless.
 */
static qboolean vg_pm_infinite_clip(weapon_t weapon)
{
	int explosives;

	if (!vg_pm_cvar_int("vg_fun", 0) || !(vg_pm_cvar_int("vg_fun_infiniteammo", 0) & 2))
	{
		return qfalse;
	}
	explosives = vg_pm_cvar_int("vg_fun_infiniteammo_explosives", 0) ? 1 : 0;
	if (!vg_BG_InfiniteAmmoWeapon(weapon, explosives))
	{
		return qfalse;
	}
#ifndef CGAMEDLL
	if ((GetWeaponTableData(weapon)->type & (WEAPON_TYPE_GRENADE | WEAPON_TYPE_RIFLENADE)) && vg_FunC_EntityBudgetLow())
	{
		return qfalse;
	}
#endif
	return qtrue;
}

/* ------------------------------------------------------------------ */
/* VanguardMod v0.14.0: the fun-mode Venom (bg_vg_venom.h)             */
/* ------------------------------------------------------------------ */

/*
 * Settings cache. Both sides read the vg_fun_venom_* values at most
 * every VG_PM_VENOM_REFRESH ms of command time instead of on every
 * pmove frame: the server would otherwise make a dozen cvar lookups
 * (incl. the map-settings override) per player per usercmd, cgame a
 * dozen info-string scans per prediction replay. The price is that an
 * admin's change reaches the client up to that long after the server -
 * a single mispredicted shot interval at worst, which the next snapshot
 * corrects.
 *
 * The time base is pm->cmd.serverTime; cgame's prediction replays go
 * back in time, so the cache refreshes on any jump of the window in
 * either direction (abs difference), not only forward.
 */
#define VG_PM_VENOM_REFRESH 250

static int s_vg_venom_values[VG_VENOM_NUM_SETTINGS];
static int s_vg_venom_cacheTime;
static int s_vg_venom_cacheValid;

/**
 * @brief Read all Venom settings into the cache, clamped.
 *
 * Server: the effective cvar value (map override first), as the other
 * vg_pm_* readers. cgame: field i of the packed CS_VG_FUN key "vgv"
 * that qagame publishes (vg_FunVenom_AppendConfigstring), so both sides
 * use the same, already clamped numbers.
 */
static void vg_pm_venom_read(void)
{
	int i;
#ifdef CGAMEDLL
	char packed[128];

	Q_strncpyz(packed, Info_ValueForKey(CG_ConfigString(CS_VG_FUN), "vgv"), sizeof(packed));
	for (i = 0; i < VG_VENOM_NUM_SETTINGS; i++)
	{
		s_vg_venom_values[i] = vg_Venom_UnpackSetting(packed, i);
	}
#else
	for (i = 0; i < VG_VENOM_NUM_SETTINGS; i++)
	{
		const vg_venom_setting_def_t *d = vg_Venom_Setting(i);

		s_vg_venom_values[i] = vg_Venom_Clamp(i, vg_pm_cvar_int(d->cvar, Q_atoi(d->def)));
	}
#endif
	s_vg_venom_cacheValid = 1;
}

/**
 * @brief Refresh the cache and copy the settings into the Venom's row
 *        of the weapon table.
 *
 * Why patch the table instead of special-casing every reader: pmove
 * (fire interval, clip, heat), Bullet_Fire (damage, spread), the reload
 * code, the heat bar and the HUD all read GetWeaponTableData(WP_VENOM)
 * already. Writing the configured numbers into that one row makes every
 * stock reader use them with no further change. The table is global
 * per module, the values are the same for every player, so writing it
 * from any player's pmove is fine.
 *
 * @param now   a time in ms (command time), used for the refresh window
 * @param force 1 = re-read now (cgame after a configstring change)
 */
void vg_BG_VenomSync(int now, int force)
{
	weaponTable_t *wt = &weaponTable[WP_VENOM];
	int           d   = now - s_vg_venom_cacheTime;

	if (!force && s_vg_venom_cacheValid && d < VG_PM_VENOM_REFRESH && d > -VG_PM_VENOM_REFRESH)
	{
		return;
	}
	s_vg_venom_cacheTime = now;
	vg_pm_venom_read();

	wt->damage       = s_vg_venom_values[VG_VENOM_DAMAGE];
	wt->spread       = (float)s_vg_venom_values[VG_VENOM_SPREAD];
	wt->maxClip      = s_vg_venom_values[VG_VENOM_CLIP];
	/* maxAmmo = what a player may carry in reserve. At least one belt,
	 * so a reload is always possible after a resupply. */
	wt->maxAmmo      = s_vg_venom_values[VG_VENOM_AMMO] > wt->maxClip ? s_vg_venom_values[VG_VENOM_AMMO] : wt->maxClip;
	wt->nextShotTime = s_vg_venom_values[VG_VENOM_FIRERATE];
	/* maxHeat 0 switches the stock heat code off for this weapon
	 * completely (PM_CoolWeapons and the overheat check both test it). */
	wt->maxHeat          = s_vg_venom_values[VG_VENOM_HEAT] ? s_vg_venom_values[VG_VENOM_HEAT_TIME] : 0;
	wt->coolRate         = s_vg_venom_values[VG_VENOM_COOLDOWN];
	wt->heatRecoveryTime = s_vg_venom_values[VG_VENOM_HEAT_RECOVERY];
}

/**
 * @brief A Venom setting (VG_VENOM_*), clamped, from the cache. Call
 *        vg_BG_VenomSync first in the same frame.
 */
int vg_BG_VenomSetting(int i)
{
	if (!s_vg_venom_cacheValid)
	{
		vg_pm_venom_read();
	}
	return (i >= 0 && i < VG_VENOM_NUM_SETTINGS) ? s_vg_venom_values[i] : 0;
}

/**
 * @brief Per-frame Venom work before PM_Weapon: settings sync and the
 *        barrel spin.
 *
 * Runs on the server and in cgame's prediction with the same inputs
 * (usercmd, playerState, pml.msec), so STAT_VG_VENOM_SPIN comes out
 * identical on both sides; the snapshot only confirms it.
 *
 * "Wants to spin" is EF_FIRING (set earlier in PmoveSingle: fire held,
 * ammo in the gun, weapon ready or firing, not leaning or zooming) plus
 * the cases in which PM_Weapon would refuse to fire anyway (dead,
 * under water, prone-moving, mounted). EF_FIRING is also what other
 * clients see in entityState_t, which is why cgame can simulate their
 * barrels with the same rule.
 *
 * Must run before PM_Weapon: PM_Weapon reads nextShotTime from the
 * weapon table in its first line.
 */
static void vg_pm_venom_frame(void)
{
	int want;

	if (pm->ps->weapon != WP_VENOM)
	{
		/* Switching away stops the barrels at once: no state survives
		 * into the next draw (and other weapons never carry a spin). */
		pm->ps->stats[STAT_VG_VENOM_SPIN] = 0;
		if (!COM_BitCheck(pm->ps->weapons, WP_VENOM))
		{
			return;
		}
		/* Carried but not in hand: keep the table in sync anyway, the
		 * heat of a carried gun cools down in PM_CoolWeapons with it. */
		vg_BG_VenomSync(pm->cmd.serverTime, 0);
		return;
	}

	vg_BG_VenomSync(pm->cmd.serverTime, 0);

	want = (pm->ps->eFlags & EF_FIRING)
	       && pm->ps->stats[STAT_HEALTH] > 0
	       && pm->waterlevel < 3
	       && !(pm->ps->eFlags & (EF_PRONE_MOVING | EF_VG_PLAYDEAD))
	       && !BG_PlayerMounted(pm->ps->eFlags);

	pm->ps->stats[STAT_VG_VENOM_SPIN] = vg_Venom_StepSpin(pm->ps->stats[STAT_VG_VENOM_SPIN], want ? 1 : 0, pml.msec,
	                                                      s_vg_venom_values[VG_VENOM_SPINUP],
	                                                      s_vg_venom_values[VG_VENOM_SPINDOWN]);
}

pmove_t * pm;
pml_t pml;

// movement parameters
float pm_stopspeed = 100;

float pm_waterSwimScale = 0.5f;
//float pm_waterWadeScale = 0.70f;
float pm_slagSwimScale = 0.30f;
//float pm_slagWadeScale  = 0.70f;

float pm_proneSpeedScale = 0.21f;    // was: 0.18 (too slow) then: 0.24 (too fast)

float pm_accelerate      = 10;
float pm_airaccelerate   = 1;
float pm_wateraccelerate = 4;
float pm_slagaccelerate  = 2;
float pm_flyaccelerate   = 8;

float pm_friction      = 6;
float pm_waterfriction = 1;
float pm_slagfriction  = 1;
//float pm_flightfriction    = 3;
float pm_ladderfriction    = 14;
float pm_spectatorfriction = 5.0f;

int c_pmove = 0;

#ifdef GAMEDLL

// In just the GAME DLL, we want to store the groundtrace surface stuff,
// so we don't have to keep tracing.
void ClientStoreSurfaceFlags(int clientNum, int surfaceFlags);

#endif

static void PM_BeginWeaponChange(weapon_t oldWeapon, weapon_t newWeapon, qboolean reload);

/**
 * @brief PM_AddEvent
 * @param[in] newEvent
 */
void PM_AddEvent(int newEvent)
{
	BG_AddPredictableEventToPlayerstate(newEvent, 0, pm->ps);
}

/**
 * @brief PM_AddEventExt
 * @param[in] newEvent
 * @param[in] eventParm
 */
void PM_AddEventExt(int newEvent, int eventParm)
{
	BG_AddPredictableEventToPlayerstate(newEvent, eventParm, pm->ps);
}

/**
 * @brief PM_IdleAnimForWeapon
 * @param[in] weapon
 * @return
 */
int PM_IdleAnimForWeapon(int weapon)
{
	if (GetWeaponTableData(weapon)->type & (WEAPON_TYPE_SET | WEAPON_TYPE_RIFLENADE))
	{
		return WEAP_IDLE2;
	}

	return WEAP_IDLE1;
}

/**
 * @brief PM_ReloadAnimForWeapon
 * @param[in] weapon
 * @return
 */
int PM_ReloadAnimForWeapon(int weapon)
{
	if ((BG_IsSkillAvailable(pm->skill, SK_LIGHT_WEAPONS, SK_LIGHT_WEAPONS_FASTER_RELOAD) && GetWeaponTableData(weapon)->attributes & WEAPON_ATTRIBUT_FAST_RELOAD)      // faster reload
	    || GetWeaponTableData(weapon)->type & (WEAPON_TYPE_SET | WEAPON_TYPE_RIFLENADE))
	{
		return WEAP_RELOAD2;
	}

	return WEAP_RELOAD1;
}

/**
 * @brief PM_AddTouchEnt
 * @param[in] entityNum
 */
void PM_AddTouchEnt(int entityNum)
{
	int i;

	if (entityNum == ENTITYNUM_WORLD)
	{
		return;
	}
	if (pm->numtouch == MAXTOUCH)
	{
		return;
	}

	// see if it is already added
	for (i = 0 ; i < pm->numtouch ; i++)
	{
		if (pm->touchents[i] == entityNum)
		{
			return;
		}
	}

	// add it
	pm->touchents[pm->numtouch] = entityNum;
	pm->numtouch++;
}

/**
 * @brief PM_StartWeaponAnim
 * @param[in] anim
 */
static void PM_StartWeaponAnim(int anim)
{
	if (pm->ps->pm_type >= PM_DEAD)
	{
		return;
	}

	if (pm->cmd.weapon == WP_NONE)
	{
		return;
	}

	pm->ps->weapAnim = ((pm->ps->weapAnim & ANIM_TOGGLEBIT) ^ ANIM_TOGGLEBIT) | anim;
}

/**
 * @brief PM_ContinueWeaponAnim
 * @param[in] anim
 */
void PM_ContinueWeaponAnim(int anim)
{
	if ((pm->ps->weapAnim & ~ANIM_TOGGLEBIT) == anim)
	{
		return;
	}

	PM_StartWeaponAnim(anim);
}

/**
 * @brief Slide off of the impacting surface
 * @param[in] in
 * @param[in] normal
 * @param[out] out
 * @param[in] overbounce
 */
void PM_ClipVelocity(vec3_t in, vec3_t normal, vec3_t out, float overbounce)
{
	float backoff = DotProduct(in, normal);

	if (backoff < 0)
	{
		backoff *= overbounce;
	}
	else
	{
		backoff /= overbounce;
	}

	out[0] = in[0] - (normal[0] * backoff);
	out[1] = in[1] - (normal[1] * backoff);
	out[2] = in[2] - (normal[2] * backoff);
}

/**

 */
/**
 * @brief finds worst trace of body/legs, for collision.
 * @param[in,out] trace
 * @param[out] legsOffset
 * @param[in] start
 * @param[in] end
 * @param[in] bodytrace
 * @param[in] viewangles
 * @param[in] ignoreent
 * @param[in] tracemask
 */
void PM_TraceLegs(trace_t *trace, float *legsOffset, vec3_t start, vec3_t end, trace_t *bodytrace, vec3_t viewangles,
                  void(tracefunc) (trace_t *results,
                                   const vec3_t start,
                                   const vec3_t mins,
                                   const vec3_t maxs,
                                   const vec3_t end,
                                   int passEntityNum,
                                   int contentMask),
                  int ignoreent,
                  int tracemask)
{
	vec3_t ofs, org, point;

	// zinx - don't let players block legs
	tracemask &= ~(CONTENTS_BODY | CONTENTS_CORPSE);

	if (legsOffset)
	{
		*legsOffset = 0;
	}

	// legs position
	BG_LegsCollisionBoxOffset(viewangles, pm->ps->eFlags, ofs);
	VectorAdd(start, ofs, org);
	//VectorCopy(start, org);
	VectorAdd(end, ofs, point);

	tracefunc(trace, org, playerlegsProneMins, playerlegsProneMaxs, point, ignoreent, tracemask);

	// if our legs start in solid while dead, just ignore them to avoid getting stuck
	if ((pm->ps->eFlags & EF_DEAD) && (trace->allsolid || trace->startsolid))
	{
		pm->pmext->deadInSolid = qtrue;
		if (pm->debugLevel)
		{
			Com_Printf("%i:legs in solid, trace skipped\n", c_pmove);
		}
		return;
	}

	if (!bodytrace || trace->fraction < bodytrace->fraction || trace->allsolid)
	{
		trace_t steptrace;

		// legs are clipping sooner than body
		// see if our legs can step up

		// give it a try with the new height
		point[2] += STEPSIZE;
		org[2]   += STEPSIZE;

		//VectorAdd(start, ofs, org);
		//VectorAdd(end, ofs, point);
		tracefunc(&steptrace, org, playerlegsProneMins, playerlegsProneMaxs, point, ignoreent, tracemask);
		if (!steptrace.allsolid && !steptrace.startsolid &&
		    steptrace.fraction > trace->fraction)
		{
			// the step trace did better -- use it instead
			*trace = steptrace;

			// get legs offset
			if (legsOffset)
			{
				*legsOffset = ofs[2];

				VectorCopy(steptrace.endpos, org);
				VectorCopy(steptrace.endpos, point);
				point[2] -= STEPSIZE;
				org[2]   -= STEPSIZE;

				tracefunc(&steptrace, org, playerlegsProneMins, playerlegsProneMaxs, point, ignoreent, tracemask);
				if (!steptrace.allsolid)
				{
					*legsOffset = ofs[2] - (org[2] - steptrace.endpos[2]);
				}
			}
		}


	}
}

/**
 * @brief PM_TraceHead
 * @param[in] trace
 * @param[in] start
 * @param[in] end
 * @param bodytrace - unused
 * @param[in] viewangles
 * @param[in] ignoreent
 * @param[in] tracemask
 */
void PM_TraceHead(trace_t *trace, vec3_t start, vec3_t end, trace_t *bodytrace, vec3_t viewangles,
                  void(tracefunc) (trace_t *results,
                                   const vec3_t start,
                                   const vec3_t mins,
                                   const vec3_t maxs,
                                   const vec3_t end,
                                   int passEntityNum,
                                   int contentMask),
                  int ignoreent,
                  int tracemask)
{
	vec3_t ofs, org, point;

	// don't let players block head
	tracemask &= ~(CONTENTS_BODY | CONTENTS_CORPSE);

	// head position
	BG_HeadCollisionBoxOffset(viewangles, pm->ps->eFlags, ofs);
	VectorAdd(start, ofs, org);
	//VectorCopy(start, org);
	VectorAdd(end, ofs, point);

	tracefunc(trace, org, playerHeadProneMins, playerHeadProneMaxs, point, ignoreent, tracemask);

	// if our head starts in solid while dead, just ignore it to avoid getting stuck
	if ((pm->ps->eFlags & EF_DEAD) && (trace->allsolid || trace->startsolid))
	{
		pm->pmext->deadInSolid = qtrue;
		if (pm->debugLevel)
		{
			Com_Printf("%i:head in solid, trace skipped\n", c_pmove);
		}
		return;
	}

	if (!bodytrace || trace->fraction < bodytrace->fraction || trace->allsolid)
	{
		trace_t steptrace;

		// head are clipping sooner than body
		// see if our head can step up

		// give it a try with the new height
		point[2] += STEPSIZE;
		org[2]   += STEPSIZE;

		//VectorAdd(start, ofs, org);
		//VectorAdd(end, ofs, point);
		tracefunc(&steptrace, org, playerHeadProneMins, playerHeadProneMaxs, point, ignoreent, tracemask);
		if (!steptrace.allsolid && !steptrace.startsolid &&
		    steptrace.fraction > trace->fraction)
		{
			// the step trace did better -- use it instead
			*trace = steptrace;
		}
	}
}

/**
 * @brief Traces all player bboxes -- body, legs, and head
 * @param[in,out] trace
 * @param[out] legsOffset
 * @param[in] start
 * @param[in] end
 */
void PM_TraceAllParts(trace_t *trace, float *legsOffset, vec3_t start, vec3_t end)
{
	// if dead, body trace with a square bbox so wounded players don't clip into solids
	if (pm->ps->eFlags & EF_DEAD)
	{
		const vec3_t squareMaxs = { 18.f, 18.f, 16.f }; // mins is -18 -18 -24
		pm->trace(trace, start, pm->mins, squareMaxs, end, pm->ps->clientNum, pm->tracemask);
	}
	else
	{
		pm->trace(trace, start, pm->mins, pm->maxs, end, pm->ps->clientNum, pm->tracemask);
	}

	// legs and head
	if ((pm->ps->eFlags & EF_PRONE) || (pm->ps->eFlags & EF_DEAD))
	{
		trace_t  legtrace;
		trace_t  headtrace;
		qboolean adjust = qfalse;

		// ignore head and legs completely if we're dead and either is stuck in solid
		if (pm->pmext->deadInSolid)
		{
			return;
		}

		PM_TraceLegs(&legtrace, legsOffset, start, end, trace,
		             pm->ps->viewangles, pm->trace, pm->ps->clientNum,
		             pm->tracemask);

		if (legtrace.fraction < trace->fraction ||
		    legtrace.startsolid ||
		    legtrace.allsolid)
		{

			*trace = legtrace;
			adjust = qtrue;
		}

		PM_TraceHead(&headtrace, start, end, trace,
		             pm->ps->viewangles, pm->trace, pm->ps->clientNum,
		             pm->tracemask);

		if (headtrace.fraction < trace->fraction ||
		    headtrace.startsolid ||
		    headtrace.allsolid)
		{

			*trace = headtrace;
			adjust = qtrue;
		}

		if (adjust)
		{
			VectorSubtract(end, start, trace->endpos);
			VectorMA(start, trace->fraction, trace->endpos,
			         trace->endpos);
		}
	}
}

/**
 * @brief PM_TraceAll
 * @param[in,out] trace
 * @param[in] start
 * @param[in] end
 */
void PM_TraceAll(trace_t *trace, vec3_t start, vec3_t end)
{
	PM_TraceAllParts(trace, NULL, start, end);
}

/**
 * @brief Handles both ground friction and water friction
 */
static void PM_Friction(void)
{
	vec3_t vec;
	float  speed, newspeed;
	float  drop;
	float  *vel = pm->ps->velocity;

	VectorCopy(vel, vec);
	if (pml.walking)
	{
		vec[2] = 0; // ignore slope movement
	}

	speed = VectorLength(vec);
	// don't do this for PM_SPECTATOR/PM_NOCLIP, we always want them to stop
	if (speed < 1 && pm->ps->pm_type != PM_SPECTATOR && pm->ps->pm_type != PM_NOCLIP)
	{
		vel[0] = 0;
		vel[1] = 0;     // allow sinking underwater
		// FIXME: still have z friction underwater?
		return;
	}

	if (speed == 0.0f)
	{
		return;
	}

	drop = 0;

	// apply ground friction
	if (pm->waterlevel <= 1)
	{
		if (pml.walking && !(pml.groundTrace.surfaceFlags & SURF_SLICK))
		{
			// if getting knocked back, no friction
			if (!(pm->ps->pm_flags & PMF_TIME_KNOCKBACK))
			{
				float control = speed < pm_stopspeed ? pm_stopspeed : speed;

				drop += control * pm_friction * pml.frametime;
			}
		}
	}

	// apply water friction even if just wading
	if (pm->waterlevel)
	{
		if (pm->watertype & CONTENTS_SLIME)     // slag
		{
			drop += speed * pm_slagfriction * pm->waterlevel * pml.frametime;
		}
		else
		{
			drop += speed * pm_waterfriction * pm->waterlevel * pml.frametime;
		}
	}

	if (pm->ps->pm_type == PM_SPECTATOR)
	{
		drop += speed * pm_spectatorfriction * pml.frametime;
	}

	// apply ladder strafe friction
	if (pml.ladder)
	{
		drop += speed * pm_ladderfriction * pml.frametime;
	}

	// scale the velocity
	newspeed = speed - drop;
	if (newspeed < 0)
	{
		newspeed = 0;
	}
	newspeed /= speed;

	// if we're barely moving and barely slowing down, we want to
	// help things along--we don't want to end up getting snapped back to
	// our previous speed
	if (pm->ps->pm_type == PM_SPECTATOR || pm->ps->pm_type == PM_NOCLIP)
	{
		if (drop < 1.0f && speed < 3.0f)
		{
			newspeed = 0.0;
		}
	}

	// used VectorScale instead of multiplying by hand
	VectorScale(vel, newspeed, vel);
}

/**
 * @brief Handles user intended acceleration
 * @param[in] wishdir
 * @param[in] wishspeed
 * @param[in] accel
 */
static void PM_Accelerate(vec3_t wishdir, float wishspeed, float accel)
{
	// q2 style
	int   i;
	float addspeed, accelspeed, currentspeed;

	currentspeed = DotProduct(pm->ps->velocity, wishdir);
	addspeed     = wishspeed - currentspeed;
	if (addspeed <= 0)
	{
		return;
	}
	accelspeed = accel * pml.frametime * wishspeed;
	if (accelspeed > addspeed)
	{
		accelspeed = addspeed;
	}

	// variable friction for AI's
	if (pm->ps->groundEntityNum != ENTITYNUM_NONE)
	{
		accelspeed *= (1.0f / pm->ps->friction);
	}
	if (accelspeed > addspeed)
	{
		accelspeed = addspeed;
	}

	for (i = 0 ; i < 3 ; i++)
	{
		pm->ps->velocity[i] += accelspeed * wishdir[i];
	}
}

/**
 * @brief This allows the clients to use axial -127 to 127 values for all directions
 * without getting a sqrt(2) distortion in speed.
 * @param[in] cmd
 * @return The scale factor to apply to cmd movements
 */
static float PM_CmdScale(usercmd_t *cmd)
{
	int   max;
	float total;
	float scale;

	max = abs(cmd->forwardmove);
	if (abs(cmd->rightmove) > max)
	{
		max = abs(cmd->rightmove);
	}
	if (abs(cmd->upmove) > max)
	{
		max = abs(cmd->upmove);
	}
	if (!max)
	{
		return 0;
	}

	total = sqrt(cmd->forwardmove * cmd->forwardmove
	             + cmd->rightmove * cmd->rightmove + cmd->upmove * cmd->upmove);
	scale = (float)pm->ps->speed * max / (127.0f * total);

	if ((pm->cmd.buttons & BUTTON_SPRINT) && pm->pmext->sprintTime > 50)
	{
		scale *= pm->ps->sprintSpeedScale;
	}
	else
	{
		scale *= pm->ps->runSpeedScale;
	}

	if (pm->ps->pm_type == PM_NOCLIP)
	{
		scale *= 3;
	}

	// half move speed if heavy weapon is carried
	// this is the counterstrike way of doing it -- ie you can switch to a non-heavy weapon and move at
	// full speed.  not completely realistic (well, sure, you can run faster with the weapon strapped to your
	// back than in carry position) but more fun to play.  If it doesn't play well this way we'll bog down the
	// player if the own the weapon at all.
	if (GetWeaponTableData(pm->ps->weapon)->skillBased == SK_HEAVY_WEAPONS && !CHECKBITWISE(GetWeaponTableData(pm->ps->weapon)->type, WEAPON_TYPE_MORTAR | WEAPON_TYPE_SET))
	{
		if (pm->ps->weapon == WP_FLAMETHROWER) // trying some different balance for the FT
		{
			if (!(BG_IsSkillAvailable(pm->skill, SK_HEAVY_WEAPONS, SK_SOLDIER_DEXTERITY)) || (pm->cmd.buttons & BUTTON_ATTACK))
			{
				scale *= 0.7f;
			}
		}
		else
		{
			if (BG_IsSkillAvailable(pm->skill, SK_HEAVY_WEAPONS, SK_SOLDIER_DEXTERITY))
			{
				scale *= 0.75f;
			}
			else
			{
				scale *= 0.5f;
			}
		}
	}

	return scale;
}

/**
 * @brief Determine the rotation of the legs reletive
 * to the facing dir
 */
static void PM_SetMovementDir(void)
{
	// changed - for more realistic angles (at the cost of more network traffic?)
	float  speed;
	vec3_t moved;

	VectorSubtract(pm->ps->origin, pml.previous_origin, moved);

	if ((pm->cmd.forwardmove || pm->cmd.rightmove)
	    &&  (pm->ps->groundEntityNum != ENTITYNUM_NONE)
	    &&  (speed = VectorLength(moved)) != 0.f
	    &&  (speed > pml.frametime * 5))          // if moving slower than 20 units per second, just face head angles
	{
		vec3_t dir;
		int    moveyaw;

		VectorNormalize2(moved, dir);
		vectoangles(dir, dir);

		moveyaw = (int)(AngleDelta(dir[YAW], pm->ps->viewangles[YAW]));

		if (pm->cmd.forwardmove < 0)
		{
			moveyaw = (int)(AngleNormalize180(moveyaw + 180));
		}

		if (abs(moveyaw) > 75)
		{
			if (moveyaw > 0)
			{
				moveyaw = 75;
			}
			else
			{
				moveyaw = -75;
			}
		}

		pm->ps->movementDir = (signed char)moveyaw;
	}
	else
	{
		pm->ps->movementDir = 0;
	}
}

/**
 * @brief Plays a player's jump animation depending on direction.
 */
static void PM_PlayJumpAnim(void)
{
	if (pm->cmd.rightmove && !pm->cmd.forwardmove)  // strafe jumping
	{
		BG_UpdateConditionValue(pm->ps->clientNum, ANIM_COND_MOVETYPE, ANIM_MT_JUMP, qtrue);
		BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_JUMP, qfalse);
		pm->ps->pm_flags &= ~PMF_BACKWARDS_JUMP;
	}
	else if (!(pm->cmd.buttons & BUTTON_WALKING) /* not walking */ && pm->cmd.forwardmove > 0)  // forward run-jumping
	{
		BG_UpdateConditionValue(pm->ps->clientNum, ANIM_COND_MOVETYPE, ANIM_MT_JUMPFORWARD, qtrue);
		BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_JUMP, qfalse);
		pm->ps->pm_flags &= ~PMF_BACKWARDS_JUMP;
	}
	else  // backwards jumping
	{
		BG_UpdateConditionValue(pm->ps->clientNum, ANIM_COND_MOVETYPE, ANIM_MT_JUMP, qtrue);
		BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_JUMPBK, qfalse);
		pm->ps->pm_flags |= PMF_BACKWARDS_JUMP;
	}
}

/**
 * @brief PM_CheckJump
 * @return
 */
static qboolean PM_CheckJump(void)
{
	/* VanguardMod v0.7.2 (Phase 12): double-jump eligibility check
	 * computed at top so the existing PM_JUMP_DELAY (line ~834) can
	 * skip the 850ms anti-bunnyhop gate when the player is mid-air,
	 * has not yet used their second jump, and vg_fun + vg_fun_doublejump
	 * are both on. Cup-orthodox path (vg_fun=0): canDoubleJump stays
	 * qfalse, all checks behave byte-identical to upstream. */
	qboolean canDoubleJump      = qfalse;
	int      dj_height_velocity = JUMP_VELOCITY;
	int      dj_stamina_drain   = 0;

	// no jumpin when prone
	if (pm->ps->eFlags & EF_PRONE)
	{
		return qfalse;
	}

	/* VanguardMod v0.7.2: evaluate double-jump eligibility once.
	 * Reads via vg_pm_cvar_int (trap_Cvar_VariableStringBuffer +
	 * atoi) so cgame and qagame agree on the same cvar values. */
	if (pm->ps->groundEntityNum == ENTITYNUM_NONE
	    && !(pm->ps->pm_flags & PMF_VG_DOUBLEJUMPED)
	    && vg_pm_cvar_int("vg_fun", 0)
	    && vg_pm_cvar_int("vg_fun_doublejump", 0))
	{
		/* All locals declared at block-top per C90 / -Wdeclaration-after-statement. */
		int      dj_classes;
		int      dj_stamina_cost;
		int      playerClass;
		int      class_bit;
		int      h;
		qboolean class_ok;
		qboolean stamina_ok;

		dj_classes      = vg_pm_cvar_int("vg_fun_doublejump_classes", 0);
		dj_stamina_cost = vg_pm_cvar_int("vg_fun_doublejump_stamina", 0);

		/* Class bitmask check (0 = all classes). Bits per class
		 * follow STAT_PLAYER_CLASS enum: 0=soldier, 1=medic,
		 * 2=engineer, 3=fieldops, 4=covertops → bits 1,2,4,8,16. */
		class_ok = qtrue;
		if (dj_classes != 0)
		{
			playerClass = pm->ps->stats[STAT_PLAYER_CLASS];
			class_bit   = 1 << playerClass;
			if (!(dj_classes & class_bit))
			{
				class_ok = qfalse;
			}
		}

		/* Stamina cost check: dj_stamina_cost is in "units"; engine
		 * STAT_SPRINTTIME runs on a 0..20000 scale, so we multiply
		 * by 100 to give admins a 0..200 sensible range
		 * (matches existing v0.7.1 falldamage units convention). */
		stamina_ok = qtrue;
		if (dj_stamina_cost > 0)
		{
			if (pm->ps->stats[STAT_SPRINTTIME] < dj_stamina_cost * 100)
			{
				stamina_ok = qfalse;
			}
		}

		if (class_ok && stamina_ok)
		{
			h                  = vg_pm_cvar_int("vg_fun_doublejump_height", JUMP_VELOCITY);
			canDoubleJump      = qtrue;
			dj_height_velocity = (h > 0) ? h : JUMP_VELOCITY;
			dj_stamina_drain   = (dj_stamina_cost > 0) ? dj_stamina_cost * 100 : 0;
		}
	}

	/* Phase 13b (v0.7.2.2) diagnostic: gated by vanguard_dev=1.
	 *
	 * Logs every jump-press rising edge (upmove>=10 and !PMF_JUMP_HELD)
	 * so we can see exactly which gate fails on press transitions.
	 * Server-side only (#ifndef CGAMEDLL): the log belongs in the
	 * server console, and cgame does not get vanguard_dev through
	 * CS_VG_FUN anyway.
	 *
	 * Phase 13c (v0.7.2.3): kept as-is. The rising-edge gate filters
	 * out subsequent ticks once the player holds SPACE through a
	 * jump, so this block tends to capture only the FIRST press of
	 * each "press, hold-through-jump" sequence — typically a ground
	 * press. Live-test data from v0.7.2.2 confirmed this: every
	 * captured line had ground=1022 (ENTITYNUM_WORLD, NOT
	 * ENTITYNUM_NONE=1023). For airborne mid-press capture see the
	 * VG_DJ[A] block below.
	 *
	 * Output fields (one line per press tick):
	 *   ground   - groundEntityNum (1023 = ENTITYNUM_NONE = airborne; other values = on entity)
	 *   djUsed   - PMF_VG_DOUBLEJUMPED bit (must be 0 to allow second jump)
	 *   fun      - vg_fun cvar (master switch, must be 1)
	 *   dj       - vg_fun_doublejump cvar (must be 1)
	 *   cls      - vg_fun_doublejump_classes bitmask (0=all, otherwise must include 1<<class)
	 *   staCost  - vg_fun_doublejump_stamina (in 100-unit chunks)
	 *   hgt      - vg_fun_doublejump_height (velocity[2] applied on success)
	 *   stam     - STAT_SPRINTTIME (must be >= staCost*100)
	 *   class    - STAT_PLAYER_CLASS (0..4)
	 *   up       - cmd.upmove (jump press intensity)
	 *   respawn  - PMF_RESPAWNED bit (must be 0)
	 *   delay    - cmd.serverTime - pmext->jumpTime (PM_JUMP_DELAY=850ms gate; bypassed when candj=yes)
	 *   candj    - eligibility result (yes = the v0.7.2 second-jump path will fire)
	 *
	 * Audit notes (local, not in the repo): PHASE_13B_DIAGNOSTIC.md.
	 * Remove both VG_DJ blocks once the v0.7.2.4 fix is confirmed on a
	 * live server (ROADMAP). */
#ifndef CGAMEDLL
	if ((pm->cmd.upmove >= 10)
	    && !(pm->ps->pm_flags & PMF_JUMP_HELD)
	    && vg_pm_cvar_int("vanguard_dev", 0))
	{
		Com_Printf("VG_DJ[S] press: ground=%d djUsed=%d "
		           "fun=%d dj=%d cls=%d staCost=%d hgt=%d "
		           "stam=%d class=%d up=%d respawn=%d "
		           "delay=%dms candj=%s\n",
		           pm->ps->groundEntityNum,
		           (pm->ps->pm_flags & PMF_VG_DOUBLEJUMPED) ? 1 : 0,
		           vg_pm_cvar_int("vg_fun", 0),
		           vg_pm_cvar_int("vg_fun_doublejump", 0),
		           vg_pm_cvar_int("vg_fun_doublejump_classes", 0),
		           vg_pm_cvar_int("vg_fun_doublejump_stamina", 0),
		           vg_pm_cvar_int("vg_fun_doublejump_height", 270),
		           pm->ps->stats[STAT_SPRINTTIME],
		           pm->ps->stats[STAT_PLAYER_CLASS],
		           pm->cmd.upmove,
		           (pm->ps->pm_flags & PMF_RESPAWNED) ? 1 : 0,
		           pm->cmd.serverTime - pm->pmext->jumpTime,
		           canDoubleJump ? "yes" : "no");
	}
#endif

	/* Phase 13c (v0.7.2.3) airborne diagnostic — VG_DJ[A].
	 *
	 * The VG_DJ[S] block above suppresses on PMF_JUMP_HELD, so any
	 * mid-air press while the player is still holding SPACE from
	 * the first jump is invisible. This block fires whenever the
	 * player is airborne (groundEntityNum == ENTITYNUM_NONE = 1023)
	 * AND has cmd.upmove >= 10, regardless of PMF_JUMP_HELD, so
	 * we can observe the actual second-jump-attempt state.
	 *
	 * Throttled via a server-static last-fire-time to one line per
	 * 100ms (across all clients on the server — solo-tester scope
	 * is the design target; for multi-tester we'd index by clientNum
	 * but the diag is meant to be enabled briefly with vanguard_dev=1
	 * so single-tester is fine).
	 *
	 * Same field set as VG_DJ[S] for grep parity. Different prefix
	 * lets log readers separate ground-press observations from
	 * airborne-press observations. Audit notes (local, not in the
	 * repo): PHASE_13C_HOTFIX.md §3. */
#ifndef CGAMEDLL
	{
		static int s_vg_dj_air_last_fire = 0;

		if ((pm->ps->groundEntityNum == ENTITYNUM_NONE)
		    && (pm->cmd.upmove >= 10)
		    && (pm->cmd.serverTime - s_vg_dj_air_last_fire >= 100)
		    && vg_pm_cvar_int("vanguard_dev", 0))
		{
			s_vg_dj_air_last_fire = pm->cmd.serverTime;
			Com_Printf("VG_DJ[A] air:   ground=%d djUsed=%d "
			           "fun=%d dj=%d cls=%d staCost=%d hgt=%d "
			           "stam=%d class=%d up=%d respawn=%d "
			           "delay=%dms held=%d candj=%s\n",
			           pm->ps->groundEntityNum,
			           (pm->ps->pm_flags & PMF_VG_DOUBLEJUMPED) ? 1 : 0,
			           vg_pm_cvar_int("vg_fun", 0),
			           vg_pm_cvar_int("vg_fun_doublejump", 0),
			           vg_pm_cvar_int("vg_fun_doublejump_classes", 0),
			           vg_pm_cvar_int("vg_fun_doublejump_stamina", 0),
			           vg_pm_cvar_int("vg_fun_doublejump_height", 270),
			           pm->ps->stats[STAT_SPRINTTIME],
			           pm->ps->stats[STAT_PLAYER_CLASS],
			           pm->cmd.upmove,
			           (pm->ps->pm_flags & PMF_RESPAWNED) ? 1 : 0,
			           pm->cmd.serverTime - pm->pmext->jumpTime,
			           (pm->ps->pm_flags & PMF_JUMP_HELD) ? 1 : 0,
			           canDoubleJump ? "yes" : "no");
		}
	}
#endif

	/* VanguardMod v0.7.2.4: PM_CheckJump is now also reached from
	 * PM_AirMove (see vg_PM_CheckAirJump). Upstream never calls it
	 * while airborne, so an airborne call that is NOT an eligible
	 * second jump must not fall through to the ground-jump path below
	 * (that would allow unlimited air jumps once the 850ms delay has
	 * expired, e.g. for a class outside vg_fun_doublejump_classes).
	 * Placed after the VG_DJ diagnostics so VG_DJ[A] still logs. */
	if (pm->ps->groundEntityNum == ENTITYNUM_NONE && !canDoubleJump)
	{
		return qfalse;
	}

	// jumping in multiplayer uses and requires sprint juice (to prevent turbo skating, sprint + jumps)
	// don't allow jump accel

	/* revert to using pmext for this since pmext is fixed now.
	 * VanguardMod v0.7.2: gate the 850ms anti-bunnyhop delay on
	 * !canDoubleJump so a legitimate mid-air second jump bypasses
	 * the cooldown. Ground-jumps still pay the delay (cup-orthodox
	 * bunnyhop prevention preserved). */
	if (!canDoubleJump
	    && pm->cmd.serverTime - pm->pmext->jumpTime < PM_JUMP_DELAY)
	{
		return qfalse;
	}

	// don't allow if player tired
	//if (pm->pmext->sprintTime < 2500) // JPW pulled this per id request; made airborne jumpers wildly inaccurate with gunfire to compensate
	//    return qfalse;


	if (pm->ps->pm_flags & PMF_RESPAWNED)
	{
		return qfalse;      // don't allow jump until all buttons are up
	}

	if (pm->cmd.upmove < 10)
	{
		// not holding jump
		return qfalse;
	}

	// must wait for jump to be released
	if (pm->ps->pm_flags & PMF_JUMP_HELD)
	{
		// clear upmove so cmdscale doesn't lower running speed
		pm->cmd.upmove = 0;
		return qfalse;
	}

	pml.groundPlane   = qfalse;     // jumping away
	pml.walking       = qfalse;
	pm->ps->pm_flags |= PMF_JUMP_HELD;

	pm->ps->groundEntityNum = ENTITYNUM_NONE;

	/* VanguardMod v0.7.2: branch the velocity assignment. Cup-orthodox
	 * (canDoubleJump=qfalse) → JUMP_VELOCITY (engine constant). Public
	 * second jump (canDoubleJump=qtrue) → admin-tuned dj_height_velocity
	 * (default JUMP_VELOCITY = same as ground jump). */
	if (canDoubleJump)
	{
		pm->ps->velocity[2] = dj_height_velocity;
		pm->ps->pm_flags   |= PMF_VG_DOUBLEJUMPED;
		if (dj_stamina_drain > 0)
		{
			pm->ps->stats[STAT_SPRINTTIME] -= dj_stamina_drain;
		}
	}
	else
	{
		pm->ps->velocity[2] = JUMP_VELOCITY;
	}

	PM_PlayJumpAnim();

	return qtrue;
}

/**
 * @brief PM_CheckWaterJump
 * @return
 */
static qboolean PM_CheckWaterJump(void)
{
	vec3_t spot;
	int    cont;
	vec3_t flatforward;

	if (pm->ps->pm_time)
	{
		return qfalse;
	}

	// check for water jump
	if (pm->waterlevel != 2)
	{
		return qfalse;
	}

	flatforward[0] = pml.forward[0];
	flatforward[1] = pml.forward[1];
	flatforward[2] = 0;
	VectorNormalize(flatforward);

	VectorMA(pm->ps->origin, 30, flatforward, spot);
	spot[2] += 4;
	cont     = pm->pointcontents(spot, pm->ps->clientNum);
	if (!(cont & CONTENTS_SOLID))
	{
		return qfalse;
	}

	spot[2] += 16;
	cont     = pm->pointcontents(spot, pm->ps->clientNum);
	if (cont)
	{
		return qfalse;
	}

	// jump out of water
	VectorScale(pml.forward, 200, pm->ps->velocity);
	pm->ps->velocity[2] = 350;

	pm->ps->pm_flags |= PMF_TIME_WATERJUMP;
	pm->ps->pm_time   = 2000;

	return qtrue;
}

/**
 * @brief Sets mins, maxs, and pm->ps->viewheight
 * @return
 */
static qboolean PM_CheckProne(void)
{
	//Com_Printf( "%i: PM_CheckProne\n", pm->cmd.serverTime);
	int pronedelay = 750;

	/* VanguardMod fun mode: no prone while playing dead (EF_VG_PLAYDEAD,
	 * g_vg_fun_playdead.c; never set in cup mode). Lying down is refused
	 * while prone, so the player is never prone here; returning before
	 * the prone checks keeps a stray prone toggle from fighting the
	 * corpse box set in PM_CheckDuck. */
	if (pm->ps->eFlags & EF_VG_PLAYDEAD)
	{
		return qfalse;
	}

	if (PM_PRONEDELAY & PRONEDELAY_TOGGLE)
	{
		pronedelay = 1750;
	}

	if (!(pm->ps->eFlags & EF_PRONE))
	{
		// can't go prone on ladders
		if (pm->ps->pm_flags & PMF_LADDER)
		{
			return qfalse;
		}

		// no prone when player is mounted
		if (BG_PlayerMounted(pm->ps->eFlags))
		{
			return qfalse;
		}

		if (pm->ps->weaponDelay && (GetWeaponTableData(pm->ps->weapon)->type & WEAPON_TYPE_PANZER))
		{
			return qfalse;
		}

		if (CHECKBITWISE(GetWeaponTableData(pm->ps->weapon)->type, WEAPON_TYPE_MORTAR | WEAPON_TYPE_SET))
		{
			return qfalse;
		}

		// can't go prone while swimming
		if (pm->waterlevel > 1)
		{
			return qfalse;
		}

		if (pm->cmd.serverTime - pm->pmext->jumpTime < PM_JUMP_DELAY && PM_PRONEDELAY & PRONEDELAY_JUMP)
		{
			return qfalse;
		}

		if ((((pm->ps->pm_flags & PMF_DUCKED) && pm->cmd.doubleTap == DT_FORWARD) ||
		     (pm->cmd.wbuttons & WBUTTON_PRONE)) && pm->cmd.serverTime - -pm->pmext->proneTime > pronedelay)
		{
			trace_t trace;
			vec3_t  end;
			vec3_t  oldOrigin;

			pm->mins[0] = pm->ps->mins[0];
			pm->mins[1] = pm->ps->mins[1];

			pm->maxs[0] = pm->ps->maxs[0];
			pm->maxs[1] = pm->ps->maxs[1];

			pm->mins[2] = pm->ps->mins[2];
			pm->maxs[2] = pm->ps->crouchMaxZ;

			BG_LegsCollisionBoxOffset(pm->ps->viewangles, EF_PRONE, end);
			VectorAdd(pm->ps->origin, end, end);

			pm->trace(&trace, pm->ps->origin, playerlegsProneMins, playerlegsProneMaxs, end, pm->ps->clientNum, pm->tracemask);

			if (trace.fraction != 1.f)
			{
				VectorSubtract(trace.endpos, end, end);
				VectorCopy(pm->ps->origin, oldOrigin);

				pm->ps->eFlags |= EF_PRONE;
				PM_StepSlideMove(qfalse);
				PM_TraceAll(&trace, pm->ps->origin, trace.endpos);

				if (trace.startsolid || trace.allsolid || trace.fraction != 1.f)
				{
					// push back the origin and retry
					VectorAdd(oldOrigin, end, pm->ps->origin);
					PM_StepSlideMove(qfalse);
					PM_TraceAll(&trace, pm->ps->origin, pm->ps->origin);

					if (trace.startsolid || trace.allsolid || trace.fraction != 1.f)
					{
						pm->ps->eFlags &= ~EF_PRONE;
						VectorCopy(oldOrigin, pm->ps->origin);
						return qfalse;
					}
				}
				pm->ps->eFlags &= ~EF_PRONE;
			}
			else
			{
				BG_HeadCollisionBoxOffset(pm->ps->viewangles, EF_PRONE, end);
				VectorAdd(pm->ps->origin, end, end);

				pm->trace(&trace, pm->ps->origin, playerHeadProneMins, playerHeadProneMaxs, end, pm->ps->clientNum, pm->tracemask);

				if (trace.fraction != 1.f)
				{
					VectorSubtract(trace.endpos, end, end);
					VectorCopy(pm->ps->origin, oldOrigin);

					pm->ps->eFlags |= EF_PRONE;
					PM_StepSlideMove(qfalse);
					PM_TraceAll(&trace, pm->ps->origin, pm->ps->origin);

					if (trace.startsolid || trace.allsolid || trace.fraction != 1.f)
					{
						// push back the origin and retry
						VectorAdd(oldOrigin, end, pm->ps->origin);
						PM_StepSlideMove(qfalse);
						PM_TraceAll(&trace, pm->ps->origin, pm->ps->origin);

						if (trace.startsolid || trace.allsolid || trace.fraction != 1.f)
						{
							pm->ps->eFlags &= ~EF_PRONE;
							VectorCopy(oldOrigin, pm->ps->origin);
							return qfalse;
						}
					}
					pm->ps->eFlags &= ~EF_PRONE;
				}
			}

			if (PM_PRONEDELAY & PRONEDELAY_TOGGLE)
			{
				pm->ps->aimSpreadScale      = AIMSPREAD_MAXSPREAD;
				pm->ps->aimSpreadScaleFloat = AIMSPREAD_MAXSPREAD;
			}

			// go prone
			if (trace.fraction == 1.0f)
			{
				pm->ps->pm_flags    |= PMF_DUCKED;                           // crouched as well
				pm->ps->eFlags      |= EF_PRONE;
				pm->pmext->proneTime = pm->cmd.serverTime;                           // timestamp 'go prone'
			}
		}
	}

	if (pm->ps->eFlags & EF_PRONE)
	{
		if (pm->waterlevel > 1 ||
		    pm->ps->pm_type == PM_DEAD ||
		    BG_PlayerMounted(pm->ps->eFlags) ||
		    ((pm->cmd.doubleTap == DT_BACK || pm->cmd.upmove > 10 || (pm->cmd.wbuttons & WBUTTON_PRONE)) && pm->cmd.serverTime - pm->pmext->proneTime > pronedelay))
		{
			trace_t trace;

			// see if we have the space to stop prone
			pm->mins[0] = pm->ps->mins[0];
			pm->mins[1] = pm->ps->mins[1];

			pm->maxs[0] = pm->ps->maxs[0];
			pm->maxs[1] = pm->ps->maxs[1];

			pm->mins[2] = pm->ps->mins[2];
			pm->maxs[2] = pm->ps->crouchMaxZ;

			pm->ps->eFlags &= ~EF_PRONE;
			PM_TraceAll(&trace, pm->ps->origin, pm->ps->origin);
			pm->ps->eFlags |= EF_PRONE;

			if (trace.fraction == 1.0f)
			{
				// crouch for a bit
				pm->ps->pm_flags |= PMF_DUCKED;

				// stop prone
				pm->ps->eFlags            &= ~EF_PRONE;
				pm->ps->eFlags            &= ~EF_PRONE_MOVING;
				pm->pmext->proneTime       = -pm->cmd.serverTime; // timestamp 'stop prone'
				pm->pmext->extendProneTime = EXTENDEDPRONE_TIME;

				// don't jump for a bit
				pm->pmext->jumpTime = pm->cmd.serverTime - 650;
				pm->ps->jumpTime    = pm->cmd.serverTime - 650;
			}
		}
	}

	if (pm->ps->eFlags & EF_PRONE)
	{
		// See if we are moving
		float    spd       = VectorLength(pm->ps->velocity);
		qboolean userinput = abs(pm->cmd.forwardmove) + abs(pm->cmd.rightmove) > 10 ? qtrue : qfalse;

		if (userinput && spd > 40.f && !(pm->ps->eFlags & EF_PRONE_MOVING))
		{
			pm->ps->eFlags |= EF_PRONE_MOVING;
		}
		else if (!userinput && spd < 20.0f && (pm->ps->eFlags & EF_PRONE_MOVING))
		{
			pm->ps->eFlags &= ~EF_PRONE_MOVING;
		}

		pm->mins[0] = pm->ps->mins[0];
		pm->mins[1] = pm->ps->mins[1];

		pm->maxs[0] = pm->ps->maxs[0];
		pm->maxs[1] = pm->ps->maxs[1];

		pm->mins[2] = pm->ps->mins[2];

		// it appears that 12 is the magic number
		// for the minimum maxs[2] that prevents
		// player from getting stuck into the world.
		pm->maxs[2]        = PRONE_BODYHEIGHT_BBOX;
		pm->ps->viewheight = PRONE_VIEWHEIGHT;

		return qtrue;
	}

	return qfalse;
}

//============================================================================

/**
 * @brief Flying out of the water
 */
static void PM_WaterJumpMove(void)
{
	// waterjump has no control, but falls

	PM_StepSlideMove(qtrue);

	pm->ps->velocity[2] -= pm->ps->gravity * pml.frametime;
	if (pm->ps->velocity[2] < 0)
	{
		// cancel as soon as we are falling down again
		pm->ps->pm_flags &= ~PMF_ALL_TIMES;
		pm->ps->pm_time   = 0;
	}
}

/**
 * @brief PM_WaterMove
 */
static void PM_WaterMove(void)
{
	vec3_t wishvel;
	float  wishspeed;
	vec3_t wishdir;
	float  scale;

	if (PM_CheckWaterJump())
	{
		PM_WaterJumpMove();
		return;
	}

	PM_Friction();

	scale = PM_CmdScale(&pm->cmd);

	// user intentions

	if (scale == 0.f)
	{
		wishvel[0] = 0;
		wishvel[1] = 0;
		wishvel[2] = -60;     // sink towards bottom
	}
	else
	{
		int i;

		for (i = 0 ; i < 3 ; i++)
		{
			wishvel[i] = scale * pml.forward[i] * pm->cmd.forwardmove + scale * pml.right[i] * pm->cmd.rightmove;
		}
		wishvel[2] += scale * pm->cmd.upmove;
	}

	VectorCopy(wishvel, wishdir);
	wishspeed = VectorNormalize(wishdir);

	if (pm->watertype & CONTENTS_SLIME)        // slag
	{
		if (wishspeed > pm->ps->speed * pm_slagSwimScale)
		{
			wishspeed = pm->ps->speed * pm_slagSwimScale;
		}

		PM_Accelerate(wishdir, wishspeed, pm_slagaccelerate);
	}
	else
	{
		if (wishspeed > pm->ps->speed * pm_waterSwimScale)
		{
			wishspeed = pm->ps->speed * pm_waterSwimScale;
		}

		PM_Accelerate(wishdir, wishspeed, pm_wateraccelerate);
	}

	// make sure we can go up slopes easily under water
	if (pml.groundPlane && DotProduct(pm->ps->velocity, pml.groundTrace.plane.normal) < 0)
	{
		float vel = VectorLength(pm->ps->velocity);

		// slide along the ground plane
		PM_ClipVelocity(pm->ps->velocity, pml.groundTrace.plane.normal,
		                pm->ps->velocity, OVERCLIP);

		VectorNormalize(pm->ps->velocity);
		VectorScale(pm->ps->velocity, vel, pm->ps->velocity);
	}

	PM_SlideMove(qfalse);
}

/**
 * @brief Only with the flight powerup
 */
static void PM_FlyMove(void)
{
	vec3_t wishvel;
	float  wishspeed;
	vec3_t wishdir;
	float  scale;

	// normal slowdown
	PM_Friction();

	scale = PM_CmdScale(&pm->cmd);

	// spectator boost
	if (pm->cmd.buttons & BUTTON_SPRINT)
	{
		scale *= 2;
	}

	// user intentions
	if (scale == 0.f)
	{
		wishvel[0] = 0;
		wishvel[1] = 0;
		wishvel[2] = 0;
	}
	else
	{
		int i;

		for (i = 0 ; i < 3 ; i++)
		{
			wishvel[i] = scale * pml.forward[i] * pm->cmd.forwardmove + scale * pml.right[i] * pm->cmd.rightmove;
		}

		wishvel[2] += scale * pm->cmd.upmove;
	}

	VectorCopy(wishvel, wishdir);
	wishspeed = VectorNormalize(wishdir);

	PM_Accelerate(wishdir, wishspeed, pm_flyaccelerate);

	PM_StepSlideMove(qfalse);
}

/**
 * @brief vg_PM_CheckAirJump
 *
 * VanguardMod v0.7.2.4: lets an airborne player trigger the vg_fun
 * second jump. Only calls PM_CheckJump when the cheap preconditions of
 * its double-jump branch hold (airborne, second jump not yet used,
 * vg_fun and vg_fun_doublejump on); PM_CheckJump itself evaluates the
 * remaining gates (class, stamina, rising edge) and refuses any other
 * airborne jump.
 */
static void vg_PM_CheckAirJump(void)
{
	if (pm->ps->groundEntityNum != ENTITYNUM_NONE
	    || (pm->ps->pm_flags & PMF_VG_DOUBLEJUMPED)
	    || pm->cmd.upmove < 10)
	{
		return;
	}

	if (!vg_pm_cvar_int("vg_fun", 0) || !vg_pm_cvar_int("vg_fun_doublejump", 0))
	{
		return;
	}

	(void)PM_CheckJump();
}

/**
 * @brief PM_AirMove
 */
static void PM_AirMove(void)
{
	vec3_t    wishvel;
	float     fmove, smove;
	vec3_t    wishdir;
	float     wishspeed;
	float     scale;
	usercmd_t cmd;

	/* VanguardMod v0.7.2.4: airborne entry point for the vg_fun
	 * double-jump. Before this, PM_CheckJump was only called from
	 * PM_WalkMove (grounded), so its airborne second-jump branch was
	 * unreachable. Gated on vg_fun + vg_fun_doublejump: with vg_fun=0
	 * (cup-orthodox) nothing here runs and air movement stays
	 * byte-identical to upstream. */
	vg_PM_CheckAirJump();

	PM_Friction();

	fmove = pm->cmd.forwardmove;
	smove = pm->cmd.rightmove;

	cmd   = pm->cmd;
	scale = PM_CmdScale(&cmd);

	pml.forward[2] = 0;
	pml.right[2]   = 0;

	VectorNormalize(pml.forward);
	VectorNormalize(pml.right);

	wishvel[0] = pml.forward[0] * fmove + pml.right[0] * smove;
	wishvel[1] = pml.forward[1] * fmove + pml.right[1] * smove;

	wishvel[2] = 0;

	VectorCopy(wishvel, wishdir);
	wishspeed  = VectorNormalize(wishdir);
	wishspeed *= scale;

	// not on ground, so little effect on velocity
	PM_Accelerate(wishdir, wishspeed, pm_airaccelerate);

	// we may have a ground plane that is very steep, even
	// though we don't have a groundentity slide along the steep plane
	if (pml.groundPlane)
	{
		PM_ClipVelocity(pm->ps->velocity, pml.groundTrace.plane.normal,
		                pm->ps->velocity, OVERCLIP);
	}

	PM_StepSlideMove(qtrue);

	// moved this down, so we use the actual movement direction
	// set the movementDir so clients can rotate the legs for strafing
	PM_SetMovementDir();
}

/**
 * @brief PM_WalkMove
 */
static void PM_WalkMove(void)
{
	int       i;
	vec3_t    wishvel;
	float     fmove, smove;
	vec3_t    wishdir;
	float     wishspeed;
	float     scale;
	usercmd_t cmd;
	float     accelerate;
	float     vel;

	if (pm->waterlevel > 2 && DotProduct(pml.forward, pml.groundTrace.plane.normal) > 0)
	{
		// begin swimming
		PM_WaterMove();
		return;
	}

	if (PM_CheckJump())
	{
		// jumped away
		if (pm->waterlevel > 1)
		{
			PM_WaterMove();
		}
		else
		{
			PM_AirMove();
		}

		if (!(pm->cmd.serverTime - pm->pmext->jumpTime < 850))
		{
			pm->pmext->sprintTime -= 2500;
			if (pm->pmext->sprintTime < 0)
			{
				pm->pmext->sprintTime = 0;
			}

			pm->pmext->jumpTime = pm->cmd.serverTime;
		}

		pm->ps->jumpTime = pm->cmd.serverTime;

		return;
	}

	PM_Friction();

	fmove = pm->cmd.forwardmove;
	smove = pm->cmd.rightmove;

	cmd   = pm->cmd;
	scale = PM_CmdScale(&cmd);

	// project moves down to flat plane
	pml.forward[2] = 0;
	pml.right[2]   = 0;

	// project the forward and right directions onto the ground plane
	PM_ClipVelocity(pml.forward, pml.groundTrace.plane.normal, pml.forward, OVERCLIP);
	PM_ClipVelocity(pml.right, pml.groundTrace.plane.normal, pml.right, OVERCLIP);
	//
	VectorNormalize(pml.forward);
	VectorNormalize(pml.right);

	for (i = 0 ; i < 3 ; i++)
	{
		wishvel[i] = pml.forward[i] * fmove + pml.right[i] * smove;
	}
	// when going up or down slopes the wish velocity should Not be zero
	//wishvel[2] = 0;

	VectorCopy(wishvel, wishdir);
	wishspeed  = VectorNormalize(wishdir);
	wishspeed *= scale;

	// clamp the speed lower if prone
	if (pm->ps->eFlags & EF_PRONE)
	{
		if (wishspeed > pm->ps->speed * pm_proneSpeedScale)
		{
			// cap the max prone speed while reloading and mouting/unmouting alt weapon
			if (pm->ps->weaponstate == WEAPON_RELOADING ||
			    (pm->ps->weapAnim & ~ANIM_TOGGLEBIT) == WEAP_ALTSWITCHFROM ||
			    (pm->ps->weapAnim & ~ANIM_TOGGLEBIT) == WEAP_ALTSWITCHTO)
			{
				wishspeed = (wishspeed < 40.f) ? pm->ps->speed * pm_proneSpeedScale : 40.f;
			}
			else
			{
				wishspeed = pm->ps->speed * pm_proneSpeedScale;
			}
		}
	}
	else if (pm->ps->pm_flags & PMF_DUCKED)       // clamp the speed lower if ducking
	{
		if (wishspeed > pm->ps->speed * pm->ps->crouchSpeedScale)
		{
			wishspeed = pm->ps->speed * pm->ps->crouchSpeedScale;
		}
	}

	// clamp the speed lower if wading or walking on the bottom
	if (pm->waterlevel)
	{
		float waterScale;

		waterScale = pm->waterlevel / 3.0f;
		if (pm->watertype & CONTENTS_SLIME)     // slag cont
		{
			waterScale = 1.0f - (1.0f - pm_slagSwimScale) * waterScale;
		}
		else
		{
			waterScale = 1.0f - (1.0f - pm_waterSwimScale) * waterScale;
		}

		if (wishspeed > pm->ps->speed * waterScale)
		{
			wishspeed = pm->ps->speed * waterScale;
		}
	}

	// when a player gets hit, they temporarily lose
	// full control, which allows them to be moved a bit
	if ((pml.groundTrace.surfaceFlags & SURF_SLICK) || (pm->ps->pm_flags & PMF_TIME_KNOCKBACK))
	{
		accelerate = pm_airaccelerate;
	}
	else
	{
		accelerate = pm_accelerate;
	}

	PM_Accelerate(wishdir, wishspeed, accelerate);

	//Com_Printf("velocity = %1.1f %1.1f %1.1f\n", pm->ps->velocity[0], pm->ps->velocity[1], pm->ps->velocity[2]);
	//Com_Printf("velocity1 = %1.1f\n", VectorLength(pm->ps->velocity));

	if ((pml.groundTrace.surfaceFlags & SURF_SLICK) || (pm->ps->pm_flags & PMF_TIME_KNOCKBACK))
	{
		pm->ps->velocity[2] -= pm->ps->gravity * pml.frametime;
	}

	// show breath when standing on 'snow' surfaces
	if (pml.groundTrace.surfaceFlags & SURF_SNOW)
	{
		pm->ps->eFlags |= EF_BREATH;
	}
	else
	{
		pm->ps->eFlags &= ~EF_BREATH;
	}

	vel = VectorLength(pm->ps->velocity);

	// slide along the ground plane
	PM_ClipVelocity(pm->ps->velocity, pml.groundTrace.plane.normal, pm->ps->velocity, OVERCLIP);

	// don't do anything if standing still
	if (pm->ps->velocity[0] == 0.f && pm->ps->velocity[1] == 0.f)
	{
		return;
	}

	// don't decrease velocity when going up or down a slope
	VectorNormalize(pm->ps->velocity);
	VectorScale(pm->ps->velocity, vel, pm->ps->velocity);

	PM_StepSlideMove(qfalse);

	// moved this down, so we use the actual movement direction
	// set the movementDir so clients can rotate the legs for strafing
	PM_SetMovementDir();
}

/**
 * @brief PM_DeadMove
 */
static void PM_DeadMove(void)
{
	float forward;

	if (!pml.walking)
	{
		return;
	}

	// extra friction
	forward  = VectorLength(pm->ps->velocity);
	forward -= 2500 * pml.frametime;
	if (forward <= 0)
	{
		VectorClear(pm->ps->velocity);
	}
	else
	{
		VectorNormalize(pm->ps->velocity);
		VectorScale(pm->ps->velocity, forward, pm->ps->velocity);
	}
}

/**
 * @brief PM_NoclipMove
 */
static void PM_NoclipMove(void)
{
	float  speed;
	int    i;
	vec3_t wishvel;
	float  fmove, smove;
	vec3_t wishdir;
	float  wishspeed;
	float  scale;

	pm->ps->viewheight = DEFAULT_VIEWHEIGHT;

	// friction
	speed = VectorLength(pm->ps->velocity);
	if (speed < 1)
	{
		VectorCopy(vec3_origin, pm->ps->velocity);
	}
	else
	{
		float drop     = 0;
		float friction = pm_friction * 1.5f; // extra friction
		float control  = speed < pm_stopspeed ? pm_stopspeed : speed;
		float newspeed;

		drop += control * friction * pml.frametime;

		// scale the velocity
		newspeed = speed - drop;
		if (newspeed < 0)
		{
			newspeed = 0;
		}
		newspeed /= speed;

		VectorScale(pm->ps->velocity, newspeed, pm->ps->velocity);
	}

	// accelerate
	scale = PM_CmdScale(&pm->cmd);

	fmove = pm->cmd.forwardmove;
	smove = pm->cmd.rightmove;

	for (i = 0 ; i < 3 ; i++)
	{
		wishvel[i] = pml.forward[i] * fmove + pml.right[i] * smove;
	}
	wishvel[2] += pm->cmd.upmove;

	VectorCopy(wishvel, wishdir);
	wishspeed  = VectorNormalize(wishdir);
	wishspeed *= scale;

	PM_Accelerate(wishdir, wishspeed, pm_accelerate);

	// move
	VectorMA(pm->ps->origin, pml.frametime, pm->ps->velocity, pm->ps->origin);
}

//============================================================================

/**
 * @brief PM_FootstepForSurface
 * @return An event number apropriate for the groundsurface
 */
static int PM_FootstepForSurface(void)
{
#ifdef GAMEDLL
	// In just the GAME DLL, we want to store the groundtrace surface stuff,
	// so we don't have to keep tracing.
	ClientStoreSurfaceFlags(pm->ps->clientNum, pml.groundTrace.surfaceFlags);
#endif // GAMEDLL

	return BG_FootstepForSurface(pml.groundTrace.surfaceFlags);
}

/**
 * @brief Check for hard landings that generate sound events
 */
static void PM_CrashLand(void)
{
	float delta;
	float dist;
	float vel, acc;
	float t;
	float a, b, c, den;
	/* VanguardMod v0.7.3: vg_fun Tier-2 falldamage tunables. Engine
	 * constants unless vg_fun=1 (see vg_pm_fun_float). */
	float dlt_short, dlt_10, dlt_15, dlt_25, dlt_50, dlt_die;
	int   kb_10, kb_15, kb_25, kb_50;

	// Ridah, only play this if coming down hard
	if (!pm->ps->legsTimer)
	{
		if (pml.previous_velocity[2] < -220)
		{
			BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_LAND, qfalse);
		}
	}

	// calculate the exact velocity on landing
	dist = pm->ps->origin[2] - pml.previous_origin[2];
	vel  = pml.previous_velocity[2];
	acc  = -pm->ps->gravity;

	a = acc / 2;
	b = vel;
	c = -dist;

	den = b * b - 4 * a * c;
	if (den < 0)
	{
		return;
	}
	t = (-b - (float)sqrt(den)) / (2 * a);

	delta = vel + t * acc;
	delta = delta * delta * 0.0001f;

	// never take falling damage if completely underwater
	if (pm->waterlevel == 3)
	{
#ifdef GAMEDLL // nothing to predict
		pm->pmext->shoved = qfalse;
#endif
		return;
	}

	// reduce falling damage if there is standing water
	if (pm->waterlevel == 2)
	{
		delta *= 0.25;
	}
	if (pm->waterlevel == 1)
	{
		delta *= 0.5;
	}

	if (delta < 1)
	{
		return;
	}

	// create a local entity event to play the sound

	// SURF_NODAMAGE is used for bounce pads where you don't ever
	// want to take damage or play a crunch sound
	if (!(pml.groundTrace.surfaceFlags & SURF_NODAMAGE) && !pm->predict)
	{
		/* VanguardMod v0.7.3 (Tier-2 falldamage): velocity thresholds and
		 * knockback durations. This block never runs during cgame
		 * prediction (!pm->predict), so no configstring sync is needed.
		 * Thresholds are evaluated top-down exactly like the upstream
		 * cascade; an admin who sets them out of order gets the first
		 * matching band. */
		dlt_short = vg_pm_fun_float("vg_fun_falldmg_delta_short", 7.0f);
		dlt_10    = vg_pm_fun_float("vg_fun_falldmg_delta_10", 38.75f);
		dlt_15    = vg_pm_fun_float("vg_fun_falldmg_delta_15", 48.0f);
		dlt_25    = vg_pm_fun_float("vg_fun_falldmg_delta_25", 58.0f);
		dlt_50    = vg_pm_fun_float("vg_fun_falldmg_delta_50", 67.0f);
		dlt_die   = vg_pm_fun_float("vg_fun_falldmg_delta_die", 77.0f);
		kb_10     = (int)vg_pm_fun_float("vg_fun_falldmg_kb_10", 1000.0f);
		kb_15     = (int)vg_pm_fun_float("vg_fun_falldmg_kb_15", 1000.0f);
		kb_25     = (int)vg_pm_fun_float("vg_fun_falldmg_kb_25", 250.0f);
		kb_50     = (int)vg_pm_fun_float("vg_fun_falldmg_kb_50", 1000.0f);

		// when falling damage happens, velocity is cleared, but
		// this needs to happen in pmove, not g_active!  (prediction will be
		// wrong, otherwise.)
		// probably never makes sense to reset speed if the player didn't take damage?
		if (delta > dlt_10)
		{
			VectorClear(pm->ps->velocity);
		}

		if (pm->debugLevel)
		{
			Com_Printf("delta: %5.2f\n", (double)delta);
		}

		if (delta > dlt_die)
		{
			PM_AddEventExt(EV_FALL_NDIE, PM_FootstepForSurface());
		}
		else if (delta > dlt_50)
		{
			// this is a pain grunt, so don't play it if dead
			if (pm->ps->stats[STAT_HEALTH] > 0)
			{
				pm->ps->pm_time   = kb_50;
				pm->ps->pm_flags |= PMF_TIME_KNOCKBACK;
				PM_AddEventExt(EV_FALL_DMG_50, PM_FootstepForSurface());

				BG_UpdateConditionValue(pm->ps->clientNum, ANIM_COND_IMPACT_POINT, IMPACTPOINT_LEGS, qtrue);
				BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_PAIN, qfalse);
			}
		}
		else if (delta > dlt_25)
		{
			// this is a pain grunt, so don't play it if dead
			if (pm->ps->stats[STAT_HEALTH] > 0)
			{
				pm->ps->pm_time   = kb_25;
				pm->ps->pm_flags |= PMF_TIME_KNOCKBACK;
				PM_AddEventExt(EV_FALL_DMG_25, PM_FootstepForSurface());

				BG_UpdateConditionValue(pm->ps->clientNum, ANIM_COND_IMPACT_POINT, IMPACTPOINT_LEGS, qtrue);
				BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_PAIN, qfalse);
			}
		}
		else if (delta > dlt_15)
		{
			// this is a pain grunt, so don't play it if dead
			if (pm->ps->stats[STAT_HEALTH] > 0)
			{
				pm->ps->pm_time   = kb_15;
				pm->ps->pm_flags |= PMF_TIME_KNOCKBACK;
				PM_AddEventExt(EV_FALL_DMG_15, PM_FootstepForSurface());

				BG_UpdateConditionValue(pm->ps->clientNum, ANIM_COND_IMPACT_POINT, IMPACTPOINT_LEGS, qtrue);
				BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_PAIN, qfalse);
			}
		}
		else if (delta > dlt_10)
		{
			// this is a pain grunt, so don't play it if dead
			if (pm->ps->stats[STAT_HEALTH] > 0)
			{
				pm->ps->pm_time   = kb_10;
				pm->ps->pm_flags |= PMF_TIME_KNOCKBACK;
				PM_AddEventExt(EV_FALL_DMG_10, PM_FootstepForSurface());

				BG_UpdateConditionValue(pm->ps->clientNum, ANIM_COND_IMPACT_POINT, IMPACTPOINT_LEGS, qtrue);
				BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_PAIN, qfalse);
			}
		}
		else if (delta > dlt_short)
		{
			PM_AddEventExt(EV_FALL_SHORT, PM_FootstepForSurface());
		}
		else
		{
			PM_AddEventExt(EV_FOOTSTEP, PM_FootstepForSurface());
		}
	}

	// start footstep cycle over
	pm->ps->bobCycle = pm->pmext->bobCycle = 0;
}

/**
 * @brief PM_CorrectAllSolid
 * @param[in] trace
 * @return
 */
static int PM_CorrectAllSolid(trace_t *trace)
{
	int    i, j, k;
	vec3_t point;

	if (pm->debugLevel)
	{
		Com_Printf("%i:allsolid\n", c_pmove);
	}

	// jitter around
	for (i = -1; i <= 1; i++)
	{
		for (j = -1; j <= 1; j++)
		{
			for (k = -1; k <= 1; k++)
			{
				if (!i && !j && !k)   // same as checking input origin again..
				{
					continue;
				}

				VectorCopy(pm->ps->origin, point);
				point[0] += (float) i;
				point[1] += (float) j;
				point[2] += (float) k;
				PM_TraceAll(trace, point, point);
				if (!trace->allsolid)
				{
					point[0] = pm->ps->origin[0];
					point[1] = pm->ps->origin[1];
					point[2] = pm->ps->origin[2] - 0.25f;

					PM_TraceAll(trace, pm->ps->origin, point);
					pml.groundTrace = *trace;
					return qtrue;
				}
			}
		}
	}

	pm->ps->groundEntityNum = ENTITYNUM_NONE;
	pml.groundPlane         = qfalse;
	pml.walking             = qfalse;

	return qfalse;
}

/**
 * @brief The ground trace didn't hit a surface, so we are in freefall
 */
static void PM_GroundTraceMissed(void)
{
	if (pm->ps->groundEntityNum != ENTITYNUM_NONE)
	{
		trace_t trace;
		vec3_t  point;

		// we just transitioned into freefall
		if (pm->debugLevel)
		{
			Com_Printf("%i:lift\n", c_pmove);
		}

		// if they aren't in a jumping animation and the ground is a ways away, force into it
		// if we didn't do the trace, the player would be backflipping down staircases
		VectorCopy(pm->ps->origin, point);
		point[2] -= 64;

		PM_TraceAll(&trace, pm->ps->origin, point);
		if (trace.fraction == 1.0f)
		{
			PM_PlayJumpAnim();
		}
	}

	// If we've never yet touched the ground, it's because we're spawning, so don't
	// set to "in air"
	if (pm->ps->groundEntityNum != -1)
	{
		// Signify that we're in mid-air
		pm->ps->groundEntityNum = ENTITYNUM_NONE;

	} // if (pm->ps->groundEntityNum != -1)...
	pml.groundPlane = qfalse;
	pml.walking     = qfalse;
}

/**
 * @brief PM_GroundTrace
 */
static void PM_GroundTrace(void)
{
	vec3_t       point;
	trace_t      trace;
	const vec3_t upwards = { 0.0f, 0.0f, 1.0f };
	float        upwardsdirection;

	point[0] = pm->ps->origin[0];
	point[1] = pm->ps->origin[1];

	if ((pm->ps->eFlags & EF_MG42_ACTIVE) || (pm->ps->eFlags & EF_AAGUN_ACTIVE))
	{
		point[2] = pm->ps->origin[2] - 1.f;
	}
	else
	{
		point[2] = pm->ps->origin[2] - 0.25f;
	}

	PM_TraceAllParts(&trace, &pm->pmext->proneLegsOffset, pm->ps->origin, point);
	pml.groundTrace = trace;

	// do something corrective if the trace starts in a solid...
	if (trace.allsolid && !(pm->ps->eFlags & EF_MOUNTEDTANK))
	{
		if (!PM_CorrectAllSolid(&trace))
		{
			return;
		}
	}

	// if the trace didn't hit anything, we are in free fall
	if (trace.fraction == 1.0f)
	{
		PM_GroundTraceMissed();
		pml.groundPlane = qfalse;
		pml.walking     = qfalse;

		if ((GetWeaponTableData(pm->ps->weapon)->type & WEAPON_TYPE_SCOPED)
		    && !pm->waterlevel && !(pm->ps->pm_flags & PMF_LADDER) && !pm->pmext->airTime)
		{
			pm->pmext->airTime = pm->cmd.serverTime;
		}

		return;
	}

	// check if getting thrown off the ground
	if (pm->ps->velocity[2] > 0 && DotProduct(pm->ps->velocity, trace.plane.normal) > 10 && !(pm->ps->eFlags & EF_PRONE))
	{
		if (pm->debugLevel)
		{
			Com_Printf("%i:kickoff\n", c_pmove);
		}

		// play jump animation only:
		//   1. when not underwater
		//   2. when being kicked _somewhat_ towards the sky or anywhere
		//      downwards
		//   3. when not on a ladder
		VectorNormalize2(pm->ps->velocity, point);  // reuse point var
		upwardsdirection = DotProduct(point, upwards);
		// NOTE: the positive cutoff value for 'upwardsdirection' below has been
		// determined by running across the terrain of official maps and finding
		// a constant that triggers only for visually distinct (steep) slopes,
		// such that the jump anim playback becomes reproducible/consistent
		if (pm->waterlevel < 3 && (upwardsdirection >= 0.335f || upwardsdirection <= 0.0f) && !(pm->ps->pm_flags & PMF_LADDER))
		{
			PM_PlayJumpAnim();
		}

		if (pm->cmd.forwardmove >= 0)
		{
			pm->ps->pm_flags &= ~PMF_BACKWARDS_JUMP;
		}
		else
		{
			pm->ps->pm_flags |= PMF_BACKWARDS_JUMP;
		}

		pm->ps->groundEntityNum = ENTITYNUM_NONE;
		pml.groundPlane         = qfalse;
		pml.walking             = qfalse;
		return;
	}

	// slopes that are too steep will not be considered onground
	if (trace.plane.normal[2] < MIN_WALK_NORMAL)
	{
		if (pm->debugLevel)
		{
			Com_Printf("%i:steep\n", c_pmove);
		}
		// FIXME: if they can't slide down the slope, let them walk (sharp crevices)
		pm->ps->groundEntityNum = ENTITYNUM_NONE;
		pml.groundPlane         = qtrue;
		pml.walking             = qfalse;
		return;
	}

	pml.groundPlane = qtrue;
	pml.walking     = qtrue;

	// hitting solid ground will end a waterjump
	if (pm->ps->pm_flags & PMF_TIME_WATERJUMP)
	{
		pm->ps->pm_flags &= ~(PMF_TIME_WATERJUMP | PMF_TIME_LAND);
		pm->ps->pm_time   = 0;
	}

	if (pm->ps->groundEntityNum == ENTITYNUM_NONE)
	{
		// just hit the ground
		if (pm->debugLevel)
		{
			Com_Printf("%i:land\n", c_pmove);
		}

		PM_CrashLand();

		/* VanguardMod v0.7.2 (Phase 12): reset double-jump flag at the
		 * landing instant so the next airtime gets a fresh second jump.
		 * This branch fires exactly once per landing (groundEntityNum
		 * transition NONE → real entity), which matches the semantic
		 * "I've touched ground, my second-jump credit is restored". */
		pm->ps->pm_flags &= ~PMF_VG_DOUBLEJUMPED;

		// don't do landing time if we were just going down a slope
		if (pml.previous_velocity[2] < -200)
		{
			// don't allow another jump for a little while
			pm->ps->pm_flags |= PMF_TIME_LAND;
			if (pm->ps->pm_time < 250)
			{
				pm->ps->pm_time = 250;
			}
		}
	}

	pm->ps->groundEntityNum = trace.entityNum;
	pm->pmext->airTime      = 0;
	// don't reset the z velocity for slopes
	//pm->ps->velocity[2] = 0;

	PM_AddTouchEnt(trace.entityNum);
}

/**
 * @brief PM_SetWaterLevel
 *
 * @todo FIXME: avoid this twice?  certainly if not moving
 */
static void PM_SetWaterLevel(void)
{
	vec3_t point;
	int    cont;

	// get waterlevel, accounting for ducking
	pm->waterlevel = 0;
	pm->watertype  = 0;

	point[0] = pm->ps->origin[0];
	point[1] = pm->ps->origin[1];
	point[2] = pm->ps->origin[2] + pm->ps->mins[2] + 1;
	cont     = pm->pointcontents(point, pm->ps->clientNum);

	if (cont & MASK_WATER)
	{
		int sample2 = pm->ps->viewheight - pm->ps->mins[2];
		int sample1 = sample2 / 2;

		pm->watertype  = cont;
		pm->waterlevel = 1;
		point[2]       = pm->ps->origin[2] + pm->ps->mins[2] + sample1;
		cont           = pm->pointcontents(point, pm->ps->clientNum);
		if (cont & MASK_WATER)
		{
			pm->waterlevel = 2;
			point[2]       = pm->ps->origin[2] + pm->ps->mins[2] + sample2;
			cont           = pm->pointcontents(point, pm->ps->clientNum);
			if (cont & MASK_WATER)
			{
				pm->waterlevel = 3;
			}
		}
	}

	// UNDERWATER
	BG_UpdateConditionValue(pm->ps->clientNum, ANIM_COND_UNDERWATER, (pm->waterlevel > 2), qtrue);
}

/**
 * @brief Sets mins, maxs, and pm->ps->viewheight
 */
static void PM_CheckDuck(void)
{
	// modified this for configurable bounding boxes
	pm->mins[0] = pm->ps->mins[0];
	pm->mins[1] = pm->ps->mins[1];

	pm->maxs[0] = pm->ps->maxs[0];
	pm->maxs[1] = pm->ps->maxs[1];

	pm->mins[2] = pm->ps->mins[2];

	if (pm->ps->pm_type == PM_DEAD)
	{
		pm->maxs[2]        = pm->ps->maxs[2];   // NOTE: must set death bounding box in game code
		pm->ps->viewheight = pm->ps->deadViewHeight;
		return;
	}

	/* VanguardMod fun mode: playing dead (EF_VG_PLAYDEAD, never set in
	 * cup mode) uses the stock corpse box and corpse view height. A real
	 * corpse gets its box from player_die (ps.maxs[2] =
	 * DEAD_BODYHEIGHT_BBOX); play dead must keep ps.maxs as the standing
	 * box for getting up, so the corpse height is applied here, in
	 * shared code, where server and client prediction see the same. */
	if (pm->ps->eFlags & EF_VG_PLAYDEAD)
	{
		pm->maxs[2]        = DEAD_BODYHEIGHT_BBOX;
		pm->ps->viewheight = pm->ps->deadViewHeight;
		return;
	}

	// duck
	if ((pm->cmd.upmove < 0 && !(pm->ps->eFlags & EF_MOUNTEDTANK) && !(pm->ps->pm_flags & PMF_LADDER))
	    || CHECKBITWISE(GetWeaponTableData(pm->ps->weapon)->type, WEAPON_TYPE_MORTAR | WEAPON_TYPE_SET))
	{
		pm->ps->pm_flags |= PMF_DUCKED;
	}
	else // stand up if possible
	{
		if (pm->ps->pm_flags & PMF_DUCKED)
		{
			trace_t trace;

			// try to stand up
			pm->maxs[2] = pm->ps->maxs[2];
			PM_TraceAll(&trace, pm->ps->origin, pm->ps->origin);
			if (trace.fraction == 1.0f)
			{
				pm->ps->pm_flags &= ~PMF_DUCKED;
			}
		}
	}

	if (pm->ps->pm_flags & PMF_DUCKED)
	{
		pm->maxs[2]        = pm->ps->crouchMaxZ;
		pm->ps->viewheight = pm->ps->crouchViewHeight;

		// reduce extend time for already crouched player
		// since animation transition from standing to crouching is already happening or happend
		if (pm->pmext->extendProneTime > 0)
		{
			pm->pmext->extendProneTime -= pml.msec;
		}
	}
	else
	{
		pm->maxs[2]                = pm->ps->maxs[2];
		pm->ps->viewheight         = pm->ps->standViewHeight;
		pm->pmext->extendProneTime = EXTENDEDPRONE_TIME;
	}
}

//===================================================================

/**
 * @brief PM_Footsteps
 */
static void PM_Footsteps(void)
{
	float    bobmove;
	float    old;
	qboolean footstep;
	int      animResult = -1;   // FIXME: never used

	/* VanguardMod fun mode: while playing dead the death animation the
	 * server started must stay; the movement animations below would
	 * replace it with idle/crouch at once. No footsteps either (the
	 * player does not move). Never set in cup mode. */
	if (pm->ps->eFlags & EF_VG_PLAYDEAD)
	{
		return;
	}

	if (pm->ps->eFlags & EF_DEAD)
	{
		//if ( pm->ps->groundEntityNum == ENTITYNUM_NONE )
		if (pm->ps->pm_flags & PMF_FLAILING)
		{
			animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_FLAILING, qtrue);

			if (!pm->ps->pm_time)
			{
				pm->ps->pm_flags &= ~PMF_FLAILING;  // the eagle has landed
			}
		}
		else if (!pm->ps->pm_time && !(pm->ps->pm_flags & PMF_LIMBO))         // before going to limbo, play a wounded/fallen animation
		{
			if (pm->ps->groundEntityNum == ENTITYNUM_NONE)
			{
				// takeoff!
				pm->ps->pm_flags |= PMF_FLAILING;
				animResult        = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_FLAILING, qtrue);
			}
			else
			{
				animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_FALLEN, qtrue);
			}
		}

		return;
	}

	// calculate speed and cycle to be used for
	// all cyclic walking effects
	pm->xyspeed = sqrt(pm->ps->velocity[0] * pm->ps->velocity[0] +  pm->ps->velocity[1] * pm->ps->velocity[1]);

	// stationary heavy weapon (e.g. misc_mg42, misc_aagun), always idle
	if (pm->ps->persistant[PERS_HWEAPON_USE])
	{
		animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_IDLE, qtrue);

		return;
	}

	// swimming
	if (pm->waterlevel > 2 || (pm->waterlevel > 1 && pm->ps->groundEntityNum == ENTITYNUM_NONE))
	{
		if (pm->ps->pm_flags & PMF_BACKWARDS_RUN)
		{
			animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_SWIMBK, qtrue);
		}
		else
		{
			animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_SWIM, qtrue);
		}

		return;
	}

	// in the air
	if (pm->ps->groundEntityNum == ENTITYNUM_NONE)
	{
		trace_t trace;
		vec3_t  end;
		if (pm->ps->pm_flags & PMF_LADDER) // on ladder
		{
			{ // check for peeking off the top from a ladder
				vec3_t forward, right;
				vec3_t viewPoint;

				AngleVectors(pm->ps->viewangles, forward, right, NULL);
				VectorCopy(pm->ps->origin, viewPoint);
				viewPoint[2] += pm->ps->viewheight + 45;

				VectorMA(viewPoint, 20, forward, end);

				PM_TraceAll(&trace, viewPoint, end);
				BG_UpdateConditionValue(pm->ps->clientNum, ANIM_COND_LADDER_PEEK, (!(trace.surfaceFlags & SURF_LADDER)), qtrue);
				if (!(trace.surfaceFlags & SURF_LADDER))
				{
					BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_IDLE, qtrue);
				}
			}


			if (pm->ps->velocity[2] >= 0)
			{
				animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_CLIMBUP, qtrue);
			}
			else
			{
				animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_CLIMBDOWN, qtrue);
			}
		}
		else // check for being midair
		{
			vec3_t up;

			AngleVectors(pm->ps->viewangles, NULL, NULL, up);

			VectorMA(pm->ps->origin, -25, up, end);

			PM_TraceAll(&trace, pm->ps->origin, end);
			if (trace.fraction == 1.0) // we're midair
			{
				// check for jumping forward first
				if (!(pm->cmd.buttons & BUTTON_WALKING) /* running */ && pm->cmd.forwardmove > 0)
				{
					BG_UpdateConditionValue(pm->ps->clientNum, ANIM_COND_MOVETYPE, ANIM_MT_JUMPFORWARD, qtrue);
				}

				BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_MIDAIR, qtrue);
			}
		}

		return;
	}

	// if not trying to move
	if (!pm->cmd.forwardmove && !pm->cmd.rightmove)
	{
		if (pm->xyspeed < 5)
		{
			pm->ps->bobCycle = pm->pmext->bobCycle = 0;   // start at beginning of cycle again
		}
		if (pm->xyspeed > 120)
		{
			return; // continue what they were doing last frame, until we stop
		}

		if ((pm->ps->eFlags & EF_PRONE) && pm->cmd.serverTime - pm->pmext->proneTime > pm->pmext->extendProneTime)
		{
			if (pm->ps->eFlags & EF_TALK && !(GetWeaponTableData(pm->ps->weapon)->type & (WEAPON_TYPE_SET | WEAPON_TYPE_SCOPED)))
			{
				animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_RADIOPRONE, qtrue);
			}
			else
			{
				animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_IDLEPRONE, qtrue);
			}
		}
		else if (pm->ps->pm_flags & PMF_DUCKED)
		{
			if (pm->ps->eFlags & EF_TALK && !(GetWeaponTableData(pm->ps->weapon)->type & (WEAPON_TYPE_SET | WEAPON_TYPE_SCOPED)))
			{
				animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_RADIOCR, qtrue);
			}
			else
			{
				animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_IDLECR, qtrue);
			}
		}

		if (animResult < 0)
		{
			if (pm->ps->eFlags & EF_TALK && !(GetWeaponTableData(pm->ps->weapon)->type & (WEAPON_TYPE_SET | WEAPON_TYPE_SCOPED)))
			{
				animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_RADIO, qtrue);
			}
			else
			{
				animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_IDLE, qtrue);
			}
		}

		return;
	}

	footstep = qfalse;

	if ((pm->ps->eFlags & EF_PRONE) && pm->cmd.serverTime - pm->pmext->proneTime > pm->pmext->extendProneTime)
	{
		bobmove = 0.2f;  // prone characters bob slower
		if (pm->ps->pm_flags & PMF_BACKWARDS_RUN)
		{
			animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_PRONEBK, qtrue);
		}
		else
		{
			animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_PRONE, qtrue);
		}
		// prone characters never play footsteps
	}
	else if (pm->ps->pm_flags & PMF_DUCKED)
	{
		bobmove = 0.5;  // ducked characters bob much faster
		if (pm->ps->pm_flags & PMF_BACKWARDS_RUN)
		{
			animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_WALKCRBK, qtrue);
		}
		else
		{
			animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_WALKCR, qtrue);
		}
		// ducked characters never play footsteps
	}
	else if (pm->ps->pm_flags & PMF_BACKWARDS_RUN)
	{
		if (!(pm->cmd.buttons & BUTTON_WALKING))
		{
			bobmove  = 0.4f; // faster speeds bob faster
			footstep = qtrue;
			// check for strafing
			if (pm->cmd.rightmove && !pm->cmd.forwardmove)
			{
				if (pm->cmd.rightmove > 0)
				{
					animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_STRAFERIGHT, qtrue);
				}
				else
				{
					animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_STRAFELEFT, qtrue);
				}
			}
			if (animResult < 0)       // if we havent found an anim yet, play the run
			{
				animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_RUNBK, qtrue);
			}
		}
		else
		{
			bobmove = 0.3f;
			// check for strafing
			if (pm->cmd.rightmove && !pm->cmd.forwardmove)
			{
				if (pm->cmd.rightmove > 0)
				{
					animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_STRAFERIGHT, qtrue);
				}
				else
				{
					animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_STRAFELEFT, qtrue);
				}
			}
			if (animResult < 0)       // if we havent found an anim yet, play the run
			{
				animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_WALKBK, qtrue);
			}
		}
	}
	else
	{
		if (!(pm->cmd.buttons & BUTTON_WALKING))
		{
			bobmove  = 0.4f; // faster speeds bob faster
			footstep = qtrue;
			// check for strafing
			if (pm->cmd.rightmove && !pm->cmd.forwardmove)
			{
				if (pm->cmd.rightmove > 0)
				{
					animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_STRAFERIGHT, qtrue);
				}
				else
				{
					animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_STRAFELEFT, qtrue);
				}
			}
			if (animResult < 0)       // if we havent found an anim yet, play the run
			{
				animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_RUN, qtrue);
			}
		}
		else
		{
			bobmove = 0.3f;  // walking bobs slow
			if (pm->cmd.rightmove && !pm->cmd.forwardmove)
			{
				if (pm->cmd.rightmove > 0)
				{
					animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_STRAFERIGHT, qtrue);
				}
				else
				{
					animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_STRAFELEFT, qtrue);
				}
			}
			if (animResult < 0)       // if we havent found an anim yet, play the run
			{
				animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_WALK, qtrue);
			}
		}
	}

	// if no anim found yet, then just use the idle as default
	if (animResult < 0)
	{
		animResult = BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_IDLE, qtrue);
	}

	// check for footstep / splash sounds
	old                 = (float)pm->ps->bobCycle + fmodf(pm->pmext->bobCycle, 1);
	pm->pmext->bobCycle = old + bobmove * pml.msec;
	pm->ps->bobCycle    = pm->pmext->bobCycle;

	if (pm->ps->bobCycle > 255)
	{
		pm->ps->bobCycle = pm->pmext->bobCycle = pm->ps->bobCycle & 255;
	}

	if ((((int)old + 64) ^ (pm->ps->bobCycle + 64)) & 128)
	{
		switch (pm->waterlevel)
		{
		case 0:
			// on ground will only play sounds if running
			if (footstep && !pm->noFootsteps)
			{
				PM_AddEventExt(EV_FOOTSTEP, PM_FootstepForSurface());
			}
			break;
		case 1:
			// splashing
			PM_AddEvent(EV_FOOTSPLASH);
			break;
		case 2:
			// wading / swimming at surface
			PM_AddEvent(EV_SWIM);
			break;
		case 3:
			// no sound when completely underwater
			break;
		default:
			break;
		}
	}
}

/**
 * @brief Generate sound events for entering and leaving water
 */
static void PM_WaterEvents(void)
{
	// if just entered a water volume, play a sound
	if (!pml.previous_waterlevel && pm->waterlevel)
	{
		PM_AddEvent(EV_WATER_TOUCH);
	}

	// if just completely exited a water volume, play a sound
	if (pml.previous_waterlevel && !pm->waterlevel)
	{
		PM_AddEvent(EV_WATER_LEAVE);
	}

	// check for head just going under water
	if (pml.previous_waterlevel != 3 && pm->waterlevel == 3)
	{
		PM_AddEvent(EV_WATER_UNDER);
	}

	// check for head just coming out of water
	if (pml.previous_waterlevel == 3 && pm->waterlevel != 3)
	{
		if (pm->ps->stats[STAT_AIRLEFT] < 6000)
		{
			PM_AddEventExt(EV_WATER_CLEAR, 1);
		}
		else
		{
			PM_AddEventExt(EV_WATER_CLEAR, 0);
		}

		pm->ps->stats[STAT_AIRLEFT] = HOLDBREATHTIME;
	}

	if (pml.previous_waterlevel == 3 && pm->waterlevel == 3)
	{
		pm->ps->stats[STAT_AIRLEFT] -= pml.msec;

		if (pm->ps->stats[STAT_AIRLEFT] < 0)
		{
			pm->ps->stats[STAT_AIRLEFT] = 0;
		}
	}
}

/**
 * @brief PM_BeginWeaponReload
 * @param weapon
 */
static void PM_BeginWeaponReload(weapon_t weapon)
{
	int reloadTime;

	// only allow reload if the weapon isn't already occupied (firing is okay)
	if (pm->ps->weaponstate != WEAPON_READY && pm->ps->weaponstate != WEAPON_FIRING)
	{
		return;
	}

	if (!IS_VALID_WEAPON(weapon))
	{
		return;
	}

	// weapon which don't use ammo don't have reload anim
	// TODO: this check seem useless ! weapon which don't use ammo don't enter in this function
	if (!GetWeaponTableData(weapon)->useAmmo)
	{
		return;
	}

	// fixing reloading with a full clip
	if (pm->ps->ammoclip[GetWeaponTableData(weapon)->clipIndex] >= GetWeaponTableData(weapon)->maxClip)
	{
		// akimbo should also check other weapon status
		if (GetWeaponTableData(weapon)->attributes & WEAPON_ATTRIBUT_AKIMBO)
		{
			if (pm->ps->ammoclip[GetWeaponTableData(GetWeaponTableData(weapon)->akimboSideArm)->clipIndex] >= GetWeaponTableData(GetWeaponTableData(GetWeaponTableData(weapon)->akimboSideArm)->clipIndex)->maxClip)
			{
				return;
			}
		}
		else
		{
			return;
		}
	}

	// no reload when leaning (this includes manual and auto reloads but no throwable as nade and canister)
	if (pm->ps->leanf != 0.f && !(GetWeaponTableData(weapon)->firingMode & WEAPON_FIRING_MODE_THROWABLE))
	{
		return;
	}

	// easier check now that the animation system handles the specifics
	if (!(GetWeaponTableData(weapon)->firingMode & WEAPON_FIRING_MODE_THROWABLE))
	{
		// override current animation (so reloading after firing will work)
		if (pm->ps->eFlags & EF_PRONE)
		{
			BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_RELOADPRONE, qfalse);
		}
		else
		{
			BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_RELOAD, qfalse);
		}
	}

	if (!(GetWeaponTableData(weapon)->type & WEAPON_TYPE_MORTAR))
	{
		PM_ContinueWeaponAnim(PM_ReloadAnimForWeapon(pm->ps->weapon));
	}

	// okay to reload while overheating without tacking the reload time onto the end of the
	// current weaponTime (the reload time is partially absorbed into the overheat time)
	reloadTime = GetWeaponTableData(weapon)->reloadTime;
	if (BG_IsSkillAvailable(pm->skill, SK_LIGHT_WEAPONS, SK_LIGHT_WEAPONS_FASTER_RELOAD) && (GetWeaponTableData(weapon)->attributes & WEAPON_ATTRIBUT_FAST_RELOAD))
	{
		reloadTime *= .65f;
	}

	/* VanguardMod v0.7.4: vg_fun fast-reload. Scales the time until the
	 * weapon is ready again (after the light-weapons skill bonus above);
	 * the reload animation itself is not sped up. Cup default 1.0, and
	 * vg_pm_fun_float returns 1.0 whenever vg_fun=0. Mirrored into
	 * CS_VG_FUN because cgame predicts weaponTime. Values outside
	 * [0.1, 1.0] are clamped: the feature can only make reloads faster. */
	{
		float vg_reload_mult = vg_pm_fun_float("vg_fun_fastreload_multiplier", 1.0f);

		if (vg_reload_mult < 1.0f)
		{
			if (vg_reload_mult < 0.1f)
			{
				vg_reload_mult = 0.1f;
			}
			reloadTime = (int)(reloadTime * vg_reload_mult);
		}
	}

	/* VanguardMod fun mode: weapon-war reload multiplier
	 * (vg_fun_weaponwar_reload), only while a weapon war runs; stacks
	 * with the fast-reload above. Range [0.1, 3.0]: unlike fast-reload
	 * it may also slow reloads down (e.g. to balance a panzer war).
	 * Mirrored into CS_VG_FUN (with vg_fun_weaponwar) because cgame
	 * predicts weaponTime. */
	if (vg_pm_weaponwar_on())
	{
		float vg_war_reload = vg_pm_fun_float("vg_fun_weaponwar_reload", 1.0f);

		if (vg_war_reload < 0.1f)
		{
			vg_war_reload = 0.1f;
		}
		else if (vg_war_reload > 3.0f)
		{
			vg_war_reload = 3.0f;
		}
		reloadTime = (int)(reloadTime * vg_war_reload);
	}

	if (pm->ps->weaponstate == WEAPON_READY)
	{
		pm->ps->weaponTime += reloadTime;
	}
	else if (pm->ps->weaponTime < reloadTime)
	{
		pm->ps->weaponTime += (reloadTime - pm->ps->weaponTime);
	}

	pm->ps->weaponstate = WEAPON_RELOADING;

	// FIXME: Currently, the rifle nade play an extra reload sound which wasn't used before. Maybe we should get ride of this in pak0.
	// once theses sound remove, we can remove this check below
	if (GetWeaponTableData(weapon)->useClip)
	{
		PM_AddEvent(EV_FILL_CLIP);      // play reload sound
	}
}

/**
 * @brief PM_BeginWeaponChange
 * @param[in] oldweapon
 * @param[in] newweapon
 * @param[in] reload
 */
static void PM_BeginWeaponChange(weapon_t oldWeapon, weapon_t newWeapon, qboolean reload)        // modified to play 1st person alt-mode transition animations.
{
	if (pm->ps->pm_flags & PMF_RESPAWNED)
	{
		return;     // don't allow weapon switch until all buttons are up
	}

	if (!IS_VALID_WEAPON(newWeapon))
	{
		return;
	}

	if (!(COM_BitCheck(pm->ps->weapons, newWeapon)))
	{
		return;
	}

	if (pm->ps->weaponstate == WEAPON_DROPPING || pm->ps->weaponstate == WEAPON_DROPPING_TORELOAD ||
	    pm->ps->weaponstate == WEAPON_RELOADING)
	{
		return;
	}

	// don't allow another weapon switch when we're still swapping alt weap, to prevent animation breaking
	// there we check the value of the animation to prevent any switch during raising and dropping alt weapon
	// until the animation is ended
	if (GetWeaponTableData(oldWeapon)->weapAlts && pm->ps->weaponstate == WEAPON_RAISING &&
	    ((pm->ps->weapAnim & ~ANIM_TOGGLEBIT) == WEAP_ALTSWITCHFROM || (pm->ps->weapAnim & ~ANIM_TOGGLEBIT) == WEAP_ALTSWITCHTO))
	{
		return;
	}

	// don't allow change during spinup
	if (pm->ps->weaponDelay)
	{
		return;
	}

	// don't allow switch if you're holding a hot potato or dynamite
	if (pm->ps->grenadeTimeLeft > 0)
	{
		return;
	}

	pm->ps->nextWeapon = newWeapon;

	// it's an alt mode, play different anim
	if (newWeapon == GetWeaponTableData(oldWeapon)->weapAlts)
	{
		// don't send change weapon event after firing with riflenade
		if (!(GetWeaponTableData(oldWeapon)->type & WEAPON_TYPE_RIFLENADE) || pm->ps->ammoclip[GetWeaponTableData(oldWeapon)->ammoIndex])
		{
			PM_AddEvent(EV_CHANGE_WEAPON_2);

			// special case for silenced pistol
			if (((GetWeaponTableData(oldWeapon)->type & WEAPON_TYPE_PISTOL) && (GetWeaponTableData(oldWeapon)->attributes & WEAPON_ATTRIBUT_SILENCED)))
			{
				PM_StartWeaponAnim(WEAP_ALTSWITCHTO);

				if (pm->ps->eFlags & EF_PRONE)
				{
					BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_UNDO_ALT_WEAPON_MODE_PRONE, qfalse);
				}
				else
				{
					BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_UNDO_ALT_WEAPON_MODE, qfalse);
				}

				pm->ps->weaponTime += GetWeaponTableData(newWeapon)->altSwitchTimeTo;
			}

			if (GetWeaponTableData(newWeapon)->type & WEAPON_TYPE_SET)
			{
				vec3_t axis[3];

				VectorCopy(pml.forward, axis[0]);
				VectorCopy(pml.right, axis[2]);
				CrossProduct(axis[0], axis[2], axis[1]);
				AxisToAngles(axis, pm->pmext->mountedWeaponAngles);
			}
		}
	}
	else
	{
		PM_AddEvent(EV_CHANGE_WEAPON);

		PM_StartWeaponAnim(WEAP_DROP);

		// play an animation
		BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_DROPWEAPON, qfalse);

		pm->ps->weaponTime += GetWeaponTableData(oldWeapon)->switchTimeBegin;            // dropping/raising usually takes 1/4 sec.
	}

	pm->ps->weaponstate = reload ? WEAPON_DROPPING_TORELOAD : WEAPON_DROPPING;
}

/**
 * @brief PM_FinishWeaponChange
 */
static void PM_FinishWeaponChange(void)
{
	weapon_t oldWeapon = (weapon_t)pm->ps->weapon, newWeapon = (weapon_t)pm->ps->nextWeapon;

	// Cannot switch to an invalid weapon
	if (!IS_VALID_WEAPON(newWeapon))
	{
		newWeapon = WP_NONE;
	}

	// Cannot switch to a weapon you don't have
	if (!(COM_BitCheck(pm->ps->weapons, newWeapon)))
	{
		newWeapon = WP_NONE;
	}

	pm->ps->weapon = newWeapon;

	if (pm->ps->weaponstate == WEAPON_DROPPING_TORELOAD)
	{
		pm->ps->weaponstate = WEAPON_RAISING_TORELOAD;
	}
	else
	{
		pm->ps->weaponstate = WEAPON_RAISING;
	}

	// don't really care about anim since these weapons don't show in view.
	// However, need to set the animspreadscale so they are initally at worst accuracy
	if (GetWeaponTableData(newWeapon)->type & WEAPON_TYPE_SCOPED)
	{
		pm->ps->aimSpreadScale      = AIMSPREAD_MAXSPREAD;       // initially at lowest accuracy
		pm->ps->aimSpreadScaleFloat = AIMSPREAD_MAXSPREAD;       // initially at lowest accuracy
	}
	else if (GetWeaponTableData(newWeapon)->type & WEAPON_TYPE_PISTOL)
	{
		if (GetWeaponTableData(newWeapon)->attributes & WEAPON_ATTRIBUT_SILENCED)
		{
			pm->pmext->silencedSideArm |= 1;
		}
		else
		{
			pm->pmext->silencedSideArm &= ~1;
		}
	}
	else if (GetWeaponTableData(newWeapon)->type & WEAPON_TYPE_RIFLE)
	{
		pm->pmext->silencedSideArm &= ~2;
	}
	else if (GetWeaponTableData(newWeapon)->type & WEAPON_TYPE_RIFLENADE)
	{
		pm->pmext->silencedSideArm |= 2;
	}

	// doesn't happen too often (player switched weapons away then back very quickly)
	if (oldWeapon == newWeapon)
	{
		return;
	}

	// play an animation
	if (GetWeaponTableData(oldWeapon)->weapAlts == newWeapon)
	{
		if (((GetWeaponTableData(newWeapon)->type & WEAPON_TYPE_RIFLE) && !pm->ps->ammoclip[GetWeaponTableData(oldWeapon)->ammoIndex])
		    || ((GetWeaponTableData(oldWeapon)->type & WEAPON_TYPE_PISTOL) && (GetWeaponTableData(oldWeapon)->attributes & WEAPON_ATTRIBUT_SILENCED)))
		{
			return;
		}

		BG_UpdateConditionValue(pm->ps->clientNum, ANIM_COND_WEAPON, newWeapon, qtrue);

		if (GetWeaponTableData(oldWeapon)->type & (WEAPON_TYPE_SET | WEAPON_TYPE_SCOPED | WEAPON_TYPE_RIFLENADE))
		{
			PM_StartWeaponAnim(WEAP_ALTSWITCHTO);

			if (pm->ps->eFlags & EF_PRONE)
			{
				BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_UNDO_ALT_WEAPON_MODE_PRONE, qfalse);
			}
			else
			{
				BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_UNDO_ALT_WEAPON_MODE, qfalse);
			}

			pm->ps->weaponTime += GetWeaponTableData(newWeapon)->altSwitchTimeTo;
		}
		else
		{
			PM_StartWeaponAnim(WEAP_ALTSWITCHFROM);

			if (pm->ps->eFlags & EF_PRONE)
			{
				BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_DO_ALT_WEAPON_MODE_PRONE, qfalse);
			}
			else
			{
				BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_DO_ALT_WEAPON_MODE, qfalse);
			}

			pm->ps->weaponTime += GetWeaponTableData(oldWeapon)->altSwitchTimeFrom;
		}
	}
	else
	{
		BG_UpdateConditionValue(pm->ps->clientNum, ANIM_COND_WEAPON, newWeapon, qtrue);

		if (pm->ps->eFlags & EF_PRONE)
		{
			BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_RAISEWEAPONPRONE, qfalse);
		}
		else
		{
			BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_RAISEWEAPON, qfalse);
		}

		PM_StartWeaponAnim(WEAP_RAISE);

		pm->ps->weaponTime += GetWeaponTableData(newWeapon)->switchTimeFinish;                  // dropping/raising usually takes 1/4 sec.
	}
}

/**
 * @brief PM_ReloadClip
 * @param[in] weapon
 */
static void PM_ReloadClip(weapon_t weapon)
{
	int ammoreserve = pm->ps->ammo[GetWeaponTableData(weapon)->ammoIndex];
	int ammoclip    = pm->ps->ammoclip[GetWeaponTableData(weapon)->clipIndex];
	int ammomove    = GetWeaponTableData(weapon)->maxClip - ammoclip;

	if (ammoreserve < ammomove)
	{
		ammomove = ammoreserve;
	}

	if (ammomove)
	{
		pm->ps->ammo[GetWeaponTableData(weapon)->ammoIndex]     -= ammomove;
		pm->ps->ammoclip[GetWeaponTableData(weapon)->clipIndex] += ammomove;
	}

	// reload akimbo stuff
	if (GetWeaponTableData(weapon)->attributes & WEAPON_ATTRIBUT_AKIMBO)
	{
		PM_ReloadClip(GetWeaponTableData(weapon)->akimboSideArm);
	}
}

/**
 * @brief PM_FinishWeaponReload
 */
static void PM_FinishWeaponReload(void)
{
	PM_ReloadClip(pm->ps->weapon);            // move ammo into clip
	pm->ps->weaponstate = WEAPON_READY;     // ready to fire
	PM_StartWeaponAnim(PM_IdleAnimForWeapon(pm->ps->weapon));
}

/**
 * @brief PM_CheckForReload
 * @param[in] weapon
 */
void PM_CheckForReload(weapon_t weapon)
{
	if (pm->noWeapClips)     // no need to reload
	{
		return;
	}

	// some weapons don't use ammo and no need to reload
	if (!GetWeaponTableData(weapon)->useAmmo)
	{
		return;
	}

	if (pm->ps->eFlags & EF_ZOOMING)
	{
		return;
	}

	if (pm->ps->weaponstate != WEAPON_READY && pm->ps->weaponstate != WEAPON_FIRING)
	{
		return;
	}

	if (pm->ps->weaponTime <= 0)
	{
		qboolean doReload = qfalse;

		// user is forcing a reload (manual reload)
		if (pm->cmd.wbuttons & WBUTTON_RELOAD)
		{
			if (pm->ps->ammo[GetWeaponTableData(weapon)->ammoIndex])
			{
				if (pm->ps->ammoclip[GetWeaponTableData(weapon)->clipIndex] < GetWeaponTableData(weapon)->maxClip)
				{
					doReload = qtrue;
				}

				// akimbo should also check other weapon status
				if (GetWeaponTableData(weapon)->attributes & WEAPON_ATTRIBUT_AKIMBO)
				{
					if (pm->ps->ammoclip[GetWeaponTableData(GetWeaponTableData(weapon)->akimboSideArm)->clipIndex] < GetWeaponTableData(GetWeaponTableData(GetWeaponTableData(weapon)->akimboSideArm)->clipIndex)->maxClip)
					{
						doReload = qtrue;
					}
				}
			}
		}
		else if (pm->pmext->bAutoReload || !(GetWeaponTableData(weapon)->firingMode & (WEAPON_FIRING_MODE_AUTOMATIC | WEAPON_FIRING_MODE_SEMI_AUTOMATIC)))   // auto reload
		{
			if (!pm->ps->ammoclip[GetWeaponTableData(weapon)->clipIndex] && pm->ps->ammo[GetWeaponTableData(weapon)->ammoIndex])
			{
				if (GetWeaponTableData(weapon)->attributes & WEAPON_ATTRIBUT_AKIMBO)
				{
					if (!pm->ps->ammoclip[GetWeaponTableData(GetWeaponTableData(weapon)->akimboSideArm)->clipIndex])
					{
						doReload = qtrue;
					}
				}
				else
				{
					doReload = qtrue;
				}
			}
		}

		if (doReload)
		{
			if (GetWeaponTableData(weapon)->type & WEAPON_TYPE_SCOPED)
			{
				PM_BeginWeaponChange(weapon, GetWeaponTableData(weapon)->weapAlts, qtrue);
			}

			PM_BeginWeaponReload(weapon);
		}
	}
}

/**
 * @brief PM_SwitchIfEmpty
 */
static void PM_SwitchIfEmpty(void)
{
	// weapon here are explosives or syringe/adrenaline, if they are not --> return
	if (!(GetWeaponTableData(pm->ps->weapon)->firingMode & (WEAPON_FIRING_MODE_ONE_SHOT | WEAPON_FIRING_MODE_THROWABLE)) || pm->ps->weapon == WP_SATCHEL_DET)
	{
		return;
	}

	// In multiplayer, pfaust fires once then switches to pistol since it's useless for a while
	// after throwing landmine, let switch to pliers
	if (!(GetWeaponTableData(pm->ps->weapon)->firingMode & WEAPON_FIRING_MODE_ONE_SHOT))
	{
		// don't consumme ammo
		if (!GetWeaponTableData(pm->ps->weapon)->useAmmo)
		{
			return;
		}

		// use clip and still got ammo in clip
		if (GetWeaponTableData(pm->ps->weapon)->useClip && pm->ps->ammoclip[GetWeaponTableData(pm->ps->weapon)->clipIndex])
		{
			return;
		}

		// still got ammo in reserve
		if (pm->ps->ammo[GetWeaponTableData(pm->ps->weapon)->ammoIndex])
		{
			return;
		}
	}

	/* VanguardMod fun mode: during a weapon war (vg_fun_weaponwar) the
	 * panzer is the only firearm, so the stock "fire once, then switch to
	 * the pistol" (EV_NOAMMO below makes cgame switch) would just drop
	 * the player to his knife after every rocket. Keep the panzer in hand
	 * while it still has rockets; the charge bar still limits the fire
	 * rate. Both sides see vg_fun_weaponwar (CS_VG_FUN), so prediction
	 * agrees. Never true in cup mode. */
	if ((GetWeaponTableData(pm->ps->weapon)->type & (WEAPON_TYPE_PANZER | WEAPON_TYPE_MORTAR)) && vg_pm_weaponwar_flag(VG_WWF_KEEP_EMPTY)
	    && (pm->ps->ammoclip[GetWeaponTableData(pm->ps->weapon)->clipIndex] || pm->ps->ammo[GetWeaponTableData(pm->ps->weapon)->ammoIndex]))
	{
		return;
	}

	// If this was the last one, remove the weapon and switch away before the player tries to fire next
	// NOTE: giving grenade ammo to a player will re-give him the weapon (if you do it through add_ammo())
	if (GetWeaponTableData(pm->ps->weapon)->type & WEAPON_TYPE_GRENADE)
	{
		COM_BitClear(pm->ps->weapons, pm->ps->weapon);
	}
	else if (pm->ps->weapon == WP_SATCHEL)
	{
		pm->ps->ammoclip[WP_SATCHEL_DET] = 1;
		pm->ps->ammoclip[WP_SATCHEL]     = 0;
		PM_BeginWeaponChange(WP_SATCHEL, WP_SATCHEL_DET, qfalse);
	}

	// force switching to rifle
	if (GetWeaponTableData(pm->ps->weapon)->type & WEAPON_TYPE_RIFLENADE)
	{
		PM_BeginWeaponChange(pm->ps->weapon, GetWeaponTableData(pm->ps->weapon)->weapAlts, qfalse);
	}

	PM_AddEvent(EV_NOAMMO);
}

/**
 * @brief Accounts for clips being used/not used
 * @param[in] wp
 * @param[in] amount
 */
void PM_WeaponUseAmmo(weapon_t wp, int amount)
{
	if (pm->noWeapClips)
	{
		pm->ps->ammo[GetWeaponTableData(wp)->ammoIndex] -= amount;
	}
	else
	{
		int takeweapon = GetWeaponTableData(wp)->clipIndex;

		if (GetWeaponTableData(wp)->attributes & WEAPON_ATTRIBUT_AKIMBO)
		{
			if (!BG_AkimboFireSequence(wp, pm->ps->ammoclip[GetWeaponTableData(wp)->clipIndex], pm->ps->ammoclip[GetWeaponTableData(GetWeaponTableData(wp)->akimboSideArm)->clipIndex]))
			{
				takeweapon = GetWeaponTableData(wp)->akimboSideArm;
			}
		}

		pm->ps->ammoclip[takeweapon] -= amount;
	}
}

/**
 * @brief Accounts for clips being used/not used
 * @param[in] wp
 * @return
 */
int PM_WeaponAmmoAvailable(weapon_t wp)
{
	if (pm->noWeapClips)
	{
		return pm->ps->ammo[GetWeaponTableData(wp)->ammoIndex];
	}

	if (GetWeaponTableData(wp)->attributes & WEAPON_ATTRIBUT_AKIMBO)
	{
		if (!BG_AkimboFireSequence(wp, pm->ps->ammoclip[GetWeaponTableData(wp)->clipIndex], pm->ps->ammoclip[GetWeaponTableData(GetWeaponTableData(wp)->akimboSideArm)->clipIndex]))
		{
			return pm->ps->ammoclip[GetWeaponTableData(wp)->akimboSideArm];
		}
	}

	return pm->ps->ammoclip[GetWeaponTableData(wp)->clipIndex];
}

/**
 * @brief Accounts for clips being used/not used
 * @param[in] wp
 * @return
 */
qboolean PM_WeaponClipEmpty(weapon_t wp)
{
	if (pm->noWeapClips)
	{
		return !pm->ps->ammo[GetWeaponTableData(wp)->ammoIndex];
	}

	return !pm->ps->ammoclip[GetWeaponTableData(wp)->clipIndex];
}

/**
 * @brief PM_CoolWeapons
 */
void PM_CoolWeapons(void)
{
	weapon_t wp;

	pm->pmext->weapHeat[WP_DUMMY_MG42] = (float)pm->ps->ammo[WP_DUMMY_MG42] + fmodf(pm->pmext->weapHeat[WP_DUMMY_MG42], 1);

	for (wp = WP_KNIFE; wp < WP_NUM_WEAPONS; wp++)
	{
		// if the weapon can heat and you have the weapon
		// dummy MG42 can't be equipped but still have a cool down
		if (GetWeaponTableData(wp)->maxHeat && (COM_BitCheck(pm->ps->weapons, wp) || wp == WP_DUMMY_MG42))
		{
			// and it's hot
			if (pm->pmext->weapHeat[wp])
			{
				/* VanguardMod fun mode: vg_fun_classmod_carry bit 4 gives
				 * every class with the Heavy Weapons level the faster MG
				 * cooldown (mirrored in CS_VG_FUN, predicted). */
				if (BG_IsSkillAvailable(pm->skill, SK_HEAVY_WEAPONS, SK_SOLDIER_OVERHEATING_COOLDOWN)
				    && (pm->ps->stats[STAT_PLAYER_CLASS] == PC_SOLDIER
				        || (vg_pm_cvar_int("vg_fun", 0) && (vg_pm_cvar_int("vg_fun_classmod_carry", 0) & 4))))
				{
					pm->pmext->weapHeat[wp] -= ((float)GetWeaponTableData(wp)->coolRate * 2.f * pml.frametime);
				}
				else
				{
					pm->pmext->weapHeat[wp] -= ((float)GetWeaponTableData(wp)->coolRate * pml.frametime);
				}

				if (pm->pmext->weapHeat[wp] < 0)
				{
					pm->pmext->weapHeat[wp] = 0;
				}
			}
		}
	}

	// current weapon can heat, convert current heat value to 0-255 range for client transmission
	if (BG_PlayerMounted(pm->ps->eFlags))
	{
		pm->ps->curWeapHeat = (int)(floor((pm->pmext->weapHeat[WP_DUMMY_MG42] / (double)GetWeaponTableData(WP_DUMMY_MG42)->maxHeat) * 255));
	}
	else if (GetWeaponTableData(pm->ps->weapon)->maxHeat)
	{
		pm->ps->curWeapHeat = (int)(floor((pm->pmext->weapHeat[pm->ps->weapon] / (double)GetWeaponTableData(pm->ps->weapon)->maxHeat) * 255));
	}
	else
	{
		pm->ps->curWeapHeat = 0;
	}

	// sanity check weapon heat
	if (pm->ps->curWeapHeat > 255)
	{
		pm->ps->curWeapHeat = 255;
	}
	else if (pm->ps->curWeapHeat < 0)
	{
		pm->ps->curWeapHeat = 0;
	}
}

#define AIMSPREAD_DECREASE_RATE     200.0f      // when I made the increase/decrease floats (so slower weapon recover could happen for scoped weaps) the average rate increased significantly
#define AIMSPREAD_INCREASE_RATE     800.0f
#define AIMSPREAD_VIEWRATE_MIN      30.0f       // degrees per second
#define AIMSPREAD_VIEWRATE_RANGE    120.0f      // degrees per second

#define FORWARD_BIT  1
#define BACKWARD_BIT 2

#ifdef GAMEDLL
extern vmCvar_t g_developer;
#endif

/**
 * @brief PM_AdjustAimSpreadScale
 */
void PM_AdjustAimSpreadScale(void)
{
	int   i;
	float increase, decrease;       // was losing lots of precision on slower weapons (scoped)
	float cmdTime, wpnScale;

	// all weapons are very inaccurate in zoomed mode
	if (pm->ps->eFlags & EF_ZOOMING)
	{
		pm->ps->aimSpreadScale      = AIMSPREAD_MAXSPREAD;
		pm->ps->aimSpreadScaleFloat = AIMSPREAD_MAXSPREAD;
		return;
	}

#ifdef GAMEDLL
	if (g_developer.integer & 2)
	{
		if (pm->cmd.flags & (1 << FORWARD_BIT))
		{
			Com_Printf("^5%i +1\n", pm->cmd.serverTime);
		}
		else if (pm->cmd.flags & (1 << BACKWARD_BIT))
		{
			Com_Printf("^6%i -2\n", pm->cmd.serverTime);
		}
		else
		{
			Com_Printf("%i  0\n", pm->cmd.serverTime);
		}
	}
#endif

	cmdTime = (pm->cmd.serverTime - pm->oldcmd.serverTime) / 1000.0f;

	wpnScale = GetWeaponTableData(pm->ps->weapon)->spreadScale;

	if (wpnScale != 0.f)
	{
		float viewchange = 0;

		if ((GetWeaponTableData(pm->ps->weapon)->type & WEAPON_TYPE_SCOPED) && BG_IsSkillAvailable(pm->skill, SK_MILITARY_INTELLIGENCE_AND_SCOPED_WEAPONS, SK_COVERTOPS_BREATH_CONTROL))
		{
			wpnScale *= 0.5;
		}

		// crouched players recover faster (mostly useful for snipers)
		if ((pm->ps->eFlags & EF_CROUCHING) || (pm->ps->eFlags & EF_PRONE))
		{
			wpnScale *= 0.5;
		}

		decrease = (cmdTime * AIMSPREAD_DECREASE_RATE) / wpnScale;

		// take player view rotation into account
		for (i = 0; i < 2; i++)
		{
			viewchange += Q_fabs(SHORT2ANGLE(pm->cmd.angles[i]) - SHORT2ANGLE(pm->oldcmd.angles[i]));

			if (viewchange > 180)
			{
				viewchange = 360 - viewchange;
			}
		}

		// take player movement into account (even if only for the scoped weapons)
		// TODO: also check for jump/crouch and adjust accordingly
		if (GetWeaponTableData(pm->ps->weapon)->type & WEAPON_TYPE_SCOPED)
		{
			for (i = 0; i < 2; i++)
			{
				viewchange += Q_fabs(pm->ps->velocity[i]);
			}
		}

		viewchange  = viewchange / cmdTime;  // convert into this movement for a second
		viewchange -= AIMSPREAD_VIEWRATE_MIN / wpnScale;
		if (viewchange <= 0)
		{
			viewchange = 0;
		}
		else if (viewchange > (AIMSPREAD_VIEWRATE_RANGE / wpnScale))
		{
			viewchange = AIMSPREAD_VIEWRATE_RANGE / wpnScale;
		}

		// now give us a scale from 0.0 to 1.0 to apply the spread increase
		viewchange = viewchange / (AIMSPREAD_VIEWRATE_RANGE / wpnScale);

		increase = (int)(cmdTime * viewchange * AIMSPREAD_INCREASE_RATE);
	}
	else
	{
		increase = 0;
		decrease = AIMSPREAD_DECREASE_RATE;
	}

	if (PM_PRONEDELAY & PRONEDELAY_TOGGLE && pm->ps->aimSpreadScaleFloat == AIMSPREAD_MAXSPREAD
	    && pm->cmd.serverTime - pm->pmext->proneTime < MAX_AIMSPREAD_TIME)
	{
		return;
	}

	// update the aimSpreadScale
	pm->ps->aimSpreadScaleFloat += (increase - decrease);
	if (pm->ps->aimSpreadScaleFloat < 0)
	{
		pm->ps->aimSpreadScaleFloat = 0;
	}
	if (pm->ps->aimSpreadScaleFloat > AIMSPREAD_MAXSPREAD)
	{
		pm->ps->aimSpreadScaleFloat = AIMSPREAD_MAXSPREAD;
	}

	pm->ps->aimSpreadScale = (int)pm->ps->aimSpreadScaleFloat;  // update the int for the client
}

#define weaponstateFiring (pm->ps->weaponstate == WEAPON_FIRING /*|| pm->ps->weaponstate == WEAPON_FIRINGALT*/)

/**
 * @brief Special mounted mg42 handling
 * @return
 */
static qboolean PM_MountedFire(void)
{
	// player is not using mounted weapon
	if (!BG_PlayerMounted(pm->ps->eFlags))
	{
		return qfalse;
	}

	if (pm->ps->weaponTime > 0)
	{
		pm->ps->weaponTime -= pml.msec;
		if (pm->ps->weaponTime <= 0)
		{
			if (!(pm->cmd.buttons & BUTTON_ATTACK))
			{
				pm->ps->weaponTime = 0;
				return qtrue;
			}
		}
		else
		{
			return qtrue;
		}
	}

	if (pm->cmd.buttons & BUTTON_ATTACK)
	{
		if (pm->ps->eFlags & EF_AAGUN_ACTIVE)
		{
			PM_AddEvent(EV_FIRE_WEAPON_AAGUN);
			pm->ps->weaponTime += AAGUN_RATE_OF_FIRE;

			BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_FIREWEAPON, qfalse);
			//pm->ps->viewlocked = VIEWLOCK_JITTER;     // this enable screen jitter when firing
		}
		else    // EF_MOUNTEDTANK | EF_MG42_ACTIVE
		{
			pm->ps->weaponTime += GetWeaponTableData(WP_DUMMY_MG42)->nextShotTime;
			BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_FIREWEAPON, qfalse);

			if (pm->ps->eFlags & EF_MG42_ACTIVE)
			{
				PM_AddEvent(EV_FIRE_WEAPON_MG42);
				pm->ps->viewlocked = VIEWLOCK_JITTER;             // this enable screen jitter when firing
			}
			else
			{
				PM_AddEvent(EV_FIRE_WEAPON_MOUNTEDMG42);
				pm->ps->viewlocked = VIEWLOCK_JITTER;             // this enable screen jitter when firing
			}

			pm->pmext->weapHeat[WP_DUMMY_MG42] += GetWeaponTableData(WP_DUMMY_MG42)->nextShotTime;

			// check for overheat
			if (pm->pmext->weapHeat[WP_DUMMY_MG42] >= GetWeaponTableData(WP_DUMMY_MG42)->maxHeat)
			{
				pm->pmext->weapHeat[WP_DUMMY_MG42] = GetWeaponTableData(WP_DUMMY_MG42)->maxHeat;        // cap heat to max
				PM_AddEvent(EV_WEAP_OVERHEAT);
				pm->ps->weaponTime = GetWeaponTableData(WP_DUMMY_MG42)->heatRecoveryTime;         // force "heat recovery minimum" right now
			}
		}

		// add the recoil amount to the aimSpreadScale
		//pm->ps->aimSpreadScaleFloat += 3.0 * GetWeaponTableData(WP_DUMMY_MG42)->aimSpreadScaleAdd;

		//if (pm->ps->aimSpreadScaleFloat > AIMSPREAD_MAXSPREAD)
		//{
		//	pm->ps->aimSpreadScaleFloat = AIMSPREAD_MAXSPREAD;
		//}

		pm->ps->aimSpreadScaleFloat = AIMSPREAD_MAXSPREAD;
		pm->ps->aimSpreadScale      = (int)pm->ps->aimSpreadScaleFloat;
	}

	return qtrue;
}

/**
 * @brief PM_CheckGrenade
 * @return
 */
static qboolean PM_CheckGrenade()
{
	if (pm->ps->grenadeTimeLeft > 0)
	{
		pm->ps->grenadeTimeLeft -= pml.msec;

		if (pm->ps->grenadeTimeLeft <= 100)         // give two frames advance notice so there's time to launch and detonate
		{
			pm->ps->grenadeTimeLeft = 100;
		}
		else if ((pm->cmd.buttons & BUTTON_ATTACK) && !(pm->ps->eFlags & EF_PRONE_MOVING))
		{
			BG_SetConditionBitFlag(pm->ps->clientNum, ANIM_COND_GEN_BITFLAG, ANIM_BITFLAG_HOLDING);
			return qtrue;
		}
	}
	else if (pm->ps->weapon == WP_DYNAMITE)
	{
		// keep dynamite in hand until fire button is released
		if ((pm->cmd.buttons & BUTTON_ATTACK) && !(pm->ps->eFlags & EF_PRONE_MOVING) && weaponstateFiring && pm->ps->weaponDelay)
		{
			BG_ClearConditionBitFlag(pm->ps->clientNum, ANIM_COND_GEN_BITFLAG, ANIM_BITFLAG_HOLDING);
			return qtrue;
		}
	}

	if (BG_GetConditionBitFlag(pm->ps->clientNum, ANIM_COND_GEN_BITFLAG, ANIM_BITFLAG_HOLDING))
	{
		if (pm->ps->eFlags & EF_PRONE)
		{
			BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_FIREWEAPONPRONE,
			                   GetWeaponTableData(pm->ps->weapon)->firingMode & WEAPON_FIRING_MODE_AUTOMATIC);
		}
		else
		{
			BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_FIREWEAPON,
			                   GetWeaponTableData(pm->ps->weapon)->firingMode & WEAPON_FIRING_MODE_AUTOMATIC);
		}
	}

	BG_ClearConditionBitFlag(pm->ps->clientNum, ANIM_COND_GEN_BITFLAG, ANIM_BITFLAG_HOLDING);
	return qfalse;
}

#define FPS_RECOIL_FACTOR 83

/**
 * @brief PM_HandleRecoil
 */
static void PM_HandleRecoil(void)
{
	if (pm->pmext->weapRecoilTime)
	{
		vec3_t muzzlebounce;
		int    i;
		int    cmdAngle;
		int    deltaTime = pm->cmd.serverTime - pm->pmext->weapRecoilTime;

		if (deltaTime > pm->pmext->weapRecoilDuration)
		{
			pm->pmext->weapRecoilTime      = 0;
			pm->pmext->lastRecoilDeltaTime = 0;
			return;
		}

		VectorCopy(pm->ps->viewangles, muzzlebounce);

		for (i = pm->pmext->lastRecoilDeltaTime; i < deltaTime; i += pml.msec)
		{
			if (pm->pmext->weapRecoilPitch > 0.f)
			{
				muzzlebounce[PITCH] -= pml.frametime * FPS_RECOIL_FACTOR * 2 * pm->pmext->weapRecoilPitch * cos(2.5 * (i) / pm->pmext->weapRecoilDuration);
				muzzlebounce[PITCH] -= pml.frametime * FPS_RECOIL_FACTOR * 0.25f * random() * (1.0f - (i) / pm->pmext->weapRecoilDuration);
			}

			if (pm->pmext->weapRecoilYaw > 0.f)
			{
				muzzlebounce[YAW] += pml.frametime * FPS_RECOIL_FACTOR * 0.5f * pm->pmext->weapRecoilYaw * cos(1.0 - (i) * 3 / pm->pmext->weapRecoilDuration);
				muzzlebounce[YAW] += pml.frametime * FPS_RECOIL_FACTOR * 0.5f * crandom() * (1.0f - (i) / pm->pmext->weapRecoilDuration);
			}
		}

		// set the delta angle
		for (i = 0; i < 3; i++)
		{
			cmdAngle                = ANGLE2SHORT(muzzlebounce[i]);
			pm->ps->delta_angles[i] = cmdAngle - pm->cmd.angles[i];
		}
		VectorCopy(muzzlebounce, pm->ps->viewangles);

		pm->pmext->lastRecoilDeltaTime = deltaTime;
	}
}

//#define DO_WEAPON_DBG 1

/**
 * @brief Generates weapon events and modifes the weapon counter
 */
static void PM_Weapon(void)
{
	int      addTime           = GetWeaponTableData(pm->ps->weapon)->nextShotTime;
	int      aimSpreadScaleAdd = GetWeaponTableData(pm->ps->weapon)->aimSpreadScaleAdd;
	qboolean delayedFire       = qfalse; // true if the delay time has just expired and this is the frame to send the fire event
	int      weapattackanim;
	qboolean akimboFire;
	int      weaponChargeTime = pm->ps->classWeaponTime;
#ifdef DO_WEAPON_DBG
	static int weaponstate_last = -1;
#endif

	// don't allow attack until all buttons are up
	if (pm->ps->pm_flags & PMF_RESPAWNED)
	{
		return;
	}

	// ignore if spectator
	if (pm->ps->persistant[PERS_TEAM] == TEAM_SPECTATOR)
	{
		return;
	}

	/* VanguardMod fun mode: playing dead (EF_VG_PLAYDEAD, never set in
	 * cup mode) - no firing, no weapon switch, no weapon animation that
	 * would replace the death pose; only the cool-down keeps running,
	 * like for a wounded player. The server refuses play dead while the
	 * weapon is busy (reload, switch, cooked grenade), so nothing is
	 * frozen half-way. */
	if (pm->ps->eFlags & EF_VG_PLAYDEAD)
	{
		PM_CoolWeapons();
		return;
	}

	// check for dead player
	if (pm->ps->stats[STAT_HEALTH] <= 0)
	{
		if (!(pm->ps->pm_flags & PMF_LIMBO))
		{
			// weapon cool down
			PM_CoolWeapons();
		}

		return;
	}

	// weapon cool down
	PM_CoolWeapons();

	// mounted mg42 handling
	if (PM_MountedFire())
	{
		return;
	}

	// commented - why do we do this in weapon code? This messes up water content type
	// only PM_SetWaterLevel and init functions should deal with this
	// if we have issues with water we know why ....
	//pm->watertype = 0;

#ifdef DO_WEAPON_DBG
	if (pm->ps->weaponstate != weaponstate_last)
	{
#ifdef CGAMEDLL
		Com_Printf(" CGAMEDLL\n");
#else
		Com_Printf("!CGAMEDLL\n");
#endif
		switch (pm->ps->weaponstate)
		{
		case WEAPON_READY:
			Com_Printf(" -- WEAPON_READY\n");
			break;
		case WEAPON_RAISING:
			Com_Printf(" -- WEAPON_RAISING\n");
			break;
		case WEAPON_RAISING_TORELOAD:
			Com_Printf(" -- WEAPON_RAISING_TORELOAD\n");
			break;
		case WEAPON_DROPPING:
			Com_Printf(" -- WEAPON_DROPPING\n");
			break;
		case WEAPON_READYING:
			Com_Printf(" -- WEAPON_READYING\n");
			break;
		case WEAPON_RELAXING:
			Com_Printf(" -- WEAPON_RELAXING\n");
			break;
		case WEAPON_DROPPING_TORELOAD:
			Com_Printf(" -- WEAPON_DROPPING_TORELOAD\n");
			break;
		case WEAPON_FIRING:
			Com_Printf(" -- WEAPON_FIRING\n");
			break;
		case WEAPON_FIRINGALT:
			Com_Printf(" -- WEAPON_FIRINGALT\n");
			break;
		case WEAPON_RELOADING:
			Com_Printf(" -- WEAPON_RELOADING\n");
			break;
		}
		weaponstate_last = pm->ps->weaponstate;
	}
#endif

	// check for weapon recoil
	// do the recoil before setting the values, that way it will be shown next frame and not this
	PM_HandleRecoil();

	if (PM_CheckGrenade())
	{
		return;
	}

	if (pm->ps->weaponDelay > 0)
	{
		pm->ps->weaponDelay -= pml.msec;

		if (pm->ps->weaponDelay <= 0)
		{
			pm->ps->weaponDelay = 0;
			delayedFire         = qtrue; // weapon delay has expired.  Fire this frame
		}
	}

	//if (pm->ps->weaponstate == WEAPON_RELAXING)
	//{
	//	pm->ps->weaponstate = WEAPON_READY;
	//	return;
	//}

	// make weapon function
	if (pm->ps->weaponTime > 0)
	{
		pm->ps->weaponTime -= pml.msec;
		if (!(pm->cmd.buttons & BUTTON_ATTACK) && pm->ps->weaponTime < 0)
		{
			pm->ps->weaponTime = 0;
		}

		// aha, THIS is the kewl quick fire mode :)
		// added back for multiplayer pistol balancing
		if (GetWeaponTableData(pm->ps->weapon)->firingMode & WEAPON_FIRING_MODE_SEMI_AUTOMATIC)
		{
			// moved releasedFire into pmext instead of ps
			if (pm->pmext->releasedFire)
			{
				if (pm->cmd.buttons & BUTTON_ATTACK)
				{
					// akimbo weapons only have a 200ms delay, so
					// use a shorter time for quickfire (#255)
					if (GetWeaponTableData(pm->ps->weapon)->attributes & WEAPON_ATTRIBUT_AKIMBO)
					{
						if (pm->ps->weaponTime <= 50)
						{
							pm->ps->weaponTime = 0;
						}
					}
					else
					{
						if (pm->ps->weaponTime <= 150)
						{
							pm->ps->weaponTime = 0;
						}
					}
				}
			}
			else if (!(pm->cmd.buttons & BUTTON_ATTACK))
			{
				// moved releasedFire into pmext instead of ps
				pm->pmext->releasedFire = qtrue;
			}
		}
	}

	// check for weapon change
	// can't change if weapon is firing, but can change
	// again if lowering or raising
	if ((pm->ps->weaponTime <= 0 || (!weaponstateFiring && pm->ps->weaponDelay <= 0)) && !delayedFire)
	{
		pm->ps->viewlocked = VIEWLOCK_NONE;

		if (pm->ps->weapon != pm->cmd.weapon)
		{
			PM_BeginWeaponChange(pm->ps->weapon, pm->cmd.weapon, qfalse);
		}
	}

	// waiting for attack animation to complete (eg. Mortar)
	if (pm->ps->weaponDelay > 0)
	{
		return;
	}

	// check for clip change
	PM_CheckForReload(pm->ps->weapon);

	// check if weapon is busy
	if (pm->ps->weaponTime > 0 || pm->ps->weaponDelay > 0)
	{
		return;
	}

	switch (pm->ps->weaponstate)
	{
	case WEAPON_RELOADING:
		PM_FinishWeaponReload();
		break;
	case WEAPON_DROPPING:
	case WEAPON_DROPPING_TORELOAD:
		PM_FinishWeaponChange();
		return;
	case WEAPON_RAISING:
		pm->ps->weaponstate = WEAPON_READY;
		PM_StartWeaponAnim(PM_IdleAnimForWeapon(pm->ps->weapon));
		return;
	case WEAPON_RAISING_TORELOAD:
		pm->ps->weaponstate = WEAPON_READY;
		PM_BeginWeaponReload(pm->ps->weapon);
		return;
	default:
		break;
	}

	// can't shoot while prone and moving
	if ((pm->ps->eFlags & EF_PRONE_MOVING) && !delayedFire)
	{
		PM_ContinueWeaponAnim(PM_IdleAnimForWeapon(pm->ps->weapon));
		return;
	}

	// this is possible since the player starts with nothing
	if (pm->ps->weapon == WP_NONE)
	{
		return;
	}

	if (GetWeaponTableData(pm->ps->weapon)->type & WEAPON_TYPE_PANZER)
	{
		if (pm->ps->eFlags & EF_PRONE)
		{
			return;
		}
	}

	// a not mounted mortar can't fire
	if (CHECKBITWISE(GetWeaponTableData(pm->ps->weapon)->type, (WEAPON_TYPE_MORTAR | WEAPON_TYPE_SETTABLE)))
	{
		return;
	}

	// check for fire
	// if not on fire button and there's not a delayed shot this frame...
	// consider also leaning, with delayed attack reset
	if ((!(pm->cmd.buttons & BUTTON_ATTACK) && !delayedFire) ||
	    (pm->ps->leanf != 0.f && !GetWeaponTableData(pm->ps->weapon)->grenadeTime))
	{
		pm->ps->weaponTime  = 0;
		pm->ps->weaponDelay = 0;

		if (weaponstateFiring)     // you were just firing, time to relax
		{
			PM_ContinueWeaponAnim(PM_IdleAnimForWeapon(pm->ps->weapon));
		}

		pm->ps->weaponstate = WEAPON_READY;
		return;
	}

	// player is zooming or using binocular - no fire
	// PC_FIELDOPS needs to zoom to call artillery
	if ((pm->ps->eFlags & EF_ZOOMING) || pm->ps->weapon == WP_BINOCULARS)
	{
		/* VanguardMod fun mode: in the binocular weapon war every class
		 * calls artillery (VG_WWF_ARTILLERY; qagame checks the same in
		 * FireWeapon / Weapon_Artillery). Both sides read the war from
		 * CS_VG_FUN / the cvar, so prediction agrees; never in cup mode. */
		if (pm->ps->stats[STAT_PLAYER_CLASS] == PC_FIELDOPS
		    || ((pm->ps->stats[STAT_KEYS] & (1 << INV_BINOCS)) && vg_pm_weaponwar_flag(VG_WWF_ARTILLERY)))
		{
			pm->ps->weaponTime += 500;
			PM_AddEventExt(EV_FIRE_WEAPON, 1);
		}

		return;
	}

	/* VanguardMod v0.14.0: the Venom fires only at full barrel speed.
	 * While the barrels spin up (vg_pm_venom_frame advanced the spin
	 * this frame) the weapon stays READY: no shot, no fire event, no
	 * ammo used, and a weapon switch is still allowed (it resets the
	 * spin). An empty gun is NOT held here, so the stock out-of-ammo
	 * click and auto-reload below still happen at once. Placed after the
	 * "fire released" block, so letting go returns to READY as usual. */
	if (pm->ps->weapon == WP_VENOM && !vg_Venom_CanFire(pm->ps->stats[STAT_VG_VENOM_SPIN])
	    && GetWeaponTableData(pm->ps->weapon)->uses <= PM_WeaponAmmoAvailable(pm->ps->weapon))
	{
		PM_ContinueWeaponAnim(PM_IdleAnimForWeapon(pm->ps->weapon));
		pm->ps->weaponstate = WEAPON_READY;
		return;
	}

	// player is underwater and weapon can't fire under water
	if (pm->waterlevel == 3 && !(GetWeaponTableData(pm->ps->weapon)->attributes & WEAPON_ATTRIBUT_FIRE_UNDERWATER))
	{
		PM_AddEvent(EV_NOFIRE_UNDERWATER);      // event for underwater 'click' for nofire
		PM_ContinueWeaponAnim(PM_IdleAnimForWeapon(pm->ps->weapon));
		pm->ps->weaponTime  = 500;
		pm->ps->weaponDelay = 0;                // avoid insta-fire after water exit on delayed weapon attacks
		return;
	}

	// don't allow some weapons to fire if charge bar isn't full
	if (GetWeaponTableData(pm->ps->weapon)->attributes & WEAPON_ATTRIBUT_CHARGE_TIME)
	{
		int index = BG_IsSkillAvailable(pm->skill,
		                                GetWeaponTableData(pm->ps->weapon)->skillBased,
		                                GetWeaponTableData(pm->ps->weapon)->chargeTimeSkill);

		float coeff = GetWeaponTableData(pm->ps->weapon)->chargeTimeCoeff[index];
		int   chargeTime;

		/* VanguardMod v0.15.0: the fun-mode trip mine costs
		 * vg_fun_tripmines_charge % of the bar (the explosives skill
		 * gives the landmine's 1/3 discount). Read through CS_VG_FUN in
		 * cgame and the cvar in qagame, computed by the same SDK-free
		 * function on both sides, so prediction and server agree and
		 * the server's refund of a refused placement subtracts exactly
		 * this amount (g_vg_fun_tripmine.c). The weapon only exists in
		 * fun mode, so cup servers never get here with it. */
		if (pm->ps->weapon == WP_VG_TRIPMINE)
		{
			coeff = vg_TM_ChargeCoeff(vg_pm_cvar_int("vg_fun_tripmines_charge", 50), index);
		}

		switch (GetWeaponTableData(pm->ps->weapon)->skillBased)
		{
		case SK_EXPLOSIVES_AND_CONSTRUCTION:              chargeTime = pm->engineerChargeTime;  break;
		case SK_FIRST_AID:                                chargeTime = pm->medicChargeTime;     break;
		case SK_SIGNALS:                                  chargeTime = pm->ltChargeTime;        break;
		case SK_HEAVY_WEAPONS:                            chargeTime = pm->soldierChargeTime;   break;
		case SK_MILITARY_INTELLIGENCE_AND_SCOPED_WEAPONS: chargeTime = pm->covertopsChargeTime; break;
		case SK_BATTLE_SENSE:
		case SK_LIGHT_WEAPONS:
		case SK_NUM_SKILLS:
		default:                                          chargeTime = -1; break;
		}

		if (chargeTime != -1)
		{
			// check if there is enough charge to fire
			if (pm->cmd.serverTime - pm->ps->classWeaponTime < chargeTime * coeff)
			{
				if ((pm->ps->weapon == WP_MEDKIT || pm->ps->weapon == WP_AMMO) && (pm->cmd.buttons & BUTTON_ATTACK) && !(pm->ps->eFlags & EF_PRONE))
				{
					BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_NOPOWER, qtrue);
				}

				return;
			}

			if (coeff != 1.f)
			{
				if (pm->cmd.serverTime - weaponChargeTime > chargeTime)
				{
					weaponChargeTime = pm->cmd.serverTime - chargeTime;
				}

				weaponChargeTime += coeff * chargeTime;
			}
			else
			{
				weaponChargeTime = pm->cmd.serverTime;
			}
		}
	}

	// decide which akimbo pistol to fire
	if (GetWeaponTableData(pm->ps->weapon)->attributes & WEAPON_ATTRIBUT_AKIMBO)
	{
		akimboFire = BG_AkimboFireSequence(
			pm->ps->weapon,
			pm->ps->ammoclip[GetWeaponTableData(pm->ps->weapon)->clipIndex],
			pm->ps->ammoclip[GetWeaponTableData(GetWeaponTableData(pm->ps->weapon)->akimboSideArm)->clipIndex]);
	}
	else
	{
		akimboFire = qfalse;
	}

	// start the animation even if out of ammo
	if (GetWeaponTableData(pm->ps->weapon)->type & WEAPON_TYPE_MELEE)
	{
		if (!delayedFire)
		{
			if (pm->ps->eFlags & EF_PRONE)
			{
				BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_FIREWEAPONPRONE, qfalse);
			}
			else
			{
				BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_FIREWEAPON, qfalse);
			}
		}
	}
	else if (GetWeaponTableData(pm->ps->weapon)->firingMode & WEAPON_FIRING_MODE_THROWABLE
	         && pm->ps->weapon != WP_AMMO && pm->ps->weapon != WP_MEDKIT)   // medic/ammo pack are dropped continuously
	{
		if (!delayedFire)
		{
			if (PM_WeaponAmmoAvailable(pm->ps->weapon))
			{
				// start at and count down
				pm->ps->grenadeTimeLeft = GetWeaponTableData(pm->ps->weapon)->grenadeTime;

				PM_StartWeaponAnim(WEAP_ATTACK1);
			}

			pm->ps->weaponDelay = GetWeaponTableData(pm->ps->weapon)->fireDelayTime;
		}
		else if (!GetWeaponTableData(pm->ps->weapon)->grenadeTime)
		{
			if (pm->ps->eFlags & EF_PRONE)
			{
				BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_FIREWEAPONPRONE, qfalse);
			}
			else
			{
				BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_FIREWEAPON, qfalse);
			}
		}
	}
	else
	{
		if (!weaponstateFiring)
		{
			// pfaust has spinup time in MP
			if (GetWeaponTableData(pm->ps->weapon)->type & WEAPON_TYPE_PANZER)
			{
				PM_AddEvent(EV_SPINUP);
			}
			else if (CHECKBITWISE(GetWeaponTableData(pm->ps->weapon)->type, WEAPON_TYPE_MORTAR | WEAPON_TYPE_SET))
			{
				// don't play sound/animation if out of ammo
				if (GetWeaponTableData(pm->ps->weapon)->uses <= PM_WeaponAmmoAvailable(pm->ps->weapon))
				{
					PM_AddEvent(EV_SPINUP);
					PM_StartWeaponAnim(WEAP_ATTACK2);
				}
			}
			else if (pm->ps->weapon == WP_SATCHEL_DET)
			{
				PM_AddEvent(EV_SPINUP);
				PM_ContinueWeaponAnim(WEAP_ATTACK1);
			}

			pm->ps->weaponDelay = GetWeaponTableData(pm->ps->weapon)->fireDelayTime;
		}

		// start the animation immediately unless out of ammo
		if (pm->ps->weaponDelay <= 0 && GetWeaponTableData(pm->ps->weapon)->uses <= PM_WeaponAmmoAvailable(pm->ps->weapon))
		{
			if (pm->ps->eFlags & EF_PRONE)
			{
				BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, akimboFire ? ANIM_ET_FIREWEAPON2PRONE : ANIM_ET_FIREWEAPONPRONE,
				                   GetWeaponTableData(pm->ps->weapon)->firingMode & WEAPON_FIRING_MODE_AUTOMATIC);
			}
			else
			{
				BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, akimboFire ? ANIM_ET_FIREWEAPON2 : ANIM_ET_FIREWEAPON,
				                   GetWeaponTableData(pm->ps->weapon)->firingMode & WEAPON_FIRING_MODE_AUTOMATIC);
			}
		}
	}

	pm->ps->weaponstate = WEAPON_FIRING;

	// check for out of ammo
	if (GetWeaponTableData(pm->ps->weapon)->uses > PM_WeaponAmmoAvailable(pm->ps->weapon))
	{
		PM_AddEvent(EV_NOAMMO);
		PM_ContinueWeaponAnim(PM_IdleAnimForWeapon(pm->ps->weapon));
		pm->ps->weaponTime += 500;
		pm->ps->weaponDelay = 0;            // avoid unwanted 2nd click firing on delayed weapon attacks

		return;
	}

	if (pm->ps->weaponDelay > 0)
	{
		// if it hits here, the 'fire' has just been hit and the weapon dictated a delay.
		// animations have been started, weaponstate has been set, but no weapon events yet. (except possibly EV_NOAMMO)
		// checks for delayed weapons that have already been fired are return'ed above.
		return;
	}

	// fire weapon

	if (!(pm->ps->eFlags & EF_PRONE) && (pml.groundTrace.surfaceFlags & SURF_SLICK))
	{
		if (GetWeaponTableData(pm->ps->weapon)->knockback > 0.f)
		{
			// Add some knockback on slick
			vec3_t kvel;

			VectorScale(pml.forward, -1.f * (GetWeaponTableData(pm->ps->weapon)->knockback / 200), kvel);        // -1 as we get knocked backwards
			VectorAdd(pm->ps->velocity, kvel, pm->ps->velocity);

			if (!pm->ps->pm_time)
			{
				pm->ps->pm_time   = 100;
				pm->ps->pm_flags |= PMF_TIME_KNOCKBACK;
			}
		}
	}

	// take an ammo away if not infinite
	/* VanguardMod fun mode: vg_fun_infiniteammo bit 2 keeps the clip
	 * full (predicted on both sides, see vg_pm_infinite_clip). */
	if (PM_WeaponAmmoAvailable(pm->ps->weapon) != -1 && !vg_pm_infinite_clip(pm->ps->weapon))
	{
		// check for being mounted
		if (!BG_PlayerMounted(pm->ps->eFlags))
		{
			PM_WeaponUseAmmo(pm->ps->weapon, GetWeaponTableData(pm->ps->weapon)->uses);
		}
	}

	// first person weapon animations

	// if this was the last round in the clip, play the 'lastshot' animation
	// this animation has the weapon in a "ready to reload" state
	if (GetWeaponTableData(pm->ps->weapon)->attributes & WEAPON_ATTRIBUT_AKIMBO)
	{
		if (akimboFire)
		{
			weapattackanim = WEAP_ATTACK1;
			PM_AddEvent(EV_FIRE_WEAPON);
		}
		else
		{
			weapattackanim = WEAP_ATTACK2;
			PM_AddEvent(EV_FIRE_WEAPONB);
		}
	}
	else
	{
		if (GetWeaponTableData(pm->ps->weapon)->type & (WEAPON_TYPE_SET | WEAPON_TYPE_RIFLENADE))
		{
			weapattackanim = WEAP_ATTACK2;
			PM_AddEvent(EV_FIRE_WEAPON);
		}
		else if (PM_WeaponClipEmpty(pm->ps->weapon))
		{
			weapattackanim = WEAP_ATTACK_LASTSHOT;
			PM_AddEvent(EV_FIRE_WEAPON_LASTSHOT);
		}
		else
		{
			weapattackanim = WEAP_ATTACK1;
			PM_AddEvent(EV_FIRE_WEAPON);
		}
	}

	// weapon firing animation
	if (GetWeaponTableData(pm->ps->weapon)->firingMode & WEAPON_FIRING_MODE_AUTOMATIC)
	{
		PM_ContinueWeaponAnim(weapattackanim);
	}
	else if (!CHECKBITWISE(GetWeaponTableData(pm->ps->weapon)->type, WEAPON_TYPE_MORTAR | WEAPON_TYPE_SET))  // no animation for mortar set
	{
		PM_StartWeaponAnim(weapattackanim);
	}

	// moved releasedFire into pmext instead of ps
	pm->pmext->releasedFire = qfalse;
	pm->ps->lastFireTime    = pm->cmd.serverTime;

	// set weapon recoil (kickback)
	pm->pmext->lastRecoilDeltaTime = 0;
	pm->pmext->weapRecoilTime      = GetWeaponTableData(pm->ps->weapon)->weapRecoilDuration ? pm->cmd.serverTime : 0;
	pm->pmext->weapRecoilDuration  = GetWeaponTableData(pm->ps->weapon)->weapRecoilDuration;
	pm->pmext->weapRecoilYaw       = GetWeaponTableData(pm->ps->weapon)->weapRecoilYaw[0] * crandom() * GetWeaponTableData(pm->ps->weapon)->weapRecoilYaw[1];
	pm->pmext->weapRecoilPitch     = GetWeaponTableData(pm->ps->weapon)->weapRecoilPitch[0] * random() * GetWeaponTableData(pm->ps->weapon)->weapRecoilPitch[1];

	// handle case depending of player skill and position for weapon recoil
	if (GetWeaponTableData(pm->ps->weapon)->type & WEAPON_TYPE_SCOPED)
	{
		if (pm->ps->weapon == WP_FG42_SCOPE)
		{
			if (BG_IsSkillAvailable(pm->skill, SK_MILITARY_INTELLIGENCE_AND_SCOPED_WEAPONS, SK_COVERTOPS_BREATH_CONTROL))
			{
				pm->pmext->weapRecoilPitch *= .75f;
			}
		}
		else
		{
			if (BG_IsSkillAvailable(pm->skill, SK_MILITARY_INTELLIGENCE_AND_SCOPED_WEAPONS, SK_COVERTOPS_BREATH_CONTROL))
			{
				pm->pmext->weapRecoilPitch = .25f;
			}
			else
			{
				pm->pmext->weapRecoilPitch = .5f;
			}
		}
	}
	else if (CHECKBITWISE(GetWeaponTableData(pm->ps->weapon)->type, WEAPON_TYPE_MG | WEAPON_TYPE_SETTABLE))
	{
		if ((pm->ps->pm_flags & PMF_DUCKED) || (pm->ps->eFlags & EF_PRONE))
		{
			pm->pmext->weapRecoilYaw   = crandom() * .5f;
			pm->pmext->weapRecoilPitch = .45f * random() * .15f;
		}
	}
	else if (GetWeaponTableData(pm->ps->weapon)->type & WEAPON_TYPE_PISTOL)
	{
		if (BG_IsSkillAvailable(pm->skill, SK_LIGHT_WEAPONS, SK_LIGHT_WEAPONS_HANDLING))
		{
			pm->pmext->weapRecoilDuration = 70;
			pm->pmext->weapRecoilPitch    = .25f * random() * .15f;
		}
	}

	// Aim Spread Scale handle
	// add randomness
	if (GetWeaponTableData(pm->ps->weapon)->type & WEAPON_TYPE_SMG)
	{
		aimSpreadScaleAdd += rand() % 10;
	}

	// covert ops received a reduction of 50% reduction in both recoil jump and weapon sway with Scoped Weapons ONLY
	if ((GetWeaponTableData(pm->ps->weapon)->type & WEAPON_TYPE_SCOPED) && BG_IsSkillAvailable(pm->skill, SK_MILITARY_INTELLIGENCE_AND_SCOPED_WEAPONS, SK_COVERTOPS_BREATH_CONTROL)
	    && pm->ps->stats[STAT_PLAYER_CLASS] == PC_COVERTOPS)
	{
		aimSpreadScaleAdd *= .5f;
	}

	// add the recoil amount to the aimSpreadScale
	pm->ps->aimSpreadScaleFloat += 3.0 * aimSpreadScaleAdd;

	if (pm->ps->aimSpreadScaleFloat > AIMSPREAD_MAXSPREAD)
	{
		pm->ps->aimSpreadScaleFloat = AIMSPREAD_MAXSPREAD;
	}

	pm->ps->aimSpreadScale = (int)(pm->ps->aimSpreadScaleFloat);

	if (GetWeaponTableData(pm->ps->weapon)->type & WEAPON_TYPE_MG)
	{
		if (weapattackanim == WEAP_ATTACK_LASTSHOT)
		{
			addTime = 0;
		}
	}
	else if (GetWeaponTableData(pm->ps->weapon)->attributes & WEAPON_ATTRIBUT_AKIMBO)
	{
		// if you're firing an akimbo weapon, and your other gun is dry,
		// nextshot needs to take 2x time

		// fixed the swapped usage of akimboFire vs. the colt
		// so that the last shot isn't delayed
		if (!pm->ps->ammoclip[GetWeaponTableData(pm->ps->weapon)->clipIndex])
		{
			if (!akimboFire)
			{
				addTime *= 2;
			}
		}
		else if (!pm->ps->ammoclip[GetWeaponTableData(GetWeaponTableData(pm->ps->weapon)->akimboSideArm)->clipIndex])
		{
			if (akimboFire)
			{
				addTime *= 2;
			}
		}
	}

	if (GetWeaponTableData(pm->ps->weapon)->type & WEAPON_TYPE_SET)
	{
		pm->ps->viewlocked = VIEWLOCK_JITTER;             // this enable screen jitter when firing
	}

	// check for overheat
	if (GetWeaponTableData(pm->ps->weapon)->maxHeat)
	{
		pm->pmext->weapHeat[pm->ps->weapon] += GetWeaponTableData(pm->ps->weapon)->nextShotTime;

		// it is overheating
		if (pm->pmext->weapHeat[pm->ps->weapon] >= GetWeaponTableData(pm->ps->weapon)->maxHeat)
		{
			pm->pmext->weapHeat[pm->ps->weapon] = GetWeaponTableData(pm->ps->weapon)->maxHeat;         // cap heat to max
			PM_AddEvent(EV_WEAP_OVERHEAT);
			//PM_StartWeaponAnim(PM_IdleAnimForWeapon(pm->ps->weapon)); // removed.  client handles anim in overheat event
			addTime            = GetWeaponTableData(pm->ps->weapon)->heatRecoveryTime; // force "heat recovery minimum" right now
			pm->ps->viewlocked = VIEWLOCK_NONE;
		}

		// sync heat for overheat check
		if (GetWeaponTableData(pm->ps->weapon)->weapAlts)
		{
			pm->pmext->weapHeat[GetWeaponTableData(pm->ps->weapon)->weapAlts] = pm->pmext->weapHeat[pm->ps->weapon];
		}
	}

	// handle the charge time
	pm->ps->classWeaponTime = weaponChargeTime;

	pm->ps->weaponTime += addTime;

#ifdef CGAMEDLL
	if (pm->ps->grenadeTimeLeft)
	{
		pm->ps->grenadeTimeLeft = 0;
	}
#endif // CGAMEDLL

	PM_SwitchIfEmpty();
}

/**
 * @brief PM_DropTimers
 */
static void PM_DropTimers(void)
{
	// drop misc timing counter
	if (pm->ps->pm_time)
	{
		if (pml.msec >= pm->ps->pm_time)
		{
			pm->ps->pm_flags &= ~PMF_ALL_TIMES;
			pm->ps->pm_time   = 0;
		}
		else
		{
			pm->ps->pm_time -= pml.msec;
		}
	}

	// drop animation counter
	if (pm->ps->legsTimer > 0)
	{
		pm->ps->legsTimer -= pml.msec;
		if (pm->ps->legsTimer < 0)
		{
			pm->ps->legsTimer = 0;
		}
	}

	if (pm->ps->torsoTimer > 0)
	{
		pm->ps->torsoTimer -= pml.msec;
		if (pm->ps->torsoTimer < 0)
		{
			pm->ps->torsoTimer = 0;
		}
	}
}

#define LEAN_MAX        28.0f
#define LEAN_TIME_TO    200.0f  // time to get to/from full lean
#define LEAN_TIME_FR    300.0f  // time to get to/from full lean

/**
 * @brief PM_UpdateLean
 * @param[in,out] ps
 * @param[in,out] cmd
 * @param[in] tpm
 */
void PM_UpdateLean(playerState_t *ps, usercmd_t *cmd, pmove_t *tpm)
{
	vec3_t  start, tmins, tmaxs, right, end;
	vec3_t  viewangles;
	trace_t trace;
	int     leaning = 0;        // -1 left, 1 right
	float   leanofs = ps->leanf;

	if (cmd->wbuttons & (WBUTTON_LEANLEFT | WBUTTON_LEANRIGHT))
	{
		if (ps->pm_type == PM_SPECTATOR ||                      // allow spectators to lean while moving
		    ((!cmd->forwardmove && cmd->upmove <= 0) &&         // not allow to lean while moving
		     !BG_PlayerMounted(ps->eFlags) &&                   // not allow to lean while on mg42
		     !(ps->eFlags & EF_FIRING) &&                       // not allow to lean while firing
		     !(ps->eFlags & EF_DEAD) &&                         // not allow to lean while dead
		     !(ps->eFlags & EF_PRONE) &&                        // not allow to lean while prone
		     !(ps->weaponstate == WEAPON_FIRING && ps->weapon == WP_DYNAMITE) && // don't allow to lean while tossing dynamite. NOTE: ATVI Wolfenstein Misc #479 - initial fix to #270 would crash in g_synchronousClients 1 situation
		     !CHECKBITWISE(GetWeaponTableData(ps->weapon)->type, WEAPON_TYPE_MORTAR | WEAPON_TYPE_SET)))     // not allow to lean while mortar set
		{
			// if both are pressed, result is no lean
			if (cmd->wbuttons & WBUTTON_LEANLEFT)
			{
				leaning -= 1;
			}

			if (cmd->wbuttons & WBUTTON_LEANRIGHT)
			{
				leaning += 1;
			}
		}
	}

	if (!leaning)      // go back to center position
	{
		if (leanofs > 0)            // right
		{
			leanofs -= (((float)pml.msec / (float)LEAN_TIME_FR) * LEAN_MAX);
			if (leanofs < 0)
			{
				leanofs = 0;
			}

			ps->leanf = leanofs;
		}
		else if (leanofs < 0)         // left
		{
			leanofs += (((float)pml.msec / (float)LEAN_TIME_FR) * LEAN_MAX);
			if (leanofs > 0)
			{
				leanofs = 0;
			}

			ps->leanf = leanofs;
		}

		ps->stats[STAT_PS_FLAGS] &= ~(STAT_LEAN_LEFT | STAT_LEAN_RIGHT);

		// also early return if already in center position
		if (!leanofs)
		{
			return;
		}
	}
	else if (leaning > 0)       // right
	{
		if (leanofs < LEAN_MAX)
		{
			leanofs += (((float)pml.msec / (float)LEAN_TIME_TO) * LEAN_MAX);
		}

		if (leanofs > LEAN_MAX)
		{
			leanofs = LEAN_MAX;
		}

		ps->stats[STAT_PS_FLAGS] |= STAT_LEAN_RIGHT;
	}
	else                  // left
	{
		if (leanofs > -LEAN_MAX)
		{
			leanofs -= (((float)pml.msec / (float)LEAN_TIME_TO) * LEAN_MAX);
		}

		if (leanofs < -LEAN_MAX)
		{
			leanofs = -LEAN_MAX;
		}

		ps->stats[STAT_PS_FLAGS] |= STAT_LEAN_LEFT;
	}

	VectorCopy(ps->origin, start);
	start[2] += ps->viewheight;

	VectorCopy(ps->viewangles, viewangles);
	viewangles[ROLL] += leanofs / 2.0f;
	AngleVectors(viewangles, NULL, right, NULL);
	VectorMA(start, leanofs, right, end);

	VectorSet(tmins, -8, -8, -7);   // NOTE: ATVI Wolfenstein Misc #472, bumped from -4 to cover gun clipping issue
	VectorSet(tmaxs, 8, 8, 4);

	if (pm)
	{
		pm->trace(&trace, start, tmins, tmaxs, end, ps->clientNum, MASK_PLAYERSOLID);
	}
	else
	{
		tpm->trace(&trace, start, tmins, tmaxs, end, ps->clientNum, MASK_PLAYERSOLID);
	}

	ps->leanf = leanofs * trace.fraction;

	// Allow Spectators to lean while moving
	if (ps->leanf != 0.f && ps->pm_type != PM_SPECTATOR)
	{
		cmd->rightmove = 0;     // also disallowed in cl_input ~391
	}
}

/**
 * @brief This can be used as another entry point when only the viewangles
 * are being updated instead of a full move
 *
 * @param[in,out] ps
 * @param[in,out] pmext
 * @param[in] cmd
 * @param[in] tracemask Take a tracemask as well - we can't use anything out of pm
 *
 * @note Any changes to mounted/prone view should be duplicated in BotEntityWithinView()
 *
 * @note Unused trace parameter
 */
void PM_UpdateViewAngles(playerState_t *ps, pmoveExt_t *pmext, usercmd_t *cmd, void(trace) (trace_t *results, const vec3_t start, const vec3_t mins, const vec3_t maxs, const vec3_t end, int passEntityNum, int contentMask), int tracemask)                      //   modified
{
	short  temp;
	int    i;
	vec3_t oldViewAngles;

	// Added support for PMF_TIME_LOCKPLAYER
	/* VanguardMod fun mode: playing dead (EF_VG_PLAYDEAD, never set in
	 * cup mode) freezes the view like the stock movement lock: the
	 * "corpse" must not turn with the mouse (a give-away for everybody
	 * looking at it) and the client predicts the same frozen angles. */
	if (ps->pm_type == PM_INTERMISSION || (ps->pm_flags & PMF_TIME_LOCKPLAYER) || (ps->eFlags & EF_VG_PLAYDEAD))
	{
		// reset all angle changes, so it does not suddenly happens after unlocked
		ps->delta_angles[0] = ANGLE2SHORT(ps->viewangles[0]) - cmd->angles[0];
		ps->delta_angles[1] = ANGLE2SHORT(ps->viewangles[1]) - cmd->angles[1];
		ps->delta_angles[2] = ANGLE2SHORT(ps->viewangles[2]) - cmd->angles[2];
		return;     // no view changes at all
	}

	if (ps->pm_type != PM_SPECTATOR && ps->stats[STAT_HEALTH] <= 0)
	{
		// Allow players to look around while 'wounded' or lock to a medic if nearby
		temp = cmd->angles[1] + ps->delta_angles[1];
		// always allow this.  viewlocking will take precedence
		// if a medic is found
		// using a full short and converting on the client so that
		// we get >1 degree resolution
		ps->stats[STAT_DEAD_YAW] = temp;
		return;     // no view changes at all
	}

	VectorCopy(ps->viewangles, oldViewAngles);

	// circularly clamp the angles with deltas
	// - game-side delta_angles modifications are broken here if you exclude the ROLL calculation
	for (i = 0 ; i < 3 ; i++)
	{
		temp = cmd->angles[i] + ps->delta_angles[i];
		if (i == PITCH)
		{
			// don't let the player look up or down more than 90 degrees
			if (temp > 16000)
			{
				ps->delta_angles[i] = 16000 - cmd->angles[i];
				temp                = 16000;
			}
			else if (temp < -16000)
			{
				ps->delta_angles[i] = -16000 - cmd->angles[i];
				temp                = -16000;
			}
		}
		ps->viewangles[i] = SHORT2ANGLE(temp);
	}

	if (BG_PlayerMounted(ps->eFlags))
	{
		float arcMin, arcMax, arcDiff;
		float yaw    = ps->viewangles[YAW];
		float oldYaw = oldViewAngles[YAW];

		if (yaw - oldYaw > 180)
		{
			yaw -= 360;
		}
		if (yaw - oldYaw < -180)
		{
			yaw += 360;
		}

		if (yaw > oldYaw)
		{
			if (yaw - oldYaw > MG42_YAWSPEED * pml.frametime)
			{
				ps->viewangles[YAW] = oldYaw + MG42_YAWSPEED * pml.frametime;

				// Set delta_angles properly
				ps->delta_angles[YAW] = ANGLE2SHORT(ps->viewangles[YAW]) - cmd->angles[YAW];
			}
		}
		else if (oldYaw > yaw)
		{
			if (oldYaw - yaw > MG42_YAWSPEED * pml.frametime)
			{
				ps->viewangles[YAW] = oldYaw - MG42_YAWSPEED * pml.frametime;

				// Set delta_angles properly
				ps->delta_angles[YAW] = ANGLE2SHORT(ps->viewangles[YAW]) - cmd->angles[YAW];
			}
		}

		// limit harc and varc

		// pitch (varc)
		arcMax = pmext->varc;
		if (ps->eFlags & EF_AAGUN_ACTIVE)
		{
			arcMin = 0;
		}
		else if (ps->eFlags & EF_MOUNTEDTANK)
		{
			float angle;

			arcMin = 14;
			arcMax = 50;

			angle = cos(DEG2RAD(AngleNormalize180(pmext->centerangles[1] - ps->viewangles[1])));
			angle = -AngleNormalize360(angle * AngleNormalize180(0 - pmext->centerangles[0]));

			pmext->centerangles[PITCH] = angle;
		}
		else
		{
			arcMin = pmext->varc / 2;
		}

		arcDiff = AngleNormalize180(ps->viewangles[PITCH] - pmext->centerangles[PITCH]);

		if (arcDiff > arcMin)
		{
			ps->viewangles[PITCH] = AngleNormalize180(pmext->centerangles[PITCH] + arcMin);

			// Set delta_angles properly
			ps->delta_angles[PITCH] = ANGLE2SHORT(ps->viewangles[PITCH]) - cmd->angles[PITCH];
		}
		else if (arcDiff < -arcMax)
		{
			ps->viewangles[PITCH] = AngleNormalize180(pmext->centerangles[PITCH] - arcMax);

			// Set delta_angles properly
			ps->delta_angles[PITCH] = ANGLE2SHORT(ps->viewangles[PITCH]) - cmd->angles[PITCH];
		}

		if (!(ps->eFlags & EF_MOUNTEDTANK))
		{
			// yaw (harc)
			arcMin  = arcMax = pmext->harc;
			arcDiff = AngleNormalize180(ps->viewangles[YAW] - pmext->centerangles[YAW]);

			if (arcDiff > arcMin)
			{
				ps->viewangles[YAW] = AngleNormalize180(pmext->centerangles[YAW] + arcMin);

				// Set delta_angles properly
				ps->delta_angles[YAW] = ANGLE2SHORT(ps->viewangles[YAW]) - cmd->angles[YAW];
			}
			else if (arcDiff < -arcMax)
			{
				ps->viewangles[YAW] = AngleNormalize180(pmext->centerangles[YAW] - arcMax);

				// Set delta_angles properly
				ps->delta_angles[YAW] = ANGLE2SHORT(ps->viewangles[YAW]) - cmd->angles[YAW];
			}
		}
	}
	else if (CHECKBITWISE(GetWeaponTableData(ps->weapon)->type, WEAPON_TYPE_MORTAR | WEAPON_TYPE_SET))
	{
		float degsSec = 60.f;
		float pitch, oldPitch;
		float pitchMax = 30.f;
		float yawDiff, pitchDiff;
		float yaw    = ps->viewangles[YAW];
		float oldYaw = oldViewAngles[YAW];

		if (yaw - oldYaw > 180)
		{
			yaw -= 360;
		}
		if (yaw - oldYaw < -180)
		{
			yaw += 360;
		}

		if (yaw > oldYaw)
		{
			if (yaw - oldYaw > degsSec * pml.frametime)
			{
				ps->viewangles[YAW] = oldYaw + degsSec * pml.frametime;

				// Set delta_angles properly
				ps->delta_angles[YAW] = ANGLE2SHORT(ps->viewangles[YAW]) - cmd->angles[YAW];
			}
		}
		else if (oldYaw > yaw)
		{
			if (oldYaw - yaw > degsSec * pml.frametime)
			{
				ps->viewangles[YAW] = oldYaw - degsSec * pml.frametime;

				// Set delta_angles properly
				ps->delta_angles[YAW] = ANGLE2SHORT(ps->viewangles[YAW]) - cmd->angles[YAW];
			}
		}

		pitch    = ps->viewangles[PITCH];
		oldPitch = oldViewAngles[PITCH];

		if (pitch - oldPitch > 180)
		{
			pitch -= 360;
		}
		if (pitch - oldPitch < -180)
		{
			pitch += 360;
		}

		if (pitch > oldPitch)
		{
			if (pitch - oldPitch > degsSec * pml.frametime)
			{
				ps->viewangles[PITCH] = oldPitch + degsSec * pml.frametime;

				// Set delta_angles properly
				ps->delta_angles[PITCH] = ANGLE2SHORT(ps->viewangles[PITCH]) - cmd->angles[PITCH];
			}
		}
		else if (oldPitch > pitch)
		{
			if (oldPitch - pitch > degsSec * pml.frametime)
			{
				ps->viewangles[PITCH] = oldPitch - degsSec * pml.frametime;

				// Set delta_angles properly
				ps->delta_angles[PITCH] = ANGLE2SHORT(ps->viewangles[PITCH]) - cmd->angles[PITCH];
			}
		}

		// yaw
		yawDiff = ps->viewangles[YAW] - pmext->mountedWeaponAngles[YAW];

		if (yawDiff > 180)
		{
			yawDiff -= 360;
		}
		else if (yawDiff < -180)
		{
			yawDiff += 360;
		}

		if (yawDiff > 30)
		{
			ps->viewangles[YAW] = AngleNormalize180(pmext->mountedWeaponAngles[YAW] + 30.f);

			// Set delta_angles properly
			ps->delta_angles[YAW] = ANGLE2SHORT(ps->viewangles[YAW]) - cmd->angles[YAW];
		}
		else if (yawDiff < -30)
		{
			ps->viewangles[YAW] = AngleNormalize180(pmext->mountedWeaponAngles[YAW] - 30.f);

			// Set delta_angles properly
			ps->delta_angles[YAW] = ANGLE2SHORT(ps->viewangles[YAW]) - cmd->angles[YAW];
		}

		// pitch
		pitchDiff = ps->viewangles[PITCH] - pmext->mountedWeaponAngles[PITCH];

		if (pitchDiff > 180)
		{
			pitchDiff -= 360;
		}
		else if (pitchDiff < -180)
		{
			pitchDiff += 360;
		}

		if (pitchDiff > (pitchMax - 10.f))
		{
			ps->viewangles[PITCH] = AngleNormalize180(pmext->mountedWeaponAngles[PITCH] + (pitchMax - 10.f));

			// Set delta_angles properly
			ps->delta_angles[PITCH] = ANGLE2SHORT(ps->viewangles[PITCH]) - cmd->angles[PITCH];
		}
		else if (pitchDiff < -(pitchMax))
		{
			ps->viewangles[PITCH] = AngleNormalize180(pmext->mountedWeaponAngles[PITCH] - (pitchMax));

			// Set delta_angles properly
			ps->delta_angles[PITCH] = ANGLE2SHORT(ps->viewangles[PITCH]) - cmd->angles[PITCH];
		}
	}
	else if (ps->eFlags & EF_PRONE)
	{
		//float degsSec = 60.f;
		//float oldYaw;
		trace_t traceres;         // renamed
		int     newDeltaAngle = ps->delta_angles[YAW];
		float   pitchMax      = 40.f;
		float   pitchDiff;
		float   oldYaw = oldViewAngles[YAW];
		//yaw = ps->viewangles[YAW];


		/*if ( yaw - oldYaw > 180 ) {
		    yaw -= 360;
		}
		if ( yaw - oldYaw < -180 ) {
		    yaw += 360;
		}

		if( yaw > oldYaw ) {
		    if( yaw - oldYaw > degsSec * pml.frametime ) {
		        ps->viewangles[YAW] = oldYaw + degsSec * pml.frametime;

		        // Set delta_angles properly
		        newDeltaAngle = ANGLE2SHORT(ps->viewangles[YAW]) - cmd->angles[YAW];
		    }
		} else if( oldYaw > yaw ) {
		    if( oldYaw - yaw > degsSec * pml.frametime ) {
		        ps->viewangles[YAW] = oldYaw - degsSec * pml.frametime;

		        // Set delta_angles properly
		        newDeltaAngle = ANGLE2SHORT(ps->viewangles[YAW]) - cmd->angles[YAW];
		    }
		}*/

		// Check if we are allowed to rotate to there
		if (CHECKBITWISE(GetWeaponTableData(ps->weapon)->type, WEAPON_TYPE_MG | WEAPON_TYPE_SET))
		{
			float yawDiff;

			pitchMax = 20.f;

			// yaw
			yawDiff = ps->viewangles[YAW] - pmext->mountedWeaponAngles[YAW];

			if (yawDiff > 180)
			{
				yawDiff -= 360;
			}
			else if (yawDiff < -180)
			{
				yawDiff += 360;
			}

			if (yawDiff > 20)
			{
				ps->viewangles[YAW] = AngleNormalize180(pmext->mountedWeaponAngles[YAW] + 20.f);

				// Set delta_angles properly
				ps->delta_angles[YAW] = ANGLE2SHORT(ps->viewangles[YAW]) - cmd->angles[YAW];
			}
			else if (yawDiff < -20)
			{
				ps->viewangles[YAW] = AngleNormalize180(pmext->mountedWeaponAngles[YAW] - 20.f);

				// Set delta_angles properly
				ps->delta_angles[YAW] = ANGLE2SHORT(ps->viewangles[YAW]) - cmd->angles[YAW];
			}
		}

		// pitch
		pitchDiff = ps->viewangles[PITCH] - pmext->mountedWeaponAngles[PITCH];

		if (pitchDiff > 180)
		{
			pitchDiff -= 360;
		}
		else if (pitchDiff < -180)
		{
			pitchDiff += 360;
		}

		if (pitchDiff > pitchMax)
		{
			ps->viewangles[PITCH] = AngleNormalize180(pmext->mountedWeaponAngles[PITCH] + pitchMax);

			// Set delta_angles properly
			ps->delta_angles[PITCH] = ANGLE2SHORT(ps->viewangles[PITCH]) - cmd->angles[PITCH];
		}
		else if (pitchDiff < -pitchMax)
		{
			ps->viewangles[PITCH] = AngleNormalize180(pmext->mountedWeaponAngles[PITCH] - pitchMax);

			// Set delta_angles properly
			ps->delta_angles[PITCH] = ANGLE2SHORT(ps->viewangles[PITCH]) - cmd->angles[PITCH];
		}

		// Check if we rotated into a wall with our legs or head, if so, undo yaw
		if (ps->viewangles[YAW] != oldYaw)
		{
			// see if we have the space to go prone
			// we know our main body isn't in a solid, check for our legs then head
			vec3_t start, end;

			BG_LegsCollisionBoxOffset(pm->ps->viewangles, pm->ps->eFlags, end);
			BG_LegsCollisionBoxOffset(oldViewAngles, pm->ps->eFlags, start);

			VectorAdd(pm->ps->origin, start, start);
			VectorAdd(pm->ps->origin, end, end);

			// check the new angles position for legs
			pm->trace(&traceres, start, playerlegsProneMins, playerlegsProneMaxs, end, pm->ps->clientNum, tracemask);

			if (traceres.fraction != 1.f)
			{
				// adjust position by bumping
				VectorSubtract(end, start, end);

				end[0] = Q_fabs(end[0]) * traceres.plane.normal[0];
				end[1] = Q_fabs(end[1]) * traceres.plane.normal[1];
				end[2] = Q_fabs(end[2]) * traceres.plane.normal[2];
				VectorAdd(ps->origin, end, end);

				// check the new position
				PM_TraceAll(&traceres, end, end);

				if (traceres.fraction != 1.f /* && trace.entityNum >= MAX_CLIENTS */)
				{
					if (pm->debugLevel)
					{
						Com_Printf("%i:rotate in solid\n", c_pmove);
					}

					// starting in a solid, no space
					ps->viewangles[YAW]   = oldYaw;
					ps->delta_angles[YAW] = ANGLE2SHORT(ps->viewangles[YAW]) - cmd->angles[YAW];

					return;
				}
				else
				{
					VectorCopy(end, ps->origin);
				}
			}
			else
			{
				BG_HeadCollisionBoxOffset(pm->ps->viewangles, pm->ps->eFlags, end);
				BG_HeadCollisionBoxOffset(oldViewAngles, pm->ps->eFlags, start);

				VectorAdd(pm->ps->origin, start, start);
				VectorAdd(pm->ps->origin, end, end);

				// check the new angles position for head
				pm->trace(&traceres, start, playerHeadProneMins, playerHeadProneMaxs, end, pm->ps->clientNum, tracemask);

				if (traceres.fraction != 1.f)
				{
					// adjust position by bumping
					VectorSubtract(end, start, end);

					end[0] = Q_fabs(end[0]) * traceres.plane.normal[0];
					end[1] = Q_fabs(end[1]) * traceres.plane.normal[1];
					end[2] = Q_fabs(end[2]) * traceres.plane.normal[2];
					VectorAdd(ps->origin, end, end);

					// check the new position
					PM_TraceAll(&traceres, end, end);

					if (traceres.fraction != 1.f /* && trace.entityNum >= MAX_CLIENTS */)
					{
						if (pm->debugLevel)
						{
							Com_Printf("%i:rotate in solid\n", c_pmove);
						}

						// starting in a solid, no space
						ps->viewangles[YAW]   = oldYaw;
						ps->delta_angles[YAW] = ANGLE2SHORT(ps->viewangles[YAW]) - cmd->angles[YAW];

						return;
					}
					else
					{
						VectorCopy(end, ps->origin);
					}
				}
			}

			// all fine
			ps->delta_angles[YAW] = newDeltaAngle;
		}
	}
}

qboolean ladderforward;
vec3_t   laddervec;

#define TRACE_LADDER_DIST   48.0

/**
 * @brief Checks to see if we are on a ladder
 */
void PM_CheckLadderMove(void)
{
	vec3_t   spot;
	vec3_t   flatforward;
	trace_t  trace;
	float    tracedist;
	qboolean wasOnLadder;

	if (pm->ps->pm_time)
	{
		return;
	}

	wasOnLadder = (pm->ps->pm_flags & PMF_LADDER);

	pml.ladder        = qfalse;
	pm->ps->pm_flags &= ~PMF_LADDER;    // clear ladder bit
	ladderforward     = qfalse;

	if (pm->ps->stats[STAT_HEALTH] <= 0)
	{
		pm->ps->groundEntityNum = ENTITYNUM_NONE;
		pml.groundPlane         = qfalse;
		pml.walking             = qfalse;
		return;
	}

	// Can't climb ladders while prone
	if (pm->ps->eFlags & EF_PRONE)
	{
		return;
	}

	tracedist = pml.walking ? 1.0 : TRACE_LADDER_DIST;

	// check for ladder
	flatforward[0] = pml.forward[0];
	flatforward[1] = pml.forward[1];
	flatforward[2] = 0;
	VectorNormalize(flatforward);

	VectorMA(pm->ps->origin, tracedist, flatforward, spot);
	pm->trace(&trace, pm->ps->origin, pm->mins, pm->maxs, spot, pm->ps->clientNum, pm->tracemask);

	if ((trace.fraction < 1) && (trace.surfaceFlags & SURF_LADDER))
	{
		VectorCopy(trace.plane.normal, laddervec);

		// if we are only just on the ladder, don't do this yet, or it may throw us back off the ladder
		if (!pml.walking && (trace.fraction * tracedist > 1.0f))
		{
			vec3_t mins;

			VectorCopy(pm->mins, mins);
			mins[2] = -1;
			VectorMA(pm->ps->origin, -tracedist, laddervec, spot);
			pm->trace(&trace, pm->ps->origin, mins, pm->maxs, spot, pm->ps->clientNum, pm->tracemask);

			if ((trace.fraction < 1) && (trace.surfaceFlags & SURF_LADDER))
			{
				ladderforward     = qtrue;
				pml.ladder        = qtrue;
				pm->ps->pm_flags |= PMF_LADDER; // set ladder bit
			}
		}
		else
		{
			pml.ladder        = qtrue;
			pm->ps->pm_flags |= PMF_LADDER; // set ladder bit
		}
	}

	// create some up/down velocity if touching ladder
	// we are currently on the ground, only go up and prevent X/Y if we are pushing forwards
	if (pml.ladder && pml.walking && pm->cmd.forwardmove <= 0)
	{
		pml.ladder = qfalse;
	}

	// if we have just dismounted the ladder at the top, play dismount
	if (!pml.ladder && wasOnLadder && pm->ps->velocity[2] > 0)
	{
		BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_CLIMB_DISMOUNT, qfalse);
	}

	// if we have just mounted the ladder
	if (pml.ladder && !wasOnLadder && pm->ps->velocity[2] < 0)        // only play anim if going down ladder
	{
		BG_AnimScriptEvent(pm->ps, pm->character->animModelInfo, ANIM_ET_CLIMB_MOUNT, qfalse);
	}
}

/**
 * @brief PM_LadderMove
 */
void PM_LadderMove(void)
{
	float  wishspeed, scale;
	vec3_t wishdir, wishvel;
	float  upscale;

	if (ladderforward)
	{
		// move towards the ladder
		VectorScale(laddervec, -200.0, wishvel);
		pm->ps->velocity[0] = wishvel[0];
		pm->ps->velocity[1] = wishvel[1];
	}

	upscale = (pml.forward[2] + 0.5f) * 2.5f;
	if (upscale > 1.0f)
	{
		upscale = 1.0f;
	}
	else if (upscale < -1.0f)
	{
		upscale = -1.0f;
	}

	// forward/right should be horizontal only
	pml.forward[2] = 0;
	pml.right[2]   = 0;
	VectorNormalize(pml.forward);
	VectorNormalize(pml.right);

	// move depending on the view, if view is straight forward, then go up
	// if view is down more then X degrees, start going down
	// if they are back pedalling, then go in reverse of above
	scale = PM_CmdScale(&pm->cmd);
	VectorClear(wishvel);

	if (pm->cmd.forwardmove)
	{
		wishvel[2] = 0.9f * upscale * scale * (float)pm->cmd.forwardmove;
	}
	//Com_Printf("wishvel[2] = %i, fwdmove = %i\n", (int)wishvel[2], (int)pm->cmd.forwardmove );

	if (pm->cmd.rightmove)
	{
		// strafe, so we can jump off ladder
		vec3_t ladder_right, ang;
		vectoangles(laddervec, ang);
		AngleVectors(ang, NULL, ladder_right, NULL);

		// if we are looking away from the ladder, reverse the right vector
		if (DotProduct(laddervec, pml.forward) < 0)
		{
			VectorInverse(ladder_right);
		}

		//VectorMA( wishvel, 0.5 * scale * (float)pm->cmd.rightmove, pml.right, wishvel );
		VectorMA(wishvel, 0.5f * scale * (float)pm->cmd.rightmove, ladder_right, wishvel);
	}

	// do strafe friction
	PM_Friction();

	if (pm->ps->velocity[0] < 1 && pm->ps->velocity[0] > -1)
	{
		pm->ps->velocity[0] = 0;
	}
	if (pm->ps->velocity[1] < 1 && pm->ps->velocity[1] > -1)
	{
		pm->ps->velocity[1] = 0;
	}

	wishspeed = VectorNormalize2(wishvel, wishdir);

	PM_Accelerate(wishdir, wishspeed, pm_accelerate);
	if (wishvel[2] == 0.f)
	{
		if (pm->ps->velocity[2] > 0)
		{
			pm->ps->velocity[2] -= pm->ps->gravity * pml.frametime;
			if (pm->ps->velocity[2] < 0)
			{
				pm->ps->velocity[2] = 0;
			}
		}
		else
		{
			pm->ps->velocity[2] += pm->ps->gravity * pml.frametime;
			if (pm->ps->velocity[2] > 0)
			{
				pm->ps->velocity[2] = 0;
			}
		}
	}

	//Com_Printf("vel[2] = %i\n", (int)pm->ps->velocity[2] );

	PM_StepSlideMove(qfalse);    // no gravity while going up ladder

	// always point legs forward
	pm->ps->movementDir = 0;
}

/**
 * @brief PM_Sprint
 */
void PM_Sprint(void)
{
	/* VanguardMod fun mode: vg_fun_infinitesprint treats every player as
	 * if he had the stock no-fatigue powerup: the stamina bar stays full
	 * (this also refills the stock jump cost and the double-jump stamina
	 * cost on the next frame). Mirrored into CS_VG_FUN so cgame predicts
	 * the full bar instead of a draining one. Always qfalse in cup mode. */
	qboolean vgNoFatigue = vg_pm_fun_on("vg_fun_infinitesprint");

	if (pm->waterlevel <= 1) // no sprint & no stamina recharge under water
	{
		if ((pm->cmd.buttons & BUTTON_SPRINT) && (pm->cmd.forwardmove || pm->cmd.rightmove)
		    && !(pm->ps->pm_flags & PMF_DUCKED) && !(pm->ps->eFlags & EF_PRONE)
		    && !(GetWeaponTableData(pm->ps->weapon)->type & (WEAPON_TYPE_SCOPED)))
		{
			if (pm->ps->powerups[PW_ADRENALINE] || pm->ps->powerups[PW_NOFATIGUE] || vgNoFatigue)
			{
				pm->pmext->sprintTime = SPRINTTIME;
			}
			// sprint time tuned for multiplayer
			else
			{
				// adjusted for framerate independence
				pm->pmext->sprintTime -= 5000 * pml.frametime;
			}

			if (pm->pmext->sprintTime < 0)
			{
				pm->pmext->sprintTime = 0;
			}

			if (!pm->ps->sprintExertTime)
			{
				pm->ps->sprintExertTime = 1;
			}
		}
		else
		{
			// in multiplayer, recharge faster for top 75% of sprint bar
			// (for people that *just* use it for jumping, not sprint) this code was
			// mucked about with to eliminate client-side framerate-dependancy in wolf single player
			if (pm->ps->powerups[PW_ADRENALINE] || pm->ps->powerups[PW_NOFATIGUE] || vgNoFatigue)
			{
				pm->pmext->sprintTime = SPRINTTIME;
			}
			else
			{
				int rechargebase = 500;

				if (BG_IsSkillAvailable(pm->skill, SK_BATTLE_SENSE, SK_BATTLE_SENSE_STAMINA_RECHARGE))
				{
					rechargebase *= 1.6f;
				}

				pm->pmext->sprintTime += rechargebase * pml.frametime;        // adjusted for framerate independence
				if (pm->pmext->sprintTime > 5000)
				{
					pm->pmext->sprintTime += rechargebase * pml.frametime;    // adjusted for framerate independence
				}
			}

			if (pm->pmext->sprintTime > SPRINTTIME)
			{
				pm->pmext->sprintTime = SPRINTTIME;
			}

			pm->ps->sprintExertTime = 0;
		}
	}
}

void trap_SnapVector(float *v);

/**
 * @brief PmoveSingle
 * @param[in,out] pmove
 */
void PmoveSingle(pmove_t *pmove)
{
	// update conditional values for anim system
	BG_AnimUpdatePlayerStateConditions(pmove);

	pm = pmove;

	// this counter lets us debug movement problems with a journal
	// by setting a conditional breakpoint for the previous frame
	c_pmove++;

	// clear results
	pm->numtouch   = 0;
	pm->watertype  = 0;
	pm->waterlevel = 0;

	// make server authoritative over stamina
	pm->pmext->sprintTime = pm->ps->stats[STAT_SPRINTTIME];

	/* VanguardMod fun mode: playing dead (EF_VG_PLAYDEAD,
	 * g_vg_fun_playdead.c; only the server sets it, never in cup mode).
	 * The player lies still: no movement, jump, fire, zoom, lean, prone,
	 * reload or weapon keys. Cleared here, at the very top, so every
	 * later step (EF_FIRING/EF_ZOOMING flags, prone toggle, lean, jump)
	 * sees an idle command - identically in qagame and in the client's
	 * prediction. Getting up is decided by the server from the RAW
	 * command before Pmove (vg_FunPD_PreMove), so it still sees the
	 * jump/fire press. */
	if (pm->ps->eFlags & EF_VG_PLAYDEAD)
	{
		pm->cmd.forwardmove = 0;
		pm->cmd.rightmove   = 0;
		pm->cmd.upmove      = 0;
		pm->cmd.doubleTap   = 0;
		pm->cmd.wbuttons    = 0;
		pm->cmd.buttons    &= ~(BUTTON_ATTACK | BUTTON_ACTIVATE | BUTTON_SPRINT);
	}

	if (pm->ps->stats[STAT_HEALTH] <= 0)
	{
		pm->tracemask  &= ~CONTENTS_BODY;   // corpses can fly through bodies
		pm->ps->eFlags &= ~EF_ZOOMING;
	}

	if (!pm->activateLean)
	{
		if (pm->cmd.wbuttons & WBUTTON_LEANLEFT && pm->cmd.buttons & BUTTON_ACTIVATE)
		{
			pm->cmd.rightmove = -127;
			pm->cmd.wbuttons ^= WBUTTON_LEANLEFT;
		}
		else if (pm->cmd.wbuttons & WBUTTON_LEANRIGHT && pm->cmd.buttons & BUTTON_ACTIVATE)
		{
			pm->cmd.rightmove = 127;
			pm->cmd.wbuttons ^= WBUTTON_LEANRIGHT;
		}
	}

	// make sure walking button is clear if they are running, to avoid
	// proxy no-footsteps cheats
	if (abs(pm->cmd.forwardmove) > 64 || abs(pm->cmd.rightmove) > 64)
	{
		pm->cmd.buttons &= ~BUTTON_WALKING;
	}

	// set the talk balloon flag
	if (pm->cmd.buttons & BUTTON_TALK)
	{
		pm->ps->eFlags |= EF_TALK;
	}
	else
	{
		pm->ps->eFlags &= ~EF_TALK;
	}

	// set the firing flag for continuous beam weapons

	pm->ps->eFlags &= ~(EF_FIRING | EF_ZOOMING);

	if ((pm->cmd.wbuttons & WBUTTON_ZOOM) && pm->ps->stats[STAT_HEALTH] >= 0 && !pm->ps->weaponDelay && pm->ps->weaponstate == WEAPON_READY)
	{
		if (pm->ps->stats[STAT_KEYS] & (1 << INV_BINOCS))               // binoculars are an inventory item (inventory==keys)
		{
			// don't allow binocs:
			if (!(GetWeaponTableData(pm->ps->weapon)->type & (WEAPON_TYPE_SCOPED | WEAPON_TYPE_SET)) &&  // if using the sniper scope or set weapon
			    !BG_PlayerMounted(pm->ps->eFlags) &&                    // or if mounted on a weapon
			    !(pm->ps->eFlags & EF_PRONE_MOVING) &&                  // when prone moving
			    !pm->ps->grenadeTimeLeft)                               // if in the middle of throwing grenade
			{
				pm->ps->eFlags |= EF_ZOOMING;
			}
		}
	}

	if (!(pm->ps->pm_flags & PMF_RESPAWNED) &&
	    ((pm->ps->pm_type != PM_INTERMISSION) && (pm->ps->pm_type != PM_NOCLIP)))
	{
		// check for ammo
		if (PM_WeaponAmmoAvailable(pm->ps->weapon))
		{
			// check if zooming
			// Let's use the same flag we just checked above, Ok?
			if (!(pm->ps->eFlags & EF_ZOOMING))
			{
				if (pm->ps->leanf == 0.f)
				{
					if (pm->ps->weaponstate == WEAPON_READY || pm->ps->weaponstate == WEAPON_FIRING)
					{
						// all clear, fire!
						if ((pm->cmd.buttons & BUTTON_ATTACK) && !(pm->cmd.buttons & BUTTON_TALK))
						{
							pm->ps->eFlags |= EF_FIRING;
						}
					}
				}
			}
		}
	}

	if (pm->ps->pm_flags & PMF_RESPAWNED)
	{
		// clear the respawned flag if attack button are cleared
		// don't clear if a weapon change is needed to prevent early weapon change
		if (pm->ps->stats[STAT_HEALTH] > 0 &&
		    !(pm->cmd.wbuttons & WBUTTON_RELOAD) &&
		    !(pm->cmd.buttons & BUTTON_ATTACK) &&  // & (BUTTON_ATTACK /*| BUTTON_USE_HOLDABLE
		    (pm->ps->weapon == pm->cmd.weapon))       // bit hacky, stop the slight lag from client -> server even on locahost, switching back to the weapon you were holding
		                                              // and then back to what weapon you should have, became VERY noticible for the kar98/carbine + gpg40, esp now i've added the
		                                              // animation locking
		{
			pm->ps->pm_flags &= ~PMF_RESPAWNED;
		}

		pm->pmext->extendProneTime = EXTENDEDPRONE_TIME;
	}

	// if talk button is down, dissallow all other input
	// this is to prevent any possible intercept proxy from
	// adding fake talk balloons
	if (pmove->cmd.buttons & BUTTON_TALK)
	{
		// keep the talk button set tho for when the cmd.serverTime > 66 msec
		// and the same cmd is used multiple times in Pmove
		pmove->cmd.buttons     = BUTTON_TALK;
		pmove->cmd.wbuttons    = 0;
		pmove->cmd.forwardmove = 0;
		pmove->cmd.rightmove   = 0;
		pmove->cmd.upmove      = 0;
		pmove->cmd.doubleTap   = 0;
	}

	// moved from engine to this very place
	// no movement while using a static mg42
	if (pm->ps->persistant[PERS_HWEAPON_USE])
	{
		pmove->cmd.forwardmove = 0;
		pmove->cmd.rightmove   = 0;
		pmove->cmd.upmove      = 0;
	}

	// clear all pmove local vars
	Com_Memset(&pml, 0, sizeof(pml));

	// determine the time
	pml.msec = pmove->cmd.serverTime - pm->ps->commandTime;
	if (pml.msec < 1)
	{
		pml.msec = 1;
	}
	else if (pml.msec > 200)
	{
		pml.msec = 200;
	}
	pm->ps->commandTime = pmove->cmd.serverTime;

	// save old org in case we get stuck
	VectorCopy(pm->ps->origin, pml.previous_origin);

	// save old velocity for crashlanding
	VectorCopy(pm->ps->velocity, pml.previous_velocity);

	pml.frametime = pml.msec * 0.001f;

	// update the viewangles
	if (pm->ps->pm_type != PM_FREEZE)     // added PM_FREEZE
	{
		if (!(pm->ps->pm_flags & PMF_LIMBO))
		{
			// added tracemask
			PM_UpdateViewAngles(pm->ps, pm->pmext, &pm->cmd, pm->trace, pm->tracemask);     // modified
			// pmove_fixed - moved update lean out of UpdateViewAngles
			PM_UpdateLean(pm->ps, &pm->cmd, pm);
		}
	}
	AngleVectors(pm->ps->viewangles, pml.forward, pml.right, pml.up);

	if (pm->cmd.upmove < 10)
	{
		// not holding jump
		pm->ps->pm_flags &= ~PMF_JUMP_HELD;
	}

	// decide if backpedaling animations should be used
	if (pm->cmd.forwardmove < 0)
	{
		pm->ps->pm_flags |= PMF_BACKWARDS_RUN;
	}
	else if (pm->cmd.forwardmove > 0 || (pm->cmd.forwardmove == 0 && pm->cmd.rightmove))
	{
		pm->ps->pm_flags &= ~PMF_BACKWARDS_RUN;
	}

	if (pm->ps->pm_type >= PM_DEAD || (pm->ps->pm_flags & (PMF_LIMBO | PMF_TIME_LOCKPLAYER)))
	{
		pm->cmd.forwardmove = 0;
		pm->cmd.rightmove   = 0;
		pm->cmd.upmove      = 0;
	}

	switch (pm->ps->pm_type)
	{
	case PM_SPECTATOR:
		PM_CheckDuck();
		PM_FlyMove();
		PM_DropTimers();
		return;
	case PM_NOCLIP:
		PM_NoclipMove();
		PM_DropTimers();
		return;
	case PM_FREEZE:       // no movement at all
	case PM_INTERMISSION: // no movement at all
		return;
	case PM_NORMAL:
		if (CHECKBITWISE(GetWeaponTableData(pm->ps->weapon)->type, WEAPON_TYPE_MORTAR | WEAPON_TYPE_SET))
		{
			pm->cmd.forwardmove = 0;
			pm->cmd.rightmove   = 0;
			pm->cmd.upmove      = 0;
		}
		break;

	default:
		break;
	}

	// set watertype, and waterlevel
	PM_SetWaterLevel();
	pml.previous_waterlevel = pmove->waterlevel;

	if (!PM_CheckProne())
	{
		PM_CheckDuck();
	}

	// set groundentity
	PM_GroundTrace();

	if (pm->ps->pm_type == PM_DEAD)
	{
		PM_DeadMove();
	}
	else if (CHECKBITWISE(GetWeaponTableData(pm->ps->weapon)->type, WEAPON_TYPE_MG | WEAPON_TYPE_SET))
	{
		if (!(pm->ps->eFlags & EF_PRONE))
		{
			PM_BeginWeaponChange(pm->ps->weapon, GetWeaponTableData(pm->ps->weapon)->weapAlts, qfalse);
#ifdef CGAMEDLL
			cg.weaponSelect             = GetWeaponTableData(pm->ps->weapon)->weapAlts;
			cg.weaponSelectDuringFiring = (pm->ps->weaponstate == WEAPON_FIRING) ? cg.time : 0;
#endif // CGAMEDLL
		}
	}
	else if (GetWeaponTableData(pm->ps->weapon)->type & WEAPON_TYPE_SCOPED)
	{
		if ((pm->ps->weapAnim & ~ANIM_TOGGLEBIT) == WEAP_ALTSWITCHFROM)
		{
			pm->pmext->switchToScopeTime = pm->cmd.serverTime;
		}
		else
		{
			// don't let players run with rifles -- speed 80 == crouch, 128 == walk, 256 == run until player start to don't run
			// but don't unscope due to extra speed while in air, as we may just have slide a step or a slope
			// consider latency implementation from vanilla for quick scope shoot by simulating lantency
			// by adding extra spare time for shooting right after scoping
			// also consider falling from slope for a moment
			if (((!pm->pmext->airTime || (pm->ps->pm_flags & PMF_JUMP_HELD)) && !(pm->cmd.buttons & BUTTON_WALKING)
			     && VectorLength(pm->ps->velocity) > 127 && pm->cmd.serverTime > pm->pmext->switchToScopeTime + 200)
			    || (pm->pmext->airTime && pm->cmd.serverTime > pm->pmext->airTime + 500))
			{
				PM_BeginWeaponChange(pm->ps->weapon, GetWeaponTableData(pm->ps->weapon)->weapAlts, qfalse);
#ifdef CGAMEDLL
				cg.weaponSelect = GetWeaponTableData(pm->ps->weapon)->weapAlts;
#endif // CGAMEDLL
			}
		}
	}
	else if (pm->ps->weapon == WP_SATCHEL_DET)
	{
		if (!(pm->ps->ammoclip[WP_SATCHEL_DET]))
		{
			PM_BeginWeaponChange(WP_SATCHEL_DET, WP_SATCHEL, qtrue);
#ifdef CGAMEDLL
			cg.weaponSelect             = WP_SATCHEL;
			cg.weaponSelectDuringFiring = (pm->ps->weaponstate == WEAPON_FIRING) ? cg.time : 0;
#endif // CGAMEDLL
		}
	}

	// ladders
	PM_CheckLadderMove();

	PM_DropTimers();

	if (pml.ladder)
	{
		PM_LadderMove();
	}
	else if (pm->ps->pm_flags & PMF_TIME_WATERJUMP)
	{
		PM_WaterJumpMove();
	}
	else if (pm->waterlevel > 1)
	{
		// swimming
		PM_WaterMove();
	}
	else if (!(pm->ps->eFlags & EF_MOUNTEDTANK))
	{
		if (pml.walking)
		{
			// walking on ground
			PM_WalkMove();
		}
		else
		{
			// airborne
			PM_AirMove();
		}
	}
	else //if (pm->ps->eFlags & EF_MOUNTEDTANK)
	{
		VectorClear(pm->ps->velocity);

		pm->ps->viewheight = DEFAULT_VIEWHEIGHT;

		BG_AnimScriptAnimation(pm->ps, pm->character->animModelInfo, ANIM_MT_IDLE, qtrue);
	}

	PM_Sprint();

	// set groundentity, watertype, and waterlevel
	PM_GroundTrace();
	PM_SetWaterLevel();

	// footstep events / legs animations
	PM_Footsteps();

	// weapons
	/* VanguardMod v0.14.0: Venom settings + barrel spin, must precede
	 * PM_Weapon (see vg_pm_venom_frame). A no-op for everyone who does
	 * not carry the Venom, i.e. always in cup mode. */
	vg_pm_venom_frame();
	PM_Weapon();

	// entering / leaving water splashes
	PM_WaterEvents();

	if (PM_FIXEDPHYSICS)
	{
		// If fractional part of computed velocity[2] which is based on gravity and frametime
		// is <0.5 then velocity[2] would be rounded up
		// add that fractional part to velocity[2] scaled by client real frametime
		// halt if not going fast enough (0.5 units/sec)
		if (VectorLengthSquared(pm->ps->velocity) < 0.25f)
		{
			VectorClear(pm->ps->velocity);
		}
		else
		{
			int   fps = PM_FIXEDPHYSICSFPS;
			float fixedFrametime, fractionalPart, scale, result;

			if (fps > 333)
			{
				fps = 333;
			}
			else if (fps < 30)
			{
				fps = 30;
			}

			fixedFrametime = (int)(1000.0f / fps) * 0.001f;
			fractionalPart = pm->ps->gravity * fixedFrametime;
			fractionalPart = rint(fractionalPart) - fractionalPart;

			if (fractionalPart < 0)
			{
				scale  = fixedFrametime / pml.frametime;
				result = Q_fabs(fractionalPart) / scale;

				if (Q_fabs(pm->ps->velocity[2] - pml.previous_velocity[2]) > result)
				{
					pm->ps->velocity[2] += result;
				}
			}
		}
	}
	else
	{
		// snap some parts of playerstate to save network bandwidth
		trap_SnapVector(pm->ps->velocity);
	}

	pm->ps->stats[STAT_SPRINTTIME] = pm->pmext->sprintTime;
	pm->ps->ammo[WP_DUMMY_MG42]    = pm->pmext->weapHeat[WP_DUMMY_MG42];
}

/**
 * @brief Can be called by either the server or the client
 * @param[in] pmove
 * @return
 */
int Pmove(pmove_t *pmove)
{
	int msec;
	int finalTime = pmove->cmd.serverTime;
	int gravity   = pmove->ps->gravity;

	if (finalTime < pmove->ps->commandTime)
	{
		return 0;   // should not happen
	}

	if (finalTime > pmove->ps->commandTime + 1000)
	{
		pmove->ps->commandTime = finalTime - 1000;
	}

	pmove->ps->pmove_framecount = (pmove->ps->pmove_framecount + 1) & ((1 << PS_PMOVEFRAMECOUNTBITS) - 1);

	pm = pmove;

	// chop the move up if it is too long, to prevent framerate
	// dependent behavior
	while (pmove->ps->commandTime != finalTime)
	{
		msec = finalTime - pmove->ps->commandTime;

		if (pmove->pmove_fixed)
		{
			if (msec > pmove->pmove_msec)
			{
				msec = pmove->pmove_msec;
			}
		}
		else
		{
			// this was 66 (15fps), but I've changed it to
			// 50 (20fps, max rate of mg42) to alleviate some of the
			// framerate dependency with the mg42.
			// in reality, this should be split according to sv_fps,
			// and pmove() shouldn't handle weapon firing
			if (msec > 50)
			{
				msec = 50;
			}
		}
		pmove->cmd.serverTime = pmove->ps->commandTime + msec;

		pmove->ps->gravity = gravity;
		PM_AdjustAimSpreadScale();
		PmoveSingle(pmove);

		if (pmove->ps->pm_flags & PMF_JUMP_HELD)
		{
			pmove->cmd.upmove = 20;
		}
	}

	if ((pm->ps->stats[STAT_HEALTH] <= 0 || pm->ps->pm_type == PM_DEAD) && (pml.groundTrace.surfaceFlags & SURF_MONSTERSLICK))
	{
		return (pml.groundTrace.surfaceFlags);
	}
	else
	{
		return 0;
	}
}

/**
 * @brief Used to calculate player movement for g_skipCorrection.
 *
 *  Before calling PmovePredict() the following player state
 *  values should be backed up and then restored after the
 *  new values have been copied to the entity state.
 *
 *  PM_GroundTrace() and friends modify
 *      ps->groundEntityNum
 *      ps->pm_flags
 *      ps->pm_time
 *      ps->eFlags
 *
 *  PM_StepSlideMove() and friends modify
 *      ps->origin
 *      ps->velocity
 *
 * @param[in] pmove
 * @param[in] frametime
 */
void PmovePredict(pmove_t *pmove, float frametime)
{
	pm = pmove;
	Com_Memset(&pml, 0, sizeof(pml));
	pml.frametime = frametime;
	PM_GroundTrace();

	// don't bother to figure out gravity if already on the ground
	//      or moving on a ladder.
	if (pml.groundPlane || (pm->ps->pm_flags & PMF_LADDER))
	{
		PM_StepSlideMove(qfalse);
	}
	else
	{
		PM_StepSlideMove(qtrue);
	}
}

/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke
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
 * g_vanguard.h — VanguardMod server-side feature module entry points.
 *
 * Master header for VanguardMod-specific qagame extensions that sit on
 * top of the imported ETLegacy SDK. Anything Vanguard-only (dev mode,
 * future hitbox tuning, future movement tweaks, ...) declares its
 * public surface here under a vg_<Subsystem>_<Func> namespace so the
 * upstream-resync diff stays compact and readable.
 *
 * Subsystem prefixes in use / reserved:
 *   vg_DevMode_*    server-controlled developer/debug visualisation
 *   vg_Hitbox_*     multi-region hitbox: per-region damage, strict mode,
 *                   VG_DIAG diagnostics (g_combat.c is the caller)
 *   vg_Netcode_*    cup / public / custom netcode preset at map start
 *   vg_Fun_*        cup-vs-fun master switch and the vg_fun_* sub-cvars
 *   vg_Movement_*   (reserved, unused) movement / strafe tweaks
 *
 * Movement code shared with cgame (bg_pmove.c) cannot call into this
 * module; it reads vg_fun values through its own helpers there, see
 * the vg_fun section at the end of this header.
 *
 * Conventions:
 *   - One vg_<Subsystem>_Init / _Shutdown / _OnFrame triple per subsystem.
 *   - Cvars owned by a subsystem are registered in its _Init.
 *   - All transitions and admin-visible warnings go through G_Printf.
 */

#ifndef VANGUARD_G_VANGUARD_H
#define VANGUARD_G_VANGUARD_H

#include "../qcommon/q_shared.h"
#include "bg_public.h"   /* animScriptImpactPoint_t for vg_Hitbox_*. */

/* ------------------------------------------------------------------ */
/* Dev mode — hitbox / bullet visualisation gated by vanguard_dev.    */
/* ------------------------------------------------------------------ */

/**
 * @brief Register the vanguard_dev cvar and reset internal state.
 *        Call once per map from G_InitGame, after WG_Init.
 */
void vg_DevMode_Init(void);

/**
 * @brief Restore any cvars dev mode took ownership of and clear state.
 *        Call once per map from G_ShutdownGame.
 */
void vg_DevMode_Shutdown(void);

/**
 * @brief Detect vanguard_dev transitions, drive the periodic admin
 *        reminder, and emit the public-server warning. Cheap; safe to
 *        call every frame.
 *
 * @param[in] leveltime  level.time at the point of the call
 */
void vg_DevMode_OnFrame(int leveltime);

/* ------------------------------------------------------------------ */
/* Multi-box hitbox — bridge between the BONE_HITTESTS pipeline       */
/* (activated in Phase 6.0) and VanguardMod's per-region damage       */
/* multiplier configuration. All functions below are implemented;     */
/* G_Damage in g_combat.c applies the multiplier and the strict-mode  */
/* reject (Phase 6.1, hardened in v0.4.3 / Phase 7.0 / Phase 8.0).    */
/* ------------------------------------------------------------------ */

/**
 * @brief Register the 11 vanguard_hitbox_* / vanguard_dmg_* cvars
 *        and reset internal state. Call once per map from G_InitGame.
 */
void vg_Hitbox_Init(void);

/**
 * @brief Returns qtrue iff vanguard_hitbox_mode >= 1, i.e. the
 *        multi-box damage path is active for this map. CVAR_LATCH
 *        on the underlying cvar means the result is stable for
 *        the map lifetime; cheap to call from a hot path.
 */
qboolean vg_Hitbox_IsActive(void);

/**
 * @brief Returns qtrue iff vanguard_hitbox_debug is non-zero. Gates
 *        the per-trace VG_DIAG server-log print in g_combat.c.
 *        Cheap; safe to call from the damage hot path.
 */
qboolean vg_Hitbox_DebugActive(void);

/**
 * @brief Returns qtrue iff vanguard_hitbox_strict is non-zero —
 *        i.e. shots that pass the engine's broad-phase player AABB
 *        but fail to land in any of the multi-region capsules
 *        defined by human_base.hit must be REJECTED rather than
 *        falling through to the legacy chain (which would credit
 *        them as ordinary body shots with full damage).
 *
 *        v0.4.3 default 1: strict on. AABB tolerance can be ~6 units
 *        wider than the visible mesh in some poses, and the legacy
 *        fallback turning that tolerance into damage is not a
 *        behaviour competitive players want. Cup admins or anyone
 *        wanting byte-identical legacy behaviour can flip it to 0.
 *
 *        Only meaningful when vg_Hitbox_IsActive() is qtrue and the
 *        weapon's MOD has isHeadshot set; non-headshot weapons
 *        (explosives etc.) skip the multi-region branch entirely
 *        and are not affected by strict mode.
 */
qboolean vg_Hitbox_StrictMode(void);

/**
 * @brief Test-and-clear the manual VG_DIAG_DUMP trigger cvar
 *        (vanguard_diag_dump). Returns qtrue exactly once after an
 *        admin sets the cvar to 1; subsequent calls return qfalse
 *        until the cvar is set again. Phase 7.0.1 capsule recon
 *        (v0.5.2-rc3+); supplements the existing
 *        vanguard_hitbox_debug 0->1 transition re-arm path.
 *
 *        Implementation: reads cvar, returns qtrue + writes "0"
 *        back via trap_Cvar_Set if non-zero; qfalse otherwise. The
 *        write is fast and the cvar isn't ARCHIVE, so no map.cfg
 *        churn either. Safe to call from the damage hot path.
 */
qboolean vg_Hitbox_ConsumeDiagDumpRequest(void);

/**
 * @brief Returns qtrue if the given means-of-death is a self / non-
 *        bullet damage source — falldamage, drowning, lava, crush,
 *        suicide, trigger_hurt, telefrag. These callers pass
 *        `point=NULL` to G_Damage (g_active.c:170/191/1014, lots of
 *        g_props.c / g_mover.c sites), and the multi-region capsule
 *        trace has no meaningful "impact point" for them anyway.
 *        Phase 8.0 v0.5.2.2 SIGSEGV fix.
 *
 *        Used by the multi-region branch entry gate in g_combat.c
 *        as defense-in-depth alongside an explicit `point != NULL &&
 *        attacker != NULL && attacker->client != NULL` check. The
 *        explicit pointer checks alone prevent the crash; this
 *        predicate documents the intent ("multi-region semantics
 *        don't apply to self-damage") and catches future call sites
 *        that might pass non-NULL placeholder points for these MODs.
 */
qboolean vg_Hitbox_IsSelfDamageMod(meansOfDeath_t mod);

/**
 * @brief Phase 13 (v0.7.2.1): splash-damage MOD detection. Returns
 *        qtrue for explosion-origin MODs (grenades, Panzerfaust,
 *        rifle-grenades, dynamite, satchel, mortar, airstrike,
 *        landmines). Used by g_combat.c strict-rejection bypass at
 *        line ~2040 — splash hits resolve to IMPACTPOINT_UNUSED
 *        because the explosion centre is outside the player volume,
 *        and would otherwise be rejected by strict-mode → 0 damage.
 *        Distinct from vg_Hitbox_IsSelfDamageMod (Phase 8.0a) which
 *        handles MODs with NULL points filtered earlier.
 */
qboolean vg_Hitbox_IsSplashMod(meansOfDeath_t mod);

/**
 * @brief Phase 13 combined predicate — true if the MOD should bypass
 *        the strict-mode capsule rejection. Currently
 *        IsSelfDamageMod || IsSplashMod. Future MOD-class bypass
 *        additions should extend this helper.
 */
qboolean vg_Hitbox_IsBypassMod(meansOfDeath_t mod);

/**
 * @brief Tear down. No-op currently — vmCvars have module lifetime.
 *        Call once per map from G_ShutdownGame for symmetry / hook
 *        point for any future teardown.
 */
void vg_Hitbox_Shutdown(void);

/**
 * @brief Damage multiplier for a hit-area's impactpoint. Returns the
 *        registered cvar value for the region, falling back to
 *        vanguard_dmg_default for IMPACTPOINT_UNUSED / out-of-range.
 *
 * @param[in] impactpoint  resolved impactpoint from mdx_hit_test
 * @return    multiplier in [0, infinity); 1.0 == no scaling
 *
 * @note Phase 6.1.1 stub returns 1.0f unconditionally.
 */
float vg_Hitbox_DamageMultiplierFor(animScriptImpactPoint_t impactpoint);

/**
 * @brief Coarse hit-region category (HR_HEAD / HR_ARMS / HR_BODY /
 *        HR_LEGS), suitable for direct use with the existing
 *        hitRegions[] stats array. Returns HR_NUM_HITREGIONS as
 *        the "no/unknown region" sentinel for IMPACTPOINT_UNUSED.
 *
 * @note  Mapping (Phase 6.1.2):
 *          HR_HEAD <- HEAD
 *          HR_BODY <- CHEST, GUT, GROIN
 *          HR_ARMS <- SHOULDER_L/R
 *          HR_LEGS <- KNEE_L/R, LEGS
 */
hitRegion_t vg_Hitbox_RegionFor(animScriptImpactPoint_t impactpoint);

/**
 * @brief Display name for an impactpoint, suitable for log lines and
 *        future stats output. Returned string is statically allocated.
 *
 * @note Phase 6.1.1 stub returns "unknown".
 */
const char *vg_Hitbox_RegionName(animScriptImpactPoint_t impactpoint);

/* ------------------------------------------------------------------ */
/* Netcode profile — cup-vs-public preset surface.                    */
/*                                                                    */
/* Phase 7.2: introduces vanguard_netcode_profile, a CVAR_LATCH cvar  */
/* whose value at G_InitGame time decides whether to apply a "cup"    */
/* preset (bumps sv_fps to 40, asserts g_antilag/g_antiwarp on),      */
/* leave engine defaults alone ("public"), or hand the wheel back     */
/* entirely to the admin's server.cfg ("custom").                     */
/* ------------------------------------------------------------------ */

/**
 * @brief Register the vanguard_netcode_profile cvar and apply the
 *        chosen profile's overrides exactly once per map. Call from
 *        G_InitGame, after the engine has finished its own cvar
 *        registration so trap_Cvar_Set on sv_fps actually takes
 *        effect on hosts that allow it.
 */
void vg_Netcode_Init(void);

/**
 * @brief Tear down for symmetry with Init. No-op currently —
 *        vmCvars are static. Call from G_ShutdownGame.
 */
void vg_Netcode_Shutdown(void);

/**
 * @brief Returns the active profile name as a literal string:
 *        "cup", "public", or "custom". No callers yet; meant for a
 *        future HUD / disclaimer line that shows the profile
 *        (Phase 7.4).
 */
const char *vg_Netcode_ProfileName(void);

/* ------------------------------------------------------------------ */
/* vg_fun mode + helper API (Phase 9.0 foundation, v0.7.0).           */
/*                                                                    */
/* Master-switch + helper API for cup-orthodox vs fun-public modes.   */
/* Features gated by it: falldamage (v0.7.1, Tier 2 v0.7.3),          */
/* double-jump (v0.7.2), fast-reload (v0.7.4), throwing knives        */
/* (v0.9.0) and the feature pack in g_vg_funmods.c (shove, goomba,    */
/* weapon wars, headshot-only, instagib, infinite sprint, low         */
/* gravity, regeneration, knockback, body dragging). Full list and    */
/* defaults: docs/VG_FUN_MODE.md.                                     */
/*                                                                    */
/* The master cvar `vg_fun` is registered through gameCvarTable in    */
/* g_cvars.c (CVAR_LATCH | CVAR_ARCHIVE | CVAR_SERVERINFO, default 0).*/
/* ------------------------------------------------------------------ */

extern vmCvar_t vg_fun;

/**
 * @brief Initialise the vg_fun subsystem. Reads vg_fun.integer (set
 *        from cvarTable), emits the boot-line (`VG_Fun: mode=...`).
 *        Call from G_InitGame AFTER vg_Netcode_Init so the mode line
 *        appears in chronological log order with the other VG_*
 *        subsystem boot lines.
 */
void vg_Fun_Init(void);

/**
 * @brief Publish the vg_fun values that bg_pmove.c needs into the
 *        CS_VG_FUN configstring, as raw cvar strings in an info
 *        string. cgame runs the same pmove code for prediction and
 *        reads them from there; without it the client would predict
 *        cup behaviour and snap back on every double-jump or reload.
 *
 *        Why a dedicated configstring: CS_SERVERINFO overflowed in
 *        v0.7.2.1/.2 once the sub-cvars were added to it.
 *
 *        Sends only when the string changed, so calling it every
 *        frame (G_RunFrame) is cheap. vg_Fun_Init resets the cache so
 *        a new map always publishes once. A new key for cgame goes
 *        into s_vg_fun_cs_keys[] in g_vanguard.c.
 */
void vg_Fun_UpdateConfigstring(void);

/**
 * @brief Print the full vg_fun status (mode + registered features +
 *        per-feature cup-defaults). Backs the `vg_status` server
 *        console command. Mirror of WG_PrintStartupBanner in spirit
 *        but renders the registry table instead of a fixed banner.
 */
void vg_Fun_PrintStatus(void);

/**
 * @brief Helper API — Strategy C lock-mechanism (Phase 9.0 audit §1).
 *        Every qagame read of a `vg_fun_*` cvar goes through these
 *        helpers, never `.integer` / `.value` directly, so cup mode
 *        cannot leak a tuned value. Not yet enforced by CI (TODO in
 *        ci.yml); reviewers check it.
 *
 *        Exception: bg_pmove.c is also compiled into cgame and cannot
 *        call these. It uses its own vg_pm_cvar_int / vg_pm_fun_float
 *        with the same contract (cup default unless vg_fun=1), reading
 *        cvars on the server and CS_VG_FUN on the client.
 *
 *        Returns the cup_default if vg_fun=0; the cvar value if
 *        vg_fun=1. The cvar is registered with the engine on each read
 *        (cheap; the engine dedups), so ad-hoc lookups work without
 *        vg_Fun_RegisterCvar, but registered cvars show up in
 *        vg_status.
 */
int   vg_Fun_GetInt(const char *cvar_name, int cup_default);
float vg_Fun_GetFloat(const char *cvar_name, float cup_default);

/**
 * @brief String variant of the helper API (first user:
 *        vg_fun_weaponwar, whose value is a mode name). Copies the cup
 *        default into buf when vg_fun=0, the cvar string otherwise.
 */
void vg_Fun_GetString(const char *cvar_name, const char *cup_default, char *buf, int bufsize);

/**
 * @brief Pattern γ — feature self-registration. Subsystems call this
 *        at their own Init time to register a sub-cvar with the
 *        introspection registry. Pre-registers the cvar with the
 *        engine using the supplied default + flags so admins can
 *        `\set vg_fun_<feature>_<param> X` immediately.
 *        All registrations live in vg_Fun_Init; the call is idempotent
 *        across map restarts (Phase 13b, v0.7.2.2).
 */
void vg_Fun_RegisterCvar(const char *name, const char *cup_default, int cvar_flags);

/**
 * @brief qtrue if name was registered through vg_Fun_RegisterCvar on this
 *        map start. Used by the map-settings glue to warn about a
 *        whitelist entry without a registered cvar (a typo).
 */
qboolean vg_Fun_IsRegistered(const char *name);

/**
 * @brief Mode query — fast path for log-line tagging and similar
 *        hot uses. Equivalent to `(vg_fun.integer != 0)` but reads
 *        more cleanly at call sites.
 */
qboolean vg_Fun_IsActive(void);

/**
 * @brief Returns the active mode name as a literal string: "cup"
 *        (vg_fun=0) or "fun" (vg_fun=1). Used by stats log-tagging
 *        sites in g_combat.c / g_client.c / g_main.c so future
 *        leaderboard endpoints can bucket events per mode.
 */
const char *vg_Fun_ModeString(void);

/**
 * @brief The value of a vg_fun_* cvar as the game should use it right
 *        now: the map setting (see below) when one applies, otherwise
 *        the raw cvar string. Does NOT apply the cup lock itself; the
 *        callers (vg_Fun_UpdateConfigstring and bg_pmove.c's server
 *        branch) check vg_fun separately, exactly as they did with the
 *        raw cvar. bg_pmove.c declares it itself (it does not include
 *        this header), so keep the signature in sync there.
 */
void vg_Fun_EffectiveString(const char *cvar_name, char *buf, int bufsize);

/* ------------------------------------------------------------------ */
/* Fun-mode map settings — "for mappers" (g_vg_funmap.c,              */
/* g_vg_funmap_core.c). A map suggests fun settings via worldspawn    */
/* keys "vg_fun_*" or a sidecar maps/<mapname>.vgfun; they override   */
/* the operator's cvars for that map only while vg_fun 1 and          */
/* vg_fun_mapsettings 1, without ever writing a cvar. Docs:           */
/* docs/VG_FUN_MODE.md "For mappers".                                 */
/* ------------------------------------------------------------------ */

/** Operator switch, registered in g_cvars.c (default 1, CVAR_ARCHIVE). */
extern vmCvar_t vg_fun_mapsettings;

/**
 * @brief Start a new map's settings: clear the table and collect the
 *        whitelisted "vg_fun_*" keys of the worldspawn entity. Call from
 *        SP_worldspawn, while level.spawnVars holds the worldspawn keys.
 */
void vg_FunMap_CollectWorldspawn(void);

/**
 * @brief Read maps/<mapname>.vgfun (sidecar wins over worldspawn for
 *        the same key), remember the operator's cvar values as the
 *        baseline and log one line with what was applied or why it was
 *        ignored. Call from vg_Fun_Init after all vg_fun_* cvars are
 *        registered (G_InitGame runs it after the entities are spawned).
 */
void vg_FunMap_Finish(void);

/**
 * @brief If a map setting applies to cvar_name right now, copy its value
 *        into buf and return qtrue. Applies only with vg_fun 1 and
 *        vg_fun_mapsettings 1. If the operator changed that cvar during
 *        the map (value differs from the baseline taken at map start),
 *        the operator wins: the map setting is dropped for the rest of
 *        the map and one line is logged.
 */
qboolean vg_FunMap_Lookup(const char *cvar_name, char *buf, int bufsize);

/**
 * @brief ", "-separated short description of the map settings that
 *        currently apply ("weapon war sniper, gravity 400"), "" if none.
 */
void vg_FunMap_Describe(char *buf, int bufsize);

/**
 * @brief Map settings exist for this map but are not applied because
 *        the operator set vg_fun_mapsettings 0 (for /vg_funinfo).
 */
qboolean vg_FunMap_IgnoredByOperator(void);

/* ------------------------------------------------------------------ */
/* Throwing knives — fun-mode feature (g_vg_throwknife.c).            */
/* Gated by vg_fun 1 + vg_fun_throwknives 1, see docs/VG_FUN_MODE.md. */
/* ------------------------------------------------------------------ */

struct gentity_s;   /* g_local.h's gentity_t; this header does not pull g_local.h */

/**
 * @brief Precache the knife models for the projectile. Called by
 *        vg_Fun_Init on every map start; does nothing in cup mode.
 */
void vg_ThrowKnife_Init(void);

/**
 * @brief Handler of the client command `vg_throwknife` (aCommandInfo
 *        table in g_cmds_ext.c, hence the table's signature). Validates
 *        everything server-side and throws the held knife.
 */
void vg_ThrowKnife_Cmd(struct gentity_s *ent, unsigned int dwCommand, int value);

/* ------------------------------------------------------------------ */
/* Fun-mode feature pack (g_vg_funmods.c): shove, goomba stomp,       */
/* weapon wars, headshot-only, instagib, infinite sprint, low         */
/* gravity, health/ammo regeneration, knockback, body dragging.       */
/* All gated by vg_fun 1 + the feature's own vg_fun_* cvar; see       */
/* docs/VG_FUN_MODE.md. Every entry point is a no-op (or returns the  */
/* stock value) while the feature is off, so the call sites in        */
/* upstream code stay byte-identical in behaviour on cup servers.     */
/* ------------------------------------------------------------------ */

struct gclient_s;   /* g_local.h's gclient_t */

/* Weapon-war modes (vg_weaponwar_t) and their table live in the
 * SDK-free bg_vg_funwar.h since v0.14.0: cgame's pmove and the admin
 * command need exactly the same list (see that header for why). */
#include "bg_vg_funwar.h"

/** Result of vg_FunShove_Mode, see G_PushPlayer (g_cmds.c). */
#define VG_SHOVE_STOCK 0   /* feature off: stock g_shove rules        */
#define VG_SHOVE_FUN   1   /* feature on: use the returned parameters */
#define VG_SHOVE_BLOCK 2   /* feature on, but this shove is refused   */

/**
 * @brief Re-read all pack cvars (through the vg_Fun_Get* helpers) into
 *        a module cache. Called once per server frame from G_RunFrame
 *        and from vg_Fun_Init, so the per-client hot paths below never
 *        touch the cvar system themselves.
 */
void vg_FunMods_Refresh(void);

/** @brief Parsed vg_fun_weaponwar (VG_WW_NONE in cup mode). */
vg_weaponwar_t vg_FunWeaponWar_Mode(void);

/**
 * @brief Weapon wars: give the spawn loadout. Called by
 *        SetWolfSpawnWeapons right after the knife; returns qtrue when it
 *        handled the rest of the loadout (the caller then returns), qfalse
 *        when no weapon war is on (stock loadout continues).
 */
qboolean vg_FunWeaponWar_SpawnWeapons(struct gclient_s *client);

/**
 * @brief The loadout of one war mode (v0.16.0, for Hide 'n Seek): like
 *        vg_FunWeaponWar_SpawnWeapons but with the mode given and the
 *        class tools optional. qfalse (nothing given) for VG_WW_NONE or a
 *        spectator.
 */
qboolean vg_FunWeaponWar_GiveMode(struct gclient_s *client, int warMode, qboolean classTools);

/**
 * @brief Weapon wars: may every class call artillery with the
 *        binoculars right now (binocular war)? Hooked into the two
 *        field-ops checks of FireWeapon / Weapon_Artillery (g_weapon.c);
 *        pmove has the same rule for prediction (bg_pmove.c).
 */
qboolean vg_FunWeaponWar_AnyArtillery(void);

/**
 * @brief Pliers war: the pliers hurt enemies. Called first in
 *        Weapon_Engineer; returns qtrue when an enemy was in reach (the
 *        stock pliers code is then skipped for this frame).
 */
qboolean vg_FunWeaponWar_Pliers(struct gentity_s *ent);

/**
 * @brief Smoke war: choking smoke. Called from weapon_smokeBombExplode
 *        on every think of a smoke cloud.
 */
void vg_FunWeaponWar_SmokeTick(struct gentity_s *smoke);

/**
 * @brief Weapon wars, once per server frame (G_RunFrame, after the
 *        clients ran): the faster charge bar (vg_fun_weaponwar_charge).
 */
void vg_FunWeaponWar_Frame(void);

/* ------------------------------------------------------------------ */
/* Fun cameras, server half (g_vg_fun_cams.c, v0.14.0): the PVS portal */
/* that sends the own projectile / the killer to the client.           */
/* ------------------------------------------------------------------ */

/** @brief Forget all camera state (map start, from vg_Fun_Init). */
void vg_FunCams_Init(void);

/** @brief Remember the killer for the killer cam (player_die). */
void vg_FunCams_PlayerDie(struct gentity_s *self, struct gentity_s *attacker);

/** @brief Point / clear the camera portals (G_RunFrame, end). */
void vg_FunCams_Frame(void);

/**
 * @brief Shove: decide how G_PushPlayer behaves. Fills *velocity (push
 *        speed in units/s) and *cooldownMs for VG_SHOVE_FUN.
 */
int vg_FunShove_Mode(struct gentity_s *shover, struct gentity_s *victim, int *velocity, int *cooldownMs);

/**
 * @brief Goomba stomp: call after the client's Pmove with the ground
 *        entity and vertical velocity from before it.
 */
void vg_FunGoomba_Check(struct gentity_s *ent, int preGroundEntityNum, float preVelocityZ);

/**
 * @brief Damage scaling before hit-region handling (weapon-war damage
 *        multiplier). Returns the new damage.
 */
int vg_FunDamage_Scale(struct gentity_s *targ, struct gentity_s *attacker, int mod, int take);

/**
 * @brief Damage rules after hit-region classification (headshot-only,
 *        instagib). hr is the hitRegion_t G_Damage determined
 *        (HR_HEAD for a headshot). May zero *knockback. Returns the new
 *        damage.
 */
int vg_FunDamage_Final(struct gentity_s *targ, struct gentity_s *attacker, int mod, int take, int hr, int *knockback);

/** @brief Knockback multiplier, 1.0 when off. */
float vg_FunKnockback_Scale(void);

/** @brief Player gravity scale, 1.0 when off. */
float vg_FunLowGrav_Scale(void);

/**
 * @brief Base gravity for players: vg_fun_gravity (clamped 100..1600)
 *        when set, else stockGravity (= g_gravity). vg_FunLowGrav_Scale
 *        is multiplied on top by the caller (ClientThink_real).
 */
float vg_FunGravity_Base(float stockGravity);

/**
 * @brief Per-client fun-mode work once per ClientThink: health and
 *        ammo regeneration.
 */
void vg_FunMods_ClientThink(struct gentity_s *ent);

/**
 * @brief Body dragging: called every frame while +activate is held
 *        (Cmd_Activate2_f). Returns qtrue when the player is dragging,
 *        so the stock activate handling is skipped for that frame.
 */
qboolean vg_FunDrag_Activate(struct gentity_s *ent);

/** @brief Body dragging: +activate released, let go of the body. */
void vg_FunDrag_Release(struct gentity_s *ent);

/**
 * @brief Print the list of active pack features. ent NULL = server
 *        console (vg_status), otherwise to that client's console.
 */
void vg_FunMods_PrintActive(struct gentity_s *ent);

/** @brief Client command `vg_funinfo` (command table in g_cmds_ext.c). */
void vg_FunInfo_Cmd(struct gentity_s *ent, unsigned int dwCommand, int value);

/**
 * @brief ClientBegin hook: tell a joining human which fun features are
 *        on (one console line, only when at least one is active).
 */
void vg_FunMods_ClientBegin(struct gentity_s *ent);

/* ------------------------------------------------------------------ */
/* Account linking — /vg_link CODE (g_vg_link.c, g_vg_link_core.c).   */
/* Publishes hashed link requests in the serverinfo key vg_link for   */
/* the vanguardmod.com getstatus poller; contract in                  */
/* g_vg_link_core.h. Switch: vg_link_enable (g_cvars.c).              */
/* ------------------------------------------------------------------ */

/* Registered through gameCvarTable in g_cvars.c (default 1, archive). */
extern vmCvar_t vg_link_enable;

/**
 * @brief Register the serverinfo key vg_link and re-adopt the requests
 *        that were pending when the previous map ended (the cvar keeps
 *        its value across the module reload; the lifetimes restart).
 *        Call once per map from G_InitGame, after G_RegisterCvars.
 */
void vg_Link_Init(int levelTime);

/**
 * @brief Expire old requests (120 s) and clear everything when
 *        vg_link_enable was switched off. Cheap when nothing is
 *        pending. Call every server frame from G_RunFrame.
 */
void vg_Link_Frame(int levelTime);

/**
 * @brief Write the games.log line `VG_Player: client=<n> guid=<hash|bot|->
 *        team=<axis|allies|spectator>` for one connected client (contract
 *        in g_vg_link_core.h). Called from ClientBegin; vg_Link_Frame
 *        also writes it for every client at the start of the
 *        intermission. Lets stats shippers tie a client slot to the
 *        website's players.guid without the raw cl_guid.
 */
void vg_Link_LogPlayer(struct gentity_s *ent);

/**
 * @brief Handler of the client command `vg_link CODE` (aCommandInfo
 *        table in g_cmds_ext.c, hence the table's signature).
 */
void vg_Link_Cmd(struct gentity_s *ent, unsigned int dwCommand, int value);

/* ------------------------------------------------------------------ */
/* Admin system — !commands, levels, local bans (g_vg_admin.c,        */
/* g_vg_admin_cmds.c; SDK-free core g_vg_admin_core.c). Design and    */
/* file formats: docs/ADMIN.md. Cvars registered in g_cvars.c.        */
/* ------------------------------------------------------------------ */

extern vmCvar_t vg_admin;
extern vmCvar_t vg_adminlevels;
extern vmCvar_t vg_admindb;
extern vmCvar_t vg_adminlog;
extern vmCvar_t vg_admin_warnexpire;
extern vmCvar_t vg_admin_warnlimit;
extern vmCvar_t vg_admin_historyexpire;
/* v0.16.0 server banners (g_vg_banner.c, docs/ADMIN.md "Server banners"). */
extern vmCvar_t vg_banners;
extern vmCvar_t vg_banners_interval;
extern vmCvar_t vg_banners_order;
extern vmCvar_t vg_banners_file;

/**
 * @brief Load the levels file and the admin database (writing default
 *        levels if the file is missing) and reset the per-slot state.
 *        Call once per map from G_InitGame, after G_RegisterCvars and
 *        BEFORE the engine reconnects the players (ClientConnect).
 */
void vg_Admin_Init(void);

/**
 * @brief Lift timed mutes that ran out (checked once per second).
 *        Call every server frame from G_RunFrame.
 */
void vg_Admin_Frame(int levelTime);

/**
 * @brief Identity, local ban check and mute restore of a connecting
 *        player. Call from ClientConnect after cl_guid is known and
 *        right BEFORE the WolfGuard gate (the two ban sources stay
 *        separate; the local one answers first).
 * @return the refusal text for a locally banned player, else NULL
 */
char *vg_Admin_ClientConnect(int clientNum, qboolean firstTime, qboolean isBot);

/**
 * @brief Greet admins on their first spawn of a connection and keep the
 *        stored admin name current. Call from ClientBegin.
 */
void vg_Admin_ClientBegin(int clientNum);

/** @brief Forget the slot. Call from ClientDisconnect. */
void vg_Admin_ClientDisconnect(int clientNum);

/**
 * @brief Write the database if the name history changed since the last
 *        save (phase 2: history updates are saved lazily, at most once
 *        a minute, and here). Call from G_ShutdownGame.
 */
void vg_Admin_Shutdown(void);

/**
 * @brief Chat hook: run "!command ..." typed in say/say_team/say_buddy.
 * @return qtrue if the text was an admin command (consumed: the caller
 *         must not broadcast it), qfalse for normal chat
 */
qboolean vg_Admin_ChatCommand(struct gentity_s *ent, const char *text);

/**
 * @brief Client console hook for "/!command ...", "/ac <text>" (admin
 *        chat) and "vgadm_list" (admin menu player list). cmd is argv[0].
 * @return qtrue if handled, qfalse if cmd is none of these
 */
qboolean vg_Admin_ClientCommand(struct gentity_s *ent, const char *cmd);

/**
 * @brief Server console / rcon hook: "!command ...", "vg_adm command
 *        ...", "vg_admin_setlevel <player> <level>". cmd is argv[0].
 * @return qtrue if handled
 */
qboolean vg_Admin_ConsoleCommand(const char *cmd);

/* ------------------------------------------------------------------ */
/* Fun group D (agent D): play dead, poison syringes, dog tags, hurt  */
/* speed. Code in g_vg_fun_d.c (glue), g_vg_fun_playdead.c,           */
/* g_vg_fun_poison.c, g_vg_fun_dogtags.c, g_vg_fun_hurtspeed.c, rules */
/* in g_vg_fun_d_core.c. Every hook is a no-op in cup mode (vg_fun 0).*/
/* ------------------------------------------------------------------ */

/** @brief Register the group's vg_fun_* cvars (from vg_Fun_Init). */
void vg_FunD_RegisterCvars(void);

/** @brief Re-read the group's cvars into its cache (from G_RunFrame). */
void vg_FunD_Refresh(void);

/** @brief Append the group's active features to the fun info list
 *         (from vg_FM_BuildActiveList, g_vg_funmods.c). */
void vg_FunD_AddInfo(char *buf, int size);

/**
 * @brief ClientThink_real hook, after ps.speed is set and before Pmove:
 *        play-dead get-up, poison tick, hurt-speed / poison slowdown.
 */
void vg_FunD_PreMove(struct gentity_s *ent, usercmd_t *ucmd);

/** @brief player_die hook: ends play dead and poison, drops a dog tag. */
void vg_FunD_PlayerDie(struct gentity_s *self, struct gentity_s *attacker, int meansOfDeath);

/**
 * @brief Weapon_Syringe hook (g_weapon.c): poisons a living enemy in
 *        front of the medic. qtrue = the shot was handled (stock code
 *        must not run), qfalse = stock revive / heal.
 */
qboolean vg_FunD_Syringe(struct gentity_s *medic);

/**
 * @brief Cure hook: source is VG_POISON_CURE_* (1 health pack from
 *        Pickup_Health, 2 health cabinet from heal_touch, 4 adrenaline
 *        from Weapon_AdrenalineSyringe).
 */
void vg_FunD_PoisonCure(struct gentity_s *ent, int source);

/** @brief ReviveEntity hook: removes the revived player's dog tag. */
void vg_FunD_DogTagRevived(struct gentity_s *ent);

/*
 * Dog tags in the ET player stats (v0.15.0, g_vg_fun_dogtags.c; wire
 * and log formats in bg_vg_dogtags.h). Every hook does nothing while
 * vg_fun_dogtags is not effectively on, so a server without the
 * feature sends exactly the stock data.
 */

/** @brief G_SendScore hook: the "vgdt" companion of sc0/sc1 for the
 *         scoreboard column. */
void vg_FunDT_SendScores(struct gentity_s *ent);

/** @brief Weapon-stats hook: " vgdt <collected> <denied>" to append to a
 *         "ws"/"wws"/"gstats" command about target, or "" (static
 *         buffer, valid until the next call). */
const char *vg_FunDT_WsTail(struct gentity_s *target);

/** @brief G_BuildEndgameStats hook: appends the "Soul Collector" award
 *         triple to the CS_ENDGAME_STATS buffer. */
void vg_FunDT_AppendEndgameAward(char *buffer, int size);

/** @brief Omni-bot hook: qtrue if bots should see ent as dead (play dead). */
qboolean vg_FunD_LooksDead(struct gentity_s *ent);
/* qtrue while the player lies on the ground playing dead (EF_VG_PLAYDEAD,
 * never set in cup mode). Every action a lying player must not do
 * (+activate: shove, kick, uniform/class steal, doors; /vg_drop,
 * /vg_adrenother, knife throws) checks it: pmove only clears the buttons
 * in its own copy of the command, the server-side handlers read the raw
 * one. g_vg_fun_playdead.c. */
qboolean vg_FunPD_IsDown(struct gentity_s *ent);

/** @brief Client commands `vg_playdead` and `vg_dogtags` (g_cmds_ext.c). */
void vg_PlayDead_Cmd(struct gentity_s *ent, unsigned int dwCommand, int value);
void vg_DogTags_Cmd(struct gentity_s *ent, unsigned int dwCommand, int value);

/** @brief Server command `vg_fund_test` (developer 1 only, g_svcmds.c). */
void vg_FunD_TestCmd(void);

/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* Fun mode: explosives & projectiles (g_vg_fun_explosives.c).        */
/* Grenade kicking, party / medpack panzer, rocket physics (speed,    */
/* gravity, guided, homing), shootable projectiles, dynamite fuse and */
/* chain. Every entry point is a no-op in cup mode (vg_fun 0) or when */
/* the feature's own vg_fun_* cvar is off. Docs: docs/VG_FUN_MODE.md. */
/* ------------------------------------------------------------------ */

/** @brief Register the group's vg_fun_* cvars (from vg_Fun_Init). */
void vg_FunB_RegisterCvars(void);

/** @brief Re-read the group's cvars into its cache (every G_RunFrame). */
void vg_FunB_Refresh(void);

/**
 * @brief Append the group's active features to the /vg_funinfo list
 *        (vg_Tr segments, ", "-separated like the pack's own entries).
 */
void vg_FunB_AddInfo(char *buf, int size);

/**
 * @brief +activate (Cmd_Activate2_f, fresh press only): kick a grenade /
 *        canister the player looks at. qtrue = kicked, skip the rest of
 *        the activate handling (shove, uniform stealing) this frame.
 */
qboolean vg_FunB_KickActivate(struct gentity_s *ent);

/**
 * @brief FireWeapon hook right after the weapon's fire function:
 *        party-panzer pattern, medpack panzer, rocket physics. Returns
 *        the projectile to report to Omni-bot (may differ from shot when
 *        the rocket was replaced by a med pack; NULL is allowed).
 */
struct gentity_s *vg_FunB_WeaponFired(struct gentity_s *ent, struct gentity_s *shot);

/**
 * @brief player_die hook (victim still alive at this point): counts
 *        panzer self-kills for vg_fun_panzer_suicides.
 */
void vg_FunB_PlayerDie(struct gentity_s *self, struct gentity_s *attacker, int meansOfDeath);

/**
 * @brief G_RadiusDamage / etpro_RadiusDamage hook: an explosion at
 *        origin. Sets off dynamite nearby (vg_fun_dynamite_chain) and
 *        damages shootable projectiles (vg_fun_vulnerable_splash).
 *        Never explodes anything synchronously (no recursion): it only
 *        schedules detonations for a later think.
 */
void vg_FunB_Explosion(const float *origin, struct gentity_s *inflictor, struct gentity_s *attacker, float damage, float radius);

/**
 * @brief Bullet_Fire_Extended hook: the bullet flew from start to end
 *        (end = where the stock trace stopped). Damages the nearest
 *        shootable projectile on that segment (vg_fun_vulnerable).
 */
void vg_FunB_Bullet(struct gentity_s *attacker, const float *start, const float *end, int damage);

/**
 * @brief Dynamite fuse in milliseconds (G_ArmDynamite): stockMs in cup
 *        mode / with vg_fun_dynamite_time 0, else the configured time.
 */
int vg_FunB_DynamiteFuseMs(int stockMs);

/**
 * @brief G_ArmDynamite: tell the engineer the configured fuse. qfalse =
 *        nothing sent (stock fuse), the caller prints the stock text.
 */
qboolean vg_FunB_DynamiteNotice(struct gentity_s *ent, int fuseMs);
/* Fun: sprees, insanity, gravity, fear, XP (group C, v0.13.0)         */
/* g_vg_fun_insanity.c, g_vg_fun_sprees.c, rules in g_vg_fun_c_core.c   */
/* ------------------------------------------------------------------ */

/** @brief Register the group's vg_fun_* cvars (from vg_Fun_Init). */
void vg_FunC_RegisterCvars(void);
/* g_vg_fun_admin.c: vg_fun_tyranny* cvars of the admin fun commands. */
void vg_FunAdmin_RegisterCvars(void);
/* qtrue while the admin fun commands may run (vg_fun 1 and
 * vg_fun_tyranny 1); for vg_funinfo / vg_status. */
qboolean vg_FunAdmin_On(void);

/** @brief Forget per-map state (from vg_Fun_Init, every map start). */
void vg_FunC_Init(void);

/** @brief Re-read the group's cvars into its cache; per server frame. */
void vg_FunC_Refresh(void);

/** @brief Append the group's active features to the funinfo list. */
void vg_FunC_AddInfo(char *buf, int size);

/** @brief Forget a slot's state (ClientDisconnect). */
void vg_FunC_ClientDisconnect(int clientNum);

/** @brief Per ClientThink of a living player: infinite ammo refill. */
void vg_FunC_ClientThink(struct gentity_s *ent);

/** @brief Instant spawn: may this limbo player respawn now? */
qboolean vg_FunC_InstantSpawn(struct gentity_s *ent);

/** @brief No charge cost: keep this player's charge bar full? */
qboolean vg_FunC_NoCharge(struct gentity_s *ent);

/** @brief Fewer free entity slots than vg_fun_nocharge_reserve. */
qboolean vg_FunC_EntityBudgetLow(void);

/** @brief Crazy gravity: current value, or base when idle. */
float vg_FunC_GravityBase(float base);

/** @brief Damage XP: called by G_Damage before health is taken. */
void vg_FunC_Damage(struct gentity_s *targ, struct gentity_s *attacker, int mod, int take);

/** @brief Skill carry-over: flak jacket / enemy recognition for all. */
qboolean vg_FunC_CarryFlak(void);
qboolean vg_FunC_CarrySpot(void);

/* g_vg_fun_sprees.c (called through the functions above or directly) */
void vg_FunC_SpreesRefresh(void);
void vg_FunC_SpreesInit(void);
void vg_FunC_SpreesClientDisconnect(int clientNum);
void vg_FunC_SpreesAddInfo(char *buf, int size);

/** @brief Kill announcements: one call per real death (player_die). */
void vg_FunC_SpreesPlayerDie(struct gentity_s *self, struct gentity_s *attacker, int meansOfDeath);

/** @brief Revive sprees: after a successful revive (Weapon_Syringe). */
void vg_FunC_SpreesRevive(struct gentity_s *medic, struct gentity_s *revived);

/**
 * @brief Killer info: send "Killed by X (HP, m)" instead of the stock
 *        centre print. qfalse = off, caller sends the stock line.
 */
qboolean vg_FunC_KillerInfo(struct gentity_s *self, struct gentity_s *attacker);

/**
 * @brief Fear: credit a /kill shortly after enemy damage to that enemy.
 *        qtrue = the death was handled, Cmd_Kill_f must return.
 */
qboolean vg_FunC_FearKill(struct gentity_s *ent);

/** @brief rcon "vg_funtest ..." (sv_cheats 1 only): headless test tool. */
void vg_FunC_TestCmd(void);
/* Fun: items & classes (agent A) — g_vg_fun_a.c and g_vg_fun_*.c:    */
/* drop/give items, pick up any weapon, pack throwing, adrenaline     */
/* sharing, class stealing, live uniform stealing. Every hook is a    */
/* no-op while its vg_fun_* toggle is off (always in cup mode).       */
/* ------------------------------------------------------------------ */

/** Register group A's vg_fun_* cvars (vg_Fun_Init, before vg_FunMap_Finish). */
void vg_FunA_RegisterCvars(void);
/** Re-read group A's cvars into its cache (G_RunFrame + vg_Fun_Init). */
void vg_FunA_Refresh(void);
/** Append group A's active features to the /vg_funinfo list. */
void vg_FunA_AddInfo(char *buf, int size);

/** /vg_drop [weapon|nade|clip] (g_vg_fun_drop.c). */
void vg_FunDrop_Cmd(struct gentity_s *ent, unsigned int dwCommand, int value);
/** Team-only window of /vg_drop items; Touch_Item asks before a pickup. */
qboolean vg_FunDrop_CanTouch(struct gentity_s *item, struct gentity_s *other);

/** Extra rule in G_CanPickupWeapon: foreign primaries (vg_fun_pickany). */
qboolean vg_FunPickAny_Allowed(struct gentity_s *ent, weapon_t weapon);
/** Fallback of G_GetPrimaryWeaponForClient*: a held foreign primary. */
weapon_t vg_FunPickAny_HeldPrimary(struct gclient_s *client);
/** SetWolfSpawnWeapons: reset a foreign sess.playerWeapon to the class default. */
void vg_FunPickAny_SpawnFix(struct gclient_s *client);

/** Pack kinds for vg_FunPackThrow_Velocity (same bits as vg_fun_packthrow_packs). */
#define VG_FUN_PACK_HEALTH 1
#define VG_FUN_PACK_AMMO   2
/** Weapon_Medic / Weapon_MagicAmmo: rewrite the pack's throw velocity. */
void vg_FunPackThrow_Velocity(struct gentity_s *ent, int pack, vec3_t velocity);

/** Weapon_AdrenalineSyringe: qtrue = dose went to the teammate aimed at. */
qboolean vg_FunAdren_Fire(struct gentity_s *ent);
/** /vg_adrenother. */
void vg_FunAdren_Cmd(struct gentity_s *ent, unsigned int dwCommand, int value);
/** Cmd_Activate2_f: +activate with the syringe on a teammate. */
qboolean vg_FunAdren_Activate(struct gentity_s *ent);

/** Cmd_Activate2_f: hold +activate on a teammate's body (class steal). */
qboolean vg_FunClassSteal_Activate(struct gentity_s *ent, struct gentity_s *body);
/** Cmd_Activate2_f: hold +activate behind a living enemy (covert ops). */
qboolean vg_FunLiveSteal_Activate(struct gentity_s *ent);
/** G_RunClient: +activate released, a running steal starts over. */
void vg_FunA_ActivateReleased(struct gentity_s *ent);

#endif /* VANGUARD_G_VANGUARD_H */

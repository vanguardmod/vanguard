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
 * g_vanguard.c — VanguardMod server-side feature module.
 *
 * Houses Vanguard-specific qagame extensions, one block per subsystem
 * with its own static state: dev mode, multi-region hitbox, netcode
 * profile and vg_fun. Public API and contracts are documented in
 * g_vanguard.h. Keeping them in one file keeps the upstream-resync
 * diff small.
 *
 * Architectural note: dev mode is server-controlled by design — the
 * 'vanguard_dev' cvar is CVAR_SERVERINFO so cgame learns of it via
 * the configstring, and clients cannot synthesize the authority on
 * their own. The actual hitbox geometry is rendered locally by
 * cgame (src/cgame/cg_vanguard_dev.c) from existing snapshot data;
 * this module only manages the cvar, the sv_cheats lifecycle and
 * the operator banner. No EV_RAILTRAIL or other broadcast traffic
 * is emitted, so dev mode is network-cost free.
 */

#include "g_local.h"
#include "g_vanguard.h"
#include "g_vg_fun_venom.h"   /* fun-mode Venom: cvars, asset check, CS_VG_FUN key */
#include "g_vg_fun_tripmine.h"   /* fun-mode trip mine: cvars, asset summary (v0.15.0) */
#include "g_vg_fun_hns.h"        /* fun-mode Hide 'n Seek: cvars, round state key (v0.16.0) */

/* ================================================================== */
/* Dev mode                                                           */
/* ================================================================== */

/* Reminder cadence: how often (ms) to re-log "DEV MODE ACTIVE" while
 * the toggle is on. 5 minutes matches the requirement so a server
 * left running can't quietly drift in dev mode unnoticed. */
#define VG_DEVMODE_REMINDER_MS  (5 * 60 * 1000)

/* Engine-side master-list cvars probed for the "public server" check.
 * sv_master1..5 are the slots etlded honours for outbound heartbeats. */
#define VG_DEVMODE_MASTER_CVAR_COUNT 5

typedef struct
{
	vmCvar_t devCvar;       /* the vanguard_dev cvar itself */

	qboolean active;        /* current latched state — mirrors devCvar.integer != 0 */
	qboolean stateKnown;    /* false until first OnFrame, prevents bogus 0->? edge */

	int      lastReminderTime;

	/* Saved sv_cheats from the moment we flipped dev mode on, so a
	 * 1->0 transition restores whatever the admin had set manually
	 * before they enabled the master switch. */
	int      savedSvCheats;
} vg_devmode_state_t;

static vg_devmode_state_t s_devmode;

/* ------------------------------------------------------------------ */
/* internal helpers                                                   */
/* ------------------------------------------------------------------ */

static int vg_DevMode_ReadCvarInt(const char *name)
{
	return trap_Cvar_VariableIntegerValue(name);
}

static void vg_DevMode_SetCvarInt(const char *name, int value)
{
	char buf[16];
	Com_sprintf(buf, sizeof(buf), "%i", value);
	trap_Cvar_Set(name, buf);
}

/**
 * @brief True if the server is publicly heartbeating to a master list.
 *        Requires both `dedicated >= 2` (the engine's "publish me"
 *        mode) and at least one populated sv_master* slot. A LAN
 *        dedicated server (`dedicated 1`) does not heartbeat even if
 *        sv_master1 is set to its engine default, so we don't warn on
 *        it — that would be noise on every dev box.
 */
static qboolean vg_DevMode_LooksLikePublicServer(void)
{
	int  i;
	int  dedicated;
	char buf[MAX_CVAR_VALUE_STRING];

	dedicated = vg_DevMode_ReadCvarInt("dedicated");
	if (dedicated < 2)
	{
		return qfalse;
	}

	for (i = 1; i <= VG_DEVMODE_MASTER_CVAR_COUNT; i++)
	{
		char name[16];
		Com_sprintf(name, sizeof(name), "sv_master%i", i);
		trap_Cvar_VariableStringBuffer(name, buf, sizeof(buf));
		if (buf[0] != '\0')
		{
			return qtrue;
		}
	}
	return qfalse;
}

static void vg_DevMode_PrintBanner(qboolean publicServer)
{
	G_Printf(S_COLOR_RED "==========================================================\n");
	G_Printf(S_COLOR_RED "VanguardMod: DEV MODE ACTIVE — do not run on public servers\n");
	G_Printf(S_COLOR_RED "  every client is authorised to render hitbox overlays\n");
	G_Printf(S_COLOR_RED "  set 'vanguard_dev 0' to disable\n");
	if (publicServer)
	{
		G_Printf(S_COLOR_RED ">> WARNING: DEV MODE ON A PUBLIC SERVER, this is unsafe <<\n");
		G_Printf(S_COLOR_RED "   sv_master* slots are populated; heartbeats are going\n");
		G_Printf(S_COLOR_RED "   out to the master list. Disable dev mode immediately.\n");
	}
	G_Printf(S_COLOR_RED "==========================================================\n");
}

/**
 * @brief Capture sv_cheats and unlock it. Called only on the 0->1 edge
 *        of vanguard_dev. Hitbox visualisation itself is rendered
 *        client-side (cg_vanguard_dev.c) from snapshot data and
 *        requires no server cvars to be flipped — the only thing dev
 *        mode unlocks server-side is sv_cheats, so the engine's
 *        CVAR_CHEAT client tools (noclip, cg_thirdperson, give, ...)
 *        become available for inspecting player models from any
 *        angle. The PUBLIC SERVER warning in the banner covers the
 *        abuse surface.
 */
static void vg_DevMode_Enable(void)
{
	s_devmode.savedSvCheats = vg_DevMode_ReadCvarInt("sv_cheats");

	vg_DevMode_SetCvarInt("sv_cheats", 1);

	s_devmode.active            = qtrue;
	s_devmode.lastReminderTime  = level.time;

	vg_DevMode_PrintBanner(vg_DevMode_LooksLikePublicServer());
}

/**
 * @brief Restore sv_cheats to its pre-toggle value. Called on the
 *        1->0 edge. A no-op restore is safe on hosts that lock the
 *        cvar (Pterodactyl) — the engine just refuses the set.
 */
static void vg_DevMode_Disable(void)
{
	vg_DevMode_SetCvarInt("sv_cheats", s_devmode.savedSvCheats);

	s_devmode.active = qfalse;

	G_Printf(S_COLOR_GREEN "VanguardMod: dev mode disabled (sv_cheats restored)\n");
}

/* ------------------------------------------------------------------ */
/* public entry points                                                */
/* ------------------------------------------------------------------ */

void vg_DevMode_Init(void)
{
	memset(&s_devmode, 0, sizeof(s_devmode));

	/* CVAR_SERVERINFO so cgame sees vanguard_dev via CS_SERVERINFO.
	 * Not CVAR_LATCH — we want runtime toggling, not map-bound state.
	 * Default 0 — competitive / production servers stay clean. */
	trap_Cvar_Register(&s_devmode.devCvar, "vanguard_dev", "0", CVAR_SERVERINFO);
	trap_Cvar_Update(&s_devmode.devCvar);
}

void vg_DevMode_Shutdown(void)
{
	if (s_devmode.active)
	{
		vg_DevMode_Disable();
	}
	memset(&s_devmode, 0, sizeof(s_devmode));
}

void vg_DevMode_OnFrame(int leveltime)
{
	qboolean wantActive;

	trap_Cvar_Update(&s_devmode.devCvar);
	wantActive = (s_devmode.devCvar.integer != 0) ? qtrue : qfalse;

	/* First call after Init: latch the current state without firing
	 * a transition (so a map restart with vanguard_dev already 1 does
	 * not double-print the banner from Enable + the previous run's
	 * residual cvar values). */
	if (!s_devmode.stateKnown)
	{
		s_devmode.stateKnown = qtrue;
		if (wantActive)
		{
			vg_DevMode_Enable();
		}
		return;
	}

	if (wantActive && !s_devmode.active)
	{
		vg_DevMode_Enable();
	}
	else if (!wantActive && s_devmode.active)
	{
		vg_DevMode_Disable();
	}

	if (s_devmode.active &&
	    (leveltime - s_devmode.lastReminderTime) >= VG_DEVMODE_REMINDER_MS)
	{
		s_devmode.lastReminderTime = leveltime;
		vg_DevMode_PrintBanner(vg_DevMode_LooksLikePublicServer());
	}
}

/* ================================================================== */
/* Multi-box hitbox                                                   */
/* ================================================================== */

/* Cvar storage. vmCvar_t is the engine-side handle the trap layer
 * keeps in sync with the underlying string cvar. Stored statically:
 * one instance per cvar, alive for the module lifetime. */
typedef struct
{
	vmCvar_t mode;          /* vanguard_hitbox_mode (0=off, 1=on) */

	/* 9 per-region damage multipliers; mapped 1:1 to the .hit-file
	 * impactpoints (head/chest/gut/groin, shoulder L+R, knee L+R,
	 * legs). IMPACTPOINT_LEGS has no L/R split. */
	vmCvar_t dmg_head;
	vmCvar_t dmg_chest;
	vmCvar_t dmg_gut;
	vmCvar_t dmg_groin;
	vmCvar_t dmg_shoulder_l;
	vmCvar_t dmg_shoulder_r;
	vmCvar_t dmg_knee_l;
	vmCvar_t dmg_knee_r;
	vmCvar_t dmg_legs;

	/* Fallback multiplier for IMPACTPOINT_UNUSED / out-of-range hits
	 * (e.g. trace landed on a hit-area that was registered without an
	 * impactpoint or on a region the .hit file doesn't cover yet). */
	vmCvar_t dmg_default;

	/* Diagnostic-print toggle. Gates the VG_DIAG server-log line that
	 * surfaces raw IMPACTPOINT values from mdx_hit_test (g_combat.c).
	 * Default 0 — admins enable live without rebuilding when tuning
	 * the .hit geometry or chasing hit-rate regressions. */
	vmCvar_t debug;

	/* Strict-hitbox toggle. When enabled (default in v0.4.3) the
	 * G_Damage multi-region branch rejects hits that pass the engine's
	 * broad-phase player AABB but fail to land in any human_base.hit
	 * capsule — instead of letting them fall through to the legacy
	 * chain with full body-shot damage. CVAR_ARCHIVE so the admin
	 * choice persists; not LATCH so cup organisers can flip live for
	 * the casual portion of an event. */
	vmCvar_t strict;

	/* VG_DIAG_DUMP manual-trigger (Phase 7.0.1, v0.5.2-rc3+). Set to
	 * 1 by an rcon admin to fire the diagnostic dump on the NEXT
	 * damage event regardless of vanguard_hitbox_debug state; the
	 * server-side handler auto-resets the cvar to 0 after consuming
	 * the request. Not ARCHIVE — transient control cvar, doesn't
	 * persist across map changes (would defeat the "fire once" UX). */
	vmCvar_t diag_dump;
} vg_hitbox_state_t;

static vg_hitbox_state_t s_hitbox;

void vg_Hitbox_Init(void)
{
	memset(&s_hitbox, 0, sizeof(s_hitbox));

	/* mode is CVAR_LATCH so a server can't drift between competitive
	 * and casual mid-match; CVAR_ARCHIVE so admin choice persists in
	 * etconfig_server.cfg; CVAR_SERVERINFO so cgame eventually learns
	 * the active mode for HUD/disclaimer purposes (Phase 6.2). */
	trap_Cvar_Register(&s_hitbox.mode, "vanguard_hitbox_mode", "1",
	                   CVAR_SERVERINFO | CVAR_LATCH | CVAR_ARCHIVE);

	/* Per-region multipliers. CVAR_ARCHIVE only — admins routinely
	 * tune these mid-match while balancing on a shared scrim server,
	 * a LATCH would be hostile UX here. Defaults are conservative
	 * starting points; final balancing happens in Phase 6.2. */
	trap_Cvar_Register(&s_hitbox.dmg_head,       "vanguard_dmg_head",       "2.0", CVAR_ARCHIVE);
	trap_Cvar_Register(&s_hitbox.dmg_chest,      "vanguard_dmg_chest",      "1.3", CVAR_ARCHIVE);
	trap_Cvar_Register(&s_hitbox.dmg_gut,        "vanguard_dmg_gut",        "1.1", CVAR_ARCHIVE);
	trap_Cvar_Register(&s_hitbox.dmg_groin,      "vanguard_dmg_groin",      "1.2", CVAR_ARCHIVE);
	trap_Cvar_Register(&s_hitbox.dmg_shoulder_l, "vanguard_dmg_shoulder_l", "0.8", CVAR_ARCHIVE);
	trap_Cvar_Register(&s_hitbox.dmg_shoulder_r, "vanguard_dmg_shoulder_r", "0.8", CVAR_ARCHIVE);
	trap_Cvar_Register(&s_hitbox.dmg_knee_l,     "vanguard_dmg_knee_l",     "0.6", CVAR_ARCHIVE);
	trap_Cvar_Register(&s_hitbox.dmg_knee_r,     "vanguard_dmg_knee_r",     "0.6", CVAR_ARCHIVE);
	trap_Cvar_Register(&s_hitbox.dmg_legs,       "vanguard_dmg_legs",       "0.7", CVAR_ARCHIVE);
	trap_Cvar_Register(&s_hitbox.dmg_default,    "vanguard_dmg_default",    "1.0", CVAR_ARCHIVE);

	/* Diagnostic toggle — default off, ARCHIVE so an admin who flips
	 * it on for a debugging session keeps it across map changes
	 * without re-typing. */
	trap_Cvar_Register(&s_hitbox.debug,          "vanguard_hitbox_debug",   "0",   CVAR_ARCHIVE);

	/* Strict-hitbox toggle — default 1 (reject AABB-only hits).
	 * CVAR_ARCHIVE so admin choice persists across map changes. */
	trap_Cvar_Register(&s_hitbox.strict,         "vanguard_hitbox_strict",  "1",   CVAR_ARCHIVE);

	/* VG_DIAG_DUMP manual-trigger — transient, not ARCHIVE. */
	trap_Cvar_Register(&s_hitbox.diag_dump,      "vanguard_diag_dump",      "0",   0);

	G_Printf("VG_Hitbox: initialized (mode=%d, strict=%d)\n",
	         s_hitbox.mode.integer, s_hitbox.strict.integer);
}

void vg_Hitbox_Shutdown(void)
{
	/* No-op currently — vmCvars are static, lifetime is module
	 * lifetime. Function exists for symmetry with Init and as a
	 * future hook for any teardown (e.g. memory pools, hit_count
	 * tracking, stats flush). */
	memset(&s_hitbox, 0, sizeof(s_hitbox));
}

qboolean vg_Hitbox_IsActive(void)
{
	return (s_hitbox.mode.integer >= 1) ? qtrue : qfalse;
}

qboolean vg_Hitbox_DebugActive(void)
{
	/* CVAR_ARCHIVE without LATCH — admins toggle live, so refresh
	 * the cached value before reading. trap_Cvar_Update is a no-op
	 * if the cvar hasn't changed. */
	trap_Cvar_Update(&s_hitbox.debug);
	return (s_hitbox.debug.integer != 0) ? qtrue : qfalse;
}

qboolean vg_Hitbox_StrictMode(void)
{
	trap_Cvar_Update(&s_hitbox.strict);
	return (s_hitbox.strict.integer != 0) ? qtrue : qfalse;
}

qboolean vg_Hitbox_ConsumeDiagDumpRequest(void)
{
	/* Atomic test-and-clear pattern for the manual VG_DIAG_DUMP
	 * trigger (Phase 7.0.1). Reading the cvar fresh and immediately
	 * resetting via trap_Cvar_Set means an admin who runs
	 * "rcon set vanguard_diag_dump 1" gets exactly one dump on the
	 * next damage event, even if multiple shots are fired in the
	 * same frame — the cvar is back to 0 by the time the second
	 * shot's G_Damage runs. */
	trap_Cvar_Update(&s_hitbox.diag_dump);
	if (s_hitbox.diag_dump.integer != 0)
	{
		trap_Cvar_Set("vanguard_diag_dump", "0");
		s_hitbox.diag_dump.integer = 0;
		return qtrue;
	}
	return qfalse;
}

qboolean vg_Hitbox_IsSelfDamageMod(meansOfDeath_t mod)
{
	/* MODs that environment / gameplay-system inflict on a player
	 * (or where the inflictor is a non-client construction entity)
	 * — the call sites pass point=NULL to G_Damage. Order is
	 * MOD_* enum order from bg_public.h:1101+ for grep-readability.
	 *
	 * Not in the list and intentionally so:
	 *   - MOD_FLAMETHROWER (g_active.c:210) — has a real player
	 *     attacker; multi-region trace makes sense for direct fire.
	 *   - MOD_DYNAMITE / MOD_LANDMINE / MOD_AIRSTRIKE / etc. —
	 *     splash MODs handled by vg_Hitbox_IsSplashMod (Phase 13,
	 *     v0.7.2.1). They have a valid point (radius origin) so
	 *     they don't trip the Phase 8.0a NULL-guard; their problem
	 *     is the strict-mode rejection at g_combat.c:2040 — which
	 *     vg_Hitbox_IsBypassMod handles. */
	switch (mod)
	{
	case MOD_WATER:
	case MOD_SLIME:
	case MOD_LAVA:
	case MOD_CRUSH:
	case MOD_TELEFRAG:
	case MOD_FALLING:
	case MOD_SUICIDE:
	case MOD_TRIGGER_HURT:
	case MOD_CRUSH_CONSTRUCTION:
	case MOD_CRUSH_CONSTRUCTIONDEATH:
	case MOD_CRUSH_CONSTRUCTIONDEATH_NOATTACKER:
		return qtrue;
	default:
		return qfalse;
	}
}

qboolean vg_Hitbox_IsSplashMod(meansOfDeath_t mod)
{
	/* Phase 13 (v0.7.2.1): splash-damage MOD detection.
	 *
	 * Splash damage (G_RadiusDamage path) calls G_Damage with the
	 * explosion ORIGIN as the damage point — not a per-player
	 * hit-point. Phase 6 multi-region capsule tests do not match
	 * because the explosion centre is typically outside the player
	 * volume. Phase 7.0 strict-mode then rejects the AABB-only hit
	 * → 0 damage, the v0.7.2 production-blocker bug.
	 *
	 * vg_Hitbox_IsSelfDamageMod (Phase 8.0a) is a SEPARATE concern
	 * — those MODs have NULL points and are filtered earlier at
	 * g_combat.c:1781 (multi-region branch entry-gate). Splash MODs
	 * have valid points; they reach the strict-rejection at
	 * g_combat.c:2040 and need to bypass IT specifically. The two
	 * helpers are orthogonal and both required.
	 *
	 * MODs covered: every weapon whose damage flow originates from
	 * G_RadiusDamage in g_combat.c. List based on bg_public.h:1081+
	 * MOD enum, filtered to explosion / splash entries. SMOKEGRENADE
	 * deliberately omitted (non-damaging). FLAMETHROWER omitted —
	 * it's a direct-fire weapon, not splash. */
	switch (mod)
	{
	case MOD_GRENADE:
	case MOD_GRENADE_LAUNCHER:        /* Axis grenade */
	case MOD_GRENADE_PINEAPPLE:       /* Allied grenade */
	case MOD_PANZERFAUST:
	case MOD_BAZOOKA:                 /* Allied panzerfaust */
	case MOD_DYNAMITE:
	case MOD_AIRSTRIKE:
	case MOD_EXPLOSIVE:
	case MOD_GPG40:                   /* Axis riflegrenade */
	case MOD_M7:                      /* Allied riflegrenade */
	case MOD_LANDMINE:
	case MOD_SATCHEL:
	case MOD_MORTAR:                  /* Allied mortar */
	case MOD_MORTAR2:                 /* Axis mortar */
	case MOD_MAPMORTAR:               /* map-script mortar */
	case MOD_MAPMORTAR_SPLASH:        /* map-script mortar splash */
	/* v0.15.0: the fun-mode trip mine explodes through G_ExplodeMissile
	 * -> G_RadiusDamage like the landmine. Without this entry strict
	 * mode traced from the owner's (stale) muzzle to the blast origin,
	 * usually missed the victim's capsules and dropped the damage to 0
	 * - found in the rig test (victim at 95 units, no damage). */
	case MOD_VG_TRIPMINE:
		return qtrue;
	default:
		return qfalse;
	}
}

qboolean vg_Hitbox_IsBypassMod(meansOfDeath_t mod)
{
	/* Phase 13 combined helper — true if the MOD should bypass the
	 * Phase 7.0 strict-mode capsule-only damage rejection. Covers
	 * both Phase 8.0a self-damage (already filtered earlier, but
	 * defensive depth) and Phase 13 splash-damage (the actual fix
	 * point at g_combat.c:2040). Future MOD-class bypasses should
	 * extend this rather than adding a third helper. */
	return vg_Hitbox_IsSelfDamageMod(mod) || vg_Hitbox_IsSplashMod(mod);
}

float vg_Hitbox_DamageMultiplierFor(animScriptImpactPoint_t impactpoint)
{
	switch (impactpoint)
	{
	case IMPACTPOINT_HEAD:           return s_hitbox.dmg_head.value;
	case IMPACTPOINT_CHEST:          return s_hitbox.dmg_chest.value;
	case IMPACTPOINT_GUT:            return s_hitbox.dmg_gut.value;
	case IMPACTPOINT_GROIN:          return s_hitbox.dmg_groin.value;
	case IMPACTPOINT_SHOULDER_LEFT:  return s_hitbox.dmg_shoulder_l.value;
	case IMPACTPOINT_SHOULDER_RIGHT: return s_hitbox.dmg_shoulder_r.value;
	case IMPACTPOINT_KNEE_LEFT:      return s_hitbox.dmg_knee_l.value;
	case IMPACTPOINT_KNEE_RIGHT:     return s_hitbox.dmg_knee_r.value;
	case IMPACTPOINT_LEGS:           return s_hitbox.dmg_legs.value;
	default:
		/* IMPACTPOINT_UNUSED, NUM_ANIM_COND_IMPACTPOINT, or
		 * any future enum value not covered above. */
		return s_hitbox.dmg_default.value;
	}
}

hitRegion_t vg_Hitbox_RegionFor(animScriptImpactPoint_t impactpoint)
{
	switch (impactpoint)
	{
	case IMPACTPOINT_HEAD:
		return HR_HEAD;

	case IMPACTPOINT_CHEST:
	case IMPACTPOINT_GUT:
	case IMPACTPOINT_GROIN:
		return HR_BODY;

	case IMPACTPOINT_SHOULDER_LEFT:
	case IMPACTPOINT_SHOULDER_RIGHT:
		return HR_ARMS;

	case IMPACTPOINT_KNEE_LEFT:
	case IMPACTPOINT_KNEE_RIGHT:
	case IMPACTPOINT_LEGS:
		return HR_LEGS;

	default:
		/* HR_NUM_HITREGIONS is the codebase convention for
		 * "no/unknown region" — see g_combat.c:1432
		 * (`hitRegion_t hr = HR_NUM_HITREGIONS;`). */
		return HR_NUM_HITREGIONS;
	}
}

const char *vg_Hitbox_RegionName(animScriptImpactPoint_t impactpoint)
{
	switch (impactpoint)
	{
	case IMPACTPOINT_HEAD:           return "head";
	case IMPACTPOINT_CHEST:          return "chest";
	case IMPACTPOINT_GUT:            return "gut";
	case IMPACTPOINT_GROIN:          return "groin";
	case IMPACTPOINT_SHOULDER_LEFT:  return "shoulder_l";
	case IMPACTPOINT_SHOULDER_RIGHT: return "shoulder_r";
	case IMPACTPOINT_KNEE_LEFT:      return "knee_l";
	case IMPACTPOINT_KNEE_RIGHT:     return "knee_r";
	case IMPACTPOINT_LEGS:           return "legs";
	default:                         return "unknown";
	}
}

/* ================================================================== */
/* Netcode profile (Phase 7.2)                                        */
/* ================================================================== */

typedef struct
{
	/* CVAR_LATCH so the value cannot drift mid-match — picked once
	 * at G_InitGame, applied once, locked until the next map load.
	 * CVAR_ARCHIVE so admin choice persists in etconfig_server.cfg.
	 * CVAR_SERVERINFO so cgame / spectators can eventually surface
	 * the active profile in HUD or disclaimer copy (Phase 7.4). */
	vmCvar_t profile;

	/* v0.8.1: vanguard_cup_cvarrules - whether the cup profile also
	 * applies the shipped client cvar rule set. Since v0.9.0 it is
	 * read by wg_cvarrules.c and only when wg_cvarrules is empty (the
	 * default); an explicit wg_cvarrules wins
	 * (configs/vanguard_cvarrules_cup.cfg). Default 1 so a cup server
	 * gets the vetted rules without extra setup; 0 lets an organiser
	 * run their own rules (e.g. from a g_customConfig .config) or none.
	 * Plain CVAR_ARCHIVE, not latched: it is only read once per map
	 * load anyway, so a change takes effect at the next map. */
	vmCvar_t cupCvarRules;
} vg_netcode_state_t;

static vg_netcode_state_t s_netcode;

/**
 * @brief Set an engine cvar and verify the host accepted the change.
 *
 *        On Pterodactyl-managed hosts the engine layer can mark
 *        certain cvars (most commonly sv_cheats, occasionally
 *        sv_fps) as read-only. trap_Cvar_Set() then silently no-ops
 *        — no error, no return value, the cvar simply doesn't
 *        change. We catch that by reading the cvar back via
 *        trap_Cvar_VariableIntegerValue() and warning the admin
 *        clearly when the apply didn't take. The cup preset still
 *        finishes (other cvars may apply); the warning tells the
 *        admin to set sv_fps in server.cfg directly and switch to
 *        vanguard_netcode_profile "custom".
 */
static void vg_Netcode_ApplyAndVerifyCvar(const char *name,
                                          const char *value,
                                          int expected)
{
	int actual;

	trap_Cvar_Set(name, value);
	actual = trap_Cvar_VariableIntegerValue(name);

	if (actual == expected)
	{
		G_Printf("VG_Netcode: applied %s=%s\n", name, value);
	}
	else
	{
		G_Printf(S_COLOR_YELLOW "VG_Netcode: WARNING %s set to %s "
		         "but engine reports %d — host may lock the cvar. "
		         "Set in server.cfg and switch profile to "
		         "\"custom\" to avoid this warning.\n",
		         name, value, actual);
	}
}

static void vg_Netcode_ApplyCupProfile(void)
{
	G_Printf("VG_Netcode: applying \"cup\" preset (sv_fps 40, "
	         "g_antilag 1, g_antiwarp 1)\n");

	/* sv_fps doubled — half the hit-detection latency floor. The
	 * MAX_CLIENT_MARKERS=40 ring then covers 1 s of rewind history
	 * (vs 2 s at sv_fps=20); see docs/CUP_VS_PUBLIC.md for the
	 * tradeoff. */
	vg_Netcode_ApplyAndVerifyCvar("sv_fps", "40", 40);

	/* Belt-and-suspenders. Both default 1 in g_cvars.c, but a cup
	 * organiser may have shipped a server config that flipped them
	 * off; the cup preset re-asserts. */
	vg_Netcode_ApplyAndVerifyCvar("g_antilag",  "1", 1);
	vg_Netcode_ApplyAndVerifyCvar("g_antiwarp", "1", 1);

	/* v0.8.1 (MOD-11) applied the cup client cvar rules from here.
	 * Since v0.9.0 (MOD-12) the WolfGuard module wg_cvarrules.c does it
	 * for every profile: with wg_cvarrules "" (default) it still picks
	 * the "cup" set exactly when this profile is cup and
	 * vanguard_cup_cvarrules is 1, so v0.8.1 configs behave the same.
	 * Execing here as well would apply the cup file twice, so the exec
	 * moved there completely (one owner, one log line per map).
	 * vanguard_cup_cvarrules stays registered below for compatibility. */
}

void vg_Netcode_Init(void)
{
	memset(&s_netcode, 0, sizeof(s_netcode));

	trap_Cvar_Register(&s_netcode.profile,
	                   "vanguard_netcode_profile",
	                   "public",
	                   CVAR_LATCH | CVAR_ARCHIVE | CVAR_SERVERINFO);

	/* Registered for every profile (not only "cup") so the admin can
	 * set it in server.cfg before switching to cup, and so cvarlist
	 * always shows it. Only the cup branch below reads it. */
	trap_Cvar_Register(&s_netcode.cupCvarRules,
	                   "vanguard_cup_cvarrules",
	                   "1",
	                   CVAR_ARCHIVE);

	G_Printf("VG_Netcode: profile=%s\n", s_netcode.profile.string);

	if (!Q_stricmp(s_netcode.profile.string, "cup"))
	{
		vg_Netcode_ApplyCupProfile();
	}
	/* "public" and "custom" are no-ops here. "public" leaves engine
	 * defaults alone; "custom" hands the wheel to the admin's
	 * server.cfg without any vanguard-side intervention. */
}

void vg_Netcode_Shutdown(void)
{
	/* No-op; vmCvars are static. Function exists for symmetry with
	 * vg_DevMode_Shutdown / vg_Hitbox_Shutdown and as a hook point
	 * for any future teardown (e.g. restoring engine defaults if
	 * the profile applied them). */
	memset(&s_netcode, 0, sizeof(s_netcode));
}

const char *vg_Netcode_ProfileName(void)
{
	if (!Q_stricmp(s_netcode.profile.string, "cup"))    { return "cup";    }
	if (!Q_stricmp(s_netcode.profile.string, "custom")) { return "custom"; }
	return "public";
}

/* TODO Phase 6.1.x — LOUD-warning when human_base.hit is missing.
 *
 * HITS_FORMAT.md §6.1 documents that mdx_LoadHitsFile silently
 * fails in release builds when the .hit file is absent — the
 * damage path then falls through to legacy single-region. We want
 * an explicit operator-visible warning when this happens.
 *
 * Why this is deferred:
 *   1. The g_mdx.c hit_t pool is `static hits = NULL` — no public
 *      accessor exists in g_mdx.h, would need a small helper added
 *      to mdx-side (`int mdx_HitCountFor(animModelInfo_t *)` or
 *      similar). That's a g_mdx.c touch, kept out of 6.1.2 scope.
 *   2. The check has to run AFTER character spawn (post-Init) since
 *      mdx_LoadHitsFile is called during G_RegisterPlayerClasses,
 *      not from G_InitGame. So the warning needs to live in
 *      vg_Hitbox_OnFrame or a post-spawn hook, not vg_Hitbox_Init.
 *
 * For now Phase 6.0's manual verification (VG_HITDUMP, archived in
 * docs/notes/hitdump_2026-04-27.txt) covers the deployment check.
 */

/* ================================================================== */
/* vg_fun subsystem (Phase 9.0 foundation, v0.7.0)                    */
/*                                                                    */
/* Master-switch + helper API + introspection registry. See            */
/* docs/notes/PHASE_9_0_VG_FUN_FOUNDATION_AUDIT.md for the full       */
/* design discussion (Strategy C lock-mechanism, Pattern γ registry). */
/* ================================================================== */

/* Upper bound of registered vg_fun_* sub-cvars. Was 64 until v0.12;
 * the v0.11 pack already used 47 slots and the v0.13 fun features add
 * well over a hundred more. A full registry silently refuses the cvar
 * ("registry full" in the log) and then the cvar is never created, so
 * the limit is generous: 512 entries cost ~66 KiB of static memory in
 * qagame, which is negligible. The lookup is a linear walk, but it runs
 * only on registration and in vg_Fun_RegistryDefault, which the hot
 * paths avoid through their per-frame caches. */
#define VG_FUN_REGISTRY_MAX 512

typedef struct
{
	char name[64];
	char cup_default[64];
	int  cvar_flags;
} vg_fun_cvar_entry_t;

static vg_fun_cvar_entry_t s_vg_fun_registry[VG_FUN_REGISTRY_MAX];
static int                 s_vg_fun_registry_count = 0;

/* v0.7.2.5: last CS_VG_FUN value sent, so the per-frame update only
 * calls trap_SetConfigstring when something actually changed. */
static char s_vg_fun_cs_last[MAX_INFO_STRING];

void vg_Fun_Init(void)
{
	/* The vg_fun cvar itself is registered through gameCvarTable in
	 * g_cvars.c (CVAR_LATCH | CVAR_ARCHIVE | CVAR_SERVERINFO). This
	 * function only emits the boot-line confirming what mode the
	 * server came up in — mirrors VG_Netcode: profile=cup pattern. */
	G_Printf("VG_Fun: mode=%s (vg_fun=%d, %s)\n",
	         vg_Fun_ModeString(),
	         vg_fun.integer,
	         vg_fun.integer ?
	             "fun-public — sub-cvars unlocked" :
	             "cup-orthodox — sub-cvars locked to cup-defaults");

	/* vg_fun-controlled features registry (v0.7.1+).
	 *
	 * First feature: Falldamage (Phase 8.0b). Five sub-cvars expose
	 * the engine-default damage values + gib_health threshold from
	 * G_FallDamage (g_active.c:972-1015). At vg_fun=0 the helper
	 * returns the cup_default (engine value) regardless of cvar
	 * setting — byte-identical upgrade. At vg_fun=1 the cvar value
	 * wins; admin can tune via server.cfg. Cvar defaults match
	 * cup-defaults (engine values) so even at vg_fun=1 with no
	 * admin tweaks the behaviour is identical to vg_fun=0. */
	vg_Fun_RegisterCvar("vg_fun_falldmg_dmg_10",     "10",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_falldmg_dmg_15",     "15",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_falldmg_dmg_25",     "25",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_falldmg_dmg_50",     "50",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_falldmg_gib_health", "-175", CVAR_ARCHIVE);

	/* v0.7.3: Tier-2 falldamage. Landing-velocity thresholds (the
	 * "delta" bands of bg_pmove.c::PM_CrashLand) and the knockback
	 * stun per band in ms. Read via vg_pm_fun_float, which returns
	 * these engine values whenever vg_fun=0. The block that uses them
	 * runs only on the server (!pm->predict), so they are not mirrored
	 * into CS_VG_FUN. */
	vg_Fun_RegisterCvar("vg_fun_falldmg_delta_short", "7",     CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_falldmg_delta_10",    "38.75", CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_falldmg_delta_15",    "48",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_falldmg_delta_25",    "58",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_falldmg_delta_50",    "67",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_falldmg_delta_die",   "77",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_falldmg_kb_10",       "1000",  CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_falldmg_kb_15",       "1000",  CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_falldmg_kb_25",       "250",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_falldmg_kb_50",       "1000",  CVAR_ARCHIVE);

	/* Phase 12 (v0.7.2): Double-jump feature.
	 *
	 * 4 cvars: master toggle (off by default — cup-orthodox), height
	 * (= JUMP_VELOCITY default = same as ground jump), class bitmask
	 * (0 = all classes), stamina cost (0 = no cost, units of 100 on
	 * STAT_SPRINTTIME's 0..20000 scale).
	 *
	 * Read in bg_pmove.c::PM_CheckJump via vg_pm_cvar_int helper
	 * (trap_Cvar_VariableStringBuffer + atoi) so cgame and qagame
	 * agree on prediction. CVAR_ARCHIVE = persisted in
	 * etconfig_server.cfg, takes effect on next jump press. Master
	 * gate vg_fun is CVAR_LATCH so cup-integrity is preserved at the
	 * mode boundary.
	 *
	 * Audit: docs/notes/PHASE_12_DOUBLEJUMP_RECON.md */
	vg_Fun_RegisterCvar("vg_fun_doublejump",         "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_doublejump_height",  "270",  CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_doublejump_classes", "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_doublejump_stamina", "0",    CVAR_ARCHIVE);

	/* v0.7.4: fast-reload. Multiplier on the reload time in
	 * bg_pmove.c::PM_BeginWeaponReload, clamped there to [0.1, 1.0].
	 * Mirrored into CS_VG_FUN for cgame prediction. */
	vg_Fun_RegisterCvar("vg_fun_fastreload_multiplier", "1.0", CVAR_ARCHIVE);

	/* Throwing knives (g_vg_throwknife.c). Master toggle off by
	 * default; vg_fun 0 locks it off regardless (vg_Fun_GetInt returns
	 * the cup default 0). The other values are the fun-mode defaults
	 * used once the toggle is on; each is clamped where it is read:
	 *   _count     knives per life (0..20)
	 *   _damage    damage per hit before hitbox region multipliers (1..500)
	 *   _speed     launch speed in units/s (300..3000); the drop comes from
	 *              TR_GRAVITY (fixed DEFAULT_GRAVITY, as for grenades)
	 *   _classes   class bitmask like vg_fun_doublejump_classes (0 = all)
	 *   _lifetime  seconds after the throw until the knife disappears (5..300)
	 * Only _throwknives and _classes are mirrored into CS_VG_FUN: cgame
	 * needs them to decide whether weapalt with the knife sends the
	 * throw command or keeps its stock behaviour. Everything else is
	 * server-only. */
	vg_Fun_RegisterCvar("vg_fun_throwknives",          "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_throwknives_count",    "3",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_throwknives_damage",   "50",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_throwknives_speed",    "1500", CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_throwknives_classes",  "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_throwknives_lifetime", "30",   CVAR_ARCHIVE);
	vg_ThrowKnife_Init();

	/* Fun-mode feature pack (g_vg_funmods.c). Every toggle defaults to
	 * off (0, "" or a neutral 1.0 multiplier), so even with vg_fun 1 and
	 * no admin tuning nothing changes. vg_fun 0 locks all of them to
	 * these cup defaults through vg_Fun_GetInt/GetFloat/GetString. The
	 * per-feature meaning, ranges and clamps are documented next to the
	 * readers in g_vg_funmods.c and in docs/VG_FUN_MODE.md.
	 *
	 * Shove: builds on the stock ETLegacy +activate shove (g_shove);
	 * with the toggle on, strength and cooldown come from these cvars and
	 * the shove works even when g_shove is 0. */
	vg_Fun_RegisterCvar("vg_fun_shove",                "0",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_shove_strength",       "300", CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_shove_cooldown",       "500", CVAR_ARCHIVE);
	/* Goomba stomp: landing on an enemy's head hurts him, damage from
	 * the fall speed times _damage. Kill credited as MOD_CRUSH. */
	vg_Fun_RegisterCvar("vg_fun_goomba",               "0",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_goomba_damage",        "1.0", CVAR_ARCHIVE);
	/* Weapon wars: "" (off) or a mode of the table in bg_vg_funwar.c
	 * (panzer, sniper, rifle, knife; since v0.14.0 also grenade,
	 * riflenade, flamethrower, poison, smoke, binoculars, pliers,
	 * mortar, smg, mg, pistol). Applied at the next spawn.
	 * _ammo_regen is an interval in seconds (-1 never, 0 = the mode's
	 * default, i.e. vg_fun_regen_ammo for the firearm modes), _damage
	 * and _reload are multipliers. v0.14.0: _charge multiplies the
	 * class charge time during a war (0 = the mode's default, e.g.
	 * binoculars 0.25), _pliers_damage / _pliers_rate make the pliers a
	 * weapon in the pliers war, _smoke_damage makes smoke choke in the
	 * smoke war (HP per second, 0 = plain smoke). */
	vg_Fun_RegisterCvar("vg_fun_weaponwar",               "",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_weaponwar_ammo_regen",    "0",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_weaponwar_damage",        "1.0", CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_weaponwar_reload",        "1.0", CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_weaponwar_charge",        "0",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_weaponwar_pliers_damage", "25",  CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_weaponwar_pliers_rate",   "500", CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_weaponwar_smoke_damage",  "5",   CVAR_ARCHIVE);
	/* Cameras (v0.14.0, g_vg_fun_cams.c + cgame cg_vg_funcams.c):
	 * _missilecam bitmask 1 rocket, 2 mortar (picture-in-picture behind
	 * the own projectile), _killercam 0/1 with _killercam_time seconds
	 * of chase view on the killer after death. Server permissions; each
	 * player can opt out with cg_vgMissileCam / cg_vgKillerCam. */
	vg_Fun_RegisterCvar("vg_fun_missilecam",              "0",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_killercam",               "0",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_killercam_time",          "3",   CVAR_ARCHIVE);
	/* Damage rules, combinable with each other and with weapon wars. */
	vg_Fun_RegisterCvar("vg_fun_headshotonly",         "0",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_instagib",             "0",   CVAR_ARCHIVE);
	/* Movement and survival. _lowgrav is a scale on g_gravity for
	 * players (1.0 = off), _regen_health is HP per second after
	 * _regen_health_delay seconds without damage, _regen_ammo an
	 * interval in seconds, _knockback a multiplier on g_knockback. */
	vg_Fun_RegisterCvar("vg_fun_infinitesprint",       "0",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_lowgrav",              "1.0", CVAR_ARCHIVE);
	/* Freely adjustable player gravity in units/s^2 (0 = off, use
	 * g_gravity; otherwise clamped to 100..1600 where it is read,
	 * vg_FunGravity_Base). The base that _lowgrav then scales; made for
	 * moon/space maps via the map settings (g_vg_funmap.c). */
	vg_Fun_RegisterCvar("vg_fun_gravity",              "0",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_regen_health",         "0",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_regen_health_delay",   "5",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_regen_ammo",           "0",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_knockback",            "1.0", CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_dragbodies",           "0",   CVAR_ARCHIVE);
	/* Fun: explosives & projectiles (g_vg_fun_explosives.c): kicking,
	 * party/medpack panzer, rocket physics, shootable projectiles,
	 * dynamite. Registered there to keep this list conflict-free. */
	vg_FunB_RegisterCvars();

	/* Fun: play dead, poison syringes, dog tags, hurt speed (agent D).
	 * All in g_vg_fun_d.c; every toggle defaults to off. */
	vg_FunD_RegisterCvars();
	/* Fun: sprees, insanity, gravity, fear, XP (group C, v0.13.0):
	 * the cvars live with their code (g_vg_fun_insanity.c), the per-map
	 * state is reset here because this runs on every map start. */
	vg_FunC_RegisterCvars();
	/* Group C admin fun commands (!slap ...): their switch and tunables,
	 * g_vg_fun_admin.c. */
	vg_FunAdmin_RegisterCvars();
	vg_FunC_Init();
	/* Fun: items & classes (agent A) — drop/give items, pick up any
	 * weapon, pack throwing, adrenaline sharing, class stealing, live
	 * uniform stealing. The cvars, their defaults and ranges live in
	 * g_vg_fun_a.c (one call here keeps this shared file merge-friendly). */
	vg_FunA_RegisterCvars();
	/* Fun-mode Venom (v0.14.0, g_vg_fun_venom.c): its tunables from the
	 * one settings table in bg_vg_venom.c, then the asset check that
	 * decides whether the gun can be handed out on this map at all. */
	vg_FunVenom_RegisterCvars();
	vg_FunVenom_Init();
	/* Fun-mode trip mine (v0.15.0, g_vg_fun_tripmine.c): its tunables
	 * from the settings table in bg_vg_tripmine.c, then the asset
	 * summary (informational: every piece falls back on its own). */
	vg_FunTripmine_RegisterCvars();
	vg_FunTripmine_Init();
	/* Fun-mode Hide 'n Seek (v0.16.0, g_vg_fun_hns.c): its tunables from
	 * the settings table in bg_vg_hns.c, then a clean round state for
	 * this map (before vg_FunMap_Finish, so maps can set them too). */
	vg_FunHns_RegisterCvars();
	vg_FunHns_Init();

	/* Map settings ("for mappers", g_vg_funmap.c): SP_worldspawn already
	 * collected the worldspawn keys; now that every vg_fun_* cvar is
	 * registered, add the sidecar maps/<mapname>.vgfun, take the
	 * operator's values as baseline and log what applies. Must come
	 * before the refresh below so the first frame already plays with
	 * the map's settings. */
	vg_FunMap_Finish();

	/* Read the values once now so the first frame already sees them
	 * (G_RunFrame refreshes the cache every frame afterwards). */
	vg_FunMods_Refresh();
	vg_FunA_Refresh();   /* fun group A (items & classes), g_vg_fun_a.c */
	vg_FunCams_Init();   /* fun cameras (g_vg_fun_cams.c): forget last map's killers */

	/* v0.7.2.5: (re)publish CS_VG_FUN on every map start / restart.
	 * Configstrings are reset on a map change while the static cache
	 * below survives, so force a resend. */
	s_vg_fun_cs_last[0] = '\0';
	vg_Fun_UpdateConfigstring();
}

/* Keys mirrored into CS_VG_FUN for cgame prediction (v0.7.2.5). Every
 * name bg_pmove.c reads through vg_pm_cvar_int / vg_pm_fun_float on a
 * path that cgame also predicts must be listed here, or the client
 * falls back to the cup default and mispredicts. Deliberately left out:
 * vanguard_dev (server-only) and vg_fun_falldmg_delta_* / _kb_*
 * (PM_CrashLand evaluates them only when !pm->predict). */
static const char *s_vg_fun_cs_keys[] =
{
	"vg_fun",
	"vg_fun_doublejump",
	"vg_fun_doublejump_height",
	"vg_fun_doublejump_classes",
	"vg_fun_doublejump_stamina",
	"vg_fun_fastreload_multiplier",
	/* Not pmove values: read by cgame's CG_AltWeapon_f to decide whether
	 * weapalt with the knife throws it (g_vg_throwknife.c). */
	"vg_fun_throwknives",
	"vg_fun_throwknives_classes",
	/* Fun-mode pack (g_vg_funmods.c), pmove values cgame predicts:
	 * PM_Sprint reads _infinitesprint every frame, and
	 * PM_BeginWeaponReload scales the reload time with _weaponwar_reload
	 * while a weapon war (_weaponwar) is on. Without these the client
	 * would predict a draining sprint bar / the stock reload time and get
	 * corrected by every snapshot (visible jitter).
	 *
	 * Deliberately NOT mirrored, because cgame already gets the result
	 * through the networked playerState:
	 *   - vg_fun_lowgrav / vg_fun_gravity: qagame writes the resulting
	 *     gravity into ps.gravity (g_active.c), which is a networked
	 *     playerState field that cgame's prediction uses as-is.
	 *   - vg_fun_knockback / _shove / _goomba / _dragbodies: these change
	 *     ps.velocity on the server (with PMF_TIME_KNOCKBACK, like stock
	 *     knockback); the client rebases its prediction on the snapshot.
	 * Everything else of the pack is server-only (damage, spawn
	 * weapons, regeneration). */
	"vg_fun_infinitesprint",
	"vg_fun_weaponwar",
	"vg_fun_weaponwar_reload",
	/* Group C (g_vg_fun_insanity.c): an infinite clip skips the ammo
	 * use in PM_Weapon, and the MG cooldown carry-over changes the heat
	 * in pmove; both are predicted, so cgame needs the values. */
	"vg_fun_infiniteammo",
	"vg_fun_infiniteammo_explosives",
	"vg_fun_classmod_carry",
	/* v0.14.0 cameras: not pmove values, but cgame alone draws them and
	 * must know whether the server allows them (and for how long the
	 * killer cam runs). The client's own cg_vgMissileCam /
	 * cg_vgKillerCam can only switch off what these allow. */
	"vg_fun_missilecam",
	"vg_fun_killercam",
	"vg_fun_killercam_time",
	/* Not a pmove value: cgame's poison vignette (cg_vg_poison.c) draws
	 * only while vg_fun and vg_fun_poison are on. The server already
	 * sets STAT_VG_POISONED only then; this second gate on the client
	 * means a cup server (vg_fun 0) can never show it, whatever the
	 * playerState says, and the overlay stops at once when an admin
	 * turns the feature off mid-poison. */
	"vg_fun_poison",
	/* v0.15.0 trip mine: PM_Weapon's charge check reads the cost of a
	 * placement in prediction too; without it the client would predict
	 * the landmine's half bar and get corrected by the server. */
	"vg_fun_tripmines_charge",
	/* Not a pmove value: the limbo panel lists the trip mine in the
	 * engineer's loadout only while the server will really hand it out
	 * (cg_limbopanel.c, vg_TM_LimboShows). Together with "vg_fun" and
	 * "vg_fun_weaponwar" above, cgame then asks the very same
	 * vg_TM_Gate as qagame. No class key: the trip mine is engineer-only
	 * (vg_fun_tripmines_classes is deprecated). */
	"vg_fun_tripmines",
	/* v0.15.0: not a pmove value either. cgame shows the dog tag
	 * scoreboard column, the weapon-stats line and the "Soul Collector"
	 * award only while vg_fun and vg_fun_dogtags are on here, so a
	 * server without the feature looks exactly like stock (and a stale
	 * vgdt from before a switch-off is not drawn any more). */
	"vg_fun_dogtags",
};

void vg_Fun_UpdateConfigstring(void)
{
	char info[MAX_INFO_STRING];
	char value[64];
	int  i;

	info[0] = '\0';
	for (i = 0; i < (int)(sizeof(s_vg_fun_cs_keys) / sizeof(s_vg_fun_cs_keys[0])); i++)
	{
		/* v0.7.4: copy the raw cvar string, not an integer rendering.
		 * bg_pmove parses it the same way on both sides (atoi for the
		 * int cvars, Q_atof for vg_fun_fastreload_multiplier), so the
		 * server and cgame stay in agreement even for float values.
		 * Map settings: publish the effective value (map override if one
		 * applies), the same one bg_pmove's server branch reads, so a
		 * map's double jump / weapon war is predicted correctly too. */
		vg_Fun_EffectiveString(s_vg_fun_cs_keys[i], value, sizeof(value));
		Info_SetValueForKey(info, s_vg_fun_cs_keys[i], value);
	}
	/* Venom (v0.14.0): all its pmove settings as ONE packed key "vgv"
	 * (~50 bytes instead of ~300 for twelve separate keys; the info
	 * string is limited to MAX_INFO_STRING). bg_pmove.c unpacks it in
	 * cgame (vg_pm_venom_read). */
	vg_FunVenom_AppendConfigstring(info, sizeof(info));
	/* Hide 'n Seek (v0.16.0): the packed round state "vgh" (phase,
	 * countdown end, seeking team, hiders left, last winner; ~30 bytes)
	 * for cgame's countdown, blindfold and round banner. Only present
	 * while the mode runs, so other servers send nothing extra. Changes
	 * a few times per round (phase, every find), and the configstring is
	 * only re-sent when the info string changed. */
	vg_FunHns_AppendConfigstring(info, sizeof(info));

	if (strcmp(info, s_vg_fun_cs_last) != 0)
	{
		trap_SetConfigstring(CS_VG_FUN, info);
		Q_strncpyz(s_vg_fun_cs_last, info, sizeof(s_vg_fun_cs_last));
	}
}

void vg_Fun_PrintStatus(void)
{
	int i;

	G_Printf("^7========================================================\n");
	G_Printf("^7  VG_FUN STATE\n");
	G_Printf("^7--------------------------------------------------------\n");
	G_Printf("^7  Master:           vg_fun = %d (%s)\n",
	         vg_fun.integer, vg_Fun_ModeString());
	G_Printf("^7  Registered:       %d sub-cvars\n",
	         s_vg_fun_registry_count);

	if (s_vg_fun_registry_count == 0)
	{
		G_Printf("^7    (none — v0.7.0 foundation only; v0.7.1 adds first feature)\n");
	}
	else
	{
		for (i = 0; i < s_vg_fun_registry_count; i++)
		{
			G_Printf("^7    %-36s (cup-default: %s)\n",
			         s_vg_fun_registry[i].name,
			         s_vg_fun_registry[i].cup_default);
		}
	}

	/* Fun-mode pack: which features are actually on right now (in cup
	 * mode always "none", because the helpers return the cup defaults). */
	G_Printf("^7--------------------------------------------------------\n");
	vg_FunMods_PrintActive(NULL);

	G_Printf("^7========================================================\n");
}

/**
 * @brief The cup-default string a cvar was registered with in vg_Fun_Init,
 *        or NULL for an unregistered (ad-hoc) name.
 *
 *        Why: vg_Fun_GetInt/GetFloat re-register the cvar on every read.
 *        If that default string differs from the registered one ("1.0"
 *        from vg_Fun_RegisterCvar vs "1.000000" from "%f"), the engine
 *        prints "cvar ... given initial values" on each read — with
 *        developer 1 that flooded the log once the fun-mode pack started
 *        reading its float cvars every frame. Reusing the registered
 *        string keeps the defaults identical.
 */
static const char *vg_Fun_RegistryDefault(const char *cvar_name)
{
	int i;

	for (i = 0; i < s_vg_fun_registry_count; i++)
	{
		if (Q_stricmp(s_vg_fun_registry[i].name, cvar_name) == 0)
		{
			return s_vg_fun_registry[i].cup_default;
		}
	}
	return NULL;
}

qboolean vg_Fun_IsRegistered(const char *name)
{
	return vg_Fun_RegistryDefault(name) ? qtrue : qfalse;
}

void vg_Fun_EffectiveString(const char *cvar_name, char *buf, int bufsize)
{
	/* Map setting first (g_vg_funmap.c answers only with vg_fun 1 and
	 * vg_fun_mapsettings 1), otherwise the operator's cvar. */
	if (vg_FunMap_Lookup(cvar_name, buf, bufsize))
	{
		return;
	}
	trap_Cvar_VariableStringBuffer(cvar_name, buf, bufsize);
}

int vg_Fun_GetInt(const char *cvar_name, int cup_default)
{
	vmCvar_t   tmp;
	char       buf[64];
	const char *regDefault;

	if (vg_fun.integer == 0)
	{
		return cup_default;
	}

	/* Fun mode: a map setting for this map beats the cvar (temporary
	 * override, the cvar itself stays untouched; see g_vg_funmap.c).
	 * atoi = the same parse the engine uses for vmCvar_t.integer. */
	if (vg_FunMap_Lookup(cvar_name, buf, sizeof(buf)))
	{
		return atoi(buf);
	}

	regDefault = vg_Fun_RegistryDefault(cvar_name);
	if (regDefault)
	{
		Q_strncpyz(buf, regDefault, sizeof(buf));
	}
	else
	{
		Com_sprintf(buf, sizeof(buf), "%d", cup_default);
	}
	trap_Cvar_Register(&tmp, cvar_name, buf, CVAR_ARCHIVE);
	trap_Cvar_Update(&tmp);
	return tmp.integer;
}

void vg_Fun_GetString(const char *cvar_name, const char *cup_default, char *buf, int bufsize)
{
	vmCvar_t tmp;

	/* Same contract as vg_Fun_GetInt: cup mode always yields the cup
	 * default, whatever the admin typed into the cvar. */
	if (vg_fun.integer == 0)
	{
		Q_strncpyz(buf, cup_default, bufsize);
		return;
	}

	/* Map setting override, see vg_Fun_GetInt. */
	if (vg_FunMap_Lookup(cvar_name, buf, bufsize))
	{
		return;
	}

	trap_Cvar_Register(&tmp, cvar_name, cup_default, CVAR_ARCHIVE);
	trap_Cvar_Update(&tmp);
	Q_strncpyz(buf, tmp.string, bufsize);
}

float vg_Fun_GetFloat(const char *cvar_name, float cup_default)
{
	vmCvar_t   tmp;
	char       buf[64];
	const char *regDefault;

	if (vg_fun.integer == 0)
	{
		return cup_default;
	}

	/* Map setting override, see vg_Fun_GetInt. Q_atof = the engine's
	 * parse for vmCvar_t.value. */
	if (vg_FunMap_Lookup(cvar_name, buf, sizeof(buf)))
	{
		return Q_atof(buf);
	}

	/* Registered default string first, see vg_Fun_RegistryDefault. */
	regDefault = vg_Fun_RegistryDefault(cvar_name);
	if (regDefault)
	{
		Q_strncpyz(buf, regDefault, sizeof(buf));
	}
	else
	{
		Com_sprintf(buf, sizeof(buf), "%f", (double)cup_default);
	}
	trap_Cvar_Register(&tmp, cvar_name, buf, CVAR_ARCHIVE);
	trap_Cvar_Update(&tmp);
	return tmp.value;
}

void vg_Fun_RegisterCvar(const char *name, const char *cup_default, int cvar_flags)
{
	vmCvar_t tmp;
	int      i;

	/* Phase 13c (v0.7.2.3): CVAR_SERVERINFO is no longer auto-applied.
	 *
	 * v0.7.2.1 Phase 13 OR-in (`cvar_flags |= CVAR_SERVERINFO`) was
	 * removed because:
	 *   1. It did not solve the cgame visibility problem it was
	 *      intended to fix — `trap_Cvar_VariableStringBuffer` in cgame
	 *      reads the client process's local cvar pool, which is NOT
	 *      auto-populated from CS_SERVERINFO. The correct cgame-side
	 *      pattern is `Info_ValueForKey` on the configstring (see
	 *      `cg_servercmds.c:276` for `vanguard_dev`).
	 *   2. It caused CS_SERVERINFO buffer overflow in production: 9
	 *      vg_fun_* cvars (5 falldmg + 4 doublejump) plus the legacy
	 *      vg_fun master + vanguard_hitbox_mode + g_netcode_profile +
	 *      vanguard_dev pushed the configstring past MAX_INFO_STRING
	 *      (1024 bytes), producing repeated server-log warnings:
	 *        "Info_SetValueForKey: Info string length exceeded"
	 *
	 * The 9 vg_fun_* cvars are server-authoritative: falldmg is read
	 * server-only in `g_active.c::G_FallDamage`; doublejump is read
	 * server-side in `bg_pmove.c::PM_CheckJump` (which also runs on
	 * the client for prediction, but that read needs the configstring
	 * fix in a future release — until then client prediction silently
	 * mismatches and the server-authoritative pmove fires the actual
	 * second-jump).
	 *
	 * `vg_fun` master switch keeps CVAR_SERVERINFO via `gameCvarTable`
	 * in `g_cvars.c` — that is necessary for UI mode-indication and
	 * is a single cvar (no overflow risk).
	 *
	 * Audit: docs/notes/PHASE_13C_HOTFIX.md §2. */

	/* Phase 13b (v0.7.2.2): idempotent registration.
	 *
	 * vg_Fun_Init runs from G_InitGame on EVERY map start AND every
	 * map_restart (Q3 engine convention). The s_vg_fun_registry array
	 * + counter are static globals that persist across G_InitGame calls
	 * (the .so stays loaded between maps). Without this idempotent
	 * check, every map_restart accumulates 9 entries (5 falldmg +
	 * 4 doublejump) and the registry overflows VG_FUN_REGISTRY_MAX
	 * after ~7 maps, silently rejecting all subsequent registrations.
	 *
	 * Discovered v0.7.2.1 production via wahke's server log:
	 *   "VG_Fun: registry full (max=64); cannot register vg_fun_*"
	 * appearing 8 times after several map_restart cycles.
	 *
	 * Effect of pre-fix overflow: registry slots silently dropped,
	 * subsequent calls skipped trap_Cvar_Register (cvar already
	 * existed from map 1 so no functional cvar-pool damage), and
	 * vg_Fun_PrintStatus accuracy degraded. Engine cvar reads via
	 * trap_Cvar_VariableStringBuffer were unaffected (registry-
	 * independent path).
	 *
	 * Fix: walk the registry first; if the name already exists,
	 * re-apply trap_Cvar_Register (engine merges flags + leaves the
	 * live value untouched) and return without bumping the counter.
	 * Behaviour for the genuine first registration is unchanged. */
	for (i = 0; i < s_vg_fun_registry_count; i++)
	{
		if (Q_stricmp(s_vg_fun_registry[i].name, name) == 0)
		{
			s_vg_fun_registry[i].cvar_flags = cvar_flags;
			trap_Cvar_Register(&tmp, name, cup_default, cvar_flags);
			return;
		}
	}

	if (s_vg_fun_registry_count >= VG_FUN_REGISTRY_MAX)
	{
		G_Printf("VG_Fun: registry full (max=%d); cannot register %s\n",
		         VG_FUN_REGISTRY_MAX, name);
		return;
	}

	Q_strncpyz(s_vg_fun_registry[s_vg_fun_registry_count].name,
	           name, sizeof(s_vg_fun_registry[0].name));
	Q_strncpyz(s_vg_fun_registry[s_vg_fun_registry_count].cup_default,
	           cup_default, sizeof(s_vg_fun_registry[0].cup_default));
	s_vg_fun_registry[s_vg_fun_registry_count].cvar_flags = cvar_flags;
	s_vg_fun_registry_count++;

	/* Pre-register with the engine so admins can `\set name X`
	 * immediately, and so trap_Cvar_VariableString lookups in
	 * vg_Fun_PrintStatus return the live admin-set value rather
	 * than a placeholder. The local `tmp` is throwaway — features
	 * that need to read the cvar repeatedly should keep their own
	 * vmCvar_t handle (or use vg_Fun_GetInt for ad-hoc reads). */
	trap_Cvar_Register(&tmp, name, cup_default, cvar_flags);
}

qboolean vg_Fun_IsActive(void)
{
	return (vg_fun.integer != 0) ? qtrue : qfalse;
}

const char *vg_Fun_ModeString(void)
{
	return vg_fun.integer ? "fun" : "cup";
}

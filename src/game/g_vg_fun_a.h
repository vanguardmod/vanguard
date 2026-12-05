/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * g_vg_fun_a.h — internal header of fun-mode feature group A
 * ("items & classes"), shared by its files only:
 *
 *   g_vg_fun_a.c           cvar registration, per-frame cache, info list
 *   g_vg_fun_drop.c        #1  drop / give items (vg_drop command)
 *   g_vg_fun_pickany.c     #18 any class picks up any weapon
 *   g_vg_fun_packthrow.c   #17 pack throwing distance / arc
 *   g_vg_fun_adrenshare.c  #11 medics share adrenaline
 *   g_vg_fun_classsteal.c  #12 take over the class of a dead teammate
 *   g_vg_fun_livesteal.c   #13 steal a uniform from behind, victim lives
 *
 * (numbers = ranked shortlist of the fun-feature catalogue). The hooks
 * the rest of the game calls are declared in g_vanguard.h; this header
 * only carries the cache struct, so the feature files read one shared,
 * already clamped copy of the cvars instead of calling vg_Fun_Get* in
 * their hot paths (that re-registers a vmCvar per call, see
 * g_vg_funmods.c "Why a per-frame cache").
 *
 * Cup lock: vg_FunA_Refresh reads every value through vg_Fun_Get*,
 * which returns the cup default (= off) while vg_fun is 0, so all
 * fields below hold "off" on a cup server whatever the cvars say.
 */

#ifndef VANGUARD_G_VG_FUN_A_H
#define VANGUARD_G_VG_FUN_A_H

#include "g_vg_fun_a_core.h"

/* vg_fun_drop bits: which kinds of item a player may drop. */
#define VG_FUNA_DROP_WEAPON  1
#define VG_FUNA_DROP_NADE    2
#define VG_FUNA_DROP_CLIP    4

/* gentity_t.vgDropKind: what a /vg_drop item is (0 = not one). */
#define VG_FUNA_KIND_WEAPON  1
#define VG_FUNA_KIND_NADE    2
#define VG_FUNA_KIND_CLIP    3

/* gclient_t.vgStealKind: which hold-to-steal action is running. */
#define VG_FUNA_STEAL_CLASS  1   /* class steal from a teammate's body */
#define VG_FUNA_STEAL_LIVE   2   /* uniform steal from a living enemy  */

/* vg_fun_drop_weapons bits: which weapons "vg_drop weapon" accepts. */
#define VG_FUNA_DROPW_PRIMARY   1   /* every class primary incl. heavy weapons */
#define VG_FUNA_DROPW_PISTOL    2   /* sidearms (pistols, akimbo)              */

/* vg_fun_pickany_weapons bits: which foreign weapons can be picked up. */
#define VG_FUNA_PICK_LIGHT   1   /* SMGs and plain rifles                    */
#define VG_FUNA_PICK_RIFLENADE 2 /* rifles with grenade launcher (engineer)  */
#define VG_FUNA_PICK_SCOPED  4   /* scoped rifles: K43, Garand, FG42         */
#define VG_FUNA_PICK_HEAVY   8   /* panzer/bazooka, MG, mortar, flamethrower */

/* vg_fun_packthrow_packs bits. */
#define VG_FUNA_PACK_HEALTH  1
#define VG_FUNA_PACK_AMMO    2

/* vg_fun_adrenshare bits: the ways a medic can share his adrenaline. */
#define VG_FUNA_ADREN_FIRE     1   /* fire the syringe while aiming at a teammate */
#define VG_FUNA_ADREN_CMD      2   /* /vg_adrenother command                      */
#define VG_FUNA_ADREN_ACTIVATE 4   /* +activate on a teammate, syringe in hand    */

/**
 * @brief Group A's cvar values as of the current server frame, clamped
 *        to their documented ranges (vg_FunA_Refresh). Every toggle is
 *        0 in cup mode.
 */
typedef struct
{
	/* #1 drop / give (g_vg_fun_drop.c) */
	int drop;              /* vg_fun_drop bitmask, 0 = off                    */
	int dropWeapons;       /* vg_fun_drop_weapons bitmask, 1..3               */
	int dropCooldown;      /* ms between two drops of one player, 250..60000  */
	int dropTeamOnly;      /* s only the own team may pick up, 0..60          */
	int dropLifetime;      /* s until a dropped grenade/clip vanishes, 5..120 */
	int dropNades;         /* grenades per drop, 1..5                         */
	int dropClips;         /* clips per drop, 1..5                            */
	int dropMax;           /* live grenade/clip drops on the map, 1..128      */
	int dropPerPlayer;     /* live grenade/clip drops per player, 1..16       */

	/* #18 pick up any weapon (g_vg_fun_pickany.c) */
	qboolean pickAny;      /* vg_fun_pickany                                  */
	int pickAnyClasses;    /* class bitmask of who may, 0 = all               */
	int pickAnyWeapons;    /* VG_FUNA_PICK_* bitmask, 1..15                   */

	/* #17 pack throwing (g_vg_fun_packthrow.c) */
	float packScale;       /* vg_fun_packthrow multiplier, 0.5..10, 1 = off   */
	float packPitch;       /* max. pitch in degrees, 30 (stock)..89           */
	float packUp;          /* extra upward speed u/s, 0..600                  */
	int packPacks;         /* VG_FUNA_PACK_* bitmask, 1..3                    */

	/* #11 adrenaline sharing (g_vg_fun_adrenshare.c) */
	int adrenShare;        /* VG_FUNA_ADREN_* bitmask, 0 = off                */
	int adrenRange;        /* reach in units, 32..512                         */
	int adrenDuration;     /* ms of adrenaline for the teammate, 1000..30000  */
	qboolean adrenSelf;    /* medic gets a dose too when sharing              */
	float adrenXp;         /* first-aid XP per share, 0..10                   */

	/* #12 class stealing (g_vg_fun_classsteal.c) */
	qboolean classSteal;   /* vg_fun_classsteal                               */
	int classStealMs;      /* hold time in ms, 250..10000                     */
	int classStealClasses; /* classes that can be taken over, 0 = all         */
	int classStealAmmo;    /* 0 empty, 1 one clip, 2 full loadout             */
	qboolean classStealKeep; /* respawn as the new class                      */
	qboolean classStealCharge; /* keep the charge bar (else it starts empty)  */
	qboolean classStealLimits; /* respect team_max<class> limits              */

	/* #13 live uniform stealing (g_vg_fun_livesteal.c) */
	qboolean liveSteal;    /* vg_fun_livesteal                                */
	int liveStealMs;       /* hold time in ms, 500..15000                     */
	int liveStealRange;    /* max. distance in units, 32..128                 */
	int liveStealCone;     /* opening angle of the "behind" cone, 30..180     */
	int liveStealCooldown; /* ms between two steals of one thief, 0..120000   */
	qboolean liveStealNotify; /* tell the victim                              */
	float liveStealXp;     /* covert-ops XP per steal, 0..20                  */
} vg_funa_t;

/**
 * @brief The cache, filled by vg_FunA_Refresh (g_vg_fun_a.c). Returned
 *        through an accessor instead of an extern variable because the
 *        coding style forbids new globals (docs/CODING_STYLE.md); the
 *        struct itself is a file-static of g_vg_fun_a.c, like s_fm in
 *        g_vg_funmods.c.
 */
const vg_funa_t *vg_FunA(void);

/**
 * @brief Developer diagnostics of group A: G_Printf only with
 *        developer 1, like the pack's VG_Regen/VG_Drag lines. One place
 *        so the format ("VG_FunA: <feature> ...") stays greppable.
 */
void QDECL vg_FunA_Diag(const char *fmt, ...) _attribute((format(printf, 1, 2)));

/* The helpers below need the SDK types: this header is only included
 * by group A's .c files, always after g_local.h. */

/**
 * @brief Is w the primary weapon of any class of either team?
 *        (g_vg_fun_pickany.c; also decides what /vg_drop weapon takes.)
 */
qboolean vg_FunA_IsAnyClassPrimary(weapon_t w);

/**
 * @brief Hold-to-steal bookkeeping shared by the class steal and the
 *        live uniform steal (g_vg_fun_classsteal.c).
 *
 *        vg_FunA_StealProgress starts a new hold when kind or target
 *        changed, prints the progress every 250 ms and returns 0..100;
 *        vg_FunA_StealReset ends a hold (done, aim lost, released).
 */
int vg_FunA_StealProgress(gentity_t *ent, int kind, gentity_t *target, int durationMs);
void vg_FunA_StealReset(gentity_t *ent);

#endif /* VANGUARD_G_VG_FUN_A_H */

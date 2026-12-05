/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * g_vg_fun_d.h — internal header of the fun-mode feature group "D":
 * play dead, poison syringes, dog tags and hurt speed.
 *
 * Who includes this: only the five qagame files of the group
 * (g_vg_fun_d.c = cvars/cache/info/test command glue, and one file per
 * feature: g_vg_fun_playdead.c, g_vg_fun_poison.c, g_vg_fun_dogtags.c,
 * g_vg_fun_hurtspeed.c). The hooks the stock game files call are
 * declared in g_vanguard.h (section "Fun group D"), so stock files never
 * see this header.
 *
 * Why one shared cache for four features: like g_vg_funmods.c, every
 * value is read once per server frame through the vg_Fun_Get* helpers
 * (cup lock + map settings) into one struct, so the per-client hot
 * paths (ClientThink, damage, touch) never query the cvar system. The
 * struct is file-static in g_vg_fun_d.c and handed out read-only by
 * vg_FunD_Cfg() — no new global (docs/CODING_STYLE.md).
 *
 * Cup lock: every cup default is "off" / the stock value, so with
 * vg_fun 0 every entry point returns at its first line.
 */

#ifndef VANGUARD_GAME_G_VG_FUN_D_H
#define VANGUARD_GAME_G_VG_FUN_D_H

#include "g_local.h"
#include "g_vanguard.h"
#include "g_vg_fun_d_core.h"

/** Poison cure sources, bits of vg_fun_poison_cure. */
#define VG_POISON_CURE_HEALTHPACK  1   /* med packs and map health items (Pickup_Health) */
#define VG_POISON_CURE_CABINET     2   /* health cabinets (trigger_heal)                  */
#define VG_POISON_CURE_ADRENALINE  4   /* the medic's own adrenaline needle               */

/** Poison effects, bits of vg_fun_poison_effects. */
#define VG_POISON_FX_VICTIM_HINT   1   /* centre print "You are poisoned ..." to the victim     */
#define VG_POISON_FX_ATTACKER_MSG  2   /* popup "You poisoned X" to the medic                   */
#define VG_POISON_FX_TICK_HINT     4   /* small popup per tick with the remaining time          */

/** Dog tag announcements, bits of vg_fun_dogtags_announce. */
#define VG_TAG_ANN_COLLECTOR       1   /* popup to the collector ("+1 tag, N total")            */
#define VG_TAG_ANN_VICTIM          2   /* popup to the victim when his tag is taken / denied    */
#define VG_TAG_ANN_ALL             4   /* one chat-area line for everybody per confirmed tag    */

/**
 * @brief Group D settings of the current server frame, already clamped.
 *        Filled by vg_FunD_Refresh (g_vg_fun_d.c); ranges are documented
 *        at the registration in vg_FunD_RegisterCvars and in
 *        docs/VG_FUN_MODE.md.
 */
typedef struct
{
	/* play dead */
	qboolean pdOn;           /* vg_fun_playdead                              */
	int pdClasses;           /* class bitmask, 0 = all                       */
	int pdMinMs;             /* min lying time before getting up, 0..10000   */
	int pdMaxSec;            /* automatic get-up, 0 = never, 0..300          */
	int pdCooldownSec;       /* seconds after getting up before the next use */
	int pdGetupMs;           /* get-up lock (revive animation), 0..3000      */
	qboolean pdObjective;    /* may an objective carrier play dead?          */
	qboolean pdFoolBots;     /* Omni-bots see a play-dead enemy as dead      */

	/* poison */
	qboolean poOn;           /* vg_fun_poison                                */
	int poDamage;            /* damage per tick, 1..50                       */
	int poIntervalMs;        /* ms between ticks, 250..5000                  */
	int poDurationSec;       /* 0 = until cured / dead, 0..120               */
	qboolean poLethal;       /* may the poison kill?                         */
	int poCure;              /* VG_POISON_CURE_* bits                        */
	int poCooldownMs;        /* per medic between two injections, 250..10000 */
	qboolean poAmmo;         /* an injection uses up a syringe               */
	int poRange;             /* reach in units, 32..128 (stock syringe: 64)  */
	int poEffects;           /* VG_POISON_FX_* bits                          */
	float poSlow;            /* speed factor while poisoned, 0.3..1.0        */

	/* dog tags */
	qboolean dtOn;           /* vg_fun_dogtags                               */
	int dtLifetimeSec;       /* seconds a tag lies around, 5..300            */
	int dtMax;               /* max tags on the map at once, 1..128          */
	int dtXp;                /* battle-sense XP per confirmed tag, 0..20     */
	qboolean dtDeny;         /* team mates may pick up (deny) a tag          */
	qboolean dtReviveRemoves;/* a revive removes the victim's tag            */
	int dtAnnounce;          /* VG_TAG_ANN_* bits                            */
	qboolean dtAnyDeath;     /* also drop on suicide / team kill / world     */

	/* hurt speed */
	qboolean hsOn;           /* vg_fun_hurtspeed                             */
	int hsStartPct;          /* % of max health where slowing starts, 1..100 */
	float hsFloor;           /* speed factor at 0 HP, 0.1..1.0               */
	int hsClasses;           /* class bitmask, 0 = all                       */
} vg_fund_cfg_t;

/** @brief The settings of this server frame (never NULL). */
const vg_fund_cfg_t *vg_FunD_Cfg(void);

/* ---- per-feature entry points used by the glue (g_vg_fun_d.c) ---- */

/* play dead (g_vg_fun_playdead.c) */
void     vg_FunPD_PreMove(gentity_t *ent, usercmd_t *ucmd);
void     vg_FunPD_PlayerDie(gentity_t *ent);
void     vg_FunPD_Toggle(gentity_t *ent, qboolean fromTest);
void     vg_FunPD_FeatureOff(void);

/* poison (g_vg_fun_poison.c) */
void     vg_FunPO_PreMove(gentity_t *ent);
void     vg_FunPO_PlayerDie(gentity_t *ent);
qboolean vg_FunPO_Inject(gentity_t *medic, gentity_t *victim);
float    vg_FunPO_SpeedScale(gentity_t *ent);
void     vg_FunPO_Frame(void);

/* dog tags (g_vg_fun_dogtags.c) */
void     vg_FunDT_PlayerDie(gentity_t *self, gentity_t *attacker, int mod);
void     vg_FunDT_Frame(void);
void     vg_FunDT_List(void);

/* hurt speed (g_vg_fun_hurtspeed.c) */
float    vg_FunHS_SpeedScale(gentity_t *ent);

#endif /* VANGUARD_GAME_G_VG_FUN_D_H */

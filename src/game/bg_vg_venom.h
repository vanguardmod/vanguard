/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 *
 * VanguardMod is built on ETLegacy (https://www.etlegacy.com),
 * which is licensed under GPL-3.0-or-later.
 */

/*
 * bg_vg_venom.h — the SDK-free rules of the "Venom", the fun-mode
 * rotary-barrel heavy gun (v0.14.0).
 *
 * What the Venom is
 * -----------------
 * A heavy gun with a cluster of rotating barrels: holding fire first
 * spins the barrels up (no shot yet), then it fires continuously while
 * the barrels stay at full speed, and after letting go they spin down.
 * Pressing fire again during the spin-down starts from the current
 * speed, so short pauses cost little. Optionally the gun overheats like
 * the stock mobile MG42 (same pmove heat code, own numbers).
 *
 * It is a fun-mode weapon only: it exists through the weapon war
 * "venom" (vg_fun_weaponwar venom / !war venom) and the switch
 * vg_fun_venom (the !insanity flag "venom"). It is in no class table,
 * so it never shows in the limbo menu, can never be picked as a class
 * weapon, has no map item and is never dropped. Cup mode (vg_fun 0)
 * cannot hand it out at all.
 *
 * Clean-room note: rotary guns with a spin-up exist in other games and
 * mods. Only the general idea (spin up, fire, spin down, overheat) was
 * used. All numbers below are our own, derived from ETLegacy's own
 * mobile MG42 row (bg_misc.c), and nothing was taken from another
 * mod's code, weapon files or assets.
 *
 * Why an SDK-free core
 * --------------------
 * The spin state machine runs in pmove, i.e. on the server AND in
 * cgame's prediction; both must compute bit-identical results or the
 * client would see the barrels jitter and shots predicted at the wrong
 * moment. Keeping the arithmetic in one SDK-free file (integer maths,
 * no floats) lets tests/venom/test_vg_venom.c pin every boundary with a
 * plain C90 compiler, like the other *_core files.
 *
 * Built into qagame AND cgame (bg_ prefix = both CMake globs). This
 * file must not include any SDK header.
 */

#ifndef VANGUARD_GAME_BG_VG_VENOM_H
#define VANGUARD_GAME_BG_VG_VENOM_H

/* ------------------------------------------------------------------ */
/* Spin                                                               */
/* ------------------------------------------------------------------ */

/**
 * Full barrel speed in the spin unit. The spin is stored in
 * ps.stats[STAT_VG_VENOM_SPIN] (a networked signed 16-bit playerState
 * slot) as a fraction of the full speed: 0 = barrels still,
 * VG_VENOM_SPIN_FULL = full speed, the gun may fire.
 *
 * Why a fraction and not milliseconds: the value does not depend on the
 * configured spin-up time, so an admin changing the cvar mid-spin does
 * not make the barrels jump.
 *
 * Why 30000 and not 1000: the per-frame step is rounded up (see
 * vg_Venom_StepSpin). With 1000 units, 1 ms frames (g_fixedphysics) and
 * a 600 ms spin-up the exact step 1.67 rounds to 2 and the gun would
 * fire after 500 ms. 30000 divides evenly by every whole-second and
 * most common spin-up times (step 50 for 1 ms / 600 ms) and still fits
 * the 16-bit slot (max 32767).
 */
#define VG_VENOM_SPIN_FULL 30000

/**
 * @brief Advance the barrel spin by one pmove frame.
 *
 * Integer only (bit-identical on server and client). Spin-up and
 * spin-down are linear; the step is rounded UP so a tiny frame time can
 * never stall the barrels at a value just below full speed.
 *
 * @param spin       current spin, 0..VG_VENOM_SPIN_FULL (clamped here)
 * @param want       1 = fire is held and the gun may fire (spin up),
 *                   0 = spin down
 * @param msec       frame time in ms (<= 0 = no change)
 * @param spinupMs   time from 0 to full speed (0 = instant)
 * @param spindownMs time from full speed to 0 (0 = instant stop)
 * @return the new spin, 0..VG_VENOM_SPIN_FULL
 */
int vg_Venom_StepSpin(int spin, int want, int msec, int spinupMs, int spindownMs);

/**
 * @brief May the gun fire at this spin? Only at full barrel speed.
 */
int vg_Venom_CanFire(int spin);

/* ------------------------------------------------------------------ */
/* Sound state machine (cgame)                                        */
/* ------------------------------------------------------------------ */

/**
 * Sound states. cgame keeps one per player and plays:
 *   SPINUP   - the spin-up sound once, when the state is entered
 *   FIRE     - the firing loop, every frame while in the state
 *   SPINDOWN - the spin-down sound once, when the state is entered
 *   IDLE     - nothing
 * The one-shots go to the same entity channel, so a spin-down cuts a
 * running spin-up off (and the other way round) instead of overlapping.
 */
typedef enum
{
	VG_VSND_IDLE = 0,
	VG_VSND_SPINUP,
	VG_VSND_FIRE,
	VG_VSND_SPINDOWN
} vg_venom_snd_t;

/**
 * @brief The next sound state.
 *
 * @param prevState the state of the last frame (VG_VSND_*)
 * @param prevSpin  the spin of the last frame
 * @param spin      the spin now
 * @param firing    1 while shots are actually leaving the gun (cgame:
 *                  a fire event within the last few shot intervals), so
 *                  an overheated or empty gun at full speed does not
 *                  play the firing loop
 * @return VG_VSND_*
 */
int vg_Venom_SoundState(int prevState, int prevSpin, int spin, int firing);

/**
 * @brief Barrel roll angle advance for one client frame, in degrees.
 *
 * Visual only (cgame): the barrels turn at VG_VENOM_BARREL_DPS degrees
 * per second at full spin, proportionally slower while spinning up or
 * down.
 *
 * @param spin spin 0..VG_VENOM_SPIN_FULL
 * @param msec client frame time in ms
 */
float vg_Venom_BarrelStep(int spin, int msec);

/** Barrel speed at full spin, degrees per second (5 turns per second). */
#define VG_VENOM_BARREL_DPS 1800.0f

/* ------------------------------------------------------------------ */
/* Settings                                                           */
/* ------------------------------------------------------------------ */

/**
 * The tunables, in the order of the settings table (bg_vg_venom.c).
 * The order is also the field order of the packed "vgv" key in the
 * CS_VG_FUN configstring (vg_Venom_PackSettings), so only append.
 */
typedef enum
{
	VG_VENOM_MODE = 0,      /* vg_fun_venom: 0 off, 1 soldiers' MG -> Venom, 2 everyone */
	VG_VENOM_SPINUP,        /* vg_fun_venom_spinup, ms                                   */
	VG_VENOM_SPINDOWN,      /* vg_fun_venom_spindown, ms                                 */
	VG_VENOM_FIRERATE,      /* vg_fun_venom_firerate, ms between shots                   */
	VG_VENOM_DAMAGE,        /* vg_fun_venom_damage, per bullet                           */
	VG_VENOM_SPREAD,        /* vg_fun_venom_spread, stock spread units                   */
	VG_VENOM_CLIP,          /* vg_fun_venom_clip, rounds per belt                        */
	VG_VENOM_AMMO,          /* vg_fun_venom_ammo, reserve rounds                         */
	VG_VENOM_HEAT,          /* vg_fun_venom_heat, 0/1 overheat on                        */
	VG_VENOM_HEAT_TIME,     /* vg_fun_venom_heat_time, ms of fire until overheat         */
	VG_VENOM_COOLDOWN,      /* vg_fun_venom_cooldown, heat ms cooled per second          */
	VG_VENOM_HEAT_RECOVERY, /* vg_fun_venom_heat_recovery, ms locked after an overheat   */
	VG_VENOM_NUM_SETTINGS
} vg_venom_setting_t;

/**
 * @brief One tunable: its cvar, cup-default string and allowed range.
 */
typedef struct
{
	const char *cvar;     /* vg_fun_venom_*                         */
	const char *def;      /* default as registered (string)         */
	int min;              /* clamp range, inclusive                 */
	int max;
} vg_venom_setting_def_t;

/** @brief Row i of the settings table, NULL out of range. */
const vg_venom_setting_def_t *vg_Venom_Setting(int i);

/**
 * @brief Clamp a raw value of setting i into its range. An out-of-range
 *        index returns 0.
 */
int vg_Venom_Clamp(int i, int value);

/**
 * @brief Pack the (already clamped) values into the CS_VG_FUN key
 *        "vgv": comma-separated integers in table order.
 *
 * Why one packed key: CS_VG_FUN is an info string (1 KB in total) that
 * already carries ~20 fun keys; twelve "vg_fun_venom_*" keys would cost
 * ~300 bytes, the packed form ~50.
 *
 * @param values VG_VENOM_NUM_SETTINGS values
 * @param out    receives the string ("" when size is too small)
 * @param size   size of out
 */
void vg_Venom_PackSettings(const int *values, char *out, int size);

/**
 * @brief Read field i of a packed "vgv" value, clamped. A missing or
 *        empty field (older server, shorter string) yields the default.
 */
int vg_Venom_UnpackSetting(const char *packed, int i);

/* ------------------------------------------------------------------ */
/* Assets and availability                                            */
/* ------------------------------------------------------------------ */

/**
 * The asset contract. The code ships without any model, texture or
 * sound for the Venom; the owner delivers original or freely licensed
 * assets later (asset wishlist, section 3.3). Until then the weapon is
 * compiled in but unavailable.
 *
 * REQUIRED files must all exist, otherwise:
 *   - the server sets vg_fun_venom_available 0 and refuses every way to
 *     hand the gun out ("Venom assets not installed"),
 *   - cgame does not parse weapons/venom.weap at all (no missing-file
 *     warnings, no default-shader boxes).
 * OPTIONAL files are used when present and silently skipped otherwise.
 * RESERVED files: see VG_VENOM_ASSET_RESERVED.
 *
 * Model conventions (ET's): v_venom.md3 hangs on tag_weapon of the
 * first-person hands model (stock MG42 hands, see venom.weap); both gun
 * models carry a tag named "tag_barrel" on the barrel axis, pointing
 * forward (+X); the barrel models have their origin on that axis and
 * are rolled around +X by the code.
 *
 * Since the assets ship in the mod pk3 that every client downloads,
 * "the server has them" equals "every client has them": presence is a
 * packaging fact, checked once at map start (trap_FS_FOpenFile).
 */
#define VG_VENOM_ASSET_REQUIRED 1
#define VG_VENOM_ASSET_OPTIONAL 0
/* RESERVED files are part of the wishlist but not loaded by this code:
 * the pickup model/sound and the limbo card (the Venom has no map item
 * and is not in the limbo menu), the texture (loaded through the
 * models' own shader references), and an own first-person hands model
 * with its animation table (venom.weap uses the stock MG42 hands and
 * weapon.cfg; point the two lines there at the own files once they
 * exist). Listed so the contract in one place is complete. */
#define VG_VENOM_ASSET_RESERVED 2

/** @brief One file of the asset contract. */
typedef struct
{
	const char *path;      /* game path inside the pk3            */
	int required;          /* VG_VENOM_ASSET_* (required/optional/reserved) */
	const char *what;      /* short description (docs, vg_funinfo) */
} vg_venom_asset_t;

/** @brief Number of files in the asset contract. */
int vg_Venom_AssetCount(void);

/** @brief File i of the contract, NULL out of range. */
const vg_venom_asset_t *vg_Venom_Asset(int i);

/**
 * @brief Are all REQUIRED assets present? (Optional and reserved files
 *        never block.)
 *
 * @param exists callback: 1 if the game path exists (qagame and cgame
 *               pass a trap_FS_FOpenFile wrapper, the test a mock)
 * @param missing receives the first missing required path, or NULL
 *               (may be NULL)
 * @return 1 = available, 0 = not
 */
int vg_Venom_AssetsPresent(int (*exists)(const char *path), const char **missing);

/* ------------------------------------------------------------------ */
/* Gating                                                             */
/* ------------------------------------------------------------------ */

/* Why a request for the Venom was refused (vg_Venom_Gate). */
#define VG_VENOM_OK          0
#define VG_VENOM_NO_FUN      1   /* vg_fun 0 (cup mode): never        */
#define VG_VENOM_NO_ASSETS   2   /* the asset contract is not met     */

/**
 * @brief May the server hand out the Venom right now?
 *
 * The single gate used by the weapon war, the vg_fun_venom spawn hook,
 * the !war / !insanity answers and the safety net that strips the gun
 * from anyone who should not have it. Cup mode wins over everything.
 *
 * @param funOn     vg_fun master switch (1 = fun mode)
 * @param available vg_fun_venom_available (the asset check)
 * @return VG_VENOM_OK or the refusal reason
 */
int vg_Venom_Gate(int funOn, int available);

/**
 * @brief What a player spawns with under vg_fun_venom.
 *
 * @param mode       clamped vg_fun_venom (0/1/2)
 * @param isSoldier  1 if the player is a soldier
 * @param primaryIsMG 1 if his primary is the mobile MG42 / Browning
 * @return 0 = nothing changes, 1 = replace the MG with the Venom,
 *         2 = give the Venom in addition (and select it)
 */
int vg_Venom_SpawnRule(int mode, int isSoldier, int primaryIsMG);

#endif /* VANGUARD_GAME_BG_VG_VENOM_H */

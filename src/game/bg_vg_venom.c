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
 * bg_vg_venom.c — spin state machine, sound states, settings table,
 * asset contract and gating of the fun-mode Venom. See bg_vg_venom.h
 * for the design and why this file is SDK-free.
 *
 * Clean-room: written from our own design notes (spin up -> fire ->
 * spin down, optional overheat). No code, numbers or files of another
 * mod's rotary gun were looked at.
 */

#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>

#include "bg_vg_venom.h"

/* ------------------------------------------------------------------ */
/* Spin                                                               */
/* ------------------------------------------------------------------ */

int vg_Venom_StepSpin(int spin, int want, int msec, int spinupMs, int spindownMs)
{
	int step;

	/* Clamp the input first: the value comes from the network (a
	 * playerState slot) and a corrupt or stale value must not make the
	 * maths below overflow or leave the range. */
	if (spin < 0)
	{
		spin = 0;
	}
	else if (spin > VG_VENOM_SPIN_FULL)
	{
		spin = VG_VENOM_SPIN_FULL;
	}
	if (msec <= 0)
	{
		return spin;
	}
	/* pmove never runs frames longer than ~200 ms (it splits them), but
	 * the cgame simulation of other players may see a hitch of seconds
	 * after a vid_restart; cap it so msec * 1000 cannot overflow. */
	if (msec > 10000)
	{
		msec = 10000;
	}

	if (want)
	{
		if (spinupMs <= 0)
		{
			return VG_VENOM_SPIN_FULL;
		}
		/* Rounded up so the gun is never LATER than configured (and a
		 * step can never be 0, which would stall the barrels); the fine
		 * unit (VG_VENOM_SPIN_FULL) keeps the "earlier" error below one
		 * frame. msec * 30000 <= 3e8 fits a 32-bit int. */
		step = (msec * VG_VENOM_SPIN_FULL + spinupMs - 1) / spinupMs;
		spin += step;
		return spin > VG_VENOM_SPIN_FULL ? VG_VENOM_SPIN_FULL : spin;
	}

	if (spindownMs <= 0)
	{
		return 0;
	}
	step  = (msec * VG_VENOM_SPIN_FULL + spindownMs - 1) / spindownMs;
	spin -= step;
	return spin < 0 ? 0 : spin;
}

int vg_Venom_CanFire(int spin)
{
	return spin >= VG_VENOM_SPIN_FULL ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* Sound states                                                       */
/* ------------------------------------------------------------------ */

int vg_Venom_SoundState(int prevState, int prevSpin, int spin, int firing)
{
	/* Shots leaving the gun always mean the firing loop. */
	if (firing && spin > 0)
	{
		return VG_VSND_FIRE;
	}
	if (spin <= 0)
	{
		return VG_VSND_IDLE;
	}
	if (spin > prevSpin)
	{
		return VG_VSND_SPINUP;
	}
	if (spin < prevSpin)
	{
		return VG_VSND_SPINDOWN;
	}
	/* Unchanged spin (two client frames inside one prediction step, or
	 * the barrels held at full speed while the gun is overheated or
	 * empty): keep the state, except that the firing loop must stop as
	 * soon as no shots come any more. */
	if (prevState == VG_VSND_FIRE)
	{
		return spin >= VG_VENOM_SPIN_FULL ? VG_VSND_SPINUP : VG_VSND_SPINDOWN;
	}
	if (prevState < VG_VSND_IDLE || prevState > VG_VSND_SPINDOWN)
	{
		return VG_VSND_IDLE;
	}
	return prevState;
}

float vg_Venom_BarrelStep(int spin, int msec)
{
	if (spin <= 0 || msec <= 0)
	{
		return 0.0f;
	}
	if (spin > VG_VENOM_SPIN_FULL)
	{
		spin = VG_VENOM_SPIN_FULL;
	}
	if (msec > 1000)
	{
		msec = 1000;   /* a hitch must not spin the barrels a full turn per frame of lag */
	}
	return VG_VENOM_BARREL_DPS * ((float)spin / (float)VG_VENOM_SPIN_FULL) * ((float)msec / 1000.0f);
}

/* ------------------------------------------------------------------ */
/* Settings                                                           */
/* ------------------------------------------------------------------ */

/*
 * The tunables. Every number is our own design, anchored on ETLegacy's
 * mobile MG42 row in bg_misc.c (damage 18, 50 ms between shots, spread
 * 2500 unset / x0.05 set, 150-round belt, 450 carried, heat 1500 with
 * 330/s cooling and 2000 ms recovery):
 *
 *   spinup 600 ms     long enough that peeking a corner costs something
 *                     (the MG42 fires on the first click), short enough
 *                     to feel responsive. 0..3000.
 *   spindown 1000 ms  a re-press within ~1 s fires again quickly, the
 *                     "keep the barrels warm" play. 100..5000 (0 would
 *                     make the spin-down sound pointless).
 *   firerate 40 ms    1500 rounds/min, faster than the MG42's 1200 - the
 *                     defining trait of a rotary gun. 25..200.
 *   damage 14         14 dmg / 40 ms = 350 dmg/s, slightly below the
 *                     MG42's 360 to pay for the higher rate of hits and
 *                     not needing to deploy. 1..100.
 *   spread 900        between an SMG (400) and the undeployed MG42
 *                     (2500): usable from the hip, not a sniper; the
 *                     stock crouch/prone MG bonus still applies.
 *                     0..4000.
 *   clip 150          one MG42 belt. 10..500.
 *   ammo 300          two spare belts (MG42 starts with 300 too).
 *                     0..999 (ammo slots are 16-bit; 999 keeps the HUD
 *                     at three digits).
 *   heat 1            overheating on by default, like the MG42.
 *   heat_time 4000 ms of continuous fire until the overheat (MG42:
 *                     1500 ms) - 100 rounds, two thirds of a belt.
 *                     500..20000.
 *   cooldown 800      heat ms removed per second: a full gun is cool
 *                     again after 5 s (MG42: 4.5 s). 100..10000.
 *   heat_recovery 2500 ms the overheated gun stays locked (MG42 2000).
 *                     500..10000.
 *
 * vg_fun_venom (mode) is the !insanity switch: 0 off, 1 = soldiers who
 * spawn with the mobile MG get the Venom instead, 2 = everyone gets it
 * (soldiers with an MG instead of it, everyone else in addition).
 */
static const vg_venom_setting_def_t vg_venom_settings[VG_VENOM_NUM_SETTINGS] =
{
	{ "vg_fun_venom",               "0",    0,   2     },
	{ "vg_fun_venom_spinup",        "600",  0,   3000  },
	{ "vg_fun_venom_spindown",      "1000", 100, 5000  },
	{ "vg_fun_venom_firerate",      "40",   25,  200   },
	{ "vg_fun_venom_damage",        "14",   1,   100   },
	{ "vg_fun_venom_spread",        "900",  0,   4000  },
	{ "vg_fun_venom_clip",          "150",  10,  500   },
	{ "vg_fun_venom_ammo",          "300",  0,   999   },
	{ "vg_fun_venom_heat",          "1",    0,   1     },
	{ "vg_fun_venom_heat_time",     "4000", 500, 20000 },
	{ "vg_fun_venom_cooldown",      "800",  100, 10000 },
	{ "vg_fun_venom_heat_recovery", "2500", 500, 10000 }
};

const vg_venom_setting_def_t *vg_Venom_Setting(int i)
{
	return (i >= 0 && i < VG_VENOM_NUM_SETTINGS) ? &vg_venom_settings[i] : NULL;
}

int vg_Venom_Clamp(int i, int value)
{
	const vg_venom_setting_def_t *s = vg_Venom_Setting(i);

	if (!s)
	{
		return 0;
	}
	if (value < s->min)
	{
		return s->min;
	}
	if (value > s->max)
	{
		return s->max;
	}
	return value;
}

void vg_Venom_PackSettings(const int *values, char *out, int size)
{
	char buf[16];
	int  i, len = 0, n;

	if (!out || size <= 0)
	{
		return;
	}
	out[0] = '\0';
	for (i = 0; i < VG_VENOM_NUM_SETTINGS; i++)
	{
		/* sprintf into a fixed buffer: the values are clamped to at most
		 * five digits, so 16 bytes always fit (C90 has no snprintf). */
		sprintf(buf, i ? ",%d" : "%d", vg_Venom_Clamp(i, values ? values[i] : 0));
		n = 0;
		while (buf[n])
		{
			n++;
		}
		if (len + n + 1 > size)
		{
			out[0] = '\0';   /* never publish a truncated (shifted) list */
			return;
		}
		for (n = 0; buf[n]; n++)
		{
			out[len++] = buf[n];
		}
		out[len] = '\0';
	}
}

int vg_Venom_UnpackSetting(const char *packed, int i)
{
	const vg_venom_setting_def_t *s = vg_Venom_Setting(i);
	const char                   *p = packed;
	int                          field = 0;

	if (!s)
	{
		return 0;
	}
	/* Walk to field i. */
	while (p && *p && field < i)
	{
		if (*p == ',')
		{
			field++;
		}
		p++;
	}
	if (!p || field != i || *p == '\0' || *p == ',')
	{
		return vg_Venom_Clamp(i, atoi(s->def));
	}
	return vg_Venom_Clamp(i, atoi(p));
}

/* ------------------------------------------------------------------ */
/* Asset contract                                                     */
/* ------------------------------------------------------------------ */

/*
 * Paths follow the asset wishlist (section 3.3) and ET's conventions:
 * weapon models under models/weapons2/<name>/, sounds under
 * sound/weapons/<name>/, HUD icons under icons/ (the .tga is what the
 * shader "icons/iconw_venom" loads when no script shader exists).
 * weapons/venom.weap is our own text file and ships with the code; it
 * references only REQUIRED files plus stock files (MG42 hands and
 * first-person animation table, MG42 muzzle flash, stock brass, stock
 * impact sounds/marks, stock dry-fire click). The OPTIONAL files are
 * loaded by cg_vg_venom.c after an existence check, so a missing one
 * never prints a warning.
 */
static const vg_venom_asset_t vg_venom_assets[] =
{
	{ "weapons/venom.weap",                          VG_VENOM_ASSET_REQUIRED, "weapon definition (ships with the code)"   },
	{ "models/weapons2/venom/v_venom.md3",           VG_VENOM_ASSET_REQUIRED, "first-person model, with tag_barrel"       },
	{ "models/weapons2/venom/venom.md3",             VG_VENOM_ASSET_REQUIRED, "world (third-person) model, with tag_barrel" },
	{ "sound/weapons/venom/venom_spinup.wav",        VG_VENOM_ASSET_REQUIRED, "barrels spin up"                           },
	{ "sound/weapons/venom/venom_fire.wav",          VG_VENOM_ASSET_REQUIRED, "firing loop"                               },
	{ "sound/weapons/venom/venom_spindown.wav",      VG_VENOM_ASSET_REQUIRED, "barrels spin down"                         },
	{ "sound/weapons/venom/venom_reload.wav",        VG_VENOM_ASSET_REQUIRED, "reload"                                    },
	{ "icons/iconw_venom.tga",                       VG_VENOM_ASSET_REQUIRED, "HUD / kill feed icon"                      },
	{ "icons/iconw_venom_1_select.tga",              VG_VENOM_ASSET_REQUIRED, "weapon selection icon"                     },
	{ "models/weapons2/venom/v_venom_barrel.md3",    VG_VENOM_ASSET_OPTIONAL, "first-person rotating barrels"             },
	{ "models/weapons2/venom/venom_barrel.md3",      VG_VENOM_ASSET_OPTIONAL, "world rotating barrels"                    },
	{ "sound/weapons/venom/venom_fire_far.wav",      VG_VENOM_ASSET_OPTIONAL, "distant firing loop"                       },
	{ "sound/weapons/venom/venom_empty.wav",         VG_VENOM_ASSET_OPTIONAL, "empty click (stock click otherwise)"       },
	{ "models/weapons2/venom/venom.tga",             VG_VENOM_ASSET_RESERVED, "skin texture (referenced by the models)"   },
	{ "models/weapons2/venom/venom_pickup.md3",      VG_VENOM_ASSET_RESERVED, "pickup model (no map item)"                },
	{ "sound/weapons/venom/venom_pickup.wav",        VG_VENOM_ASSET_RESERVED, "pickup sound (no map item)"                },
	{ "gfx/limbo/venom_card.tga",                    VG_VENOM_ASSET_RESERVED, "limbo card (not in the limbo menu)"        },
	{ "models/weapons2/venom/v_venom_hand.md3",      VG_VENOM_ASSET_RESERVED, "own first-person hands (stock MG42 hands used)" },
	{ "models/weapons2/venom/weapon.cfg",            VG_VENOM_ASSET_RESERVED, "animation table for own hands"             }
};

#define VG_VENOM_N_ASSETS ((int)(sizeof(vg_venom_assets) / sizeof(vg_venom_assets[0])))

int vg_Venom_AssetCount(void)
{
	return VG_VENOM_N_ASSETS;
}

const vg_venom_asset_t *vg_Venom_Asset(int i)
{
	return (i >= 0 && i < VG_VENOM_N_ASSETS) ? &vg_venom_assets[i] : NULL;
}

int vg_Venom_AssetsPresent(int (*exists)(const char *path), const char **missing)
{
	int i;

	if (missing)
	{
		*missing = NULL;
	}
	if (!exists)
	{
		return 0;
	}
	for (i = 0; i < VG_VENOM_N_ASSETS; i++)
	{
		if (vg_venom_assets[i].required == VG_VENOM_ASSET_REQUIRED && !exists(vg_venom_assets[i].path))
		{
			if (missing)
			{
				*missing = vg_venom_assets[i].path;
			}
			return 0;
		}
	}
	return 1;
}

/* ------------------------------------------------------------------ */
/* Gating                                                             */
/* ------------------------------------------------------------------ */

int vg_Venom_Gate(int funOn, int available)
{
	/* Cup first: in cup mode the answer is "no" even with the assets. */
	if (!funOn)
	{
		return VG_VENOM_NO_FUN;
	}
	if (!available)
	{
		return VG_VENOM_NO_ASSETS;
	}
	return VG_VENOM_OK;
}

int vg_Venom_SpawnRule(int mode, int isSoldier, int primaryIsMG)
{
	switch (mode)
	{
	case 1:
		/* Only the soldier's mobile MG is swapped; an SMG soldier keeps
		 * his SMG (he did not pick the heavy weapon). */
		return (isSoldier && primaryIsMG) ? 1 : 0;
	case 2:
		/* Everyone. A soldier with the MG gets the Venom INSTEAD of it,
		 * two belt-fed guns on one back would only clutter his bank. */
		return (isSoldier && primaryIsMG) ? 1 : 2;
	default:
		return 0;
	}
}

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
 * bg_vg_tripmine.c — SDK-free rules of the fun-mode trip mine
 * (v0.15.0). See bg_vg_tripmine.h for what the trip mine is and why the
 * decisions live here. No game headers: tests/tripmine builds this
 * file alone with a C90 compiler.
 */

#include "bg_vg_tripmine.h"

#include <stddef.h>   /* NULL */

/* ------------------------------------------------------------------ */
/* Settings                                                           */
/* ------------------------------------------------------------------ */

/*
 * Defaults and why:
 *   on 0           every fun feature is off until an operator wants it.
 *   classes 4      DEPRECATED and ignored (engineer only, see the header):
 *                  the row stays so old configs and .vgfun files that
 *                  set it still load silently and the table order
 *                  (vg_funinfo, docs) does not shift. Default and range
 *                  unchanged for the same reason.
 *   arm 2000       "nach ~2 s" of the design; long enough that the
 *                  placer can step away, short enough to set a trap
 *                  behind you while retreating.
 *   wire 512       "max. ~512 Einheiten": a wide corridor or a door
 *                  frame, not a whole courtyard.
 *   damage 250     the stock landmine's splashDamage / splashRadius
 *   radius 250     (bg_misc.c): "Schaden wie eine Landmine".
 *   delay 500      the click must be audible before the blast; half a
 *                  second lets a sprinting enemy get ~1 m away, so the
 *                  wire rewards attention without being useless.
 *   per_player 2   enough for a front and a back door, not enough to
 *   per_team 6     wall off a map; 6 = three engineers' worth.
 *   wire_visible 1 enemies see the (subtle) wire: the owner's texture
 *                  brief asks for a wire that is noticed "nur bei
 *                  genauem Hinsehen", i.e. fair but easy to miss.
 *   charge 50      the stock landmine's half bar at skill level 0.
 * Ranges keep the server sane (no 0-unit wire, no 10 000-unit blast,
 * no 1000 mines per team flooding the entity list).
 */
static const vg_tm_setting_def_t vg_tm_settings[VG_TM_NUM_SETTINGS] =
{
	{ "vg_fun_tripmines",              "0",    0, 1     },
	{ "vg_fun_tripmines_classes",      "4",    0, 31    },
	{ "vg_fun_tripmines_arm",          "2000", 0, 10000 },
	{ "vg_fun_tripmines_wire",         "512",  VG_TM_WIRE_MIN, 2048 },
	{ "vg_fun_tripmines_damage",       "250",  1, 1000  },
	{ "vg_fun_tripmines_radius",       "250",  16, 1000 },
	{ "vg_fun_tripmines_delay",        "500",  0, 5000  },
	{ "vg_fun_tripmines_per_player",   "2",    1, 20    },
	{ "vg_fun_tripmines_per_team",     "6",    1, 64    },
	{ "vg_fun_tripmines_wire_visible", "1",    0, 1     },
	{ "vg_fun_tripmines_charge",       "50",   0, 100   }
};

const vg_tm_setting_def_t *vg_TM_Setting(int i)
{
	return (i >= 0 && i < VG_TM_NUM_SETTINGS) ? &vg_tm_settings[i] : NULL;
}

int vg_TM_Clamp(int i, int value)
{
	const vg_tm_setting_def_t *d = vg_TM_Setting(i);

	if (!d)
	{
		return 0;
	}
	if (value < d->min)
	{
		return d->min;
	}
	if (value > d->max)
	{
		return d->max;
	}
	return value;
}

/* ------------------------------------------------------------------ */
/* Gate                                                               */
/* ------------------------------------------------------------------ */

int vg_TM_Gate(int funOn, int on, int cls, int war)
{
	/* Order = the order of the reasons a player would want to hear:
	 * cup mode first (nothing else matters), then the switch, then the
	 * war (it overrides every loadout), then the class. The class is no
	 * setting any more: only the engineer (VG_TM_CLASS) carries it, see
	 * "Engineer only" in bg_vg_tripmine.h. */
	if (!funOn)
	{
		return VG_TM_NO_FUN;
	}
	if (!on)
	{
		return VG_TM_OFF;
	}
	if (war)
	{
		return VG_TM_WAR;
	}
	if (cls != VG_TM_CLASS)
	{
		return VG_TM_NO_CLASS;
	}
	return VG_TM_OK;
}

int vg_TM_ClassesDeprecatedWarn(int classes)
{
	/* The old default (engineer bit only) is exactly what the mod does
	 * now: no reason to nag. Everything else (0 = "all", soldier bits,
	 * engineer plus others) asked for more than engineers. */
	return classes != VG_TM_CLASS_BIT ? 1 : 0;
}

int vg_TM_LimboShows(int funOn, int on, int team, int cls, int war)
{
	/* 1 = TEAM_AXIS, 2 = TEAM_ALLIES (bg_public.h team_t): the limbo
	 * panel draws no loadout for spectators, so neither does this. */
	if (team != 1 && team != 2)
	{
		return 0;
	}
	return vg_TM_Gate(funOn, on, cls, war) == VG_TM_OK ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* Placement                                                          */
/* ------------------------------------------------------------------ */

int vg_TM_JudgeWall(float fraction, float normalZ, int world, int badSurf)
{
	float nz = normalZ < 0.f ? -normalZ : normalZ;

	if (fraction >= 1.f)
	{
		return VG_TM_PLACE_NO_WALL;
	}
	/* Surface checks before the angle: a sky brush is "no place" even
	 * when it is vertical. Movers and entities are refused because the
	 * mine would hang in the air once the door opens (a mine does not
	 * ride along with its wall). */
	if (badSurf || !world)
	{
		return VG_TM_PLACE_BAD_SURFACE;
	}
	if (nz > VG_TM_WALL_MAX_NZ)
	{
		return VG_TM_PLACE_NOT_WALL;
	}
	return VG_TM_PLACE_OK;
}

int vg_TM_JudgeWire(int hit, float length, int startSolid)
{
	/* A wire that starts inside a brush (a mine pushed into a thin
	 * pillar or a corner) has no sane end point: same verdict as a
	 * wire that is too short. */
	if (startSolid)
	{
		return VG_TM_PLACE_TOO_SHORT;
	}
	if (!hit)
	{
		return VG_TM_PLACE_NO_OPPOSITE;
	}
	if (length < (float)VG_TM_WIRE_MIN)
	{
		return VG_TM_PLACE_TOO_SHORT;
	}
	return VG_TM_PLACE_OK;
}

int vg_TM_JudgeLimits(int playerCount, int teamCount, int perPlayer, int perTeam)
{
	if (playerCount >= perPlayer)
	{
		return VG_TM_PLACE_PLAYER_LIMIT;
	}
	if (teamCount >= perTeam)
	{
		return VG_TM_PLACE_TEAM_LIMIT;
	}
	return VG_TM_PLACE_OK;
}

int vg_TM_Remaining(int playerCount, int teamCount, int perPlayer, int perTeam)
{
	int own  = perPlayer - playerCount;
	int team = perTeam - teamCount;
	int left = own < team ? own : team;

	/* Negative when an admin lowered a limit below the mines already on
	 * the map (they stay until used / defused): nothing left, not -2. */
	return left > 0 ? left : 0;
}

/* ------------------------------------------------------------------ */
/* Trigger                                                            */
/* ------------------------------------------------------------------ */

int vg_TM_SegmentHitsBox(const float a[3], const float b[3], const float mins[3], const float maxs[3])
{
	/* Liang-Barsky / slab clipping of the parameter t in [0,1]: for
	 * every axis keep the part of the segment that lies between the two
	 * planes of the box; the segment touches the box when something is
	 * left after all three axes. Inclusive comparisons, so touching a
	 * face counts. */
	float t0 = 0.f, t1 = 1.f;
	int   k;

	for (k = 0; k < 3; k++)
	{
		float d = b[k] - a[k];

		if (d == 0.f)
		{
			/* Parallel to this slab: inside or never. */
			if (a[k] < mins[k] || a[k] > maxs[k])
			{
				return 0;
			}
		}
		else
		{
			float tn = (mins[k] - a[k]) / d;
			float tf = (maxs[k] - a[k]) / d;

			if (tn > tf)
			{
				float tmp = tn;

				tn = tf;
				tf = tmp;
			}
			if (tn > t0)
			{
				t0 = tn;
			}
			if (tf < t1)
			{
				t1 = tf;
			}
			if (t0 > t1)
			{
				return 0;
			}
		}
	}
	return 1;
}

int vg_TM_Triggers(int mineTeam, int playerTeam, int playerAlive)
{
	/* 1 = TEAM_AXIS, 2 = TEAM_ALLIES (bg_public.h team_t). */
	if (!playerAlive)
	{
		return 0;
	}
	if (playerTeam != 1 && playerTeam != 2)
	{
		return 0;
	}
	return playerTeam != mineTeam ? 1 : 0;
}

int vg_TM_CanDefuse(int mineTeam, int mineOwner, int playerTeam, int playerNum)
{
	if (playerTeam != 1 && playerTeam != 2)
	{
		return 0;
	}
	if (playerNum == mineOwner)
	{
		return 1;
	}
	return playerTeam != mineTeam ? 1 : 0;
}

int vg_TM_DefuseStep(int progress, int fastHands)
{
	progress += fastHands ? VG_TM_DISARM_RATE * 2 : VG_TM_DISARM_RATE;
	if (progress > VG_TM_DISARM_DONE)
	{
		progress = VG_TM_DISARM_DONE;
	}
	if (progress < 0)
	{
		progress = 0;
	}
	return progress;
}

/* ------------------------------------------------------------------ */
/* Charge                                                             */
/* ------------------------------------------------------------------ */

float vg_TM_ChargeCoeff(int percent, int upgraded)
{
	float c;

	if (percent < 0)
	{
		percent = 0;
	}
	if (percent > 100)
	{
		percent = 100;
	}
	c = (float)percent / 100.f;
	/* The stock landmine row: {.5f, .33f}. Same ratio for the upgrade,
	 * written as a product of two exactly-representable steps so the
	 * server and the client prediction get the same float. */
	if (upgraded)
	{
		c = c * 0.66f;
	}
	return c;
}

/* ------------------------------------------------------------------ */
/* Assets                                                             */
/* ------------------------------------------------------------------ */

/* The contract of wishlist 3.5 (required = part of the complete set). */
static const vg_tm_asset_t vg_tm_assets[] =
{
	{ VG_TM_MODEL,           VG_TM_ASSET_REQUIRED },
	{ VG_TM_MODEL_TEX,       VG_TM_ASSET_REQUIRED },
	{ VG_TM_WIRE_TEX,        VG_TM_ASSET_REQUIRED },
	{ VG_TM_SND_PLACE,       VG_TM_ASSET_REQUIRED },
	{ VG_TM_SND_ARM,         VG_TM_ASSET_REQUIRED },
	{ VG_TM_SND_TRIGGER,     VG_TM_ASSET_REQUIRED },
	{ VG_TM_ICON,            VG_TM_ASSET_REQUIRED },
	{ VG_TM_ICON_SELECT,     VG_TM_ASSET_REQUIRED },
	{ VG_TM_MODEL_LED,       VG_TM_ASSET_OPTIONAL },
	{ VG_TM_MODEL_VIEW,      VG_TM_ASSET_OPTIONAL },
	{ VG_TM_SND_DEFUSE,      VG_TM_ASSET_OPTIONAL },
	{ VG_TM_WIRE_TEX_AXIS,   VG_TM_ASSET_OPTIONAL },
	{ VG_TM_WIRE_TEX_ALLIES, VG_TM_ASSET_OPTIONAL }
};

#define VG_TM_N_ASSETS ((int)(sizeof(vg_tm_assets) / sizeof(vg_tm_assets[0])))

int vg_TM_AssetCount(void)
{
	return VG_TM_N_ASSETS;
}

const vg_tm_asset_t *vg_TM_Asset(int i)
{
	return (i >= 0 && i < VG_TM_N_ASSETS) ? &vg_tm_assets[i] : NULL;
}

int vg_TM_AssetsPresent(int (*exists)(const char *path), const char **missing)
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
	for (i = 0; i < VG_TM_N_ASSETS; i++)
	{
		if (vg_tm_assets[i].required == VG_TM_ASSET_REQUIRED && !exists(vg_tm_assets[i].path))
		{
			if (missing)
			{
				*missing = vg_tm_assets[i].path;
			}
			return 0;
		}
	}
	return 1;
}

void vg_TM_AssetsSummary(int (*exists)(const char *path), int *reqHave, int *reqTotal, int *optHave, int *optTotal)
{
	int i, rh = 0, rt = 0, oh = 0, ot = 0;

	for (i = 0; i < VG_TM_N_ASSETS; i++)
	{
		int have = exists ? (exists(vg_tm_assets[i].path) ? 1 : 0) : 0;

		if (vg_tm_assets[i].required == VG_TM_ASSET_REQUIRED)
		{
			rt++;
			rh += have;
		}
		else
		{
			ot++;
			oh += have;
		}
	}
	if (reqHave)
	{
		*reqHave = rh;
	}
	if (reqTotal)
	{
		*reqTotal = rt;
	}
	if (optHave)
	{
		*optHave = oh;
	}
	if (optTotal)
	{
		*optTotal = ot;
	}
}

int vg_TM_WireChoice(int haveSingle, int haveAxis, int haveAllies)
{
	/* The single wire of the wishlist wins: it is the owner's own
	 * design brief (subtle, team-neutral). The team pair only counts as
	 * a pair, see VG_TM_WIRE_TEX_AXIS. */
	if (haveSingle)
	{
		return 1;
	}
	if (haveAxis && haveAllies)
	{
		return 2;
	}
	return 0;
}

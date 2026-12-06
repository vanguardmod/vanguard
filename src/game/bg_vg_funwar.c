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
 * bg_vg_funwar.c — tables and pure rules of weapon wars, !war /
 * !insanity and the fun cameras. See bg_vg_funwar.h for why this is one
 * SDK-free table shared by qagame, cgame and the unit test.
 *
 * Clean-room note: weapon wars, "insanity" switches and missile/killer
 * cameras exist in other ET mods (NoQuarter's !war / !insanity were the
 * community's example). Only the idea and the public list of modes were
 * used; nothing here is derived from another mod's code.
 */

#include <math.h>
#include <stddef.h>

#include "bg_vg_funwar.h"
#include "bg_vg_i18n.h"   /* VG_N_: marks the !insanity labels for the extractor */

/* ------------------------------------------------------------------ */
/* Helpers                                                            */
/* ------------------------------------------------------------------ */

/* ASCII lower case without <ctype.h>: the locale of the host must not
 * change which words the server accepts. */
static int vg_fw_lower(int c)
{
	return (c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c;
}

/* Case-insensitive equality; NULL counts as "". */
static int vg_fw_eq(const char *a, const char *b)
{
	if (!a)
	{
		a = "";
	}
	if (!b)
	{
		b = "";
	}
	while (*a && *b)
	{
		if (vg_fw_lower((unsigned char)*a) != vg_fw_lower((unsigned char)*b))
		{
			return 0;
		}
		a++;
		b++;
	}
	return (*a == '\0' && *b == '\0') ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* Weapon-war modes                                                   */
/* ------------------------------------------------------------------ */

/*
 * The mode table, in vg_weaponwar_t order (index = enum value; row 0 is
 * the "off" placeholder so the index matches). Defaults, and why:
 *
 *   regenDefault  only for the modes whose weapon is a handful of single
 *                 shots (grenades, rifle grenades, syringes): without a
 *                 refill those wars end after four throws and everyone
 *                 is down to the knife. 5 s per unit keeps a steady
 *                 trickle without turning the map into a grenade carpet.
 *                 Firearm modes keep 0 (= stock ammo, vg_fun_regen_ammo
 *                 applies) so the v0.13 modes behave exactly as before.
 *   chargePercent binoculars: an artillery call needs a full field-ops
 *                 bar (~30 s); a war where you wait half a minute per
 *                 shot is no war, so 25 % (4x faster). Smoke: the covert
 *                 bar, 50 %. Everything else stock (100).
 */
static const vg_ww_mode_t vg_ww_modes[VG_WW_COUNT] =
{
	/* name          weapon              flags                                   regen  charge */
	{ "off",         VG_WWW_NONE,        0,                                      0,     100 },
	{ "panzer",      VG_WWW_PANZER,      VG_WWF_KEEP_EMPTY,                      0,     100 },
	{ "sniper",      VG_WWW_K43,         0,                                      0,     100 },
	{ "rifle",       VG_WWW_KAR98,       VG_WWF_NO_ALT,                          0,     100 },
	{ "knife",       VG_WWW_NONE,        0,                                      0,     100 },
	{ "grenade",     VG_WWW_GRENADE,     VG_WWF_TOPUP,                           5,     100 },
	{ "riflenade",   VG_WWW_RIFLENADE,   VG_WWF_ALT_ONLY | VG_WWF_TOPUP,         5,     100 },
	{ "flamethrower", VG_WWW_FLAMER,     0,                                      0,     100 },
	{ "poison",      VG_WWW_SYRINGE,     VG_WWF_TOPUP,                           5,     100 },
	{ "smoke",       VG_WWW_SMOKEBOMB,   0,                                      0,     50  },
	{ "binoculars",  VG_WWW_BINOCULARS,  VG_WWF_ARTILLERY,                       0,     25  },
	{ "pliers",      VG_WWW_PLIERS,      VG_WWF_NO_KNIFE,                        0,     100 },
	{ "mortar",      VG_WWW_MORTAR,      VG_WWF_KEEP_EMPTY,                      0,     100 },
	{ "smg",         VG_WWW_SMG,         0,                                      0,     100 },
	{ "mg",          VG_WWW_MG,          0,                                      0,     100 },
	{ "pistol",      VG_WWW_PISTOL,      0,                                      0,     100 },
	/* v0.14.0: the Venom rotary gun. Parses like every mode, but qagame
	 * only runs it with the weapon's assets installed (!war refuses,
	 * the cvar path falls back to "no war": g_vg_funmods.c and
	 * vg_pm_weaponwar_mode). No flags: a normal clip weapon. */
	{ "venom",       VG_WWW_VENOM,       0,                                      0,     100 }
};

/* Extra spellings admins actually type. Each maps to a mode; the
 * canonical names above are matched first. */
static const struct
{
	const char *word;
	vg_weaponwar_t mode;
} vg_ww_aliases[] =
{
	{ "panzerfaust",  VG_WW_PANZER     },
	{ "bazooka",      VG_WW_PANZER     },
	{ "rocket",       VG_WW_PANZER     },
	{ "k43",          VG_WW_SNIPER     },
	{ "garand",       VG_WW_SNIPER     },
	{ "kar98",        VG_WW_RIFLE      },
	{ "carbine",      VG_WW_RIFLE      },
	{ "nade",         VG_WW_GRENADE    },
	{ "nades",        VG_WW_GRENADE    },
	{ "grenades",     VG_WW_GRENADE    },
	{ "riflegrenade", VG_WW_RIFLENADE  },
	{ "riflenades",   VG_WW_RIFLENADE  },
	{ "rnade",        VG_WW_RIFLENADE  },
	{ "flamer",       VG_WW_FLAMER     },
	{ "flame",        VG_WW_FLAMER     },
	{ "syringe",      VG_WW_POISON     },
	{ "needle",       VG_WW_POISON     },
	{ "arty",         VG_WW_BINOCULARS },
	{ "artillery",    VG_WW_BINOCULARS },
	{ "binocs",       VG_WW_BINOCULARS },
	{ "mp40",         VG_WW_SMG        },
	{ "thompson",     VG_WW_SMG        },
	{ "mg42",         VG_WW_MG         },
	{ "browning",     VG_WW_MG         },
	{ "luger",        VG_WW_PISTOL     },
	{ "colt",         VG_WW_PISTOL     },
	{ NULL,           VG_WW_NONE       }
};

const vg_ww_mode_t *vg_WW_Mode(int mode)
{
	if (mode <= VG_WW_NONE || mode >= VG_WW_COUNT)
	{
		return NULL;
	}
	return &vg_ww_modes[mode];
}

vg_weaponwar_t vg_WW_Parse(const char *s, int *known)
{
	int i;

	if (known)
	{
		*known = 1;
	}
	if (!s || !s[0] || vg_fw_eq(s, "off") || vg_fw_eq(s, "none") || vg_fw_eq(s, "0"))
	{
		return VG_WW_NONE;
	}
	for (i = VG_WW_NONE + 1; i < VG_WW_COUNT; i++)
	{
		if (vg_fw_eq(s, vg_ww_modes[i].name))
		{
			return (vg_weaponwar_t)i;
		}
	}
	for (i = 0; vg_ww_aliases[i].word; i++)
	{
		if (vg_fw_eq(s, vg_ww_aliases[i].word))
		{
			return vg_ww_aliases[i].mode;
		}
	}
	if (known)
	{
		*known = 0;
	}
	return VG_WW_NONE;
}

const char *vg_WW_Name(int mode)
{
	if (mode <= VG_WW_NONE || mode >= VG_WW_COUNT)
	{
		return vg_ww_modes[0].name;
	}
	return vg_ww_modes[mode].name;
}

int vg_WW_RegenSeconds(int mode, int cvarSeconds)
{
	const vg_ww_mode_t *m = vg_WW_Mode(mode);

	if (!m)
	{
		return 0;
	}
	if (cvarSeconds < 0)
	{
		return 0;   /* -1: never, even for the refilled modes */
	}
	if (cvarSeconds > 300)
	{
		cvarSeconds = 300;
	}
	return cvarSeconds ? cvarSeconds : m->regenDefault;
}

int vg_WW_ChargePercent(int mode, float cvarFactor)
{
	const vg_ww_mode_t *m = vg_WW_Mode(mode);
	int                p;

	if (!m)
	{
		return 100;
	}
	if (cvarFactor <= 0.0f)
	{
		return m->chargePercent;
	}
	if (cvarFactor < 0.05f)
	{
		cvarFactor = 0.05f;
	}
	if (cvarFactor > 1.0f)
	{
		cvarFactor = 1.0f;
	}
	/* Round to the nearest percent (0.25 -> 25, not 24 from float
	 * representation). */
	p = (int)(cvarFactor * 100.0f + 0.5f);
	return p < 5 ? 5 : (p > 100 ? 100 : p);
}

int vg_WW_ChargeShift(int percent, int frameMs, int *carry)
{
	int num, shift;

	if (percent >= 100 || percent <= 0 || frameMs <= 0)
	{
		if (carry)
		{
			*carry = 0;
		}
		return 0;
	}
	/* Bar progress per frame must be frameMs * 100 / percent; pmove
	 * already counts frameMs, so the extra is frameMs * (100-p) / p. */
	num   = frameMs * (100 - percent) + (carry ? *carry : 0);
	shift = num / percent;
	if (carry)
	{
		*carry = num - shift * percent;
	}
	return shift;
}

/* ------------------------------------------------------------------ */
/* !insanity                                                          */
/* ------------------------------------------------------------------ */

/*
 * The whitelist. Order = order of the !insanity listing and of the
 * admin menu buttons. Every entry is an existing fun feature; the
 * command only switches it, every other setting of the feature (damage,
 * delays, ...) stays as the operator configured it. Values:
 *
 *   ammo        3 = reserve AND clip infinite: "unlimited ammo" means no
 *               reload at all, which is what players expect from it.
 *   kick        80 = bit 16 (unarmed dynamite) + bit 64 (armed dynamite):
 *               the "kickable dynamite" of the community request. Other
 *               kick bits the operator set (grenades ...) stay untouched.
 *   guided /    the two values of vg_fun_rocket_guided; switching one on
 *   homing      replaces the other, switching one off leaves the other.
 *   rocketcam / the two bits of vg_fun_missilecam.
 *   mortarcam
 *
 *   venom       vg_fun_venom 1 (the soldier's mobile MG becomes the
 *               Venom); 0 switches it off. !insanity refuses it while
 *               the Venom's assets are missing (g_vg_fun_warcmds.c).
 *
 *   tripmines   vg_fun_tripmines 1 (v0.15.0): engineers get the trip
 *               mine at once; 0 takes it away and clears the live
 *               mines. Works without the owner's assets (stock
 *               stand-ins), so no refusal like the Venom's.
 *
 *   hns         vg_fun_hns 1 (v0.16.0): Hide 'n Seek rounds start after
 *               a short countdown; 0 ends the running round and restores
 *               the teams (g_vg_fun_hns.c). Also reachable as !hns
 *               on|off, which uses the same "insanity" permission: one
 *               switch, one permission.
 */
/*
 * Labels (last column, v0.15.0): what players read in the announcement.
 * Most reuse msgids that already name the feature in the fun-mode join
 * line / !funinfo list (g_vg_fun_insanity.c, g_vg_funmods.c), so de.po
 * keeps one translation per feature and both places agree. They are
 * noun phrases in the nominative on purpose: the announcement puts the
 * label after a colon ("switched on: killer cam"), so German needs no
 * accusative form of every label.
 */
static const vg_ins_feature_t vg_ins_features[] =
{
	{ "instantspawn", "vg_fun_instantspawn", VG_INS_BOOL,  1, VG_N_("instant spawn") },
	{ "ammo",         "vg_fun_infiniteammo", VG_INS_BOOL,  3, VG_N_("infinite ammo") },
	{ "nocharge",     "vg_fun_nocharge",     VG_INS_BOOL,  1, VG_N_("no charge cost") },
	{ "mortarcam",    "vg_fun_missilecam",   VG_INS_BITS,  VG_CAM_MORTAR, VG_N_("mortar cam") },
	{ "rocketcam",    "vg_fun_missilecam",   VG_INS_BITS,  VG_CAM_ROCKET, VG_N_("rocket cam") },
	{ "guided",       "vg_fun_rocket_guided", VG_INS_VALUE, 1, VG_N_("guided rockets") },
	{ "homing",       "vg_fun_rocket_guided", VG_INS_VALUE, 2, VG_N_("homing rockets") },
	{ "dogtags",      "vg_fun_dogtags",      VG_INS_BOOL,  1, VG_N_("dog tags") },
	{ "poison",       "vg_fun_poison",       VG_INS_BOOL,  1, VG_N_("poison syringes") },
	{ "killerhp",     "vg_fun_killerhp",     VG_INS_BITS,  1, VG_N_("killer health on death") },
	{ "kick",         "vg_fun_kick",         VG_INS_BITS,  16 | 64, VG_N_("kickable dynamite") },
	{ "killercam",    "vg_fun_killercam",    VG_INS_BOOL,  1, VG_N_("killer cam") },
	{ "venom",        "vg_fun_venom",        VG_INS_BOOL,  1, VG_N_("Venom replaces the soldier MG") },
	{ "tripmines",    "vg_fun_tripmines",    VG_INS_BOOL,  1, VG_N_("trip mines") },
	{ "hns",          "vg_fun_hns",          VG_INS_BOOL,  1, VG_N_("Hide 'n Seek") }
};

#define VG_INS_N ((int)(sizeof(vg_ins_features) / sizeof(vg_ins_features[0])))

static const struct
{
	const char *word;
	const char *feature;
} vg_ins_aliases[] =
{
	{ "spawn",          "instantspawn" },
	{ "unlimitedammo",  "ammo"         },
	{ "infiniteammo",   "ammo"         },
	{ "charge",         "nocharge"     },
	{ "unlimitedcharge", "nocharge"    },
	{ "guidedrockets",  "guided"       },
	{ "homingrockets",  "homing"       },
	{ "tags",           "dogtags"      },
	{ "attackerhealth", "killerhp"     },
	{ "killerinfo",     "killerhp"     },
	{ "dynamite",       "kick"         },
	{ "kickdynamite",   "kick"         },
	{ "panzercam",      "rocketcam"    },
	{ "tripmine",       "tripmines"    },
	{ "mines",          "tripmines"    },
	{ "hideandseek",    "hns"          },
	{ "hidenseek",      "hns"          },
	{ NULL,             NULL           }
};

int vg_INS_Count(void)
{
	return VG_INS_N;
}

const vg_ins_feature_t *vg_INS_Get(int i)
{
	return (i >= 0 && i < VG_INS_N) ? &vg_ins_features[i] : NULL;
}

int vg_INS_Find(const char *name)
{
	int i, j;

	if (!name || !name[0])
	{
		return -1;
	}
	for (i = 0; i < VG_INS_N; i++)
	{
		if (vg_fw_eq(name, vg_ins_features[i].name))
		{
			return i;
		}
	}
	for (j = 0; vg_ins_aliases[j].word; j++)
	{
		if (vg_fw_eq(name, vg_ins_aliases[j].word))
		{
			if (!vg_ins_aliases[j].feature)
			{
				return -1;
			}
			for (i = 0; i < VG_INS_N; i++)
			{
				if (vg_fw_eq(vg_ins_aliases[j].feature, vg_ins_features[i].name))
				{
					return i;
				}
			}
		}
	}
	return -1;
}

int vg_INS_IsOn(const vg_ins_feature_t *f, int cvarValue)
{
	if (!f)
	{
		return 0;
	}
	switch (f->kind)
	{
	case VG_INS_BITS:
		return ((cvarValue & f->value) == f->value) ? 1 : 0;
	case VG_INS_VALUE:
		return (cvarValue == f->value) ? 1 : 0;
	default:
		/* BOOL: any non-zero value counts as on (an operator may have
		 * written 2 for a 0/1 cvar; the feature reads it as on too). */
		return cvarValue ? 1 : 0;
	}
}

int vg_INS_NewValue(const vg_ins_feature_t *f, int cvarValue, int on)
{
	if (!f)
	{
		return cvarValue;
	}
	switch (f->kind)
	{
	case VG_INS_BITS:
		return on ? (cvarValue | f->value) : (cvarValue & ~f->value);
	case VG_INS_VALUE:
		if (on)
		{
			return f->value;
		}
		return (cvarValue == f->value) ? 0 : cvarValue;
	default:
		return on ? f->value : 0;
	}
}

int vg_INS_ParseSwitch(const char *s)
{
	if (vg_fw_eq(s, "1") || vg_fw_eq(s, "on") || vg_fw_eq(s, "yes") || vg_fw_eq(s, "true")
	    || vg_fw_eq(s, "an") || vg_fw_eq(s, "ein"))
	{
		return 1;
	}
	if (vg_fw_eq(s, "0") || vg_fw_eq(s, "off") || vg_fw_eq(s, "no") || vg_fw_eq(s, "false")
	    || vg_fw_eq(s, "aus"))
	{
		return 0;
	}
	return -1;
}

/* ------------------------------------------------------------------ */
/* Cameras                                                            */
/* ------------------------------------------------------------------ */

int vg_CAM_MissileBits(int serverBits, int clientBits)
{
	return serverBits & clientBits & (VG_CAM_ROCKET | VG_CAM_MORTAR);
}

int vg_CAM_ToggleValue(int current, const char *arg, int onValue)
{
	int sw;

	/* No argument: the key-bind case - flip between off and the full
	 * "on" value. Any non-zero value counts as on, so a player who set
	 * cg_vgMissileCam 1 (rocket only) by hand gets "off" first and the
	 * full default afterwards, never a half-remembered bitmask. */
	if (!arg || !arg[0])
	{
		return current ? 0 : onValue;
	}
	/* Same switch words as !insanity (incl. German an/aus), so the
	 * manual can document one vocabulary for every on/off argument. */
	sw = vg_INS_ParseSwitch(arg);
	if (sw < 0)
	{
		return -1;
	}
	return sw ? onValue : 0;
}

int vg_CAM_KillerCamActive(int deathTime, int now, int seconds)
{
	if (deathTime <= 0 || now < deathTime)
	{
		return 0;
	}
	if (seconds < 1)
	{
		seconds = 1;
	}
	if (seconds > 10)
	{
		seconds = 10;
	}
	return (now - deathTime < seconds * 1000) ? 1 : 0;
}

void vg_CAM_ChasePosition(const float *eye, float yawDeg, float back, float up,
                          float *outPos, float *outAng)
{
	double yaw = yawDeg * 3.14159265358979323846 / 180.0;
	float  fx  = (float)cos(yaw);
	float  fy  = (float)sin(yaw);
	float  dx, dy, dz, horiz;

	outPos[0] = eye[0] - fx * back;
	outPos[1] = eye[1] - fy * back;
	outPos[2] = eye[2] + up;

	/* Look from the camera at the eye. */
	dx    = eye[0] - outPos[0];
	dy    = eye[1] - outPos[1];
	dz    = eye[2] - outPos[2];
	horiz = (float)sqrt((double)(dx * dx + dy * dy));

	/* Quake pitch: positive = looking down. */
	outAng[0] = (float)(-atan2((double)dz, (double)horiz) * 180.0 / 3.14159265358979323846);
	outAng[1] = (back > 0.0f) ? yawDeg : (float)(atan2((double)dy, (double)dx) * 180.0 / 3.14159265358979323846);
	outAng[2] = 0.0f;
}

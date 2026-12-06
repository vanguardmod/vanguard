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
 * g_vg_funmap_core.c — whitelist, value check, table and sidecar parser
 * of the fun-mode map settings. SDK-free on purpose (only the C
 * standard library), see g_vg_funmap_core.h for the why and the rules.
 * Written as C90 because qagame is built that way and the unit test
 * (tests/funmap/) compiles it with -std=c90 -pedantic -Werror.
 */

#include <string.h>

#include "g_vg_funmap_core.h"

/*
 * The whitelist: every key a map may set. Exactly the vg_fun_* gameplay
 * sub-settings registered in vg_Fun_Init (g_vanguard.c), nothing else.
 *
 * Deliberately NOT here:
 *   vg_fun              the latched master switch: a map must never
 *                       turn a cup server into a fun server.
 *   vg_fun_mapsettings  the operator's switch to ignore map settings;
 *                       a map that could set it could lock the operator
 *                       out of his own decision.
 *   any other cvar      g_*, sv_*, rcon/passwords, vanguard_*, ... a map
 *                       is third-party content and gets no say there.
 *
 * Adding a new fun feature that mappers should be able to set means
 * adding its keys here AND registering them in vg_Fun_Init; the glue
 * warns at map start if a key here is not registered (catches typos).
 */
static const char *const s_whitelist[] =
{
	/* Fall damage (v0.7.1 / v0.7.3) */
	"vg_fun_falldmg_dmg_10",
	"vg_fun_falldmg_dmg_15",
	"vg_fun_falldmg_dmg_25",
	"vg_fun_falldmg_dmg_50",
	"vg_fun_falldmg_gib_health",
	"vg_fun_falldmg_delta_short",
	"vg_fun_falldmg_delta_10",
	"vg_fun_falldmg_delta_15",
	"vg_fun_falldmg_delta_25",
	"vg_fun_falldmg_delta_50",
	"vg_fun_falldmg_delta_die",
	"vg_fun_falldmg_kb_10",
	"vg_fun_falldmg_kb_15",
	"vg_fun_falldmg_kb_25",
	"vg_fun_falldmg_kb_50",
	/* Double jump, fast reload */
	"vg_fun_doublejump",
	"vg_fun_doublejump_height",
	"vg_fun_doublejump_classes",
	"vg_fun_doublejump_stamina",
	"vg_fun_fastreload_multiplier",
	/* Throwing knives */
	"vg_fun_throwknives",
	"vg_fun_throwknives_count",
	"vg_fun_throwknives_damage",
	"vg_fun_throwknives_speed",
	"vg_fun_throwknives_classes",
	"vg_fun_throwknives_lifetime",
	/* Feature pack (g_vg_funmods.c) */
	"vg_fun_shove",
	"vg_fun_shove_strength",
	"vg_fun_shove_cooldown",
	"vg_fun_goomba",
	"vg_fun_goomba_damage",
	"vg_fun_weaponwar",
	"vg_fun_weaponwar_ammo_regen",
	"vg_fun_weaponwar_damage",
	"vg_fun_weaponwar_reload",
	"vg_fun_weaponwar_charge",
	"vg_fun_weaponwar_pliers_damage",
	"vg_fun_weaponwar_pliers_rate",
	"vg_fun_weaponwar_smoke_damage",
	/* Cameras (v0.14.0): a map may switch them on/off for itself
	 * (e.g. a mortar-only map with the mortar cam). */
	"vg_fun_missilecam",
	"vg_fun_killercam",
	"vg_fun_killercam_time",
	"vg_fun_headshotonly",
	"vg_fun_instagib",
	"vg_fun_infinitesprint",
	"vg_fun_lowgrav",
	"vg_fun_gravity",
	"vg_fun_regen_health",
	"vg_fun_regen_health_delay",
	"vg_fun_regen_ammo",
	"vg_fun_knockback",
	"vg_fun_dragbodies",
	/* Fun group D (g_vg_fun_d.c): play dead, poison, dog tags, hurt speed */
	"vg_fun_playdead",
	"vg_fun_playdead_classes",
	"vg_fun_playdead_mintime",
	"vg_fun_playdead_maxtime",
	"vg_fun_playdead_cooldown",
	"vg_fun_playdead_getup",
	"vg_fun_playdead_objective",
	"vg_fun_playdead_bots",
	"vg_fun_poison",
	"vg_fun_poison_damage",
	"vg_fun_poison_interval",
	"vg_fun_poison_duration",
	"vg_fun_poison_lethal",
	"vg_fun_poison_cure",
	"vg_fun_poison_cooldown",
	"vg_fun_poison_ammo",
	"vg_fun_poison_range",
	"vg_fun_poison_effects",
	"vg_fun_poison_slow",
	"vg_fun_dogtags",
	"vg_fun_dogtags_lifetime",
	"vg_fun_dogtags_max",
	"vg_fun_dogtags_xp",
	"vg_fun_dogtags_deny",
	"vg_fun_dogtags_revive",
	"vg_fun_dogtags_announce",
	"vg_fun_dogtags_anydeath",
	"vg_fun_hurtspeed",
	"vg_fun_hurtspeed_start",
	"vg_fun_hurtspeed_floor",
	"vg_fun_hurtspeed_classes",
	/* Explosives & projectiles (g_vg_fun_explosives.c). The party-panzer
	 * pattern is allowed too; maps write its rows with '+' because '/'
	 * is not a legal map value character (see the value check). */
	"vg_fun_kick",
	"vg_fun_kick_force",
	"vg_fun_kick_lift",
	"vg_fun_kick_range",
	"vg_fun_kick_angle",
	"vg_fun_kick_cooldown",
	"vg_fun_kick_owner",
	"vg_fun_kick_classes",
	"vg_fun_kick_teams",
	"vg_fun_partypanzer",
	"vg_fun_partypanzer_pattern",
	"vg_fun_partypanzer_spread",
	"vg_fun_partypanzer_damage",
	"vg_fun_partypanzer_max",
	"vg_fun_partypanzer_maxlive",
	"vg_fun_partypanzer_cooldown",
	"vg_fun_partypanzer_teams",
	"vg_fun_panzer_suicides",
	"vg_fun_panzer_medpack_count",
	"vg_fun_panzer_medpack_speed",
	"vg_fun_rocket_speed",
	"vg_fun_rocket_gravity",
	"vg_fun_rocket_guided",
	"vg_fun_rocket_guided_speed",
	"vg_fun_rocket_turnrate",
	"vg_fun_rocket_steer_delay",
	"vg_fun_rocket_homing_range",
	"vg_fun_rocket_homing_angle",
	"vg_fun_rocket_homing_warn",
	"vg_fun_rocket_maxsteered",
	"vg_fun_vulnerable",
	"vg_fun_vulnerable_health",
	"vg_fun_vulnerable_size",
	"vg_fun_vulnerable_splash",
	"vg_fun_vulnerable_team",
	"vg_fun_vulnerable_credit",
	"vg_fun_vulnerable_delay",
	"vg_fun_dynamite_time",
	"vg_fun_dynamite_chain",
	"vg_fun_dynamite_chain_radius",
	"vg_fun_dynamite_chain_delay",
	"vg_fun_dynamite_chain_unarmed",
	"vg_fun_dynamite_chain_team",
	/* Group C, v0.13.0 (g_vg_fun_sprees.c, g_vg_fun_insanity.c). The
	 * vg_fun_sprees_sound_* paths are NOT here: a map value may not
	 * contain '/', and which sound files play on a server is the
	 * operator's choice, not a map's. */
	"vg_fun_sprees",
	"vg_fun_sprees_step",
	"vg_fun_sprees_ended_min",
	"vg_fun_sprees_multikill_ms",
	"vg_fun_sprees_revive_step",
	"vg_fun_sprees_print",
	"vg_fun_sprees_maxpersec",
	"vg_fun_killerhp",
	"vg_fun_killerhp_unitspermetre",
	"vg_fun_fear",
	"vg_fun_fear_announce",
	"vg_fun_fear_xp",
	"vg_fun_instantspawn",
	"vg_fun_instantspawn_delay",
	"vg_fun_instantspawn_teams",
	"vg_fun_infiniteammo",
	"vg_fun_infiniteammo_explosives",
	"vg_fun_nocharge",
	"vg_fun_nocharge_classes",
	"vg_fun_nocharge_reserve",
	"vg_fun_crazygravity",
	"vg_fun_crazygravity_min",
	"vg_fun_crazygravity_max",
	"vg_fun_crazygravity_interval",
	"vg_fun_crazygravity_warn",
	"vg_fun_crazygravity_announce",
	"vg_fun_crazygravity_mindelta",
	"vg_fun_damagexp",
	"vg_fun_classmod_carry",
	/* Fun: items & classes (agent A, g_vg_fun_a.c): every gameplay
	 * value of the group; ranges are clamped where they are read. */
	"vg_fun_drop",
	"vg_fun_drop_weapons",
	"vg_fun_drop_cooldown",
	"vg_fun_drop_teamonly",
	"vg_fun_drop_lifetime",
	"vg_fun_drop_nades",
	"vg_fun_drop_clips",
	"vg_fun_drop_max",
	"vg_fun_drop_perplayer",
	"vg_fun_pickany",
	"vg_fun_pickany_classes",
	"vg_fun_pickany_weapons",
	"vg_fun_packthrow",
	"vg_fun_packthrow_pitch",
	"vg_fun_packthrow_up",
	"vg_fun_packthrow_packs",
	"vg_fun_adrenshare",
	"vg_fun_adrenshare_range",
	"vg_fun_adrenshare_duration",
	"vg_fun_adrenshare_self",
	"vg_fun_adrenshare_xp",
	"vg_fun_classsteal",
	"vg_fun_classsteal_ms",
	"vg_fun_classsteal_classes",
	"vg_fun_classsteal_ammo",
	"vg_fun_classsteal_keep",
	"vg_fun_classsteal_charge",
	"vg_fun_classsteal_limits",
	"vg_fun_livesteal",
	"vg_fun_livesteal_ms",
	"vg_fun_livesteal_range",
	"vg_fun_livesteal_cone",
	"vg_fun_livesteal_cooldown",
	"vg_fun_livesteal_notify",
	"vg_fun_livesteal_xp",
	/* Fun-mode Venom (v0.14.0, g_vg_fun_venom.c). A map may switch it
	 * on and tune it; it still only works when the server has the
	 * Venom assets (vg_fun_venom_available, deliberately not listed:
	 * it is the answer of a file check, not a setting). */
	"vg_fun_venom",
	"vg_fun_venom_spinup",
	"vg_fun_venom_spindown",
	"vg_fun_venom_firerate",
	"vg_fun_venom_damage",
	"vg_fun_venom_spread",
	"vg_fun_venom_clip",
	"vg_fun_venom_ammo",
	"vg_fun_venom_heat",
	"vg_fun_venom_heat_time",
	"vg_fun_venom_cooldown",
	"vg_fun_venom_heat_recovery",
	/* Fun-mode trip mine (v0.15.0, g_vg_fun_tripmine.c): every tunable,
	 * so a map can e.g. switch trip mines on for a corridor map or make
	 * the wire shorter; vg_fun_tripmines_assets (read-only) is no
	 * setting and deliberately not listed. */
	"vg_fun_tripmines",
	"vg_fun_tripmines_classes",
	"vg_fun_tripmines_arm",
	"vg_fun_tripmines_wire",
	"vg_fun_tripmines_damage",
	"vg_fun_tripmines_radius",
	"vg_fun_tripmines_delay",
	"vg_fun_tripmines_per_player",
	"vg_fun_tripmines_per_team",
	"vg_fun_tripmines_wire_visible",
	"vg_fun_tripmines_charge",
	/* Hide 'n Seek (v0.16.0, g_vg_fun_hns.c): every numeric setting and
	 * the two loadout words, so a map can be a Hide 'n Seek map
	 * ("vg_fun_hns 1", longer hide time for a big map, ...). Not the
	 * taunt sound: which sound file plays is the operator's choice,
	 * like the spree sounds. Kept in the order of bg_vg_hns.c's table
	 * (tests/funmap checks every table row is listed). */
	"vg_fun_hns",
	"vg_fun_hns_hidetime",
	"vg_fun_hns_seektime",
	"vg_fun_hns_endtime",
	"vg_fun_hns_maxrounds",
	"vg_fun_hns_minplayers",
	"vg_fun_hns_seekers",
	"vg_fun_hns_seekerteam",
	"vg_fun_hns_swap",
	"vg_fun_hns_infect",
	"vg_fun_hns_found_delay",
	"vg_fun_hns_seeker_respawn",
	"vg_fun_hns_blind",
	"vg_fun_hns_hider_speed",
	"vg_fun_hns_seeker_speed",
	"vg_fun_hns_hider_tools",
	"vg_fun_hns_taunt",
	"vg_fun_hns_taunt_interval",
	"vg_fun_hns_taunt_start",
	"vg_fun_hns_ping_time",
	"vg_fun_hns_xp_find",
	"vg_fun_hns_xp_survive",
	"vg_fun_hns_survive_interval",
	"vg_fun_hns_xp_round",
	"vg_fun_hns_xp_seekwin",
	"vg_fun_hns_bots",
	"vg_fun_hns_hider_weapon",
	"vg_fun_hns_seeker_weapon"
};

#define VG_FUNMAP_WL_COUNT ((int)(sizeof(s_whitelist) / sizeof(s_whitelist[0])))

/**
 * @brief ASCII case-insensitive string compare (no locale, no SDK).
 *        Returns 0 when equal, like Q_stricmp.
 */
static int vg_FMC_Stricmp(const char *a, const char *b)
{
	int ca, cb;

	do
	{
		ca = (unsigned char)*a++;
		cb = (unsigned char)*b++;
		if (ca >= 'A' && ca <= 'Z')
		{
			ca += 'a' - 'A';
		}
		if (cb >= 'A' && cb <= 'Z')
		{
			cb += 'a' - 'A';
		}
		if (ca != cb)
		{
			return ca - cb;
		}
	}
	while (ca);

	return 0;
}

/** @brief Bounded copy that always terminates (strncpy does not). */
static void vg_FMC_Copy(char *dst, const char *src, int size)
{
	int n = (int)strlen(src);

	if (n > size - 1)
	{
		n = size - 1;
	}
	memcpy(dst, src, (size_t)n);
	dst[n] = '\0';
}

const char *vg_FunMapCore_CanonicalKey(const char *key)
{
	int i;

	if (!key)
	{
		return NULL;
	}
	for (i = 0; i < VG_FUNMAP_WL_COUNT; i++)
	{
		if (vg_FMC_Stricmp(key, s_whitelist[i]) == 0)
		{
			return s_whitelist[i];
		}
	}
	return NULL;
}

int vg_FunMapCore_WhitelistCount(void)
{
	return VG_FUNMAP_WL_COUNT;
}

const char *vg_FunMapCore_WhitelistName(int i)
{
	if (i < 0 || i >= VG_FUNMAP_WL_COUNT)
	{
		return NULL;
	}
	return s_whitelist[i];
}

int vg_FunMapCore_ValueOk(const char *value)
{
	int n = 0;

	if (!value || !value[0])
	{
		/* Empty is refused: a map turning a feature off should say so
		 * explicitly ("0", or "off" for vg_fun_weaponwar). An empty
		 * value would read as 0 for the numeric settings, which is a
		 * silent and often wrong meaning (e.g. gib_health 0). */
		return 0;
	}
	for (; *value; value++, n++)
	{
		char c = *value;

		if (n >= VG_FUNMAP_VALUE_MAX - 1)
		{
			return 0;   /* too long */
		}
		/* Numbers ("400", "-175", "38.75", "+1") and weapon-war words
		 * only. No '^' (colour codes in logs), no '\\' or '"' (info
		 * strings), no ';' or whitespace (console/log injection). */
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
		      || c == '.' || c == '-' || c == '+'))
		{
			return 0;
		}
	}
	return 1;
}

void vg_FunMapCore_Clear(vg_funmap_table_t *t)
{
	memset(t, 0, sizeof(*t));
}

const vg_funmap_entry_t *vg_FunMapCore_Find(const vg_funmap_table_t *t, const char *key)
{
	int i;

	for (i = 0; i < t->count; i++)
	{
		if (vg_FMC_Stricmp(t->entry[i].key, key) == 0)
		{
			return &t->entry[i];
		}
	}
	return NULL;
}

int vg_FunMapCore_Set(vg_funmap_table_t *t, const char *key, const char *value, int source)
{
	const char        *canon = vg_FunMapCore_CanonicalKey(key);
	vg_funmap_entry_t *e;
	int                i;

	if (!canon)
	{
		return VG_FUNMAP_BAD_KEY;
	}
	if (!vg_FunMapCore_ValueOk(value))
	{
		return VG_FUNMAP_BAD_VALUE;
	}

	/* Same key again (also from the other source): replace in place so
	 * the order of first appearance stays stable for the log line. */
	for (i = 0; i < t->count; i++)
	{
		e = &t->entry[i];
		if (strcmp(e->key, canon) == 0)
		{
			vg_FMC_Copy(e->value, value, sizeof(e->value));
			e->source = source;
			return VG_FUNMAP_REPLACED;
		}
	}

	if (t->count >= VG_FUNMAP_MAX_ENTRIES)
	{
		return VG_FUNMAP_FULL;
	}
	e = &t->entry[t->count++];
	vg_FMC_Copy(e->key, canon, sizeof(e->key));
	vg_FMC_Copy(e->value, value, sizeof(e->value));
	e->source = source;
	return VG_FUNMAP_OK;
}

/** @brief Space or tab (the only separators the sidecar knows). */
static int vg_FMC_IsBlank(char c)
{
	return c == ' ' || c == '\t';
}

/**
 * @brief Read one word from *p (up to blank / end of line) into out,
 *        or a "quoted" word. Returns 0 if the word does not fit or a
 *        quote is not closed on this line. *p is left after the word.
 */
static int vg_FMC_Word(const char **p, const char *end, char *out, int size)
{
	const char *s = *p;
	int         n = 0;
	int         quoted = 0;

	if (s < end && *s == '"')
	{
		quoted = 1;
		s++;
	}
	while (s < end)
	{
		if (quoted ? (*s == '"') : vg_FMC_IsBlank(*s))
		{
			break;
		}
		if (n >= size - 1)
		{
			return 0;
		}
		out[n++] = *s++;
	}
	out[n] = '\0';
	if (quoted)
	{
		if (s >= end || *s != '"')
		{
			return 0;   /* unterminated quote */
		}
		s++;
	}
	*p = s;
	return 1;
}

/** @brief Is the rest of the line empty or a '#' / '//' comment? */
static int vg_FMC_RestIsEmpty(const char *s, const char *end)
{
	while (s < end && vg_FMC_IsBlank(*s))
	{
		s++;
	}
	if (s >= end || *s == '#')
	{
		return 1;
	}
	return (end - s >= 2 && s[0] == '/' && s[1] == '/') ? 1 : 0;
}

int vg_FunMapCore_ParseText(vg_funmap_table_t *t, const char *text, int source,
                            vg_funmap_reject_fn reject, void *ctx)
{
	const char *line = text;
	int         lineNo = 0;
	int         accepted = 0;

	while (line && *line)
	{
		const char *end = line;
		const char *p;
		/* Words are read into buffers larger than the limits, so an
		 * over-long key/value is reported as BAD_KEY / BAD_VALUE by
		 * vg_FunMapCore_Set instead of being silently cut. */
		char key[VG_FUNMAP_KEY_MAX * 2];
		char value[VG_FUNMAP_VALUE_MAX * 2];
		int  result;

		lineNo++;
		while (*end && *end != '\n')
		{
			end++;
		}
		p = line;
		/* Next line starts after the '\n' (or at the final NUL). */
		line = *end ? end + 1 : end;
		/* Drop the CR of CR LF files. */
		if (end > p && end[-1] == '\r')
		{
			end--;
		}

		while (p < end && vg_FMC_IsBlank(*p))
		{
			p++;
		}
		if (vg_FMC_RestIsEmpty(p, end))
		{
			continue;   /* blank or comment line */
		}

		key[0]   = '\0';
		value[0] = '\0';
		if (!vg_FMC_Word(&p, end, key, sizeof(key)))
		{
			if (reject)
			{
				reject(ctx, lineNo, "", VG_FUNMAP_BAD_KEY);
			}
			continue;
		}
		while (p < end && vg_FMC_IsBlank(*p))
		{
			p++;
		}
		if (p >= end || !vg_FMC_Word(&p, end, value, sizeof(value))
		    || !vg_FMC_RestIsEmpty(p, end))
		{
			/* No value, broken quote or a third word: we do not guess
			 * what the author meant. */
			if (reject)
			{
				reject(ctx, lineNo, key, VG_FUNMAP_BAD_LINE);
			}
			continue;
		}

		result = vg_FunMapCore_Set(t, key, value, source);
		if (result == VG_FUNMAP_OK || result == VG_FUNMAP_REPLACED)
		{
			accepted++;
		}
		else if (reject)
		{
			reject(ctx, lineNo, key, result);
		}
	}
	return accepted;
}

const char *vg_FunMapCore_ResultName(int result)
{
	switch (result)
	{
	case VG_FUNMAP_OK:        return "ok";
	case VG_FUNMAP_REPLACED:  return "replaced";
	case VG_FUNMAP_BAD_KEY:   return "not a map-settable fun setting";
	case VG_FUNMAP_BAD_VALUE: return "bad value (1-31 chars of A-Z a-z 0-9 . + -)";
	case VG_FUNMAP_FULL:      return "too many settings";
	case VG_FUNMAP_BAD_LINE:  return "expected: key value";
	default:                  return "unknown";
	}
}

/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * test_vg_funmap.c — unit test of the SDK-free fun-mode map settings
 * core (src/game/g_vg_funmap_core.c).
 *
 * Why it matters: map settings let third-party map content change
 * settings on a server. The whitelist and the value check are the only
 * thing that keeps a map from touching vg_fun itself, the operator's
 * vg_fun_mapsettings switch or any non-fun cvar, so they are pinned
 * here: every rule in g_vg_funmap_core.h has a case below.
 *
 * Build and run (tests/funmap/run_tests.sh, CI job build-linux):
 *   cc -std=c90 -Wall -Wextra -pedantic -Werror -Isrc/game \
 *      tests/funmap/test_vg_funmap.c src/game/g_vg_funmap_core.c
 * Exit code 0 = all passed.
 */

#include <stdio.h>
#include <string.h>

#include "g_vg_funmap_core.h"
#include "bg_vg_hns.h"   /* v0.16.0: every Hide 'n Seek setting is map-settable */

static int s_failed, s_passed;

static void check(int ok, const char *what)
{
	if (ok)
	{
		s_passed++;
	}
	else
	{
		s_failed++;
		printf("FAIL: %s\n", what);
	}
}

/* Collects parser rejects so the tests can check line numbers. */
typedef struct
{
	int  count;
	int  line[16];
	int  result[16];
	char key[16][96];
} rejects_t;

static void onReject(void *ctx, int line, const char *key, int result)
{
	rejects_t *r = (rejects_t *)ctx;

	if (r->count < 16)
	{
		r->line[r->count]   = line;
		r->result[r->count] = result;
		strncpy(r->key[r->count], key, sizeof(r->key[0]) - 1);
		r->key[r->count][sizeof(r->key[0]) - 1] = '\0';
		r->count++;
	}
}

static void testWhitelist(void)
{
	int i;

	/* Allowed: fun sub-settings, any case, canonical spelling back. */
	check(vg_FunMapCore_CanonicalKey("vg_fun_weaponwar") != NULL, "weaponwar allowed");
	check(vg_FunMapCore_CanonicalKey("vg_fun_gravity") != NULL, "gravity allowed");
	check(vg_FunMapCore_CanonicalKey("vg_fun_lowgrav") != NULL, "lowgrav allowed");
	check(vg_FunMapCore_CanonicalKey("VG_FUN_Gravity") != NULL
	      && strcmp(vg_FunMapCore_CanonicalKey("VG_FUN_Gravity"), "vg_fun_gravity") == 0,
	      "case-insensitive, canonical spelling");

	/* Never: the master switch, the operator switch, non-fun cvars,
	 * prefixes/suffixes of allowed keys, unknown vg_fun_ names. */
	check(vg_FunMapCore_CanonicalKey("vg_fun") == NULL, "vg_fun refused");
	check(vg_FunMapCore_CanonicalKey("VG_FUN") == NULL, "VG_FUN refused");
	check(vg_FunMapCore_CanonicalKey("vg_fun_mapsettings") == NULL, "vg_fun_mapsettings refused");
	/* v0.13.0: whether admins may slap players is the operator's call,
	 * never a map's, and the sound paths are the operator's too. */
	check(vg_FunMapCore_CanonicalKey("vg_fun_tyranny") == NULL, "vg_fun_tyranny refused");
	check(vg_FunMapCore_CanonicalKey("vg_fun_tyranny_all") == NULL, "vg_fun_tyranny_all refused");
	check(vg_FunMapCore_CanonicalKey("vg_fun_sprees_sound_spree") == NULL, "sound paths refused");
	check(vg_FunMapCore_CanonicalKey("vg_fun_sprees") != NULL, "vg_fun_sprees allowed");
	check(vg_FunMapCore_CanonicalKey("rconpassword") == NULL, "rconpassword refused");
	check(vg_FunMapCore_CanonicalKey("g_gravity") == NULL, "g_gravity refused");
	check(vg_FunMapCore_CanonicalKey("sv_hostname") == NULL, "sv_hostname refused");
	check(vg_FunMapCore_CanonicalKey("vanguard_dev") == NULL, "vanguard_dev refused");
	check(vg_FunMapCore_CanonicalKey("g_netcode_profile") == NULL, "netcode profile refused");
	check(vg_FunMapCore_CanonicalKey("vg_fun_weaponwa") == NULL, "prefix refused");
	check(vg_FunMapCore_CanonicalKey("vg_fun_weaponwarx") == NULL, "suffix refused");
	check(vg_FunMapCore_CanonicalKey("vg_fun_nosuch") == NULL, "unknown vg_fun_ refused");
	check(vg_FunMapCore_CanonicalKey("") == NULL, "empty refused");
	check(vg_FunMapCore_CanonicalKey(NULL) == NULL, "NULL refused");

	/* Every whitelist entry is a vg_fun_ sub-setting and fits the key
	 * buffer; neither the master nor the operator switch slipped in. */
	check(vg_FunMapCore_WhitelistCount() > 40, "whitelist has the pack");
	for (i = 0; i < vg_FunMapCore_WhitelistCount(); i++)
	{
		const char *n = vg_FunMapCore_WhitelistName(i);

		check(n && strncmp(n, "vg_fun_", 7) == 0, "whitelist entry is vg_fun_*");
		check(n && strlen(n) < VG_FUNMAP_KEY_MAX, "whitelist entry fits");
		check(n && strcmp(n, "vg_fun_mapsettings") != 0, "operator switch not listed");
	}
	/* v0.16.0 Hide 'n Seek: every numeric setting of bg_vg_hns.c's
	 * table and both loadout words may come from a map (a map can be a
	 * Hide 'n Seek map); the taunt sound path stays the operator's. */
	for (i = 0; i < VG_HNS_NUM_SETTINGS; i++)
	{
		check(vg_FunMapCore_CanonicalKey(vg_HNS_Setting(i)->cvar) != NULL, "hns: every numeric setting is map-settable");
	}
	check(vg_FunMapCore_CanonicalKey(VG_HNS_CVAR_HIDER_WEAPON) != NULL, "hns: hider weapon map-settable");
	check(vg_FunMapCore_CanonicalKey(VG_HNS_CVAR_SEEKER_WEAPON) != NULL, "hns: seeker weapon map-settable");
	check(vg_FunMapCore_CanonicalKey(VG_HNS_CVAR_TAUNT_SOUND) == NULL, "hns: taunt sound path refused");
	check(vg_FunMapCore_ValueOk(VG_HNS_DEF_HIDER_WEAPON) && vg_FunMapCore_ValueOk(VG_HNS_DEF_SEEKER_WEAPON), "hns: default loadout words are legal map values");

	check(vg_FunMapCore_WhitelistName(-1) == NULL, "index -1");
	check(vg_FunMapCore_WhitelistName(vg_FunMapCore_WhitelistCount()) == NULL, "index past end");
}

static void testValues(void)
{
	check(vg_FunMapCore_ValueOk("sniper"), "word ok");
	check(vg_FunMapCore_ValueOk("400"), "int ok");
	check(vg_FunMapCore_ValueOk("-175"), "negative ok");
	check(vg_FunMapCore_ValueOk("38.75"), "float ok");
	check(vg_FunMapCore_ValueOk("+1"), "plus ok");
	check(vg_FunMapCore_ValueOk("0123456789012345678901234567890"), "31 chars ok");
	check(!vg_FunMapCore_ValueOk("01234567890123456789012345678901"), "32 chars refused");
	check(!vg_FunMapCore_ValueOk(""), "empty refused");
	check(!vg_FunMapCore_ValueOk(NULL), "NULL refused");
	check(!vg_FunMapCore_ValueOk("1;quit"), "semicolon refused");
	check(!vg_FunMapCore_ValueOk("a b"), "space refused");
	check(!vg_FunMapCore_ValueOk("a\\b"), "backslash refused");
	check(!vg_FunMapCore_ValueOk("a\"b"), "quote refused");
	check(!vg_FunMapCore_ValueOk("^1red"), "colour code refused");
	check(!vg_FunMapCore_ValueOk("1\n"), "newline refused");
}

static void testTable(void)
{
	vg_funmap_table_t        t;
	const vg_funmap_entry_t *e;

	vg_FunMapCore_Clear(&t);
	check(t.count == 0, "clear");

	check(vg_FunMapCore_Set(&t, "vg_fun_weaponwar", "panzer", VG_FUNMAP_SRC_WORLDSPAWN) == VG_FUNMAP_OK, "set ok");
	check(vg_FunMapCore_Set(&t, "VG_FUN_GRAVITY", "400", VG_FUNMAP_SRC_WORLDSPAWN) == VG_FUNMAP_OK, "set other");
	check(vg_FunMapCore_Set(&t, "vg_fun", "1", VG_FUNMAP_SRC_WORLDSPAWN) == VG_FUNMAP_BAD_KEY, "set vg_fun refused");
	check(vg_FunMapCore_Set(&t, "vg_fun_gravity", "4 00", VG_FUNMAP_SRC_WORLDSPAWN) == VG_FUNMAP_BAD_VALUE, "bad value refused");
	check(t.count == 2, "refused ones not stored");

	/* Sidecar after worldspawn: same key replaced, source updated,
	 * position kept. */
	check(vg_FunMapCore_Set(&t, "vg_fun_weaponwar", "sniper", VG_FUNMAP_SRC_SIDECAR) == VG_FUNMAP_REPLACED, "replace");
	check(t.count == 2, "replace does not grow");
	e = vg_FunMapCore_Find(&t, "Vg_Fun_WeaponWar");
	check(e && strcmp(e->value, "sniper") == 0 && e->source == VG_FUNMAP_SRC_SIDECAR, "find + replaced value");
	check(e == &t.entry[0], "position kept");
	e = vg_FunMapCore_Find(&t, "vg_fun_gravity");
	check(e && strcmp(e->key, "vg_fun_gravity") == 0, "canonical key stored");
	check(vg_FunMapCore_Find(&t, "vg_fun_lowgrav") == NULL, "missing key");
}

static void testParser(void)
{
	vg_funmap_table_t        t;
	rejects_t                r;
	const vg_funmap_entry_t *e;
	int                      n;
	/* One case per line; line numbers are checked below. */
	const char *text =
		"# moon map\r\n"                          /* 1 comment      */
		"\r\n"                                    /* 2 blank        */
		"vg_fun_gravity 300\r\n"                  /* 3 ok           */
		"  vg_fun_weaponwar\t\"sniper\"  # war\n" /* 4 ok, quoted   */
		"// another comment\n"                    /* 5 comment      */
		"vg_fun 1\n"                              /* 6 bad key      */
		"rconpassword secret\n"                   /* 7 bad key      */
		"vg_fun_lowgrav\n"                        /* 8 no value     */
		"vg_fun_shove 1 2\n"                      /* 9 third word   */
		"vg_fun_goomba 1;quit\n"                  /* 10 bad value   */
		"vg_fun_instagib \"1\n"                   /* 11 open quote  */
		"vg_fun_mapsettings 0\n"                  /* 12 bad key     */
		"vg_fun_gravity 350 // later wins\n"      /* 13 replace     */
		"vg_fun_knockback 2";                     /* 14 ok, no EOL  */

	vg_FunMapCore_Clear(&t);
	memset(&r, 0, sizeof(r));
	n = vg_FunMapCore_ParseText(&t, text, VG_FUNMAP_SRC_SIDECAR, onReject, &r);

	check(n == 4, "4 accepted lines (3, 4, 13, 14)");
	check(t.count == 3, "3 distinct keys");
	e = vg_FunMapCore_Find(&t, "vg_fun_gravity");
	check(e && strcmp(e->value, "350") == 0, "later line wins");
	e = vg_FunMapCore_Find(&t, "vg_fun_weaponwar");
	check(e && strcmp(e->value, "sniper") == 0, "quoted value, trailing comment");
	e = vg_FunMapCore_Find(&t, "vg_fun_knockback");
	check(e && strcmp(e->value, "2") == 0, "last line without newline");
	check(vg_FunMapCore_Find(&t, "vg_fun") == NULL, "vg_fun never stored");

	check(r.count == 7, "7 rejected lines");
	if (r.count == 7)
	{
		check(r.line[0] == 6 && r.result[0] == VG_FUNMAP_BAD_KEY && strcmp(r.key[0], "vg_fun") == 0, "line 6");
		check(r.line[1] == 7 && r.result[1] == VG_FUNMAP_BAD_KEY, "line 7");
		check(r.line[2] == 8 && r.result[2] == VG_FUNMAP_BAD_LINE, "line 8");
		check(r.line[3] == 9 && r.result[3] == VG_FUNMAP_BAD_LINE, "line 9");
		check(r.line[4] == 10 && r.result[4] == VG_FUNMAP_BAD_VALUE, "line 10");
		check(r.line[5] == 11 && r.result[5] == VG_FUNMAP_BAD_LINE, "line 11");
		check(r.line[6] == 12 && r.result[6] == VG_FUNMAP_BAD_KEY, "line 12");
	}

	/* Empty text and a NULL reject callback are fine. */
	vg_FunMapCore_Clear(&t);
	check(vg_FunMapCore_ParseText(&t, "", VG_FUNMAP_SRC_SIDECAR, NULL, NULL) == 0, "empty text");
	check(vg_FunMapCore_ParseText(&t, "vg_fun 1\nvg_fun_shove 1\n", VG_FUNMAP_SRC_SIDECAR, NULL, NULL) == 1,
	      "NULL callback");

	/* An over-long key is a reject, not a truncated match. */
	memset(&r, 0, sizeof(r));
	vg_FunMapCore_Clear(&t);
	n = vg_FunMapCore_ParseText(&t,
		"vg_fun_gravity_aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa 1\n",
		VG_FUNMAP_SRC_SIDECAR, onReject, &r);
	check(n == 0 && t.count == 0 && r.count == 1 && r.result[0] == VG_FUNMAP_BAD_KEY, "long key rejected");
}

int main(void)
{
	testWhitelist();
	testValues();
	testTable();
	testParser();

	printf("funmap core: %d passed, %d failed\n", s_passed, s_failed);
	return s_failed ? 1 : 0;
}

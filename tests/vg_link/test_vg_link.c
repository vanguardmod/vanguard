/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * test_vg_link.c — unit test of the SDK-free /vg_link core
 * (src/game/g_vg_link_core.c): code normalisation, the code hash c,
 * the guid_sha256 g and the serverinfo table (replace, oldest dropped,
 * expiry, format, re-adoption).
 *
 * Why pinned vectors: the serverinfo key vg_link is a contract with a
 * second code base (the vanguardmod.com poller, see
 * g_vg_link_core.h). The vectors below were computed independently
 * (Python hashlib) and the website's tests use the same ones, so a
 * change on either side that breaks the match fails CI.
 *
 * Build and run (tests/vg_link/run_tests.sh, CI job build-linux):
 *   cc -std=c90 -Wall -Wextra -pedantic -Werror -Isrc/game \
 *      tests/vg_link/test_vg_link.c src/game/g_vg_link_core.c \
 *      src/game/wolfguard/wg_sha256.c
 * Exit code 0 = all passed.
 */

#include <stdio.h>
#include <string.h>

#include "g_vg_link_core.h"
#include "wolfguard/wg_sha256.h"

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

static void checkStr(const char *got, const char *want, const char *what)
{
	if (strcmp(got, want) != 0)
	{
		printf("FAIL: %s\n  got  %s\n  want %s\n", what, got, want);
		s_failed++;
	}
	else
	{
		s_passed++;
	}
}

/* One contract vector: what the player types + cl_guid -> c and g. */
typedef struct
{
	const char *typed;
	const char *norm;
	const char *guid;
	const char *c;
	const char *g;
} vector_t;

static const vector_t vectors[] =
{
	/* lower case and the dash the website prints */
	{ "abcd-1234", "ABCD1234", "0123456789ABCDEF0123456789ABCDEF",
	  "107c36942ffda5e0",
	  "cd6c1f7d1dc6717d6371d2647910ca71ba3bf0b611083d322466b8843b4285b6" },
	/* a blank, and the Crockford look-alikes L -> 1, O -> 0, I -> 1 */
	{ "hjkl mnoi", "HJK1MN01", "FEDCBA9876543210FEDCBA9876543210",
	  "61dcddce3b771389",
	  "1bdbbbcd801aa342f9f565cf30972b3b01fa4de6a6dbdcf5c3e78a6fd8bedf86" },
	/* the website's own test vector (c only; g reuses vector 1) */
	{ "7K3M9QXZ", "7K3M9QXZ", "0123456789ABCDEF0123456789ABCDEF",
	  "6f30cd84a2c6ebe1",
	  "cd6c1f7d1dc6717d6371d2647910ca71ba3bf0b611083d322466b8843b4285b6" }
};

static void testVectors(void)
{
	size_t i;

	for (i = 0; i < sizeof(vectors) / sizeof(vectors[0]); i++)
	{
		char norm[VG_LINK_CODE_LEN + 1], c[VG_LINK_C_LEN + 1], g[VG_LINK_G_LEN + 1];

		check(vg_Link_NormalizeCode(vectors[i].typed, norm) == 0, "vector: code accepted");
		checkStr(norm, vectors[i].norm, "vector: normalised code");
		vg_Link_CodeHash(norm, c);
		checkStr(c, vectors[i].c, "vector: c");
		check(vg_Link_GuidValid(vectors[i].guid), "vector: guid valid");
		check(vg_Link_GuidHash(vectors[i].guid, g) == 0, "vector: guid hashed");
		checkStr(g, vectors[i].g, "vector: g");
	}
}

static void testNormalize(void)
{
	char n[VG_LINK_CODE_LEN + 1];

	check(vg_Link_NormalizeCode("  AB-CD 12-34 ", n) == 0 && !strcmp(n, "ABCD1234"),
	      "normalize: separators anywhere");
	check(vg_Link_NormalizeCode("ZZZZ-ZZZZ", n) == 0, "normalize: Z is in the alphabet");
	check(vg_Link_NormalizeCode("ABCD-UUUU", n) != 0, "normalize: U is not in the alphabet");
	check(vg_Link_NormalizeCode("ABCD-123", n) != 0, "normalize: 7 chars rejected");
	check(vg_Link_NormalizeCode("ABCD-12345", n) != 0, "normalize: 9 chars rejected");
	check(vg_Link_NormalizeCode("ABCD_1234", n) != 0, "normalize: underscore rejected");
	check(vg_Link_NormalizeCode("ABCD.1234", n) != 0, "normalize: dot rejected");
	check(vg_Link_NormalizeCode("", n) != 0, "normalize: empty rejected");
	check(vg_Link_NormalizeCode("--  --", n) != 0, "normalize: separators only rejected");
	check(vg_Link_NormalizeCode("ABCD\xc3\xa4" "1234", n) != 0, "normalize: non-ASCII rejected");
	check(vg_Link_NormalizeCode(NULL, n) != 0, "normalize: NULL rejected");
	check(vg_Link_NormalizeCode("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA", n) != 0,
	      "normalize: long input rejected without overflow");
}

static void testGuid(void)
{
	char g[VG_LINK_G_LEN + 1];

	check(vg_Link_GuidValid("0123456789abcdef0123456789abcdef"), "guid: lower-case hex ok");
	check(!vg_Link_GuidValid(""), "guid: empty (bot) refused");
	check(!vg_Link_GuidValid("unknown"), "guid: 'unknown' refused");
	check(!vg_Link_GuidValid("NO_GUID"), "guid: 'NO_GUID' refused");
	check(!vg_Link_GuidValid("0123456789ABCDEF0123456789ABCDE"), "guid: 31 chars refused");
	check(!vg_Link_GuidValid("0123456789ABCDEF0123456789ABCDEF0"), "guid: 33 chars refused");
	check(!vg_Link_GuidValid("0123456789ABCDEF0123456789ABCDEG"), "guid: non-hex refused");
	check(!vg_Link_GuidValid(NULL), "guid: NULL refused");
	/* Same function as the WolfGuard bridge: empty GUID -> -1, "" */
	check(vg_Link_GuidHash("", g) == -1 && g[0] == '\0', "guid: empty hash refused");
	/* No normalisation: case matters, exactly like WolfGuard. */
	vg_Link_GuidHash("0123456789abcdef0123456789abcdef", g);
	check(strcmp(g, vectors[0].g) != 0, "guid: hash is case-sensitive (raw bytes)");
}

/* Fill a 16-hex c and a 64-hex g that differ per index. */
static void mk(int i, char c[VG_LINK_C_LEN + 1], char g[VG_LINK_G_LEN + 1])
{
	memset(c, 'a' + i, VG_LINK_C_LEN);
	c[VG_LINK_C_LEN] = '\0';
	memset(g, '0' + i, VG_LINK_G_LEN);
	g[VG_LINK_G_LEN] = '\0';
}

static void testTable(void)
{
	vg_link_table_t t, u;
	char            c[VG_LINK_C_LEN + 1], g[VG_LINK_G_LEN + 1], g0[VG_LINK_G_LEN + 1];
	char            out[VG_LINK_VALUE_MAX], want[VG_LINK_VALUE_MAX];
	int             i;

	vg_Link_TableClear(&t);
	check(vg_Link_TableFormat(&t, out, sizeof(out)) == 0 && out[0] == '\0', "table: empty");

	mk(0, c, g);
	vg_Link_TableAdd(&t, c, g, 1000, VG_LINK_LIFETIME_MS);
	sprintf(want, "%s.%s", c, g);
	check(vg_Link_TableFormat(&t, out, sizeof(out)) == VG_LINK_ENTRY_LEN, "table: one entry length");
	checkStr(out, want, "table: one entry");

	/* Same player again: replaced, not added. */
	memset(c, 'f', VG_LINK_C_LEN);
	vg_Link_TableAdd(&t, c, g, 2000, VG_LINK_LIFETIME_MS);
	check(t.n == 1 && t.e[0].c[0] == 'f' && t.e[0].expires == 2000 + VG_LINK_LIFETIME_MS,
	      "table: same g replaces");

	/* Fill to 3, then a fourth player drops the oldest (g = '0...'). */
	memcpy(g0, g, sizeof(g0));
	for (i = 1; i <= 3; i++)
	{
		mk(i, c, g);
		vg_Link_TableAdd(&t, c, g, 2000 + i, VG_LINK_LIFETIME_MS);
	}
	check(VG_LINK_MAX_ENTRIES == 3, "table: mod publishes at most 3 (cvar limit)");
	check(t.n == VG_LINK_MAX_ENTRIES, "table: capped at 3");
	check(strcmp(t.e[0].g, g0) != 0 && t.e[0].g[0] == '1' && t.e[2].g[0] == '3',
	      "table: oldest dropped, order kept");
	check(vg_Link_TableFormat(&t, out, sizeof(out)) == 3 * VG_LINK_ENTRY_LEN + 2,
	      "table: three entries = 245 chars");
	check((int)strlen(out) < VG_LINK_VALUE_MAX, "table: fits VG_LINK_VALUE_MAX");
	check((int)strlen(out) < 256, "table: below MAX_CVAR_VALUE_STRING (256)");
	check(vg_Link_TableFormat(&t, out, 100) == -1 && out[0] == '\0', "table: small buffer refused");

	/* Re-adopt the published value (map change). */
	vg_Link_TableFormat(&t, out, sizeof(out));
	check(vg_Link_TableParse(&u, out, 50, VG_LINK_LIFETIME_MS) == 3, "parse: three adopted");
	vg_Link_TableFormat(&u, want, sizeof(want));
	checkStr(want, out, "parse: round trip");
	check(u.e[0].expires == 50 + VG_LINK_LIFETIME_MS, "parse: fresh lifetime");
	check(vg_Link_TableParse(&u, "zz.zz,", 0, 1) == 0, "parse: garbage skipped");
	check(vg_Link_TableParse(&u, "", 0, 1) == 0, "parse: empty");
	/* Upper-case hex is not something we publish: refused. */
	mk(1, c, g);
	sprintf(want, "%s.%s", c, g);
	want[0] = 'A';
	check(vg_Link_TableParse(&u, want, 0, 1) == 0, "parse: upper-case refused");

	/* A website-style value with 4 entries is folded to the newest 3. */
	{
		char four[4 * (VG_LINK_ENTRY_LEN + 1)];

		four[0] = '\0';
		for (i = 0; i < 4; i++)
		{
			mk(i, c, g);
			sprintf(four + strlen(four), "%s%s.%s", i ? "," : "", c, g);
		}
		check(vg_Link_TableParse(&u, four, 0, 1) == 3 && u.e[0].g[0] == '1',
		      "parse: 4 entries folded to the newest 3");
	}

	/* Expiry: entries made at 2001..2003 live 120 s. */
	check(vg_Link_TableExpire(&t, 2001 + VG_LINK_LIFETIME_MS - 1) == 0, "expire: not yet");
	check(vg_Link_TableExpire(&t, 2002 + VG_LINK_LIFETIME_MS) == 2 && t.n == 1, "expire: two gone");
	check(vg_Link_TableExpire(&t, 1 << 30) == 1 && t.n == 0, "expire: all gone");
}

/* VG_Player games.log line (stats shippers): exact format, whitelisted
 * fields, and the same guid decision as the dog-tag stats block. The
 * format strings here ARE the contract the server-tools stats-shipper
 * parses - change them only together with the shipper and the docs. */
static void testPlayerLine(void)
{
	char g[VG_LINK_G_LEN + 1];
	char line[VG_LINK_PLAYERLINE_MAX];
	char want[VG_LINK_PLAYERLINE_MAX];

	/* guid field: bot wins over everything, a valid cl_guid is hashed
	 * with the contract function, anything else is "-". */
	vg_Link_PlayerGuidField(1, vectors[0].guid, g);
	checkStr(g, "bot", "player: bot -> bot");
	vg_Link_PlayerGuidField(0, vectors[0].guid, g);
	checkStr(g, vectors[0].g, "player: valid cl_guid -> guid_sha256 vector");
	vg_Link_PlayerGuidField(0, "NO_GUID", g);
	checkStr(g, "-", "player: invalid cl_guid -> -");
	vg_Link_PlayerGuidField(0, NULL, g);
	checkStr(g, "-", "player: NULL cl_guid -> -");

	check(vg_Link_FormatPlayerLine(line, sizeof(line), 3, vectors[0].g, "axis") > 0, "player: line written");
	sprintf(want, "client=3 guid=%s team=axis", vectors[0].g);
	checkStr(line, want, "player: exact format (hash, axis)");

	vg_Link_FormatPlayerLine(line, sizeof(line), 63, "bot", "allies");
	checkStr(line, "client=63 guid=bot team=allies", "player: bot on allies, slot 63");
	vg_Link_FormatPlayerLine(line, sizeof(line), 0, "-", "spectator");
	checkStr(line, "client=0 guid=- team=spectator", "player: no guid, spectator");

	/* Whitelist: forged/odd values never pass through. */
	vg_Link_FormatPlayerLine(line, sizeof(line), 5, "0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF", "red");
	checkStr(line, "client=5 guid=- team=spectator", "player: upper-case hash and unknown team replaced");
	vg_Link_FormatPlayerLine(line, sizeof(line), 5, "0123456789abcdef0123456789abcdef", NULL);
	checkStr(line, "client=5 guid=- team=spectator", "player: raw 32-char cl_guid never written");
	vg_Link_FormatPlayerLine(line, sizeof(line), 5, "bot team=axis", "axis");
	checkStr(line, "client=5 guid=- team=axis", "player: injected text replaced");

	/* Bounds: impossible slot or a too small buffer -> empty, -1. */
	check(vg_Link_FormatPlayerLine(line, sizeof(line), 64, "bot", "axis") == -1 && line[0] == '\0',
	      "player: slot 64 refused");
	check(vg_Link_FormatPlayerLine(line, sizeof(line), -1, "bot", "axis") == -1 && line[0] == '\0',
	      "player: negative slot refused");
	check(vg_Link_FormatPlayerLine(line, 20, 1, vectors[0].g, "axis") == -1 && line[0] == '\0',
	      "player: never half a line");
	/* Longest possible line fits the documented maximum. */
	check(vg_Link_FormatPlayerLine(line, sizeof(line), 63, vectors[0].g, "spectator") == 94,
	      "player: longest line is 94 chars");
}

/* VG_Match winner names: the CS_MULTI_MAPWINNER encoding. */
static void testWinner(void)
{
	checkStr(vg_Link_WinnerName(0), "axis", "winner: 0 -> axis");
	checkStr(vg_Link_WinnerName(1), "allies", "winner: 1 -> allies");
	checkStr(vg_Link_WinnerName(-1), "draw", "winner: -1 (unset) -> draw");
	checkStr(vg_Link_WinnerName(7), "draw", "winner: garbage -> draw");
}

int main(void)
{
	testVectors();
	testNormalize();
	testGuid();
	testTable();
	testPlayerLine();
	testWinner();
	printf("test_vg_link: %d passed, %d failed\n", s_passed, s_failed);
	return s_failed ? 1 : 0;
}

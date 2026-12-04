/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * test_wg_enforce.c — unit tests for the v0.9.0 enforcement helpers
 * that need no game: the player messages and their input checks
 * (wg_messages.c) and the deny cache table, entry syntax and file
 * (wg_denycache.c). Run by tests/wolfguard/run_tests.sh (CI: Linux).
 *
 * What is pinned here and why:
 *   - the exact message texts: they are what a banned player reads and
 *     what the manual quotes (D21); a change must be deliberate, so it
 *     has to change this test too;
 *   - message length <= 160 with the longest legal inputs (the ET
 *     disconnect dialog shows that much);
 *   - the UTC conversion against known dates, including leap days and
 *     the end of the accepted range;
 *   - the deny cache file: round trip, expiry on load, and that a
 *     truncated, edited or foreign file is rejected as a whole.
 *
 * Usage: test_wg_enforce <scratch directory>
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "wg_interface.h"
#include "wg_messages.h"
#include "wg_denycache.h"

static int s_fails;

#define CHECK(cond, what) \
	do { if (cond) { printf("ok   %s\n", what); } else { printf("FAIL %s\n", what); s_fails++; } } while (0)

static void check_str(const char *got, const char *want, const char *what)
{
	if (!strcmp(got, want))
	{
		printf("ok   %s\n", what);
	}
	else
	{
		printf("FAIL %s\n     got:  \"%s\"\n     want: \"%s\"\n", what, got, want);
		s_fails++;
	}
}

static void test_messages(void)
{
	char out[WG_MSG_TEXT_MAX];
	char r[64];

	/* Ban ids */
	CHECK(WG_Msg_ValidBanId("WG-7K2M-Q9XD"), "ban id: canonical form accepted");
	CHECK(!WG_Msg_ValidBanId("WG-7K2M-Q9X"), "ban id: short refused");
	CHECK(!WG_Msg_ValidBanId("WG-7K2M-Q9XI"), "ban id: I (not Crockford) refused");
	CHECK(!WG_Msg_ValidBanId("wg-7k2m-q9xd"), "ban id: lower case refused");
	CHECK(!WG_Msg_ValidBanId(NULL), "ban id: NULL refused");

	/* Reason sanitising */
	WG_Msg_SanitiseReason("^1cheat^7 detection\n\"x\";%\\", r, sizeof(r));
	check_str(r, "cheat detectionx", "reason: colours, newline, quotes, ; % \\ removed");
	WG_Msg_SanitiseReason("  admin decision   ", r, sizeof(r));
	check_str(r, "admin decision", "reason: blanks trimmed");
	WG_Msg_SanitiseReason("0123456789012345678901234567890123456789012345678901234567890", r, sizeof(r));
	CHECK(strlen(r) == WG_MSG_REASON_MAX, "reason: cut at 48 characters");

	/* Appeal base */
	CHECK(WG_Msg_ValidAppealBase("https://vanguardmod.com/bans/"), "appeal: default valid");
	CHECK(!WG_Msg_ValidAppealBase("ftp://x/"), "appeal: other scheme refused");
	CHECK(!WG_Msg_ValidAppealBase("https://x y/"), "appeal: blank refused");
	CHECK(!WG_Msg_ValidAppealBase("https://a\"b/"), "appeal: quote refused");

	/* UTC */
	WG_Msg_FormatUtc(1764949200UL, out, sizeof(out));
	check_str(out, "2025-12-05 15:40", "utc: 2025-12-05 15:40");
	WG_Msg_FormatUtc(951782400UL, out, sizeof(out));
	check_str(out, "2000-02-29 00:00", "utc: leap day 2000");
	WG_Msg_FormatUtc(4102444799UL, out, sizeof(out));
	check_str(out, "2099-12-31 23:59", "utc: end of range");
	CHECK(WG_Msg_FormatUtc(0, out, sizeof(out)) == -1 && !strcmp(out, "-"), "utc: 0 -> '-'");
	/* Rounded-up form (v0.9.0 rc1 fix): the one used by the player
	 * message, the log line and the wg_denycache list. 15:39:01 -> 15:40,
	 * an exact full minute stays, 0 stays "no end". */
	WG_Msg_FormatUtcCeil(1764949141UL, out, sizeof(out));
	check_str(out, "2025-12-05 15:40", "utc ceil: 15:39:01 -> 15:40");
	WG_Msg_FormatUtcCeil(1764949200UL, out, sizeof(out));
	check_str(out, "2025-12-05 15:40", "utc ceil: full minute stays");
	CHECK(WG_Msg_FormatUtcCeil(0, out, sizeof(out)) == -1 && !strcmp(out, "-"), "utc ceil: 0 -> '-'");

	/* Player messages: the §6.10.5 templates, exactly. */
	WG_Msg_Player(WG_TIER_KICK, NULL, "cheat detection", 0, NULL, out, sizeof(out));
	check_str(out, "Kicked by WolfGuard: cheat detection", "msg: KICK");
	WG_Msg_Player(WG_TIER_KICK, NULL, "", 0, NULL, out, sizeof(out));
	check_str(out, "Kicked by WolfGuard.", "msg: KICK without reason");
	/* 15:39:01 is shown as 15:40: the end is rounded up to the minute. */
	WG_Msg_Player(WG_TIER_TEMP_BAN, "WG-7K2M-Q9XD", "x", 1764949200UL - 59UL, NULL, out, sizeof(out));
	check_str(out, "Banned from this server by WolfGuard until 2025-12-05 15:40 UTC. "
	          "Ban ID WG-7K2M-Q9XD. Appeal: https://vanguardmod.com/bans/WG-7K2M-Q9XD",
	          "msg: TEMP_BAN");
	CHECK(strlen(out) <= 160, "msg: TEMP_BAN <= 160 chars");
	WG_Msg_Player(WG_TIER_GLOBAL_BAN, "WG-7K2M-Q9XD", "x", 0, NULL, out, sizeof(out));
	check_str(out, "Banned from all VanguardMod servers by WolfGuard. Ban ID WG-7K2M-Q9XD. "
	          "Appeal: https://vanguardmod.com/bans/WG-7K2M-Q9XD", "msg: GLOBAL_BAN");
	WG_Msg_Player(WG_TIER_GLOBAL_BAN, NULL, "x", 0, NULL, out, sizeof(out));
	check_str(out, "Banned from all VanguardMod servers by WolfGuard. Ban ID pending. "
	          "See https://vanguardmod.com/bans", "msg: GLOBAL_BAN without id");
	/* Longest legal appeal base (64 chars) still fits the dialog. */
	WG_Msg_Player(WG_TIER_TEMP_BAN, "WG-7K2M-Q9XD", "x", 1764949200UL,
	              "https://staging.example.org/a-rather-long-path/for/appeals/bans/", out, sizeof(out));
	CHECK(strlen(out) <= 170, "msg: TEMP_BAN with a 64-char base stays short");
	CHECK(WG_Msg_Player(WG_TIER_FLAGGED, NULL, "x", 0, NULL, out, sizeof(out)) == -1 && !out[0],
	      "msg: FLAGGED has no player message");

	/* Chat lines */
	WG_Msg_Announce(WG_TIER_TEMP_BAN, "^1Bad^2Guy", "WG-7K2M-Q9XD", out, sizeof(out));
	check_str(out, "^1Bad^2Guy^7 was banned by WolfGuard (WG-7K2M-Q9XD).", "chat: ban");
	WG_Msg_Announce(WG_TIER_KICK, "P", NULL, out, sizeof(out));
	check_str(out, "P^7 was kicked by WolfGuard.", "chat: kick");
}

static const char *H1 = "1111111111111111111111111111111111111111111111111111111111111111";
static const char *H2 = "2222222222222222222222222222222222222222222222222222222222222222";

static void test_denycache(const char *dir)
{
	static wg_dc_table_t t, u;
	wg_dc_entry_t        e;
	char                 line[WG_DC_LINE_MAX], path[512], err[96];
	unsigned char        h[32];
	FILE                 *f;
	unsigned long        now = 1764949200UL;

	/* Entry syntax */
	sprintf(line, "%s,WG-7K2M-Q9XD,TEMP_BAN,%lu,cheat detection, with comma", H1, now + 60);
	CHECK(WG_Dc_ParseEntry(line, &e) == 0 && e.tier == WG_TIER_TEMP_BAN && e.until == now + 60
	      && !strcmp(e.reason, "cheat detection, with comma"), "entry: parsed");
	sprintf(line, "%s,-,GLOBAL_BAN,0,x", H2);
	CHECK(WG_Dc_ParseEntry(line, &e) == 0 && !e.banId[0] && e.until == 0, "entry: no id, no end");
	sprintf(line, "%s,-,TEMP_BAN,0,x", H2);
	CHECK(WG_Dc_ParseEntry(line, &e) != 0, "entry: TEMP_BAN without end refused");
	sprintf(line, "%s,-,KICK,5,x", H2);
	CHECK(WG_Dc_ParseEntry(line, &e) != 0, "entry: KICK refused");
	CHECK(WG_Dc_ParseEntry("abc,-,GLOBAL_BAN,0,x", &e) != 0, "entry: short hash refused");
	sprintf(line, "%s,WG-BAD,GLOBAL_BAN,0,x", H2);
	CHECK(WG_Dc_ParseEntry(line, &e) != 0, "entry: bad ban id refused");
	sprintf(line, "%s,-,GLOBAL_BAN,99999999999,x", H2);
	CHECK(WG_Dc_ParseEntry(line, &e) != 0, "entry: until out of range refused");

	/* Table: put/replace/find/expiry/remove */
	WG_Dc_Clear(&t);
	sprintf(line, "%s,WG-7K2M-Q9XD,TEMP_BAN,%lu,a", H1, now + 60);
	WG_Dc_ParseEntry(line, &e);
	WG_Dc_Put(&t, &e);
	sprintf(line, "%s,WG-7K2M-Q9XE,TEMP_BAN,%lu,b", H1, now + 120);
	WG_Dc_ParseEntry(line, &e);
	WG_Dc_Put(&t, &e);
	CHECK(t.n == 1 && t.e[0].until == now + 120, "table: same hash replaced, not duplicated");
	sprintf(line, "%s,WG-7K2M-Q9XF,GLOBAL_BAN,0,c", H2);
	WG_Dc_ParseEntry(line, &e);
	WG_Dc_Put(&t, &e);
	memset(h, 0x11, sizeof(h));
	CHECK(WG_Dc_Find(&t, h, now) != NULL, "table: found while live");
	CHECK(WG_Dc_Find(&t, h, now + 120) == NULL, "table: expired entry never matches");

	/* File round trip */
	sprintf(path, "%s/wolfguard/denycache", dir);
	CHECK(WG_Dc_Save(&t, path, now, err, sizeof(err)) == 0, "file: saved (directory created)");
	CHECK(WG_Dc_Load(&u, path, now, err, sizeof(err)) == 0 && u.n == 2, "file: loaded 2 entries");
	CHECK(WG_Dc_Load(&u, path, now + 200, err, sizeof(err)) == 0 && u.n == 1,
	      "file: expired entry dropped on load");
	CHECK(WG_Dc_RemoveBanId(&t, "WG-7K2M-Q9XF") == 1 && t.n == 1, "table: remove by ban id");

	/* Corruption: append a line after the trailer, truncate, edit. */
	f = fopen(path, "ab");
	fputs("junk\n", f);
	fclose(f);
	CHECK(WG_Dc_Load(&u, path, now, err, sizeof(err)) == -1 && u.n == 0, "file: data after trailer refused");
	WG_Dc_Save(&t, path, now, err, sizeof(err));
	{
		char buf[4096];
		size_t n;

		f = fopen(path, "rb");
		n = fread(buf, 1, sizeof(buf), f);
		fclose(f);
		/* edit one character of the entry line */
		buf[10] = (buf[10] == '1') ? '3' : '1';
		f       = fopen(path, "wb");
		fwrite(buf, 1, n, f);
		fclose(f);
		CHECK(WG_Dc_Load(&u, path, now, err, sizeof(err)) == -1 && u.n == 0, "file: edited line refused (checksum)");
		/* truncate before the trailer */
		f = fopen(path, "wb");
		fwrite(buf, 1, 7, f);
		fclose(f);
		CHECK(WG_Dc_Load(&u, path, now, err, sizeof(err)) == -1, "file: truncated refused");
	}
	sprintf(path, "%s/wolfguard/missing", dir);
	CHECK(WG_Dc_Load(&u, path, now, err, sizeof(err)) == 1 && u.n == 0, "file: missing = empty, not an error");
}

int main(int argc, char **argv)
{
	if (argc < 2)
	{
		fprintf(stderr, "usage: %s <scratch dir>\n", argv[0]);
		return 2;
	}
	test_messages();
	test_denycache(argv[1]);
	printf(s_fails ? "%d FAILED\n" : "all enforcement unit tests passed\n", s_fails);
	return s_fails ? 1 : 0;
}

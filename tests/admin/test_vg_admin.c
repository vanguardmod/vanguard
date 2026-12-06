/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * test_vg_admin.c — unit tests of the SDK-free admin core
 * (src/game/g_vg_admin_core.c). Every rule that decides something is
 * pinned here: permissions and the flag syntax, the protection and
 * !setlevel rules, durations, text sanitising (the injection guard),
 * name cleaning and targeting (the anti-impersonation rule), file and
 * map name checks, the tokenizer, the rate limiter, and the database
 * text format (parse, repair, round trip, prune); phase 2: the name
 * history (aliases, first/last seen, eviction, retention), offline
 * "#id" lookup, name search, the new permissions/default levels and
 * the admin menu wire protocol (bg_vg_admin_proto.c).
 *
 * Output: one "ok"/"FAIL" line per check, exit code = failures.
 */

#include <stdio.h>
#include <string.h>

#include "g_vg_admin_core.h"
#include "bg_vg_admin_proto.h"

static int fails  = 0;
static int checks = 0;

static void check(int cond, const char *what)
{
	checks++;
	if (cond)
	{
		printf("ok   %s\n", what);
	}
	else
	{
		printf("FAIL %s\n", what);
		fails++;
	}
}

static void checkStr(const char *got, const char *want, const char *what)
{
	checks++;
	if (!strcmp(got, want))
	{
		printf("ok   %s\n", what);
	}
	else
	{
		printf("FAIL %s: got \"%s\", want \"%s\"\n", what, got, want);
		fails++;
	}
}

/* Two valid ids (64 lower-case hex). */
static const char *ID_A = "1a2b3c4d5e6f708192a3b4c5d6e7f8091a2b3c4d5e6f708192a3b4c5d6e7f809";
static const char *ID_B = "ffeeddccbbaa99887766554433221100ffeeddccbbaa99887766554433221100";
static const char *ID_C = "1a2bffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff";

/* The database is large (fixed tables); keep it out of the stack. */
static vg_admin_db_t db;
static vg_admin_db_t db2;
static char          text4k[4096];

static void test_perms(void)
{
	unsigned char p[VG_PERM_COUNT];
	char          bad[64];
	int           i, n;

	/* Table sanity: every permission has a unique name and letter. */
	for (i = 0; i < VG_PERM_COUNT; i++)
	{
		int j;
		int dup = 0;

		for (j = 0; j < VG_PERM_COUNT; j++)
		{
			if (i != j && (!strcmp(vg_Admin_PermName(i), vg_Admin_PermName(j)) || vg_Admin_PermLetter(i) == vg_Admin_PermLetter(j)))
			{
				dup = 1;
			}
		}
		check(!dup && vg_Admin_PermByName(vg_Admin_PermName(i)) == i && vg_Admin_PermByLetter(vg_Admin_PermLetter(i)) == i,
		      "perm table: unique name/letter, lookups round trip");
	}
	check(vg_Admin_PermByName("KICK") == VG_PERM_KICK, "perm name lookup is case-insensitive");
	check(vg_Admin_PermByLetter('b') == VG_PERM_BAN && vg_Admin_PermByLetter('B') == VG_PERM_SHOWBANS, "letters are case-sensitive");
	check(vg_Admin_PermByName("nope") == -1 && vg_Admin_PermByLetter('z') == -1, "unknown name/letter -> -1");
	check(vg_Admin_PermName(-1) == NULL && vg_Admin_PermName(VG_PERM_COUNT) == NULL, "PermName bounds");

	n = vg_Admin_ParseFlags(NULL, "help kick", p, bad, sizeof(bad));
	check(n == 0 && p[VG_PERM_HELP] && p[VG_PERM_KICK] && !p[VG_PERM_BAN], "flags: names");

	n = vg_Admin_ParseFlags("khm", NULL, p, bad, sizeof(bad));
	check(n == 0 && p[VG_PERM_KICK] && p[VG_PERM_HELP] && p[VG_PERM_MUTE], "letters");

	n = vg_Admin_ParseFlags(NULL, "khm", p, bad, sizeof(bad));
	check(n == 1 && !p[VG_PERM_KICK], "flags: a letter run is NOT read in flags");

	n = vg_Admin_ParseFlags(NULL, "kick kik ban", p, bad, sizeof(bad));
	check(n == 1 && p[VG_PERM_KICK] && p[VG_PERM_BAN] && !p[VG_PERM_LISTPLAYERS], "flags: misspelt name refused, not read as letters");
	checkStr(bad, "kik", "flags: first unknown token reported");

	n = vg_Admin_ParseFlags(NULL, "*", p, bad, sizeof(bad));
	check(n == 0 && p[VG_PERM_SETLEVEL] && p[VG_PERM_PERMBAN] && !p[VG_PERM_IMMUNE], "flags: * = all but immune");

	n = vg_Admin_ParseFlags("*-sG", NULL, p, bad, sizeof(bad));
	check(n == 0 && !p[VG_PERM_SETLEVEL] && !p[VG_PERM_READCONFIG] && p[VG_PERM_KICK] && !p[VG_PERM_IMMUNE], "letters: * and -removal");

	n = vg_Admin_ParseFlags("ahk", "* immune -setlevel", p, bad, sizeof(bad));
	check(n == 0 && p[VG_PERM_IMMUNE] && !p[VG_PERM_SETLEVEL] && p[VG_PERM_KICK], "letters + flags combine, explicit immune");

	n = vg_Admin_ParseFlags("k", "-kick", p, bad, sizeof(bad));
	check(n == 0 && !p[VG_PERM_KICK], "flags -name removes a letter grant");

	n = vg_Admin_ParseFlags("kZ", NULL, p, bad, sizeof(bad));
	check(n == 1 && p[VG_PERM_KICK], "letters: unknown letter counted, rest applied");
	checkStr(bad, "Z", "letters: unknown letter reported");

	n = vg_Admin_ParseFlags(NULL, "kick,ban  ,mute", p, NULL, 0);
	check(n == 0 && p[VG_PERM_KICK] && p[VG_PERM_BAN] && p[VG_PERM_MUTE], "flags: commas also separate");

	n = vg_Admin_ParseFlags(NULL, "time", p, bad, sizeof(bad));
	check(n == 0 && p[VG_PERM_TIME], "flags: time");

	n = vg_Admin_ParseFlags(NULL, NULL, p, bad, sizeof(bad));
	check(n == 0 && !p[VG_PERM_HELP], "NULL/NULL = nothing");

	n = vg_Admin_ParseFlags(NULL, "-", p, bad, sizeof(bad));
	check(n == 1, "flags: lone '-' is unknown");

	vg_Admin_ParseFlags(NULL, "kick help immune", p, NULL, 0);
	{
		char out[128];

		vg_Admin_FormatPerms(p, out, sizeof(out));
		checkStr(out, "help kick immune", "FormatPerms in table order");
		vg_Admin_FormatPerms(p, out, 6);
		checkStr(out, "help ", "FormatPerms truncates safely");
	}
}

static void test_protection(void)
{
	check(vg_Admin_CanTarget(3, 0, 2, 0), "higher level may target lower");
	check(!vg_Admin_CanTarget(3, 0, 3, 0), "equal level may not");
	check(!vg_Admin_CanTarget(2, 0, 3, 0), "lower level may not");
	check(!vg_Admin_CanTarget(5, 0, 0, 1), "immune target is protected from players");
	check(vg_Admin_CanTarget(0, 1, 5, 1), "console may target anyone, immune too");
	/* !put: bots never go to the spectators (stock Omni-bot scripts
	 * break on a spectator bot and kick it), team moves are fine. */
	check(!vg_Admin_PutAllowed(1, 's'), "bot may not be put to the spectators");
	check(vg_Admin_PutAllowed(1, 'r'), "bot may be put to axis");
	check(vg_Admin_PutAllowed(1, 'b'), "bot may be put to allies");
	check(vg_Admin_PutAllowed(0, 's'), "human may be put to the spectators");
	check(vg_Admin_PutAllowed(0, 'r'), "human may be put to axis");

	check(vg_Admin_SetLevelAllowed(4, 0, 1, 0, 3), "setlevel: below own level ok");
	check(!vg_Admin_SetLevelAllowed(4, 0, 1, 0, 4), "setlevel: own level refused (no peers)");
	check(!vg_Admin_SetLevelAllowed(4, 0, 4, 0, 1), "setlevel: demoting a peer refused");
	check(!vg_Admin_SetLevelAllowed(4, 0, 1, 1, 2), "setlevel: immune target refused");
	check(vg_Admin_SetLevelAllowed(0, 1, 9, 1, 5), "setlevel: console anything");
	check(!vg_Admin_SetLevelAllowed(0, 1, 0, 0, -1), "setlevel: negative level refused even for console");
	check(!vg_Admin_SetLevelAllowed(0, 1, 0, 0, VG_ADMIN_LEVEL_MAX + 1), "setlevel: level above max refused");
}

static void test_duration(void)
{
	int  s = -7;
	char out[32];

	check(vg_Admin_ParseDuration("30s", &s) == 0 && s == 30, "duration 30s");
	check(vg_Admin_ParseDuration("10m", &s) == 0 && s == 600, "duration 10m");
	check(vg_Admin_ParseDuration("2H", &s) == 0 && s == 7200, "duration 2H (case)");
	check(vg_Admin_ParseDuration("7d", &s) == 0 && s == 604800, "duration 7d");
	check(vg_Admin_ParseDuration("1w", &s) == 0 && s == 604800, "duration 1w");
	check(vg_Admin_ParseDuration("1h30m", &s) == 0 && s == 5400, "duration 1h30m");
	check(vg_Admin_ParseDuration("perm", &s) == 1 && s == 0, "duration perm");
	check(vg_Admin_ParseDuration("Permanent", &s) == 1, "duration Permanent");
	check(vg_Admin_ParseDuration("0", &s) == 1, "duration 0 = permanent");
	check(vg_Admin_ParseDuration("7", &s) == -1, "plain number refused (ambiguous)");
	check(vg_Admin_ParseDuration("m", &s) == -1, "unit without number refused");
	check(vg_Admin_ParseDuration("10x", &s) == -1, "unknown unit refused");
	check(vg_Admin_ParseDuration("1h30", &s) == -1, "trailing number without unit refused");
	check(vg_Admin_ParseDuration("0m", &s) == -1, "zero duration refused");
	check(vg_Admin_ParseDuration("", &s) == -1 && vg_Admin_ParseDuration(NULL, &s) == -1, "empty/NULL refused");
	check(vg_Admin_ParseDuration("-5m", &s) == -1, "negative refused");
	check(vg_Admin_ParseDuration("521w", &s) == 0 && s == 521 * 604800, "10 years minus a bit accepted");
	check(vg_Admin_ParseDuration("600w", &s) == -1, "over 10 years refused");
	check(vg_Admin_ParseDuration("99999999999999999999s", &s) == -1, "huge number refused (no overflow)");
	check(vg_Admin_ParseDuration("300000000w", &s) == -1, "number*unit overflow refused");
	check(vg_Admin_ParseDuration("cheater", &s) == -1, "a reason word is not a duration");

	vg_Admin_FormatDuration(45, out, sizeof(out));
	checkStr(out, "45s", "format 45s");
	vg_Admin_FormatDuration(9000, out, sizeof(out));
	checkStr(out, "2h 30m", "format 2h 30m");
	vg_Admin_FormatDuration(604800 + 2 * 86400 + 5, out, sizeof(out));
	checkStr(out, "1w 2d", "format: two units at most");
	vg_Admin_FormatDuration(604800 + 3 * 3600, out, sizeof(out));
	checkStr(out, "1w", "format: stops at a gap");
	vg_Admin_FormatDuration(0, out, sizeof(out));
	checkStr(out, "permanent", "format permanent");
	vg_Admin_FormatDuration(9000, out, 4);
	checkStr(out, "2h ", "format truncates safely");
}

static void test_text(void)
{
	char out[64];
	char id[VG_ADMIN_SHORTID_LEN + 1];

	vg_Admin_Sanitize("  say \"hi\"; quit\\x\n\r\tend  ", out, sizeof(out));
	checkStr(out, "say 'hi', quit/x   end", "sanitize: quotes, ;, backslash, controls, trim");
	vg_Admin_Sanitize("^1Red^7Name", out, sizeof(out));
	checkStr(out, "^1Red^7Name", "sanitize keeps color codes");
	vg_Admin_Sanitize("abcdefgh", out, 5);
	checkStr(out, "abcd", "sanitize truncates");
	vg_Admin_Sanitize(NULL, out, sizeof(out));
	checkStr(out, "", "sanitize NULL");
	strcpy(out, "in \"place\"");
	vg_Admin_Sanitize(out, out, sizeof(out));
	checkStr(out, "in 'place'", "sanitize in place");

	vg_Admin_CleanName("^1B^7o^4B ^^x", out, sizeof(out));
	checkStr(out, "bob x", "clean name: colors and case");
	vg_Admin_CleanName("Trailing^", out, sizeof(out));
	checkStr(out, "trailing^", "clean name: lone trailing ^ kept");

	{
		int v = 0;

		check(vg_Admin_ParseInt("42", &v) == 0 && v == 42, "parse int");
		check(vg_Admin_ParseInt("-3", &v) == 0 && v == -3, "parse negative int");
		check(vg_Admin_ParseInt("2147483647", &v) == 0 && v == 2147483647, "parse INT_MAX");
		check(vg_Admin_ParseInt("2147483648", &v) == -1, "overflow refused");
		check(vg_Admin_ParseInt("12abc", &v) == -1 && vg_Admin_ParseInt("", &v) == -1 && vg_Admin_ParseInt("-", &v) == -1,
		      "junk refused");
	}
	check(vg_Admin_IdValid(ID_A), "id valid");
	check(!vg_Admin_IdValid("1A2B3C4D5E6F708192A3B4C5D6E7F8091A2B3C4D5E6F708192A3B4C5D6E7F809"), "upper-case id invalid (stored form is lower)");
	check(!vg_Admin_IdValid("abc"), "short id invalid");
	check(!vg_Admin_IdValid(""), "empty id invalid");
	vg_Admin_ShortId(ID_A, id);
	checkStr(id, "1a2b3c4d", "short id");
	vg_Admin_ShortId("", id);
	checkStr(id, "-", "short id of no id");

	vg_Admin_FormatGreeting("^3Admin ^7[n] ^3([l]) \"hi\"", "^1Bob", "Senior", out, sizeof(out));
	checkStr(out, "^3Admin ^7^1Bob ^3(Senior) 'hi'", "greeting placeholders + sanitised");
	vg_Admin_FormatGreeting("[x] [n", "a;b", "L", out, sizeof(out));
	checkStr(out, "[x] [n", "greeting: unknown/incomplete placeholders copied");
	vg_Admin_FormatGreeting("hi [n]", "a;b", "L", out, sizeof(out));
	checkStr(out, "hi a,b", "greeting: name sanitised");

	check(vg_Admin_SafeFileName("vg_admin.db"), "file name ok");
	check(vg_Admin_SafeFileName("admin/levels.cfg"), "file name with subdir ok");
	check(!vg_Admin_SafeFileName("../etc/passwd"), "file name .. refused");
	check(!vg_Admin_SafeFileName("/etc/passwd"), "absolute refused");
	check(!vg_Admin_SafeFileName(".hidden"), "leading dot refused");
	check(!vg_Admin_SafeFileName("qagame.mp.x86_64.so"), ".so refused (engine would abort)");
	check(!vg_Admin_SafeFileName("x.PK3"), ".pk3 refused (any case)");
	check(!vg_Admin_SafeFileName("a.dll") && !vg_Admin_SafeFileName("a.dylib") && !vg_Admin_SafeFileName("a.exe"), "dll/dylib/exe refused");
	check(!vg_Admin_SafeFileName("a b") && !vg_Admin_SafeFileName("a;b") && !vg_Admin_SafeFileName("a\\b"), "blank ; backslash refused");
	check(!vg_Admin_SafeFileName("") && !vg_Admin_SafeFileName("dir/"), "empty / trailing slash refused");

	check(vg_Admin_ValidMapName("oasis") && vg_Admin_ValidMapName("et_ice-2_b3"), "map names ok");
	check(!vg_Admin_ValidMapName("oasis;quit"), "map name ; refused");
	check(!vg_Admin_ValidMapName("oasis quit"), "map name blank refused");
	check(!vg_Admin_ValidMapName("../x") && !vg_Admin_ValidMapName("a.b"), "map name dot/slash refused");
	check(!vg_Admin_ValidMapName("\"x\"") && !vg_Admin_ValidMapName(""), "map name quote/empty refused");
}

static void test_tokenize(void)
{
	vg_admin_args_t a;

	check(vg_Admin_Tokenize("!KICK  bob   spamming the chat ", &a) == 5, "tokenize argc");
	checkStr(a.argv[0], "kick", "tokenize: ! removed, lower-cased");
	checkStr(a.argv[1], "bob", "tokenize arg 1");
	checkStr(vg_Admin_ArgsRest(&a, 2), "spamming the chat ", "rest of line verbatim");
	checkStr(vg_Admin_ArgsRest(&a, 9), "", "rest beyond argc is empty");

	check(vg_Admin_Tokenize("put \"Some Guy\" r", &a) == 3, "tokenize quotes");
	checkStr(a.argv[1], "Some Guy", "quoted argument");
	checkStr(a.argv[2], "r", "argument after quotes");

	check(vg_Admin_Tokenize("ban \"unterminated", &a) == 2, "unterminated quote");
	checkStr(a.argv[1], "unterminated", "unterminated quote content");

	check(vg_Admin_Tokenize("   ", &a) == 0 && vg_Admin_Tokenize(NULL, &a) == 0, "empty line");
	check(vg_Admin_Tokenize("a b c d e f g h i j k l m n o p q r s", &a) == VG_ADMIN_MAX_ARGS, "argc capped");
}

static void test_match(void)
{
	vg_admin_cand_t c[5];
	int             m[8];
	int             n;

	c[0].slot = 0; c[0].name = "^1Bob";     c[0].id = ID_A;
	c[1].slot = 3; c[1].name = "Bobby";     c[1].id = ID_B;
	c[2].slot = 7; c[2].name = "^4Alice";   c[2].id = "";
	c[3].slot = 9; c[3].name = "[VG]Alice"; c[3].id = ID_C;
	c[4].slot = 12; c[4].name = "#1 Fan";   c[4].id = "";

	n = vg_Admin_MatchTarget("3", c, 5, m, 8);
	check(n == 1 && m[0] == 3, "slot number");
	n = vg_Admin_MatchTarget("4", c, 5, m, 8);
	check(n == 0, "empty slot number matches nobody");
	n = vg_Admin_MatchTarget("bob", c, 5, m, 8);
	check(n == 1 && m[0] == 0, "exact name wins over substring");
	n = vg_Admin_MatchTarget("bobb", c, 5, m, 8);
	check(n == 1 && m[0] == 3, "unique substring");
	n = vg_Admin_MatchTarget("alice", c, 5, m, 8);
	check(n == 1 && m[0] == 7, "exact (color-stripped) beats [VG]Alice");
	n = vg_Admin_MatchTarget("lic", c, 5, m, 8);
	check(n == 2, "ambiguous substring -> 2 matches, caller refuses");
	n = vg_Admin_MatchTarget("#1a2b3c4d", c, 5, m, 8);
	check(n == 1 && m[0] == 0, "short id");
	n = vg_Admin_MatchTarget("#1A2B", c, 5, m, 8);
	check(n == 2, "short id prefix ambiguous (case-insensitive)");
	n = vg_Admin_MatchTarget("#1 fan", c, 5, m, 8);
	check(n == 1 && m[0] == 12, "#-name that is no hex id falls back to names");
	n = vg_Admin_MatchTarget("#1a2", c, 5, m, 8);
	check(n == 0, "short id needs 4 hex digits; '#1a2' as a name matches nobody");
	n = vg_Admin_MatchTarget("", c, 5, m, 8);
	check(n == 0, "empty argument matches nobody");
	n = vg_Admin_MatchTarget("^1", c, 5, m, 8);
	check(n == 0, "color code only matches nobody");
	n = vg_Admin_MatchTarget("b", c, 5, m, 1);
	check(n == 2 && m[0] == 0, "count exceeds maxMatches safely");

	/* Impersonation: a second "Bob" makes the name ambiguous. */
	c[1].name = "B^2ob";
	n = vg_Admin_MatchTarget("bob", c, 5, m, 8);
	check(n == 2, "two players named Bob -> ambiguous, slot required");
}

static void test_rate(void)
{
	vg_admin_rate_t r;
	int             i, ok = 1;

	memset(&r, 0, sizeof(r));
	for (i = 0; i < VG_ADMIN_RATE_COUNT; i++)
	{
		ok = ok && vg_Admin_RateCheck(&r, 1000 + i * 100);
	}
	check(ok, "rate: burst within limit allowed");
	check(!vg_Admin_RateCheck(&r, 1600), "rate: one more refused");
	check(vg_Admin_RateCheck(&r, 1000 + VG_ADMIN_RATE_WINDOW_MS), "rate: allowed again after the window");
	check(vg_Admin_RateCheck(&r, 50), "rate: time going backwards (map change) resets");
}

/* Collect writer output into a buffer. */
static char wbuf[200000];
static void collect(void *ctx, const char *line)
{
	(void)ctx;
	if (strlen(wbuf) + strlen(line) < sizeof(wbuf))
	{
		strcat(wbuf, line);
	}
}

static void test_db(void)
{
	vg_admin_parser_t p;
	int               e, num, num2, i;

	/* Default levels. */
	vg_AdminDB_Clear(&db);
	vg_AdminDB_DefaultLevels(&db);
	check(db.numLevels == 6, "6 default levels");
	check(vg_AdminDB_LevelHasPerm(&db, 0, VG_PERM_HELP) && !vg_AdminDB_LevelHasPerm(&db, 0, VG_PERM_LISTPLAYERS), "level 0 perms");
	check(vg_AdminDB_LevelHasPerm(&db, 2, VG_PERM_KICK) && !vg_AdminDB_LevelHasPerm(&db, 2, VG_PERM_BAN), "level 2 perms");
	check(vg_AdminDB_LevelHasPerm(&db, 3, VG_PERM_BAN) && !vg_AdminDB_LevelHasPerm(&db, 3, VG_PERM_PERMBAN), "level 3 temp bans only");
	check(vg_AdminDB_LevelHasPerm(&db, 4, VG_PERM_SETLEVEL) && !vg_AdminDB_LevelHasPerm(&db, 4, VG_PERM_IMMUNE), "level 4 * without immune");
	check(vg_AdminDB_LevelHasPerm(&db, 5, VG_PERM_IMMUNE), "level 5 immune");
	check(!vg_AdminDB_LevelHasPerm(&db, 42, VG_PERM_HELP), "undefined level has nothing");

	/* Levels round trip. */
	wbuf[0] = '\0';
	vg_AdminDB_WriteLevels(&db, collect, NULL);
	check(!strncmp(wbuf, "# vg_adminlevels 1\n", 19), "levels file version line");
	vg_AdminDB_Clear(&db2);
	e = vg_AdminDB_ParseText(&db2, wbuf, &p);
	check(e == 0 && db2.numLevels == 6 && !strcmp(db2.levels[2].name, "Moderator") && db2.levels[5].perms[VG_PERM_IMMUNE],
	      "levels round trip");

	/* Admins. */
	check(vg_AdminDB_SetLevel(&db, ID_A, "Bob\n\"x\"", 5, "console", 100) == 0, "set level");
	check(vg_AdminDB_LevelOf(&db, ID_A) == 5 && !strcmp(db.admins[0].name, "Bob 'x'"), "level stored, name sanitised");
	check(vg_AdminDB_SetLevel(&db, "bad", "x", 1, "c", 1) == -1, "set level refuses bad id");
	check(vg_AdminDB_TouchName(&db, ID_A, "Bobby") == 1 && vg_AdminDB_TouchName(&db, ID_A, "Bobby") == 0, "touch name reports changes");
	check(vg_AdminDB_TouchName(&db, ID_B, "x") == 0, "touch name ignores non-admins");
	vg_AdminDB_SetLevel(&db, ID_B, "Two", 2, "Bobby", 101);
	check(vg_AdminDB_SetLevel(&db, ID_B, "Two", 0, "Bobby", 102) == 0 && vg_AdminDB_FindAdmin(&db, ID_B) < 0, "level 0 removes record");
	check(vg_AdminDB_LevelOf(&db, ID_C) == 0 && vg_AdminDB_LevelOf(&db, "") == 0, "unknown/invalid id is level 0");

	/* Bans. */
	num = vg_AdminDB_AddBan(&db, ID_B, "Cheater", "wall;hack", "Bobby", 1000, 0);
	check(num == 1, "first ban number 1");
	num2 = vg_AdminDB_AddBan(&db, ID_C, "Other", "spam", "Bobby", 1000, 2000);
	check(num2 == 2, "second ban number 2");
	check(vg_AdminDB_FindBan(&db, ID_B, 999999) >= 0, "permanent ban active");
	check(vg_AdminDB_FindBan(&db, ID_C, 1999) >= 0 && vg_AdminDB_FindBan(&db, ID_C, 2000) < 0, "timed ban ends at expires");
	check(!strcmp(db.bans[0].reason, "wall,hack"), "ban reason sanitised");
	check(vg_AdminDB_AddBan(&db, ID_B, "Cheater2", "again", "Bobby", 1100, 5000) == 1 && db.numBans == 2, "re-ban replaces, keeps number");
	check(vg_AdminDB_AddBan(&db, "x", "n", "r", "b", 1, 0) == -1, "ban refuses bad id");

	/* Mutes. */
	check(vg_AdminDB_SetMute(&db, ID_C, "Other", "caps", "Bobby", 1000, 1600) == 0, "mute");
	check(vg_AdminDB_FindMute(&db, ID_C, 1500) >= 0 && vg_AdminDB_FindMute(&db, ID_C, 1600) < 0, "timed mute ends");
	vg_AdminDB_SetMute(&db, ID_C, "Other", "caps", "Bobby", 1000, 0);
	check(db.numMutes == 1 && vg_AdminDB_FindMute(&db, ID_C, 99999) >= 0, "re-mute replaces");

	/* Warnings. */
	vg_AdminDB_AddWarn(&db, ID_C, "Other", "one", "Bobby", 1000);
	vg_AdminDB_AddWarn(&db, ID_C, "Other", "two", "Bobby", 5000);
	vg_AdminDB_AddWarn(&db, ID_B, "Cheater", "x", "Bobby", 5000);
	check(vg_AdminDB_CountWarns(&db, ID_C, 6000, 0) == 2, "count warns (no expiry)");
	check(vg_AdminDB_CountWarns(&db, ID_C, 6000, 3000) == 1, "count warns (expiry)");

	/* Data round trip. */
	wbuf[0] = '\0';
	vg_AdminDB_WriteData(&db, collect, NULL);
	check(!strncmp(wbuf, "# vg_admindb 1\n", 15), "db file version line");
	vg_AdminDB_ClearData(&db2);
	e = vg_AdminDB_ParseText(&db2, wbuf, &p);
	check(e == 0, "db parse without errors");
	check(db2.numAdmins == 1 && db2.numBans == 2 && db2.numMutes == 1 && db2.numWarns == 3, "db round trip counts");
	check(db2.nextBanNum == 3, "next ban number restored");
	check(!strcmp(db.bans[0].id, db2.bans[0].id) && !strcmp(db.bans[0].reason, db2.bans[0].reason)
	      && !strcmp(db.bans[0].name, db2.bans[0].name) && !strcmp(db.bans[0].by, db2.bans[0].by)
	      && db.bans[0].num == db2.bans[0].num && db.bans[0].created == db2.bans[0].created
	      && db.bans[0].expires == db2.bans[0].expires, "db round trip: ban fields exact");
	check(!strcmp(db.admins[0].id, db2.admins[0].id) && !strcmp(db.admins[0].name, db2.admins[0].name)
	      && db.admins[0].level == db2.admins[0].level && db.admins[0].created == db2.admins[0].created,
	      "db round trip: admin fields exact");

	/* Prune. */
	i = vg_AdminDB_Prune(&db2, 6000, 3000);
	check(i == 3, "prune: timed ban, ... removed");   /* ban ID_C (2000), ban ID_B (5000), warn one (1000) */
	check(db2.numBans == 0 && db2.numMutes == 1 && db2.numWarns == 2, "prune: the right records stay");

	/* Remove ban, clear warns. */
	vg_AdminDB_RemoveBan(&db, vg_AdminDB_FindBanNum(&db, 1));
	check(db.numBans == 1 && db.bans[0].num == 2, "remove ban by number");
	check(vg_AdminDB_ClearWarns(&db, ID_C) == 2 && db.numWarns == 1, "clear warns of one id");
	check(vg_AdminDB_RemoveMute(&db, ID_C) == 1 && vg_AdminDB_RemoveMute(&db, ID_C) == 0, "remove mute");
}

static void test_parse_robust(void)
{
	vg_admin_parser_t p;
	int               e;
	char              text[4096];

	/* A damaged / hand-edited file: every problem is reported, every
	 * good record still loads. */
	sprintf(text,
	        "# vg_admindb 1\r\n"
	        "stray = value\n"                  /* key outside a section     */
	        "[admin]\n"
	        "id = %s\n"
	        "level = 3\n"
	        "name = Good Admin\n"
	        "futurekey = ignored\n"            /* unknown key: silent       */
	        "[admin]\n"
	        "id = not-a-hash\n"                /* invalid: dropped          */
	        "level = 2\n"
	        "[admin]\n"
	        "id = %s\n"
	        "level = 4x\n"                     /* invalid level: dropped    */
	        "[ban]\n"
	        "id = %s\n"
	        "num = 7\n"
	        "expires = 0\n"
	        "[ban]\n"
	        "id = %s\n"
	        "num = 7\n"                        /* duplicate number: renumbered */
	        "expires = soon\n"                 /* invalid: becomes expired  */
	        "[ban]\n"
	        "id = %s\n"                        /* no number: numbered       */
	        "[future]\n"
	        "whatever = 1\n"                   /* unknown section: silent   */
	        "[warn\n"                          /* broken header             */
	        "no equals sign here\n"
	        "[mute]\n"
	        "id = %s\n"
	        "expires = 0\n",
	        ID_A, ID_B, ID_B, ID_C, ID_A, ID_C);

	vg_AdminDB_Clear(&db);
	e = vg_AdminDB_ParseText(&db, text, &p);
	check(db.numAdmins == 1 && vg_AdminDB_LevelOf(&db, ID_A) == 3, "robust: good admin loaded, bad ones dropped");
	check(db.numBans == 3, "robust: all three bans kept");
	check(db.bans[0].num == 7 && db.bans[1].num == 8 && db.bans[2].num == 9, "robust: duplicate/missing numbers repaired");
	check(db.bans[1].expires == 1, "robust: corrupt expires = expired, not permanent");
	check(db.numMutes == 1, "robust: records after damage still load");
	check(e == 6, "robust: error count");
	check(!strncmp(p.firstError, "line 2:", 7), "robust: first error has its line number");

	/* Levels with unknown permissions are kept with the known ones. */
	vg_AdminDB_Clear(&db);
	e = vg_AdminDB_ParseText(&db,
	                         "[level]\nlevel = 1\nname = One\nletters = ab\nflags = kick frobnicate\n"
	                         "[level]\nname = no number\n"
	                         "[level]\nlevel = 0\nname = Zero\n"
	                         "[level]\nlevel = 1\nname = One again\n", &p);
	check(db.numLevels == 2 && db.levels[0].level == 0 && db.levels[1].level == 1, "levels sorted, missing number dropped");
	check(!strcmp(db.levels[1].name, "One again"), "duplicate level: later wins");
	vg_AdminDB_Clear(&db);
	vg_AdminDB_ParseText(&db, "[level]\nlevel = 1\nname = One\nletters = ab\nflags = kick frobnicate\n", &p);
	check(db.levels[0].perms[VG_PERM_ADMINTEST] && db.levels[0].perms[VG_PERM_BAN] && db.levels[0].perms[VG_PERM_KICK],
	      "levels file: letters and flags both applied, unknown flag skipped");
	check(e == 3, "levels: unknown flag, missing number, duplicate reported");
}

/* Phase 2: new permissions in the default levels. */
static void test_phase2_levels(void)
{
	vg_AdminDB_Clear(&db);
	vg_AdminDB_DefaultLevels(&db);
	check(vg_AdminDB_LevelHasPerm(&db, 0, VG_PERM_REPORT) && !vg_AdminDB_LevelHasPerm(&db, 0, VG_PERM_SEEN),
	      "phase2 defaults: level 0 may report, not seen");
	check(vg_AdminDB_LevelHasPerm(&db, 1, VG_PERM_SEEN) && !vg_AdminDB_LevelHasPerm(&db, 1, VG_PERM_FINGER),
	      "phase2 defaults: level 1 seen, no finger");
	check(vg_AdminDB_LevelHasPerm(&db, 2, VG_PERM_FINGER) && vg_AdminDB_LevelHasPerm(&db, 2, VG_PERM_ADMINCHAT),
	      "phase2 defaults: level 2 finger + adminchat");
	check(vg_AdminDB_LevelHasPerm(&db, 4, VG_PERM_ADMINCHAT) && vg_AdminDB_LevelHasPerm(&db, 4, VG_PERM_REPORT),
	      "phase2 defaults: * includes the new permissions");
	check(vg_Admin_PermByName("finger") == VG_PERM_FINGER && vg_Admin_PermByLetter('F') == VG_PERM_FINGER
	      && vg_Admin_PermByLetter('E') == VG_PERM_SEEN && vg_Admin_PermByLetter('A') == VG_PERM_ADMINCHAT
	      && vg_Admin_PermByLetter('T') == VG_PERM_REPORT, "phase2 permission names and letters");
	check(VG_PERM_IMMUNE == VG_PERM_COUNT - 1, "immune stays the last permission");

	/* v0.13.0 fun-mode commands: names, letters, letters unique (the
	 * loop at the top checks uniqueness for all), only "*" levels get
	 * them by default (level 3 = Admin must NOT be able to burn
	 * players after an upgrade), and "*-U" removes one. */
	check(vg_Admin_PermByName("slap") == VG_PERM_SLAP && vg_Admin_PermByLetter('x') == VG_PERM_SLAP
	      && vg_Admin_PermByLetter('y') == VG_PERM_FLING && vg_Admin_PermByLetter('L') == VG_PERM_LAUNCH
	      && vg_Admin_PermByLetter('o') == VG_PERM_THROW && vg_Admin_PermByLetter('j') == VG_PERM_PIP
	      && vg_Admin_PermByLetter('O') == VG_PERM_POP && vg_Admin_PermByLetter('U') == VG_PERM_BURN
	      && vg_Admin_PermByLetter('D') == VG_PERM_LOL && vg_Admin_PermByName("lol") == VG_PERM_LOL,
	      "fun permission names and letters");
	check(!vg_AdminDB_LevelHasPerm(&db, 3, VG_PERM_SLAP) && !vg_AdminDB_LevelHasPerm(&db, 3, VG_PERM_LOL),
	      "fun defaults: level 3 has no fun command");
	check(vg_AdminDB_LevelHasPerm(&db, 4, VG_PERM_SLAP) && vg_AdminDB_LevelHasPerm(&db, 4, VG_PERM_LOL),
	      "fun defaults: * includes the fun commands");
	{
		unsigned char fp[VG_PERM_COUNT];
		char          bad[64];

		vg_Admin_ParseFlags("*-U", "", fp, bad, sizeof(bad));
		check(fp[VG_PERM_SLAP] && !fp[VG_PERM_BURN] && !fp[VG_PERM_IMMUNE], "fun: *-U removes burn only");
		vg_Admin_ParseFlags("", "pip pop", fp, bad, sizeof(bad));
		check(fp[VG_PERM_PIP] && fp[VG_PERM_POP] && !fp[VG_PERM_SLAP], "fun: names grant single commands");
	}

	/* v0.14.0 !war / !insanity: own names and letters (X, N), not in
	 * level 3 by default (setting a weapon war is a server setting like
	 * rcon), part of "*", and separable: "war" alone does not grant the
	 * insanity switches. */
	check(vg_Admin_PermByName("war") == VG_PERM_WAR && vg_Admin_PermByLetter('X') == VG_PERM_WAR
	      && vg_Admin_PermByName("insanity") == VG_PERM_INSANITY && vg_Admin_PermByLetter('N') == VG_PERM_INSANITY,
	      "war/insanity permission names and letters");
	check(!vg_AdminDB_LevelHasPerm(&db, 3, VG_PERM_WAR) && !vg_AdminDB_LevelHasPerm(&db, 3, VG_PERM_INSANITY),
	      "war defaults: level 3 has neither");
	check(vg_AdminDB_LevelHasPerm(&db, 4, VG_PERM_WAR) && vg_AdminDB_LevelHasPerm(&db, 4, VG_PERM_INSANITY),
	      "war defaults: * includes both");
	{
		unsigned char fp[VG_PERM_COUNT];
		char          bad[64];

		vg_Admin_ParseFlags("", "war", fp, bad, sizeof(bad));
		check(fp[VG_PERM_WAR] && !fp[VG_PERM_INSANITY], "war: name grants only !war");
		vg_Admin_ParseFlags("*-N", "", fp, bad, sizeof(bad));
		check(fp[VG_PERM_WAR] && !fp[VG_PERM_INSANITY], "war: *-N removes insanity only");
	}
}

/* Phase 2: name history. */
static void test_history(void)
{
	vg_admin_parser_t p;
	char              id[VG_ADMIN_ID_LEN + 1];
	int               m[4];
	int               i, n, e;

	vg_AdminDB_Clear(&db);
	check(vg_AdminDB_TouchPlayer(&db, ID_A, "Alpha", 100) == 2, "history: first visit = new record");
	i = vg_AdminDB_FindPlayer(&db, ID_A);
	check(i == 0 && db.players[0].first == 100 && db.players[0].last == 100 && db.players[0].numAliases == 1,
	      "history: first/last/alias set");
	check(vg_AdminDB_TouchPlayer(&db, ID_A, "Alpha", 200) == 1 && db.players[0].last == 200 && db.players[0].first == 100,
	      "history: same name only updates last seen");
	check(vg_AdminDB_TouchPlayer(&db, ID_A, "^1AL^7pha", 210) == 1 && !strcmp(db.players[0].aliases[0], "^1AL^7pha")
	      && db.players[0].numAliases == 1, "history: same clean name = new spelling, no new alias");
	check(vg_AdminDB_TouchPlayer(&db, ID_A, "Beta", 300) == 2 && !strcmp(db.players[0].aliases[0], "Beta")
	      && !strcmp(db.players[0].aliases[1], "^1AL^7pha"), "history: new alias goes first");
	check(vg_AdminDB_TouchPlayer(&db, ID_A, "alpha", 310) == 1 && !strcmp(db.players[0].aliases[0], "alpha")
	      && !strcmp(db.players[0].aliases[1], "Beta") && db.players[0].numAliases == 2,
	      "history: known alias moves to the front");
	vg_AdminDB_TouchPlayer(&db, ID_A, "n3", 320);
	vg_AdminDB_TouchPlayer(&db, ID_A, "n4", 330);
	vg_AdminDB_TouchPlayer(&db, ID_A, "n5", 340);
	vg_AdminDB_TouchPlayer(&db, ID_A, "n6", 350);
	vg_AdminDB_TouchPlayer(&db, ID_A, "n7", 360);
	check(db.players[0].numAliases == VG_ADMIN_MAX_ALIASES && !strcmp(db.players[0].aliases[0], "n7")
	      && !strcmp(db.players[0].aliases[VG_ADMIN_MAX_ALIASES - 1], "alpha"), "history: oldest alias (Beta) falls off");
	check(vg_AdminDB_TouchPlayer(&db, ID_B, "", 400) == 2 && db.players[1].numAliases == 0, "history: empty name is no alias");
	check(vg_AdminDB_TouchPlayer(&db, "nothex", "x", 1) == 0 && db.numPlayers == 2, "history: invalid id ignored");
	vg_AdminDB_TouchPlayer(&db, ID_B, "Bra\"vo;\n", 410);
	checkStr(db.players[1].aliases[0], "Bra'vo,", "history: alias sanitised");

	/* Round trip, together with the other tables. */
	vg_AdminDB_AddBan(&db, ID_C, "Gamma", "r", "x", 50, 0);
	wbuf[0] = '\0';
	vg_AdminDB_WriteData(&db, collect, NULL);
	vg_AdminDB_Clear(&db2);
	e = vg_AdminDB_ParseText(&db2, wbuf, &p);
	check(e == 0 && db2.numPlayers == 2 && db2.numBans == 1, "history: round trip counts");
	check(!strcmp(db2.players[0].id, ID_A) && db2.players[0].first == 100 && db2.players[0].last == 360
	      && db2.players[0].numAliases == VG_ADMIN_MAX_ALIASES && !strcmp(db2.players[0].aliases[0], "n7")
	      && !strcmp(db2.players[0].aliases[5], "alpha"), "history: round trip fields exact, order kept");
	check(strstr(wbuf, "1.2.3.4") == NULL && strstr(wbuf, "ip") == NULL, "history: nothing IP-like written");

	/* Robust parsing of [player]. */
	vg_AdminDB_Clear(&db2);
	sprintf(text4k, "[player]\nid = bad\nalias = x\n[player]\nid = %s\nfirst = 50\nlast = 10\nalias = A\nalias = \nalias = B\n"
	        "alias = C\nalias = D\nalias = E\nalias = F\nalias = G\n", ID_B);
	e = vg_AdminDB_ParseText(&db2, text4k, &p);
	check(e == 1 && db2.numPlayers == 1, "history parse: bad id dropped and reported");
	check(db2.players[0].last == 50 && db2.players[0].numAliases == VG_ADMIN_MAX_ALIASES
	      && !strcmp(db2.players[0].aliases[1], "B"), "history parse: last repaired, empty alias skipped, extra aliases ignored");

	/* Retention. */
	check(vg_AdminDB_PruneHistory(&db, 1000, 0) == 0 && db.numPlayers == 2, "history prune: 0 = keep forever");
	check(vg_AdminDB_PruneHistory(&db, 1000, 600) == 1 && db.numPlayers == 1 && !strcmp(db.players[0].id, ID_B),
	      "history prune: drops players not seen for expire seconds");

	/* Eviction when full: the record seen longest ago goes. */
	vg_AdminDB_Clear(&db);
	for (i = 0; i < VG_ADMIN_MAX_PLAYERS; i++)
	{
		char hid[VG_ADMIN_ID_LEN + 1];
		int  k;

		for (k = 0; k < VG_ADMIN_ID_LEN; k++)
		{
			hid[k] = "0123456789abcdef"[(i >> ((k % 4) * 4)) & 15];
		}
		hid[VG_ADMIN_ID_LEN] = '\0';
		vg_AdminDB_TouchPlayer(&db, hid, "p", i == 7 ? 5 : 1000 + i);
	}
	check(db.numPlayers == VG_ADMIN_MAX_PLAYERS, "history: table full");
	vg_AdminDB_TouchPlayer(&db, ID_A, "New", 99999);
	check(db.numPlayers == VG_ADMIN_MAX_PLAYERS && vg_AdminDB_FindPlayer(&db, ID_A) == 7, "history full: oldest record replaced");

	/* Offline id lookup across tables. */
	vg_AdminDB_Clear(&db);
	vg_AdminDB_TouchPlayer(&db, ID_A, "Alpha", 100);
	vg_AdminDB_SetLevel(&db, ID_A, "Alpha", 3, "c", 1);
	vg_AdminDB_AddWarn(&db, ID_C, "Gamma", "w", "c", 1);
	n = vg_AdminDB_FindIdPrefix(&db, "#1a2b3c4d", id);
	check(n == 1 && !strcmp(id, ID_A), "id prefix: one identity counted once across tables");
	n = vg_AdminDB_FindIdPrefix(&db, "1A2B3C4D", id);
	check(n == 1, "id prefix: case-insensitive, '#' optional");
	n = vg_AdminDB_FindIdPrefix(&db, "#1a2b", id);
	check(n == 0, "id prefix: shorter than the short id matches nothing offline");
	vg_AdminDB_TouchPlayer(&db, "1a2b3c4dffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "Twin", 100);
	n = vg_AdminDB_FindIdPrefix(&db, "#1a2b3c4d", id);
	check(n == 2, "id prefix: ambiguous prefix reports 2");
	n = vg_AdminDB_FindIdPrefix(&db, ID_B, id);
	check(n == 1 && !strcmp(id, ID_B), "id prefix: unknown full id is still one identity");
	n = vg_AdminDB_FindIdPrefix(&db, "#1a2b3c4z", id);
	check(n == 0, "id prefix: non-hex refused");

	/* Name search. */
	vg_AdminDB_Clear(&db);
	vg_AdminDB_TouchPlayer(&db, ID_A, "^1Sniper", 100);
	vg_AdminDB_TouchPlayer(&db, ID_A, "Other", 150);
	vg_AdminDB_TouchPlayer(&db, ID_B, "snipe-king", 300);
	vg_AdminDB_TouchPlayer(&db, ID_C, "Nobody", 200);
	n = vg_AdminDB_SearchName(&db, "SNIPE", m, 4);
	check(n == 2 && m[0] == 1 && m[1] == 0, "search: old aliases count, color/case ignored, newest first");
	n = vg_AdminDB_SearchName(&db, "snipe", m, 1);
	check(n == 2 && m[0] == 1, "search: count beyond max, best kept");
	check(vg_AdminDB_SearchName(&db, "^7", m, 4) == 0, "search: empty clean needle matches nothing");

	/* Known names. */
	checkStr(vg_AdminDB_KnownName(&db, ID_A), "Other", "known name: newest alias");
	vg_AdminDB_Clear(&db);
	vg_AdminDB_AddBan(&db, ID_C, "Banned Guy", "r", "x", 1, 0);
	checkStr(vg_AdminDB_KnownName(&db, ID_C), "Banned Guy", "known name: from a ban record");
	checkStr(vg_AdminDB_KnownName(&db, ID_B), "", "known name: unknown");
}

/* Phase 2: admin menu wire protocol. */
static void test_proto(void)
{
	int  slot, lvl;
	char sid[VG_ADMPROTO_SID_LEN + 1];
	char marks[VG_ADMPROTO_MARKS_MAX];
	char out[64];

	check(vg_AdmProto_ParseListEntry("3:5:1a2b3c4d:MW2", &slot, &lvl, sid, marks) == 0 && slot == 3 && lvl == 5
	      && !strcmp(sid, "1a2b3c4d") && !strcmp(marks, "MW2"), "proto: valid entry");
	check(vg_AdmProto_ParseListEntry("63:0:-:-", &slot, &lvl, sid, marks) == 0 && slot == 63 && !sid[0] && !marks[0],
	      "proto: '-' for no id / no marks");
	check(vg_AdmProto_ParseListEntry("64:0:-:-", &slot, &lvl, sid, marks) == -1, "proto: slot range");
	check(vg_AdmProto_ParseListEntry("3:5:1A2B3C4D:-", &slot, &lvl, sid, marks) == -1, "proto: upper-case hex refused");
	check(vg_AdmProto_ParseListEntry("3:5:1a2b3c4:-", &slot, &lvl, sid, marks) == -1, "proto: short id length");
	check(vg_AdmProto_ParseListEntry("3:5:-:M;quit", &slot, &lvl, sid, marks) == -1, "proto: injection in marks refused");
	check(vg_AdmProto_ParseListEntry("3:-1:-:-", &slot, &lvl, sid, marks) == -1, "proto: negative level refused");
	check(vg_AdmProto_ParseListEntry("3:1000000:-:-", &slot, &lvl, sid, marks) == -1, "proto: level range");
	check(vg_AdmProto_ParseListEntry("3:5:-", &slot, &lvl, sid, marks) == -1, "proto: missing field");
	check(vg_AdmProto_ParseListEntry("3:5:-:-:x", &slot, &lvl, sid, marks) == -1, "proto: extra field");
	check(vg_AdmProto_ParseListEntry(":5:-:-", &slot, &lvl, sid, marks) == -1, "proto: empty slot");
	vg_AdmProto_FormatListEntry(7, 2, "deadbeef", "B", out, sizeof(out));
	checkStr(out, "7:2:deadbeef:B", "proto: format");
	vg_AdmProto_FormatListEntry(7, 0, "", "", out, sizeof(out));
	checkStr(out, "7:0:-:-", "proto: format empty fields");
	vg_AdmProto_FormatListEntry(7, 0, "x\";quit", "", out, sizeof(out));
	checkStr(out, "7:0:-:-", "proto: bad short id never written");
	check(vg_AdmProto_ParseListEntry(out, &slot, &lvl, sid, marks) == 0, "proto: format output parses");
	check(vg_AdmProto_ValidCmdName("kick") && vg_AdmProto_ValidCmdName("spec999"), "proto: cmd names");
	check(!vg_AdmProto_ValidCmdName("") && !vg_AdmProto_ValidCmdName("Kick") && !vg_AdmProto_ValidCmdName("a;b")
	      && !vg_AdmProto_ValidCmdName("abcdefghijklmnopqrstuvwxyz"), "proto: bad cmd names refused");
}

/* v0.12.0: admin panel messages (vgadm_out / vgadm_chat / vgadm_bans /
 * vgadm_ban) - field validators, text cleaning and the hex transport
 * between cgame and the UI module. One block per message type. */
static void test_panel_proto(void)
{
	char txt[VG_ADMPROTO_TEXT_MAX];
	char hex[VG_ADMPROTO_HEX_MAX];
	char small[8];
	int  v;

	/* vgadm_out: the command field is a command name or "-"; the text
	 * travels hex-encoded to the UI and must arrive byte for byte. */
	check(vg_AdmProto_ValidCmdName("finger") && !vg_AdmProto_ValidCmdName("fin ger"), "panel out: command field");
	vg_AdmProto_CleanText("^3!finger:^7 Bob\"; quit\n\x1d", txt, sizeof(txt));
	checkStr(txt, "^3!finger:^7 Bob'; quit", "panel out: quote, line break and control bytes cleaned");
	vg_AdmProto_HexEncode(txt, hex, sizeof(hex));
	checkStr(hex, "5e332166696e6765723a5e3720426f62273b2071756974", "panel out: hex form");
	check(vg_AdmProto_HexDecode(hex, txt, sizeof(txt)) == 0 && !strcmp(txt, "^3!finger:^7 Bob'; quit"),
	      "panel out: hex round trip");
	vg_AdmProto_HexEncode("", hex, sizeof(hex));
	checkStr(hex, "-", "panel out: empty text encodes as '-'");
	check(vg_AdmProto_HexDecode("-", txt, sizeof(txt)) == 0 && !txt[0], "panel out: '-' decodes to empty");
	check(vg_AdmProto_HexDecode("4", txt, sizeof(txt)) == -1 && !txt[0], "panel out: odd length refused");
	check(vg_AdmProto_HexDecode("4G", txt, sizeof(txt)) == -1, "panel out: non-hex refused");
	check(vg_AdmProto_HexDecode("4A", txt, sizeof(txt)) == -1, "panel out: upper-case hex refused");
	check(vg_AdmProto_HexDecode("4100", txt, sizeof(txt)) == -1, "panel out: NUL byte refused");
	check(vg_AdmProto_HexDecode("", txt, sizeof(txt)) == -1, "panel out: empty argument refused");
	check(vg_AdmProto_HexDecode("4142434445464748", small, sizeof(small)) == -1, "panel out: too long for buffer refused");
	vg_AdmProto_HexEncode("ABCDEFGH", small, sizeof(small));
	checkStr(small, "414243", "panel out: encoder cuts at a byte boundary");
	vg_AdmProto_CleanText("abcdef^1x", small, sizeof(small));
	checkStr(small, "abcdef", "panel out: no lone '^' at a cut");
	vg_AdmProto_CleanText("a\tb", small, sizeof(small));
	checkStr(small, "a b", "panel out: tab becomes a blank");

	/* vgadm_chat: only the two known kinds. */
	check(vg_AdmProto_ValidChatKind("ac") && vg_AdmProto_ValidChatKind("report"), "panel chat: kinds");
	check(!vg_AdmProto_ValidChatKind("") && !vg_AdmProto_ValidChatKind("AC") && !vg_AdmProto_ValidChatKind("ac;x")
	      && !vg_AdmProto_ValidChatKind(NULL), "panel chat: unknown kinds refused");

	/* vgadm_bans <page> <pages> <total>: strict integers in range. */
	check(vg_AdmProto_ParseInt("3", 1, 9999, &v) == 0 && v == 3, "panel bans: page");
	check(vg_AdmProto_ParseInt("0", 1, 9999, &v) == -1, "panel bans: page below range");
	check(vg_AdmProto_ParseInt("+3", 1, 9999, &v) == -1 && vg_AdmProto_ParseInt(" 3", 1, 9999, &v) == -1
	      && vg_AdmProto_ParseInt("3a", 1, 9999, &v) == -1 && vg_AdmProto_ParseInt("", 1, 9999, &v) == -1
	      && vg_AdmProto_ParseInt("-", -1, 9, &v) == -1, "panel bans: junk numbers refused");
	check(vg_AdmProto_ParseInt("99999999999", 0, 2147483647, &v) == -1, "panel bans: overflow refused");
	check(vg_AdmProto_ParseInt("2147483647", 0, 2147483647, &v) == 0 && v == 2147483647, "panel bans: int max");

	/* vgadm_ban <num> <shortid> <secsleft> ...: */
	check(vg_AdmProto_ParseInt("-1", -1, VG_ADMPROTO_SECS_MAX, &v) == 0 && v == -1, "panel ban: -1 = permanent");
	check(vg_AdmProto_ParseInt("-2", -1, VG_ADMPROTO_SECS_MAX, &v) == -1, "panel ban: secsleft below -1 refused");
	check(vg_AdmProto_ValidSid("1a2b3c4d") && vg_AdmProto_ValidSid("-"), "panel ban: short id");
	check(!vg_AdmProto_ValidSid("1a2b3c4") && !vg_AdmProto_ValidSid("1a2b3c4d5") && !vg_AdmProto_ValidSid("1A2B3C4D")
	      && !vg_AdmProto_ValidSid("") && !vg_AdmProto_ValidSid(NULL), "panel ban: bad short ids refused");
}

int main(void)
{
	test_perms();
	test_protection();
	test_duration();
	test_text();
	test_tokenize();
	test_match();
	test_rate();
	test_db();
	test_parse_robust();
	test_panel_proto();
	test_phase2_levels();
	test_history();
	test_proto();

	printf("%d checks, %d failed\n", checks, fails);
	return fails ? 1 : 0;
}

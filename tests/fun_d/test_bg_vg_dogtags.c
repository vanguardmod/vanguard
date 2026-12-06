/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * test_bg_vg_dogtags.c — unit test of the dog tag STATS rules
 * (src/game/bg_vg_dogtags.c, v0.15.0): the "Soul Collector" award
 * pick, the vgdt scoreboard command (build + parse round trip and
 * every malformed case), the weapon-stats tail and the games.log line.
 *
 * Why it matters: the award names a player in front of everybody, the
 * scoreboard column must never show another player's count, and the
 * log line is a contract the website parser relies on - a changed
 * field order would silently break the fun leaderboard.
 *
 * Build and run (tests/fun_d/run_tests.sh, CI job build-linux):
 *   cc -std=c90 -Wall -Wextra -pedantic -Werror -Isrc/game \
 *      tests/fun_d/test_bg_vg_dogtags.c src/game/bg_vg_dogtags.c
 * Exit code 0 = all passed.
 */

#include <stdio.h>
#include <string.h>

#include "bg_vg_dogtags.h"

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

/* ---- argv emulation for the parsers (cgame passes CG_Argv) ------- */

/* Split a command line into words, like the engine's Cmd_TokenizeString
 * does for plain words; a missing argument yields "" (as CG_Argv). */
static char s_line[2048];
static char *s_words[512];
static int  s_nwords;

static void tokenize(const char *line)
{
	char *p;

	strncpy(s_line, line, sizeof(s_line) - 1);
	s_line[sizeof(s_line) - 1] = '\0';
	s_nwords = 0;
	p        = s_line;
	while (*p && s_nwords < 512)
	{
		while (*p == ' ')
		{
			*p++ = '\0';
		}
		if (!*p)
		{
			break;
		}
		s_words[s_nwords++] = p;
		while (*p && *p != ' ')
		{
			p++;
		}
	}
}

static const char *argv_fn(int i)
{
	return (i >= 0 && i < s_nwords) ? s_words[i] : "";
}

/* ---- tests -------------------------------------------------------- */

static void test_clamp(void)
{
	check(vg_DTS_Clamp(-5) == 0, "negative count clamps to 0");
	check(vg_DTS_Clamp(0) == 0, "0 stays 0");
	check(vg_DTS_Clamp(42) == 42, "normal count unchanged");
	check(vg_DTS_Clamp(VG_DTS_MAX_COUNT + 1) == VG_DTS_MAX_COUNT, "count above max clamps");
}

static void test_winner(void)
{
	int col[6] = { 3, 5, 5, 0, 9, 2 };
	int den[6] = { 0, 1, 4, 7, 0, 0 };
	int el[6]  = { 1, 1, 1, 1, 0, 1 };
	int none[3] = { 0, 0, 0 };
	int all1[3] = { 1, 1, 1 };
	int same[3] = { 4, 4, 4 };

	/* Index 4 has the most tags but is not eligible (spectator /
	 * disconnected); 1 and 2 tie on 5, 2 has more denied. */
	check(vg_DTS_Winner(col, den, el, 6) == 2, "tie on collected goes to more denied");
	el[2] = 0;
	check(vg_DTS_Winner(col, den, el, 6) == 1, "ineligible leader is skipped");
	el[4] = 1;
	check(vg_DTS_Winner(col, den, el, 6) == 4, "eligible top count wins");
	check(vg_DTS_Winner(none, none, all1, 3) == -1, "nobody collected -> no award");
	check(vg_DTS_Winner(same, none, all1, 3) == 0, "full tie -> lowest client number");
	check(vg_DTS_Winner(col, den, el, 0) == -1, "empty table -> no award");
	/* denied alone never wins: index 3 has 7 denied, 0 collected */
	{
		int c[2] = { 0, 1 }, d[2] = { 7, 0 }, e[2] = { 1, 1 };

		check(vg_DTS_Winner(c, d, e, 2) == 1, "denied tags alone do not win the award");
	}
}

static void test_score_cmd(void)
{
	int  el[64], col[64], den[64], pc[64], pd[64];
	char buf[1022];
	int  i, k;

	memset(el, 0, sizeof(el));
	memset(col, 0, sizeof(col));
	memset(den, 0, sizeof(den));
	el[0]  = 1; col[0] = 2; den[0] = 1;
	el[5]  = 1; col[5] = 0; den[5] = 0;
	el[63] = 1; col[63] = 12345; den[63] = -3;

	k = vg_DTS_BuildScoreCmd(buf, sizeof(buf), el, col, den, 64);
	check(k == 3, "three eligible entries written");
	check(strcmp(buf, "vgdt 3 0 2 1 5 0 0 63 9999 0") == 0, "exact wire text (clamped)");

	tokenize(buf);
	k = vg_DTS_ParseScoreCmd(argv_fn, pc, pd, 64);
	check(k == 3, "parser reads three entries");
	check(pc[0] == 2 && pd[0] == 1, "round trip client 0");
	check(pc[5] == 0 && pd[5] == 0, "round trip client 5 (zero row)");
	check(pc[63] == 9999 && pd[63] == 0, "round trip client 63");
	check(pc[1] == 0 && pc[62] == 0, "unlisted clients are 0");

	/* full server: 64 clients with max values must fit the engine's
	 * 1022-byte command limit */
	for (i = 0; i < 64; i++)
	{
		el[i] = 1; col[i] = 9999; den[i] = 9999;
	}
	k = vg_DTS_BuildScoreCmd(buf, sizeof(buf), el, col, den, 64);
	check(k == 64 && strlen(buf) < 1022, "64 clients at max fit in one command");

	/* too small buffer: nothing half-built */
	k = vg_DTS_BuildScoreCmd(buf, 20, el, col, den, 64);
	check(k == -1 && buf[0] == '\0', "too small buffer -> empty, -1");

	/* nobody eligible: still a valid command meaning "all 0" */
	memset(el, 0, sizeof(el));
	k = vg_DTS_BuildScoreCmd(buf, sizeof(buf), el, col, den, 64);
	check(k == 0 && strcmp(buf, "vgdt 0") == 0, "no eligible -> vgdt 0");
}

static void test_score_parse_malformed(void)
{
	int pc[64], pd[64];
	static const char *bad[] =
	{
		"vgdt",                 /* no count */
		"vgdt x",               /* count not a number */
		"vgdt -1",              /* negative count */
		"vgdt 65",              /* more entries than clients */
		"vgdt 2 1 3 4",         /* count says 2, one entry */
		"vgdt 1 64 1 1",        /* client number out of range */
		"vgdt 1 -2 1 1",        /* negative client number */
		"vgdt 2 3 1 1 3 2 2",   /* duplicate client number */
		"vgdt 1 3 1",           /* missing denied */
		"vgdt 1 3 1x 2",        /* trailing garbage in a number */
		"vgdt 1 3 99999999 1",  /* absurd value */
	};
	int i;

	for (i = 0; i < (int)(sizeof(bad) / sizeof(bad[0])); i++)
	{
		pc[3] = 77;
		tokenize(bad[i]);
		check(vg_DTS_ParseScoreCmd(argv_fn, pc, pd, 64) == -1, bad[i]);
		check(pc[3] == 0 && pc[1] == 0, "malformed input leaves all zero");
	}
	tokenize("vgdt 0");
	pc[3] = 77;
	check(vg_DTS_ParseScoreCmd(argv_fn, pc, pd, 64) == 0 && pc[3] == 0, "vgdt 0 clears the table");
	check(vg_DTS_ParseScoreCmd(argv_fn, pc, pd, VG_DTS_MAX_SLOTS + 1) == -1, "oversized table refused");
}

static void test_ws_tail(void)
{
	char buf[64];
	int  c, d;

	vg_DTS_BuildWsTail(buf, sizeof(buf), 7, 2);
	check(strcmp(buf, " vgdt 7 2") == 0, "weapon-stats tail text");
	vg_DTS_BuildWsTail(buf, 5, 7, 2);
	check(buf[0] == '\0', "too small tail buffer -> empty");

	/* A stock "ws" ends after its last field; the tail follows it. */
	tokenize("ws 3 1 0 0 vgdt 7 2");
	check(vg_DTS_ParseWsTail(argv_fn, 5, &c, &d) == 1 && c == 7 && d == 2, "tail found at its index");
	check(vg_DTS_ParseWsTail(argv_fn, 4, &c, &d) == 0 && c == 0 && d == 0, "no marker -> 0");
	tokenize("ws 3 1 0 0");
	check(vg_DTS_ParseWsTail(argv_fn, 5, &c, &d) == 0, "stock command without tail -> 0");
	tokenize("ws 3 1 0 0 vgdt 7");
	check(vg_DTS_ParseWsTail(argv_fn, 5, &c, &d) == 0, "half tail refused");
}

static void test_log_line(void)
{
	char buf[256];

	vg_DTS_FormatStatsLine(buf, sizeof(buf), 3, "axis", 5, 1,
	                       "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", "fun", "^1Some ^7Name");
	check(strcmp(buf, "stats client=3 team=axis collected=5 denied=1 "
	                  "guid=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef mode=fun name=^1Some ^7Name") == 0,
	      "documented log line, exact field order");

	vg_DTS_FormatStatsLine(buf, sizeof(buf), 12, "allies", 0, 20000, "bot", "fun", "[BOT]Axel");
	check(strcmp(buf, "stats client=12 team=allies collected=0 denied=9999 guid=bot mode=fun name=[BOT]Axel") == 0,
	      "bot line, clamped count");

	vg_DTS_FormatStatsLine(buf, sizeof(buf), 0, "axis", 1, 0, "", "fun", "");
	check(strcmp(buf, "stats client=0 team=axis collected=1 denied=0 guid=- mode=fun name=") == 0,
	      "empty guid -> '-', empty name allowed");

	vg_DTS_FormatStatsLine(buf, 30, 0, "axis", 1, 0, "bot", "fun", "x");
	check(strlen(buf) == 29, "long line cut at the buffer, still terminated");
}

int main(void)
{
	test_clamp();
	test_winner();
	test_score_cmd();
	test_score_parse_malformed();
	test_ws_tail();
	test_log_line();

	printf("bg_vg_dogtags: %d passed, %d failed\n", s_passed, s_failed);
	return s_failed ? 1 : 0;
}

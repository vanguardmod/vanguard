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
 * test_vg_banner.c — pins the server banners core (g_vg_banner_core.c)
 * and the bilingual segment of bg_vg_i18n.c. Run by run_tests.sh.
 */

#include <stdio.h>
#include <string.h>

#include "g_vg_banner_core.h"
#include "bg_vg_i18n.h"

static int fails  = 0;
static int checks = 0;

static void check(int cond, const char *what)
{
	checks++;
	printf("%s %s\n", cond ? "ok  " : "FAIL", what);
	if (!cond)
	{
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

static vg_banner_list_t list;
static vg_banner_list_t list2;

static void test_names(void)
{
	int i;

	for (i = 0; i < VG_BPOS_COUNT; i++)
	{
		check(vg_Banner_PosByName(vg_Banner_PosName(i)) == i, "position name round trip");
	}
	check(vg_Banner_PosByName("CP") == VG_BPOS_CENTER && vg_Banner_PosByName("bp") == VG_BPOS_TOP
	      && vg_Banner_PosByName("cpm") == VG_BPOS_POPUP && vg_Banner_PosByName("print") == VG_BPOS_CONSOLE,
	      "ETL command names as aliases");
	check(vg_Banner_PosByName("sky") == -1 && vg_Banner_PosByName(NULL) == -1, "unknown position");
	checkStr(vg_Banner_PosCommand(VG_BPOS_CHAT), "chat", "chat command");
	checkStr(vg_Banner_PosCommand(VG_BPOS_CENTER), "cp", "center command");
	checkStr(vg_Banner_PosCommand(VG_BPOS_TOP), "bp", "top command");
	checkStr(vg_Banner_PosCommand(VG_BPOS_POPUP), "cpm", "popup command");
	checkStr(vg_Banner_PosCommand(VG_BPOS_CONSOLE), "vgcon", "console command");
	check(vg_Banner_PosCommand(9) == NULL, "bad position has no command");
	check(vg_Banner_PhaseByName("playing") == VG_BPHASE_MATCH && vg_Banner_PhaseByName("Intermission") == VG_BPHASE_INTERMISSION,
	      "phase words");
	check(vg_Banner_TeamByName("r") == VG_BTEAM_AXIS && vg_Banner_TeamByName("blue") == VG_BTEAM_ALLIES
	      && vg_Banner_TeamByName("spec") == VG_BTEAM_SPECTATORS, "team words");
	check(vg_Banner_ModeByName("fun") == VG_BMODE_FUN && vg_Banner_ModeByName("x") == -1, "mode words");
}

static void test_text(void)
{
	char out[VG_BANNER_TEXT_MAX];
	char lng[400];
	int  i;

	vg_Banner_CleanText("  ^1Hi \"you\"\\ \x1dx\x1f\ty  ", out, sizeof(out));
	checkStr(out, "^1Hi 'you'/  x  y", "clean: quote, backslash, control and framing bytes, trim");
	for (i = 0; i < 399; i++)
	{
		lng[i] = 'a';
	}
	lng[399] = '\0';
	check(vg_Banner_CleanText(lng, out, sizeof(out)) == VG_BANNER_TEXT_MAX - 1, "clean: cut to the buffer");
	/* never ends in a lone '^' */
	{
		char small[6];

		vg_Banner_CleanText("abcd^1", small, sizeof(small));
		checkStr(small, "abcd", "clean: cut before a colour pair");
	}
}

static const char *lookup(void *ctx, const char *name)
{
	(void)ctx;
	if (!strcmp(name, "d2"))
	{
		return "map battery ; set nextmap \"vstr d3\"";
	}
	if (!strcmp(name, "loop"))
	{
		return "vstr loop";
	}
	if (!strcmp(name, "camp"))
	{
		return "campaign cmpgn_centraleurope";
	}
	return "";
}

static void test_expand(void)
{
	vg_banner_vars_t v;
	char             out[VG_BANNER_TEXT_MAX];
	char             nm[64];

	memset(&v, 0, sizeof(v));
	v.hostname   = "^1Vanguard \"Test\"";
	v.map        = "oasis";
	v.nextmap    = "battery";
	v.version    = "v0.16.0";
	v.time       = "14:05";
	v.players    = 7;
	v.maxplayers = 20;
	vg_Banner_Expand("Welcome to {hostname}^7 on {MAP} ({players}/{maxplayers}), next {nextmap}, {version} {time}", &v, out, sizeof(out));
	checkStr(out, "Welcome to ^1Vanguard 'Test'^7 on oasis (7/20), next battery, v0.16.0 14:05", "expand all placeholders, value cleaned");
	vg_Banner_Expand("{{hostname} {nope} {unclosed", &v, out, sizeof(out));
	checkStr(out, "{hostname} {nope} {unclosed", "expand: {{ escape, unknown and unclosed kept");
	v.nextmap = "";
	vg_Banner_Expand("next {nextmap}", &v, out, sizeof(out));
	checkStr(out, "next -", "expand: unknown nextmap shows -");

	vg_Banner_NextMap("vstr d2", lookup, NULL, nm, sizeof(nm));
	checkStr(nm, "battery", "nextmap: follows vstr to the map command");
	vg_Banner_NextMap("map goldrush; set nextmap vstr d2", lookup, NULL, nm, sizeof(nm));
	checkStr(nm, "goldrush", "nextmap: direct map command");
	vg_Banner_NextMap("vstr loop", lookup, NULL, nm, sizeof(nm));
	checkStr(nm, "", "nextmap: self loop ends empty");
	vg_Banner_NextMap("vstr camp", lookup, NULL, nm, sizeof(nm));
	checkStr(nm, "", "nextmap: campaign gives empty");
	vg_Banner_NextMap("", lookup, NULL, nm, sizeof(nm));
	checkStr(nm, "", "nextmap: empty");
}

static vg_banner_t mk(int pos, const char *text)
{
	vg_banner_t b;

	vg_Banner_Default(&b);
	b.pos = pos;
	strcpy(b.text, text);
	return b;
}

static void test_conditions(void)
{
	vg_banner_t       b = mk(VG_BPOS_CHAT, "x");
	vg_banner_state_t s;

	s.players = 5;
	s.phase   = VG_BPHASE_MATCH;
	s.fun     = 0;
	check(vg_Banner_Matches(&b, &s), "default matches");
	b.enabled = 0;
	check(!vg_Banner_Matches(&b, &s), "disabled never matches");
	b.enabled    = 1;
	b.minPlayers = 6;
	check(!vg_Banner_Matches(&b, &s), "below min players");
	b.minPlayers = 5;
	b.maxPlayers = 5;
	check(vg_Banner_Matches(&b, &s), "min/max inclusive");
	b.maxPlayers = 4;
	check(!vg_Banner_Matches(&b, &s), "above max players");
	b.maxPlayers = 0;
	b.phase      = VG_BPHASE_WARMUP;
	check(!vg_Banner_Matches(&b, &s), "phase mismatch");
	s.phase = VG_BPHASE_WARMUP;
	check(vg_Banner_Matches(&b, &s), "phase match");
	b.mode = VG_BMODE_FUN;
	check(!vg_Banner_Matches(&b, &s), "fun banner on a cup server");
	s.fun = 1;
	check(vg_Banner_Matches(&b, &s), "fun banner in fun mode");
	b.mode = VG_BMODE_CUP;
	check(!vg_Banner_Matches(&b, &s), "cup banner in fun mode");
	b.team = VG_BTEAM_AXIS;
	check(vg_Banner_TeamMatches(&b, VG_BTEAM_AXIS) && !vg_Banner_TeamMatches(&b, VG_BTEAM_ALLIES)
	      && !vg_Banner_TeamMatches(&b, VG_BTEAM_SPECTATORS), "team condition per player");
	b.team = VG_BTEAM_ANY;
	check(vg_Banner_TeamMatches(&b, VG_BTEAM_SPECTATORS), "any team reaches spectators");
	b.text[0] = '\0';
	b.mode    = VG_BMODE_ANY;
	check(!vg_Banner_Matches(&b, &s), "empty text never matches");
}

static void test_rotation(void)
{
	vg_banner_state_t s;
	vg_banner_t       b;
	unsigned int      seed = 12345u;
	int               i, last, seen[4];

	memset(&list, 0, sizeof(list));
	s.players = 2;
	s.phase   = VG_BPHASE_MATCH;
	s.fun     = 0;
	check(vg_Banner_Next(&list, &s, -1, 0, &seed) == -1, "empty list: none");
	b = mk(VG_BPOS_CHAT, "a");
	vg_Banner_Add(&list, &b);
	b = mk(VG_BPOS_TOP, "b");
	b.enabled = 0;
	vg_Banner_Add(&list, &b);
	b = mk(VG_BPOS_CENTER, "c");
	vg_Banner_Add(&list, &b);
	b = mk(VG_BPOS_POPUP, "d");
	b.phase = VG_BPHASE_WARMUP;
	vg_Banner_Add(&list, &b);
	/* sequential: a, c, a, c (b disabled, d wrong phase) */
	last = vg_Banner_Next(&list, &s, -1, 0, &seed);
	check(last == 0, "seq: first");
	last = vg_Banner_Next(&list, &s, last, 0, &seed);
	check(last == 2, "seq: skips disabled");
	last = vg_Banner_Next(&list, &s, last, 0, &seed);
	check(last == 0, "seq: skips wrong phase and wraps");
	s.phase = VG_BPHASE_WARMUP;
	check(vg_Banner_Next(&list, &s, 2, 0, &seed) == 3, "seq: phase banner in its phase");
	/* random: never the same twice in a row, every candidate shows up */
	memset(seen, 0, sizeof(seen));
	last = -1;
	for (i = 0; i < 200; i++)
	{
		int n = vg_Banner_Next(&list, &s, last, 1, &seed);

		if (n == last || n < 0 || n == 1)
		{
			break;
		}
		seen[n]++;
		last = n;
	}
	check(i == 200, "random: no repeat, never the disabled one");
	check(seen[0] && seen[2] && seen[3], "random: all candidates appear");
	/* a single candidate repeats (there is no alternative) */
	s.phase              = VG_BPHASE_INTERMISSION;
	list.b[2].enabled    = 0;
	check(vg_Banner_Next(&list, &s, 0, 1, &seed) == 0, "random: single candidate repeats");
	list.b[2].enabled    = 1;
	s.players = 99;
	list.b[0].maxPlayers = 10;
	list.b[2].maxPlayers = 10;
	check(vg_Banner_Next(&list, &s, -1, 0, &seed) == -1, "nothing matches");
}

static void test_edit(void)
{
	vg_banner_t b;
	int         i;

	memset(&list, 0, sizeof(list));
	for (i = 0; i < VG_BANNER_MAX; i++)
	{
		char t[8];

		t[0] = (char)('A' + i % 26);
		t[1] = '\0';
		b    = mk(VG_BPOS_CHAT, t);
		check(vg_Banner_Add(&list, &b) == i, "add fills in order");
	}
	b = mk(VG_BPOS_CHAT, "overflow");
	check(vg_Banner_Add(&list, &b) == -1, "add to a full list refused");
	check(vg_Banner_Delete(&list, 0) == 0 && list.num == VG_BANNER_MAX - 1 && list.b[0].text[0] == 'B', "delete first keeps order");
	check(vg_Banner_Delete(&list, 99) == -1, "delete out of range");
	b = mk(VG_BPOS_CHAT, "   ");
	check(vg_Banner_Add(&list, &b) == -1, "add with blank text refused");
	check(vg_Banner_Replace(&list, 0, &b) == -1 && list.b[0].text[0] == 'B', "replace with blank text refused, unchanged");
	b            = mk(42, "Z");
	b.phase      = -3;
	b.minPlayers = 99;
	b.maxPlayers = 5;
	check(vg_Banner_Replace(&list, 0, &b) == 0 && list.b[0].pos == VG_BPOS_CHAT && list.b[0].phase == VG_BPHASE_ANY
	      && list.b[0].minPlayers == VG_BANNER_PLAYERS_MAX && list.b[0].maxPlayers == 0, "replace validates enums and limits");

	memset(&list, 0, sizeof(list));
	b = mk(0, "1");
	vg_Banner_Add(&list, &b);
	b = mk(0, "2");
	vg_Banner_Add(&list, &b);
	b = mk(0, "3");
	vg_Banner_Add(&list, &b);
	check(vg_Banner_Move(&list, 0, 2) == 0 && !strcmp(list.b[0].text, "2") && !strcmp(list.b[2].text, "1"), "move down to the end");
	check(vg_Banner_Move(&list, 2, 0) == 0 && !strcmp(list.b[0].text, "1") && !strcmp(list.b[1].text, "2"), "move up to the top");
	check(vg_Banner_Move(&list, 0, 3) == -1 && vg_Banner_Move(&list, -1, 0) == -1, "move out of range");
}

static char wbuf[32768];

static void wappend(void *ctx, const char *line)
{
	(void)ctx;
	if (strlen(wbuf) + strlen(line) < sizeof(wbuf))
	{
		strcat(wbuf, line);
	}
}

static void test_file(void)
{
	vg_banner_parser_t p;
	vg_banner_t        b;
	int                e;

	memset(&list, 0, sizeof(list));
	b = mk(VG_BPOS_TOP, "^7Welcome to {hostname}^7!");
	strcpy(b.textDe, "^7Willkommen auf {hostname}^7!");
	b.phase      = VG_BPHASE_WARMUP;
	b.mode       = VG_BMODE_FUN;
	b.team       = VG_BTEAM_ALLIES;
	b.minPlayers = 2;
	b.maxPlayers = 12;
	vg_Banner_Add(&list, &b);
	b         = mk(VG_BPOS_CONSOLE, "Website: vanguardmod.com # not a comment");
	b.enabled = 0;
	vg_Banner_Add(&list, &b);

	wbuf[0] = '\0';
	vg_Banner_Write(&list, wappend, NULL);
	check(!strncmp(wbuf, "# vg_banners 1\n", 15), "file starts with the version line");
	e = vg_Banner_ParseText(&list2, wbuf, &p);
	check(e == 0 && list2.num == 2, "round trip: no errors, two banners");
	for (e = 0; e < 2; e++)
	{
		const vg_banner_t *x = &list.b[e];
		const vg_banner_t *y = &list2.b[e];

		check(x->enabled == y->enabled && x->pos == y->pos && x->phase == y->phase && x->mode == y->mode && x->team == y->team
		      && x->minPlayers == y->minPlayers && x->maxPlayers == y->maxPlayers && !strcmp(x->text, y->text)
		      && !strcmp(x->textDe, y->textDe), "round trip: identical banner");
	}

	e = vg_Banner_ParseText(&list2,
	                        "# hand written\n"
	                        "[settings]\nfoo = bar\n"
	                        "[banner]\ntext = only text\n"
	                        "[banner]\nposition = sky\ntext = x\nminplayers = many\nnewkey = 1\n"
	                        "[banner]\nenabled = 1\n"
	                        "broken line\n"
	                        "[banner\n",
	                        &p);
	check(list2.num == 2, "robust: valid banners load, the textless one is dropped");
	check(list2.b[0].pos == VG_BPOS_CHAT && list2.b[0].enabled == 1 && !strcmp(list2.b[0].text, "only text"), "robust: defaults");
	check(list2.b[1].pos == VG_BPOS_CHAT, "robust: unknown position falls back to chat");
	check(e == 5 && !strncmp(p.firstError, "line 7:", 7), "robust: errors counted with the first line");
}

static void test_lang(void)
{
	char enc[512];
	char out[512];

	/* no German text: plain English, no segment */
	vg_TrEncodeLang(enc, sizeof(enc), "^7Hello", "");
	checkStr(enc, "^7Hello", "lang: without German no segment");
	check(!vg_TrHasSegment(enc), "lang: plain text has no segment");

	vg_TrEncodeLang(enc, sizeof(enc), "^7Hello {1}", "^7Hallo");
	check(vg_TrHasSegment(enc), "lang: bilingual is a segment");
	vg_TrSetLanguage("en");
	vg_TrDecode(enc, out, sizeof(out), NULL);
	checkStr(out, "^7Hello {1}", "lang: English client (a {1} in admin text stays literal)");
	vg_TrSetLanguage("DE_de");
	vg_TrDecode(enc, out, sizeof(out), NULL);
	checkStr(out, "^7Hallo", "lang: German client");
	vg_TrSetLanguage("fr");
	vg_TrDecode(enc, out, sizeof(out), NULL);
	checkStr(out, "^7Hello {1}", "lang: other languages get English");
	vg_TrSetLanguage("en");
	checkStr(vg_TrEnglish(enc), "^7Hello {1}", "lang: server console English");
	/* inside surrounding text, e.g. a prefix */
	{
		char wrap[600];

		strcpy(wrap, "pre ");
		strcat(wrap, enc);
		strcat(wrap, " post");
		vg_TrSetLanguage("de");
		vg_TrDecode(wrap, out, sizeof(out), NULL);
		checkStr(out, "pre ^7Hallo post", "lang: segment inside text");
		vg_TrSetLanguage("en");
	}
}

int main(void)
{
	test_names();
	test_text();
	test_expand();
	test_conditions();
	test_rotation();
	test_edit();
	test_file();
	test_lang();
	printf("%d checks, %d failed\n", checks, fails);
	return fails ? 1 : 0;
}

/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * test_vg_i18n.c — unit test of the translatable server texts
 * (src/game/bg_vg_i18n.c): msgid rule (shared case table with the
 * Python extractor), encode -> decode round trips in English and with
 * a fake German catalogue, placeholder reordering, nesting, cut and
 * malformed input (never out of bounds), plain text pass-through.
 * Built C90 + gnu extensions (snprintf), like qagame/cgame.
 */

#include <stdio.h>
#include <string.h>

#include "bg_vg_i18n.h"

static int fails = 0;
static int oks   = 0;

static void check(int cond, const char *what)
{
	if (cond)
	{
		oks++;
		printf("ok   %s\n", what);
	}
	else
	{
		fails++;
		printf("FAIL %s\n", what);
	}
}

static void check_str(const char *got, const char *want, const char *what)
{
	int ok = strcmp(got, want) == 0;

	check(ok, what);
	if (!ok)
	{
		printf("     got:  [%s]\n     want: [%s]\n", got, want);
	}
}

/* A two-entry "German catalogue" standing in for CG_TranslateString.
 * Returns the msgid itself when there is no entry, like the engine. */
static const char *fake_de(const char *msgid)
{
	if (!strcmp(msgid, "Please wait {1} second{2} before using /vg_link again."))
	{
		return "Bitte warte {1} Sekunde{2}, bevor du /vg_link erneut benutzt.";
	}
	if (!strcmp(msgid, "^3!{1}:^7 {2}^7 is protected (level {3})"))
	{
		/* reordered placeholders */
		return "^3!{1}:^7 Level {3} schuetzt {2}^7";
	}
	if (!strcmp(msgid, "Fun mode: ^3{1}^7 (details: /vg_funinfo)"))
	{
		return "Spassmodus: ^3{1}^7 (Details: /vg_funinfo)";
	}
	if (!strcmp(msgid, "until unmuted"))
	{
		return "bis zur Aufhebung";
	}
	if (!strcmp(msgid, "You have been muted ({1})"))
	{
		return "Du wurdest stummgeschaltet ({1})";
	}
	if (!strcmp(msgid, "broken {7}"))
	{
		return "kaputt {7} {pct}";
	}
	return msgid;
}

/* Reads msgid_cases.tsv (path from argv) and checks vg_TrIsSentence
 * and vg_TrMsgid against it. */
static void test_case_table(const char *path)
{
	FILE *f = fopen(path, "r");
	char line[1024];
	int  n = 0;

	check(f != NULL, "case table opens");
	if (!f)
	{
		return;
	}
	while (fgets(line, sizeof(line), f))
	{
		char *fmt;
		char *sent;
		char *want;
		char *nl;
		char got[512];
		char what[1100];
		int  r;

		nl = strchr(line, '\n');
		if (nl)
		{
			*nl = '\0';
		}
		if (!line[0] || line[0] == '#')
		{
			continue;
		}
		fmt  = line;
		sent = strchr(fmt, '\t');
		if (!sent)
		{
			continue;
		}
		*sent++ = '\0';
		want    = strchr(sent, '\t');
		if (!want)
		{
			continue;
		}
		*want++ = '\0';
		n++;

		sprintf(what, "sentence rule: %s", fmt);
		check(vg_TrIsSentence(fmt) == (sent[0] == '1'), what);
		r = vg_TrMsgid(fmt, got, sizeof(got));
		sprintf(what, "msgid rule: %s", fmt);
		if (!strcmp(want, "-"))
		{
			check(r < 0, what);
		}
		else
		{
			check_str(got, want, what);
		}
	}
	fclose(f);
	check(n >= 10, "case table has cases");
}

static void test_roundtrip(void)
{
	char enc[VG_TR_TEXT_MAX];
	char dec[VG_TR_TEXT_MAX];
	char nested[VG_TR_TEXT_MAX];

	/* English: decode without catalogue == printf. */
	vg_TrEncode(enc, sizeof(enc), "Please wait %d second%s before using /vg_link again.", 3, "s");
	check(enc[0] == VG_TR_GS && enc[strlen(enc) - 1] == VG_TR_RS, "segment framed");
	check(strchr(enc, '%') == NULL, "no percent sign on the wire");
	vg_TrDecode(enc, dec, sizeof(dec), NULL);
	check_str(dec, "Please wait 3 seconds before using /vg_link again.", "english round trip");

	/* German. */
	vg_TrDecode(enc, dec, sizeof(dec), fake_de);
	check_str(dec, "Bitte warte 3 Sekundes, bevor du /vg_link erneut benutzt.", "german round trip");

	/* Padding/precision done on the server, exactly as printf. */
	vg_TrEncode(enc, sizeof(enc), "row [%-5s] [%3d] [%.2f] [%*d] [%lu]", "ab", 7, 1.5, 4, 9, 123UL);
	vg_TrDecode(enc, dec, sizeof(dec), NULL);
	check_str(dec, "row [ab   ] [  7] [1.50] [   9] [123]", "conversions keep printf formatting");

	/* Reordered placeholders in a translation. */
	vg_TrEncode(enc, sizeof(enc), "^3!%s:^7 %s^7 is protected (level %d)", "kick", "Bob", 5);
	vg_TrDecode(enc, dec, sizeof(dec), fake_de);
	check_str(dec, "^3!kick:^7 Level 5 schuetzt Bob^7", "reordered placeholders");

	/* Nested segment as argument (vg_TrStr inside vg_Tr). */
	vg_TrEncodeStr(nested, sizeof(nested), "until unmuted");
	vg_TrEncode(enc, sizeof(enc), "You have been muted (%s)", nested);
	vg_TrDecode(enc, dec, sizeof(dec), fake_de);
	check_str(dec, "Du wurdest stummgeschaltet (bis zur Aufhebung)", "nested segment translated");
	vg_TrDecode(enc, dec, sizeof(dec), NULL);
	check_str(dec, "You have been muted (until unmuted)", "nested segment english");

	/* Text around segments stays; several segments in one print. */
	{
		char a[256];
		char b[256];
		char all[600];

		vg_TrEncode(a, sizeof(a), "Fun mode: ^3%s^7 (details: /vg_funinfo)", "knives");
		vg_TrEncodeStr(b, sizeof(b), "until unmuted");
		sprintf(all, "[x] %s\n%s!", a, b);
		vg_TrDecode(all, dec, sizeof(dec), fake_de);
		check_str(dec, "[x] Spassmodus: ^3knives^7 (Details: /vg_funinfo)\nbis zur Aufhebung!", "mixed text and segments");
	}

	/* Non-sentences are plain text, no framing. */
	vg_TrEncode(enc, sizeof(enc), "  %4d %s^7", 12, "Bob");
	check_str(enc, "    12 Bob^7", "table row stays plain text");
	check(!vg_TrHasSegment(enc), "plain text has no segment");

	/* "%%" travels as {pct}. */
	vg_TrEncode(enc, sizeof(enc), "progress %d%%", 50);
	check(strchr(enc, '%') == NULL, "percent escaped on the wire");
	vg_TrDecode(enc, dec, sizeof(dec), NULL);
	check_str(dec, "progress 50%", "percent restored");
}

static void test_robustness(void)
{
	char enc[64];
	char dec[VG_TR_TEXT_MAX];
	char small[8];
	char big[VG_TR_TEXT_MAX];
	int  i;

	/* Output cut by a small buffer: still terminated, still framed. */
	vg_TrEncode(enc, sizeof(enc), "A very long sentence that does not fit at all %s", "into sixty-four bytes of buffer");
	check(strlen(enc) < sizeof(enc), "encode respects size");
	check(enc[strlen(enc) - 1] == VG_TR_RS, "cut segment keeps its RS");
	vg_TrDecode(enc, dec, sizeof(dec), NULL);
	check(strlen(dec) > 0, "cut segment still decodes");

	/* Decoder into a tiny buffer. */
	vg_TrDecode(enc, small, sizeof(small), NULL);
	check(strlen(small) == sizeof(small) - 1, "decode respects size");

	/* Malformed: unterminated segment, stray separators, too many
	 * args, missing args in a translation, too deep nesting. */
	vg_TrDecode("\x1dHello {1}\x1fWorld", dec, sizeof(dec), NULL);
	check_str(dec, "Hello World", "unterminated segment");
	vg_TrDecode("a\x1f\x1e" "b", dec, sizeof(dec), NULL);
	check_str(dec, "ab", "stray separators dropped");
	vg_TrDecode("\x1d" "broken {7}\x1fx\x1e", dec, sizeof(dec), fake_de);
	check_str(dec, "kaputt {7} %", "missing argument shows placeholder");
	vg_TrDecode("\x1d{1}{2}{3}{4}{5}{6}{7}{8}{9}\x1f" "1\x1f" "2\x1f" "3\x1f" "4\x1f" "5\x1f" "6\x1f" "7\x1f" "8\x1f" "9\x1f" "10\x1e",
	            dec, sizeof(dec), NULL);
	check_str(dec, "123456789", "nine arguments, tenth ignored");
	vg_TrDecode("\x1d{1}\x1f\x1d{1}\x1f\x1d{1}\x1f\x1d{1}\x1f\x1d{1}\x1f\x1dx\x1e\x1e\x1e\x1e\x1e\x1e", dec, sizeof(dec), NULL);
	/* the fifth level is copied without translation or framing */
	check_str(dec, "{1}x", "deep nesting bounded");

	/* Garbage input of every byte value never crashes. */
	for (i = 0; i < (int)sizeof(big) - 1; i++)
	{
		big[i] = (char)(1 + (i * 37) % 255);
	}
	big[sizeof(big) - 1] = '\0';
	vg_TrDecode(big, dec, sizeof(dec), fake_de);
	check(strlen(dec) < sizeof(dec), "garbage input bounded");

	/* NULL safety. */
	check(vg_TrDecode(NULL, dec, sizeof(dec), NULL) == 0, "decode NULL");
	check(vg_TrEncodeStr(enc, sizeof(enc), "") == 0, "empty msgid gives empty text");
	check(!vg_TrIsSentence(NULL), "IsSentence NULL");

	/* va()-style helpers: rotating buffers + English rendering. */
	{
		const char *a = vg_Tr("Hello %s", "A");
		const char *b = vg_TrStr("World");

		check(a != b && vg_TrHasSegment(a) && vg_TrHasSegment(b), "rotating helper buffers");
		check_str(vg_TrEnglish(a), "Hello A", "vg_TrEnglish");
	}
}

int main(int argc, char **argv)
{
	test_case_table(argc > 1 ? argv[1] : "tests/i18n/msgid_cases.tsv");
	test_roundtrip();
	test_robustness();
	printf("%d ok, %d failed\n", oks, fails);
	return fails ? 1 : 0;
}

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
 * bg_vg_admin_proto.c — admin menu wire protocol, shared by qagame and
 * cgame (see bg_vg_admin_proto.h for the format and why it is strict).
 * Only <string.h>: no snprintf (not C90), no <ctype.h> (locale), so
 * tests/admin compiles it as it is.
 */

#include <string.h>

#include "bg_vg_admin_proto.h"

static int vg_admproto_isDigit(char c)
{
	return c >= '0' && c <= '9';
}

static int vg_admproto_isHexLower(char c)
{
	return vg_admproto_isDigit(c) || (c >= 'a' && c <= 'f');
}

/* Strict non-negative decimal of at most 6 digits ([start, end)).
 * Returns -1 for anything else, so "1e3", "-1", "" and overflow are
 * all refused. */
static int vg_admproto_num(const char *start, const char *end)
{
	int v = 0;

	if (end <= start || end - start > 6)
	{
		return -1;
	}
	for (; start < end; start++)
	{
		if (!vg_admproto_isDigit(*start))
		{
			return -1;
		}
		v = v * 10 + (*start - '0');
	}
	return v;
}

int vg_AdmProto_ParseListEntry(const char *entry, int *slot, int *level, char sid[VG_ADMPROTO_SID_LEN + 1], char marks[VG_ADMPROTO_MARKS_MAX])
{
	const char *f[4];
	const char *e[4];
	const char *p;
	int        n = 0;
	int        len;
	int        i;

	if (!entry)
	{
		return -1;
	}
	/* Split at ':' into exactly four fields. */
	f[0] = entry;
	for (p = entry; ; p++)
	{
		if (*p == ':' || *p == '\0')
		{
			if (n >= 4)
			{
				return -1;
			}
			e[n] = p;
			n++;
			if (*p == '\0')
			{
				break;
			}
			if (n < 4)
			{
				f[n] = p + 1;
			}
		}
	}
	if (n != 4)
	{
		return -1;
	}

	*slot = vg_admproto_num(f[0], e[0]);
	if (*slot < 0 || *slot >= VG_ADMPROTO_MAX_SLOTS)
	{
		return -1;
	}
	*level = vg_admproto_num(f[1], e[1]);
	if (*level < 0 || *level > VG_ADMPROTO_LEVEL_MAX)
	{
		return -1;
	}

	len = (int)(e[2] - f[2]);
	if (len == 1 && f[2][0] == '-')
	{
		sid[0] = '\0';
	}
	else
	{
		if (len != VG_ADMPROTO_SID_LEN)
		{
			return -1;
		}
		for (i = 0; i < len; i++)
		{
			if (!vg_admproto_isHexLower(f[2][i]))
			{
				return -1;
			}
			sid[i] = f[2][i];
		}
		sid[len] = '\0';
	}

	len = (int)(e[3] - f[3]);
	if (len == 1 && f[3][0] == '-')
	{
		marks[0] = '\0';
	}
	else
	{
		if (len < 1 || len >= VG_ADMPROTO_MARKS_MAX)
		{
			return -1;
		}
		for (i = 0; i < len; i++)
		{
			char c = f[3][i];

			if (!vg_admproto_isDigit(c) && !(c >= 'A' && c <= 'Z'))
			{
				return -1;
			}
			marks[i] = c;
		}
		marks[len] = '\0';
	}
	return 0;
}

/* Append the decimal form of a non-negative int (clamped at 0). */
static void vg_admproto_appendInt(char *out, int v, int size)
{
	char tmp[16];
	int  n = 0;
	int  len = (int)strlen(out);

	if (v < 0)
	{
		v = 0;
	}
	do
	{
		tmp[n++] = (char)('0' + v % 10);
		v       /= 10;
	}
	while (v > 0 && n < (int)sizeof(tmp));
	while (n > 0 && len < size - 1)
	{
		out[len++] = tmp[--n];
	}
	out[len] = '\0';
}

static void vg_admproto_append(char *out, const char *in, int size)
{
	int len = (int)strlen(out);

	while (*in && len < size - 1)
	{
		out[len++] = *in++;
	}
	out[len] = '\0';
}

void vg_AdmProto_FormatListEntry(int slot, int level, const char *sid, const char *marks, char *out, int size)
{
	int i;
	int sidOk = sid && (int)strlen(sid) == VG_ADMPROTO_SID_LEN;

	if (size <= 0)
	{
		return;
	}
	out[0] = '\0';
	for (i = 0; sidOk && i < VG_ADMPROTO_SID_LEN; i++)
	{
		if (!vg_admproto_isHexLower(sid[i]))
		{
			sidOk = 0;
		}
	}
	vg_admproto_appendInt(out, slot, size);
	vg_admproto_append(out, ":", size);
	/* The reader refuses levels above VG_ADMPROTO_LEVEL_MAX; the
	 * levels file allows the same range, so this never clamps a real
	 * level. */
	vg_admproto_appendInt(out, level > VG_ADMPROTO_LEVEL_MAX ? VG_ADMPROTO_LEVEL_MAX : level, size);
	vg_admproto_append(out, ":", size);
	vg_admproto_append(out, sidOk ? sid : "-", size);
	vg_admproto_append(out, ":", size);
	vg_admproto_append(out, (marks && marks[0]) ? marks : "-", size);
}

int vg_AdmProto_ValidCmdName(const char *s)
{
	int i;

	if (!s || !s[0])
	{
		return 0;
	}
	for (i = 0; s[i]; i++)
	{
		if (i >= VG_ADMPROTO_CMD_MAX - 1)
		{
			return 0;
		}
		if (!vg_admproto_isDigit(s[i]) && !(s[i] >= 'a' && s[i] <= 'z'))
		{
			return 0;
		}
	}
	return 1;
}

/* ------------------------------------------------------------------ */
/* Admin panel (v0.12.0)                                               */
/* ------------------------------------------------------------------ */

int vg_AdmProto_ValidSid(const char *s)
{
	int i;

	if (!s)
	{
		return 0;
	}
	if (s[0] == '-' && !s[1])
	{
		return 1;
	}
	for (i = 0; i < VG_ADMPROTO_SID_LEN; i++)
	{
		if (!vg_admproto_isHexLower(s[i]))
		{
			return 0;   /* also catches a string shorter than 8 */
		}
	}
	return s[VG_ADMPROTO_SID_LEN] == '\0';
}

int vg_AdmProto_ParseInt(const char *s, int min, int max, int *out)
{
	/* C90 has no long long: at most 10 digits and an overflow check
	 * before every step keep the value inside 32 bits. */
	int neg = 0;
	int n   = 0;
	long v  = 0;

	if (!s || !out)
	{
		return -1;
	}
	if (*s == '-')
	{
		neg = 1;
		s++;
	}
	for (; *s; s++, n++)
	{
		if (!vg_admproto_isDigit(*s) || n >= 10)
		{
			return -1;
		}
		/* Checked BEFORE the multiplication: long is only 32 bits on
		 * Windows, so v * 10 must never be allowed to overflow. */
		if (v > (2147483647L - (*s - '0')) / 10)
		{
			return -1;
		}
		v = v * 10 + (*s - '0');
	}
	if (n == 0)
	{
		return -1;
	}
	if (neg)
	{
		v = -v;
	}
	if (v < (long)min || v > (long)max)
	{
		return -1;
	}
	*out = (int)v;
	return 0;
}

int vg_AdmProto_ValidChatKind(const char *s)
{
	return s && (!strcmp(s, "ac") || !strcmp(s, "report"));
}

int vg_AdmProto_CleanText(const char *in, char *out, int size)
{
	int n = 0;

	if (size <= 0)
	{
		return 0;
	}
	for (; in && *in && n < size - 1; in++)
	{
		unsigned char c = (unsigned char)*in;

		if (c == '\t')
		{
			c = ' ';
		}
		else if (c < 32 || c == 127)
		{
			continue;
		}
		else if (c == '"')
		{
			c = '\'';
		}
		/* A colour code is two bytes; if only the '^' still fits,
		 * stop instead of leaving a lone '^' at the end (it would
		 * colour whatever the UI draws next to it). */
		if (c == '^' && in[1] && n >= size - 2)
		{
			break;
		}
		out[n++] = (char)c;
	}
	out[n] = '\0';
	return n;
}

void vg_AdmProto_HexEncode(const char *in, char *out, int size)
{
	static const char digits[] = "0123456789abcdef";
	int               n = 0;

	if (size <= 0)
	{
		return;
	}
	if (!in || !in[0])
	{
		if (size >= 2)
		{
			out[0] = '-';
			out[1] = '\0';
		}
		else
		{
			out[0] = '\0';
		}
		return;
	}
	for (; *in && n + 2 < size; in++)
	{
		unsigned char c = (unsigned char)*in;

		out[n++] = digits[c >> 4];
		out[n++] = digits[c & 15];
	}
	out[n] = '\0';
}

static int vg_admproto_hexVal(char c)
{
	if (vg_admproto_isDigit(c))
	{
		return c - '0';
	}
	if (c >= 'a' && c <= 'f')
	{
		return c - 'a' + 10;
	}
	return -1;
}

int vg_AdmProto_HexDecode(const char *in, char *out, int size)
{
	int n = 0;

	if (size <= 0)
	{
		return -1;
	}
	out[0] = '\0';
	if (!in)
	{
		return -1;
	}
	if (in[0] == '-' && !in[1])
	{
		return 0;
	}
	if (!in[0])
	{
		return -1;
	}
	while (in[0])
	{
		int hi = vg_admproto_hexVal(in[0]);
		int lo = in[1] ? vg_admproto_hexVal(in[1]) : -1;

		if (hi < 0 || lo < 0 || (hi == 0 && lo == 0) || n >= size - 1)
		{
			out[0] = '\0';
			return -1;
		}
		out[n++] = (char)(hi * 16 + lo);
		in      += 2;
	}
	out[n] = '\0';
	return 0;
}

/* v0.14.0: vgadm_bot. One {min, max} pair per field, protocol order. */
static const int vg_admproto_botRange[VG_ADMPROTO_BOT_FIELDS][2] =
{
	{ 0, 2 },     /* on                                   */
	{ 0, 64 },    /* bots                                 */
	{ 0, 64 },    /* axis bots                            */
	{ 0, 64 },    /* allies bots                          */
	{ 0, 64 },    /* humans                               */
	{ 1, 64 },    /* sv_maxclients                        */
	{ -1, 64 },   /* minbots (-1 off)                     */
	{ -1, 64 },   /* maxbots (-1 off)                     */
	{ -1, 6 },    /* difficulty (-1 random)               */
	{ 0, 4 },     /* moveskill (4 random)                 */
	{ 0, 1 },     /* balance                              */
	{ 0, 2 },     /* versus: bot team, 0 off              */
	{ 0, 99 }     /* versus: bots per human               */
};

int vg_AdmProto_ParseBot(const char *const fields[VG_ADMPROTO_BOT_FIELDS], int vals[VG_ADMPROTO_BOT_FIELDS])
{
	int i;

	for (i = 0; i < VG_ADMPROTO_BOT_FIELDS; i++)
	{
		if (!fields[i] || vg_AdmProto_ParseInt(fields[i], vg_admproto_botRange[i][0], vg_admproto_botRange[i][1], &vals[i]) != 0)
		{
			return -1;
		}
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* v0.16.0: BANNERS / LEVELS pages                                     */
/* ------------------------------------------------------------------ */

/* Check n strict decimal fields against [lo[i], hi[i]]. */
static int vg_admproto_parseRanges(const char *const *fields, const int *lo, const int *hi, int n, int *vals)
{
	int i;

	for (i = 0; i < n; i++)
	{
		if (!fields[i] || vg_AdmProto_ParseInt(fields[i], lo[i], hi[i], &vals[i]) != 0)
		{
			return -1;
		}
	}
	return 0;
}

int vg_AdmProto_ParseBannerHdr(const char *const fields[VG_ADMPROTO_BNRHDR_FIELDS], int vals[VG_ADMPROTO_BNRHDR_FIELDS])
{
	/* on, interval, order, count, writable - the same bounds as
	 * g_vg_banner_core.h (VG_BANNER_INTERVAL_MIN/MAX, VG_BANNER_MAX). */
	static const int lo[VG_ADMPROTO_BNRHDR_FIELDS] = { 0, 10, 0, 0, 0 };
	static const int hi[VG_ADMPROTO_BNRHDR_FIELDS] = { 1, 3600, 1, 32, 1 };

	return vg_admproto_parseRanges(fields, lo, hi, VG_ADMPROTO_BNRHDR_FIELDS, vals);
}

int vg_AdmProto_ParseBanner(const char *const fields[VG_ADMPROTO_BNR_FIELDS], int vals[VG_ADMPROTO_BNR_FIELDS])
{
	/* num, enabled, pos, phase, mode, team, min, max */
	static const int lo[VG_ADMPROTO_BNR_FIELDS] = { 1, 0, 0, 0, 0, 0, 0, 0 };
	static const int hi[VG_ADMPROTO_BNR_FIELDS] = { 32, 1, 4, 3, 2, 3, 64, 64 };

	return vg_admproto_parseRanges(fields, lo, hi, VG_ADMPROTO_BNR_FIELDS, vals);
}

int vg_AdmProto_ValidLetters(const char *s)
{
	int i;
	int j;

	if (!s || !s[0])
	{
		return 0;
	}
	if (!strcmp(s, "-"))
	{
		return 1;
	}
	for (i = 0; s[i]; i++)
	{
		char c = s[i];

		if (i >= VG_ADMPROTO_LETTERS_MAX - 1)
		{
			return 0;
		}
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '!'))
		{
			return 0;
		}
		for (j = 0; j < i; j++)
		{
			if (s[j] == c)
			{
				return 0;
			}
		}
	}
	return 1;
}

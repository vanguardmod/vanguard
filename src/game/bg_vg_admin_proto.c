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

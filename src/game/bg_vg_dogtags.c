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
 * bg_vg_dogtags.c — SDK-free dog tag stats rules, see bg_vg_dogtags.h
 * for the wire and log formats and why they look the way they do.
 *
 * Only <string.h> and <stdlib.h>: no snprintf (C90 test build), no
 * q_shared.h (the unit test compiles this file alone). Every writer is
 * bounded by the caller's buffer size and always NUL-terminates.
 */

#include <string.h>
#include <stdlib.h>

#include "bg_vg_dogtags.h"

int vg_DTS_Clamp(int n)
{
	if (n < 0)
	{
		return 0;
	}
	if (n > VG_DTS_MAX_COUNT)
	{
		return VG_DTS_MAX_COUNT;
	}
	return n;
}

int vg_DTS_Winner(const int *collected, const int *denied, const int *eligible, int n)
{
	int i, best = -1;

	for (i = 0; i < n; i++)
	{
		if (!eligible[i] || collected[i] <= 0)
		{
			continue;
		}
		/* Strictly greater on both keys: an equal entry later in the
		 * list never replaces the earlier one, so a full tie goes to
		 * the lower client number (documented rule). */
		if (best < 0 || collected[i] > collected[best]
		    || (collected[i] == collected[best] && denied[i] > denied[best]))
		{
			best = i;
		}
	}
	return best;
}

/* ------------------------------------------------------------------ */
/* bounded string building                                            */
/* ------------------------------------------------------------------ */

/* Append s to out (length *len, capacity size). Returns 0 when it did
 * not fit; out stays NUL-terminated and is cut at the capacity. The
 * builders below treat a cut as an error where a half value would be
 * wrong (wire data) and accept it where it is harmless (log name). */
static int vg_DTS_AppStr(char *out, int size, int *len, const char *s)
{
	int n = (int)strlen(s);

	if (*len + n >= size)
	{
		n = size - 1 - *len;
		if (n > 0)
		{
			memcpy(out + *len, s, (size_t)n);
			*len += n;
		}
		out[*len] = '\0';
		return 0;
	}
	memcpy(out + *len, s, (size_t)n + 1);
	*len += n;
	return 1;
}

/* Append a non-negative-or-negative int in decimal. Hand-written
 * instead of sprintf so the file needs nothing beyond C90 string.h. */
static int vg_DTS_AppInt(char *out, int size, int *len, int v)
{
	char tmp[16];
	int  i = (int)sizeof(tmp) - 1;
	int  neg = v < 0;
	/* unsigned arithmetic so INT_MIN does not overflow on negation */
	unsigned int u = neg ? 0u - (unsigned int)v : (unsigned int)v;

	tmp[i] = '\0';
	do
	{
		tmp[--i] = (char)('0' + (int)(u % 10u));
		u       /= 10u;
	}
	while (u && i > 1);
	if (neg)
	{
		tmp[--i] = '-';
	}
	return vg_DTS_AppStr(out, size, len, tmp + i);
}

int vg_DTS_BuildScoreCmd(char *out, int size, const int *eligible, const int *collected, const int *denied, int n)
{
	int i, k = 0, len = 0, ok = 1;

	if (!out || size <= 0)
	{
		return -1;
	}
	out[0] = '\0';
	for (i = 0; i < n; i++)
	{
		if (eligible[i])
		{
			k++;
		}
	}
	ok &= vg_DTS_AppStr(out, size, &len, VG_DTS_CMD " ");
	ok &= vg_DTS_AppInt(out, size, &len, k);
	for (i = 0; i < n && ok; i++)
	{
		if (!eligible[i])
		{
			continue;
		}
		ok &= vg_DTS_AppStr(out, size, &len, " ");
		ok &= vg_DTS_AppInt(out, size, &len, i);
		ok &= vg_DTS_AppStr(out, size, &len, " ");
		ok &= vg_DTS_AppInt(out, size, &len, vg_DTS_Clamp(collected[i]));
		ok &= vg_DTS_AppStr(out, size, &len, " ");
		ok &= vg_DTS_AppInt(out, size, &len, vg_DTS_Clamp(denied[i]));
	}
	if (!ok)
	{
		/* A cut command would make the client drop it as malformed
		 * anyway (count != entries); send nothing instead. */
		out[0] = '\0';
		return -1;
	}
	return k;
}

/* Strict decimal parse: only digits (an optional leading '-' is
 * refused, counts and client numbers are never negative on the wire).
 * Returns -1 for anything else, including the empty string a missing
 * argument gives. */
static int vg_DTS_Num(const char *s)
{
	long v = 0;
	int  digits = 0;

	if (!s)
	{
		return -1;
	}
	while (*s >= '0' && *s <= '9')
	{
		v = v * 10 + (*s - '0');
		if (v > 1000000L)
		{
			return -1;    /* far beyond any valid value; also no overflow */
		}
		s++;
		digits++;
	}
	if (!digits || *s)
	{
		return -1;
	}
	return (int)v;
}

/* Reset both arrays (the vgdt command carries the complete state). */
static void vg_DTS_Zero(int *collected, int *denied, int n)
{
	int i;

	for (i = 0; i < n; i++)
	{
		collected[i] = 0;
		denied[i]    = 0;
	}
}

int vg_DTS_ParseScoreCmd(vg_dts_argfn argv, int *collected, int *denied, int maxClients)
{
	/* Seen-marker per client number, to refuse duplicates. Sized for
	 * MAX_CLIENTS (64) with room; a bigger maxClients is refused rather
	 * than overrunning it. */
	char seen[VG_DTS_MAX_SLOTS];
	int  i, k, cn, c, d;
	int  arg = 1;

	if (maxClients <= 0 || maxClients > VG_DTS_MAX_SLOTS)
	{
		return -1;
	}
	vg_DTS_Zero(collected, denied, maxClients);
	memset(seen, 0, sizeof(seen));

	k = vg_DTS_Num(argv(arg++));
	if (k < 0 || k > maxClients)
	{
		return -1;
	}
	for (i = 0; i < k; i++)
	{
		cn = vg_DTS_Num(argv(arg++));
		c  = vg_DTS_Num(argv(arg++));
		d  = vg_DTS_Num(argv(arg++));
		/* A missing value parses as -1; a duplicate client number cannot
		 * come from our server. Both mean corruption: show nothing
		 * rather than half a table. */
		if (cn < 0 || cn >= maxClients || c < 0 || d < 0 || seen[cn])
		{
			vg_DTS_Zero(collected, denied, maxClients);
			return -1;
		}
		seen[cn]      = 1;
		collected[cn] = vg_DTS_Clamp(c);
		denied[cn]    = vg_DTS_Clamp(d);
	}
	return k;
}

int vg_DTS_ParseWsTail(vg_dts_argfn argv, int idx, int *collected, int *denied)
{
	const char *m = argv(idx);
	int        c, d;

	*collected = 0;
	*denied    = 0;
	if (!m || strcmp(m, VG_DTS_CMD) != 0)
	{
		return 0;
	}
	c = vg_DTS_Num(argv(idx + 1));
	d = vg_DTS_Num(argv(idx + 2));
	if (c < 0 || d < 0)
	{
		return 0;
	}
	*collected = vg_DTS_Clamp(c);
	*denied    = vg_DTS_Clamp(d);
	return 1;
}

void vg_DTS_BuildWsTail(char *out, int size, int collected, int denied)
{
	int len = 0;

	if (!out || size <= 0)
	{
		return;
	}
	out[0] = '\0';
	if (!vg_DTS_AppStr(out, size, &len, " " VG_DTS_CMD " ")
	    || !vg_DTS_AppInt(out, size, &len, vg_DTS_Clamp(collected))
	    || !vg_DTS_AppStr(out, size, &len, " ")
	    || !vg_DTS_AppInt(out, size, &len, vg_DTS_Clamp(denied)))
	{
		out[0] = '\0';   /* never send half a tail */
	}
}

void vg_DTS_FormatStatsLine(char *out, int size, int clientNum, const char *team, int collected, int denied,
                            const char *guid, const char *mode, const char *name)
{
	int len = 0;

	if (!out || size <= 0)
	{
		return;
	}
	out[0] = '\0';
	/* Field order is part of the documented contract (website parser,
	 * docs/VG_FUN_MODE.md): fixed key=value fields first, the free-form
	 * name last so it may contain spaces. A name cut at the buffer end
	 * is acceptable (the numbers before it are complete). */
	vg_DTS_AppStr(out, size, &len, "stats client=");
	vg_DTS_AppInt(out, size, &len, clientNum);
	vg_DTS_AppStr(out, size, &len, " team=");
	vg_DTS_AppStr(out, size, &len, team ? team : "-");
	vg_DTS_AppStr(out, size, &len, " collected=");
	vg_DTS_AppInt(out, size, &len, vg_DTS_Clamp(collected));
	vg_DTS_AppStr(out, size, &len, " denied=");
	vg_DTS_AppInt(out, size, &len, vg_DTS_Clamp(denied));
	vg_DTS_AppStr(out, size, &len, " guid=");
	vg_DTS_AppStr(out, size, &len, (guid && guid[0]) ? guid : "-");
	vg_DTS_AppStr(out, size, &len, " mode=");
	vg_DTS_AppStr(out, size, &len, mode ? mode : "-");
	vg_DTS_AppStr(out, size, &len, " name=");
	vg_DTS_AppStr(out, size, &len, name ? name : "");
}

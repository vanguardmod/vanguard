/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * g_vg_link_core.c — SDK-free core of `/vg_link` (contract and design
 * notes in g_vg_link_core.h). Only <string.h> and the in-tree SHA-256
 * (wolfguard/wg_sha256.c): no new dependency, and the file builds
 * standalone for tests/vg_link/test_vg_link.c.
 */

#include <string.h>   /* memmove, memcpy, memset, strchr, strcmp, strlen, strcpy, strcat */

#include "g_vg_link_core.h"
#include "wolfguard/wg_sha256.h"

/* The Crockford base32 alphabet of the website's link codes. It leaves
 * out I, L, O and U: I/L/O look like 1/1/0 (mapped below, so a player
 * who reads the code wrongly still gets it right), U is simply absent. */
static const char vg_link_alphabet[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

/* Lower-case hex digit test; the published values are always lower
 * case, so re-adopted entries must be too. */
static int vg_link_isLowerHex(char ch)
{
	return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
}

int vg_Link_NormalizeCode(const char *in, char out[VG_LINK_CODE_LEN + 1])
{
	int n = 0;

	if (!in)
	{
		return -1;
	}
	for (; *in; in++)
	{
		char ch = *in;

		/* Separators the website prints ("ABCD-EFGH") or a player may
		 * type ("ABCD EFGH") carry no information. */
		if (ch == '-' || ch == ' ')
		{
			continue;
		}
		/* ASCII upper-casing by hand: toupper() depends on the C locale
		 * and the contract is defined on ASCII only. */
		if (ch >= 'a' && ch <= 'z')
		{
			ch = (char)(ch - 'a' + 'A');
		}
		/* Crockford decoding rules for look-alike letters. */
		if (ch == 'I' || ch == 'L')
		{
			ch = '1';
		}
		else if (ch == 'O')
		{
			ch = '0';
		}
		/* Anything outside the alphabet (U, punctuation, non-ASCII)
		 * makes the whole code invalid; no guessing. */
		if (!strchr(vg_link_alphabet, ch))
		{
			return -1;
		}
		if (n >= VG_LINK_CODE_LEN)
		{
			return -1;   /* too long: stop early, never overflow out */
		}
		out[n++] = ch;
	}
	if (n != VG_LINK_CODE_LEN)
	{
		return -1;
	}
	out[n] = '\0';
	return 0;
}

void vg_Link_CodeHash(const char *norm, char out[VG_LINK_C_LEN + 1])
{
	/* The "VGLINK:" prefix separates this hash domain from any other
	 * SHA-256 of a short string, so a code hash can never be mistaken
	 * for (or precomputed as) something else. */
	static const char prefix[] = "VGLINK:";
	wg_sha256_t       s;
	unsigned char     d[WG_SHA256_DIGEST];
	char              hex[2 * WG_SHA256_DIGEST + 1];

	WG_Sha256_Init(&s);
	WG_Sha256_Update(&s, prefix, sizeof(prefix) - 1);
	WG_Sha256_Update(&s, norm, strlen(norm));
	WG_Sha256_Final(&s, d);
	WG_HexEncode(d, sizeof(d), hex);
	memcpy(out, hex, VG_LINK_C_LEN);
	out[VG_LINK_C_LEN] = '\0';
}

int vg_Link_GuidValid(const char *guid)
{
	int i;

	if (!guid)
	{
		return 0;
	}
	/* 32 = MAX_GUID_LENGTH of q_shared.h (not included: SDK-free). */
	for (i = 0; i < 32; i++)
	{
		char ch = guid[i];

		if (!((ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'F') || (ch >= 'a' && ch <= 'f')))
		{
			return 0;   /* also catches a GUID shorter than 32 (NUL) */
		}
	}
	return guid[32] == '\0';
}

int vg_Link_GuidHash(const char *guid, char out[VG_LINK_G_LEN + 1])
{
	return WG_GuidSha256Hex(guid, out);
}

void vg_Link_TableClear(vg_link_table_t *t)
{
	memset(t, 0, sizeof(*t));
}

/* Remove entry i, keeping the remaining ones in age order. */
static void vg_link_tableRemove(vg_link_table_t *t, int i)
{
	if (i < t->n - 1)
	{
		memmove(&t->e[i], &t->e[i + 1], (size_t)(t->n - 1 - i) * sizeof(t->e[0]));
	}
	t->n--;
	memset(&t->e[t->n], 0, sizeof(t->e[0]));
}

void vg_Link_TableAdd(vg_link_table_t *t, const char *c, const char *g, int now, int lifetimeMs)
{
	int i;

	/* One entry per player, identified by g rather than by slot: that
	 * also covers a player who reconnects into another slot, and the
	 * entries re-adopted after a map change, which have no slot. */
	for (i = 0; i < t->n; i++)
	{
		if (strcmp(t->e[i].g, g) == 0)
		{
			vg_link_tableRemove(t, i);
			break;
		}
	}
	/* Full: the oldest request goes. The array is kept oldest first,
	 * so that is always index 0. */
	if (t->n >= VG_LINK_MAX_ENTRIES)
	{
		vg_link_tableRemove(t, 0);
	}
	i = t->n++;
	memcpy(t->e[i].c, c, VG_LINK_C_LEN);
	t->e[i].c[VG_LINK_C_LEN] = '\0';
	memcpy(t->e[i].g, g, VG_LINK_G_LEN);
	t->e[i].g[VG_LINK_G_LEN] = '\0';
	t->e[i].created = now;
	t->e[i].expires = now + lifetimeMs;
}

int vg_Link_TableExpire(vg_link_table_t *t, int now)
{
	int i, removed = 0;

	for (i = 0; i < t->n; )
	{
		if (now >= t->e[i].expires)
		{
			vg_link_tableRemove(t, i);
			removed++;
		}
		else
		{
			i++;
		}
	}
	return removed;
}

int vg_Link_TableFormat(const vg_link_table_t *t, char *out, int size)
{
	int i, len = 0;

	if (size <= 0)
	{
		return -1;
	}
	out[0] = '\0';
	for (i = 0; i < t->n; i++)
	{
		/* separator + entry + final NUL must fit */
		int need = (i > 0 ? 1 : 0) + VG_LINK_ENTRY_LEN + 1;

		if (len + need > size)
		{
			out[0] = '\0';
			return -1;
		}
		if (i > 0)
		{
			out[len++] = ',';
		}
		memcpy(out + len, t->e[i].c, VG_LINK_C_LEN);
		len            += VG_LINK_C_LEN;
		out[len++]      = '.';
		memcpy(out + len, t->e[i].g, VG_LINK_G_LEN);
		len            += VG_LINK_G_LEN;
		out[len]        = '\0';
	}
	return len;
}

int vg_Link_TableParse(vg_link_table_t *t, const char *value, int now, int lifetimeMs)
{
	const char *p = value;

	vg_Link_TableClear(t);
	if (!value)
	{
		return 0;
	}
	while (*p)
	{
		const char *end = strchr(p, ',');
		size_t     len  = end ? (size_t)(end - p) : strlen(p);
		int        ok   = (len == VG_LINK_ENTRY_LEN && p[VG_LINK_C_LEN] == '.');
		size_t     k;

		/* Strict shape check: only what this module itself wrote is
		 * re-published (the cvar is ROM, but be defensive anyway). */
		for (k = 0; ok && k < len; k++)
		{
			if (k != VG_LINK_C_LEN && !vg_link_isLowerHex(p[k]))
			{
				ok = 0;
			}
		}
		if (ok)
		{
			vg_Link_TableAdd(t, p, p + VG_LINK_C_LEN + 1, now, lifetimeMs);
		}
		if (!end)
		{
			break;
		}
		p = end + 1;
	}
	/* Duplicates and a fifth entry were folded by vg_Link_TableAdd. */
	return t->n;
}

void vg_Link_PlayerGuidField(int isBot, const char *clGuid, char out[VG_LINK_G_LEN + 1])
{
	/* Same decision order as the dog-tag stats block (vg_DT_LogStats),
	 * so both lines always agree on one client: bots first (their
	 * cl_guid is a placeholder), then only a well-formed cl_guid is
	 * hashed - anything else must not become a fake identity. */
	if (isBot)
	{
		memcpy(out, "bot", 4);
		return;
	}
	if (!vg_Link_GuidValid(clGuid) || vg_Link_GuidHash(clGuid, out) != 0)
	{
		memcpy(out, "-", 2);
	}
}

/* 1 when s is exactly 64 lower-case hex chars (a guid_sha256). */
static int vg_link_isGuidHash(const char *s)
{
	int i;

	for (i = 0; i < VG_LINK_G_LEN; i++)
	{
		if (!vg_link_isLowerHex(s[i]))
		{
			return 0;   /* also catches a shorter string (NUL) */
		}
	}
	return s[VG_LINK_G_LEN] == '\0';
}

int vg_Link_FormatPlayerLine(char *out, int size, int clientNum, const char *guid, const char *team)
{
	char        num[4];
	const char *g, *t;
	size_t      need;

	if (!out || size <= 0)
	{
		return -1;
	}
	out[0] = '\0';
	/* 64 = MAX_CLIENTS; a line for a slot that cannot exist would only
	 * confuse a parser, so nothing is written. */
	if (clientNum < 0 || clientNum > 63)
	{
		return -1;
	}
	/* Whitelist every field (header doc): the line is a contract for
	 * external tools, so it must never carry anything else. */
	g = (guid && (vg_link_isGuidHash(guid) || !strcmp(guid, "bot"))) ? guid : "-";
	t = (team && (!strcmp(team, "axis") || !strcmp(team, "allies"))) ? team : "spectator";
	num[0] = (char)(clientNum >= 10 ? '0' + clientNum / 10 : '0' + clientNum);
	num[1] = (char)(clientNum >= 10 ? '0' + clientNum % 10 : '\0');
	num[2] = '\0';
	need   = strlen("client=") + strlen(num) + strlen(" guid=") + strlen(g) + strlen(" team=") + strlen(t);
	if (need + 1 > (size_t)size)
	{
		return -1;   /* never write half a line */
	}
	/* C90 has no snprintf; the length check above makes these safe. */
	strcpy(out, "client=");
	strcat(out, num);
	strcat(out, " guid=");
	strcat(out, g);
	strcat(out, " team=");
	strcat(out, t);
	return (int)need;
}

const char *vg_Link_WinnerName(int w)
{
	/* The map scripts' encoding (wm_setwinner): 0 axis, 1 allies;
	 * G_InitGame resets it to -1, so a map that never set a winner is a
	 * draw for the stats - never guessed from the scores. */
	if (w == 0)
	{
		return "axis";
	}
	if (w == 1)
	{
		return "allies";
	}
	return "draw";
}

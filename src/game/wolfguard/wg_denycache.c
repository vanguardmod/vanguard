/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_denycache.c — table, entry syntax and file of the WolfGuard deny
 * cache. Contract, privacy rules and file format: wg_denycache.h.
 *
 * Plain C stdio for the file (like the bridge's secret file): the
 * module is SDK-free, and the engine's virtual filesystem is reachable
 * only through qagame's syscalls. The two OS-specific steps (mkdir,
 * atomic replace) come from wg_bridge_io.c.
 *
 * Cost: lookups scan at most WG_DC_MAX entries with memcmp — about
 * 130 KB of compares, only in client_connect (a few times per minute),
 * never per frame. A sorted index would save microseconds and add a
 * second structure that must stay consistent; not worth it.
 */

#include <stdio.h>
#include <string.h>

#include "wg_interface.h"   /* WG_TIER_* */
#include "wg_sha256.h"
#include "wg_bridge_io.h"
#include "wg_denycache.h"

/* First line of the file. Bump the number for an incompatible format;
 * an unknown header makes the loader ignore the file (one warning)
 * instead of misreading it. */
#define WG_DC_HEADER "WGDC 1"

/* ------------------------------------------------------------------ */
/* Table                                                              */
/* ------------------------------------------------------------------ */

void WG_Dc_Clear(wg_dc_table_t *t)
{
	t->n = 0;
}

static int wg_DcIndex(const wg_dc_table_t *t, const unsigned char hash[32])
{
	int i;

	for (i = 0; i < t->n; i++)
	{
		if (!memcmp(t->e[i].hash, hash, 32))
		{
			return i;
		}
	}
	return -1;
}

int WG_Dc_Put(wg_dc_table_t *t, const wg_dc_entry_t *e)
{
	int i = wg_DcIndex(t, e->hash);

	/* Same GUID again (re-sync, a longer ban, a global ban replacing a
	 * local one): replace, never duplicate. */
	if (i >= 0)
	{
		t->e[i] = *e;
		return 0;
	}
	if (t->n >= WG_DC_MAX)
	{
		return -1;
	}
	t->e[t->n++] = *e;
	return 0;
}

/* Remove index i by moving the last entry into its place (order does
 * not matter for lookups; O(1) instead of shifting the tail). */
static void wg_DcRemoveAt(wg_dc_table_t *t, int i)
{
	t->n--;
	if (i != t->n)
	{
		t->e[i] = t->e[t->n];
	}
}

int WG_Dc_Remove(wg_dc_table_t *t, const unsigned char hash[32])
{
	int i = wg_DcIndex(t, hash);

	if (i < 0)
	{
		return 0;
	}
	wg_DcRemoveAt(t, i);
	return 1;
}

int WG_Dc_RemoveBanId(wg_dc_table_t *t, const char *banId)
{
	int i, removed = 0;

	if (!banId || !banId[0])
	{
		return 0;
	}
	for (i = t->n - 1; i >= 0; i--)
	{
		if (!strcmp(t->e[i].banId, banId))
		{
			wg_DcRemoveAt(t, i);
			removed++;
		}
	}
	return removed;
}

/* An entry is live while it has no end or its end is still ahead. */
static int wg_DcLive(const wg_dc_entry_t *e, unsigned long now)
{
	return e->until == 0 || e->until > now;
}

const wg_dc_entry_t *WG_Dc_Find(const wg_dc_table_t *t, const unsigned char hash[32],
                                unsigned long now)
{
	int i = wg_DcIndex(t, hash);

	return (i >= 0 && wg_DcLive(&t->e[i], now)) ? &t->e[i] : NULL;
}

int WG_Dc_Prune(wg_dc_table_t *t, unsigned long now)
{
	int i, removed = 0;

	for (i = t->n - 1; i >= 0; i--)
	{
		if (!wg_DcLive(&t->e[i], now))
		{
			wg_DcRemoveAt(t, i);
			removed++;
		}
	}
	return removed;
}

/* ------------------------------------------------------------------ */
/* Entry syntax                                                       */
/* ------------------------------------------------------------------ */

/* Strict unsigned decimal within [0, max]: digits only, no sign, no
 * blanks, at most 10 digits (fits a 32-bit unsigned long). */
static int wg_DcParseUlong(const char *s, size_t len, unsigned long max, unsigned long *out)
{
	unsigned long v = 0;
	size_t        i;

	if (len == 0 || len > 10)
	{
		return -1;
	}
	for (i = 0; i < len; i++)
	{
		if (s[i] < '0' || s[i] > '9')
		{
			return -1;
		}
		/* Overflow-safe for 10 digits only when checked before the
		 * multiplication on 32-bit unsigned long. */
		if (v > (max - (unsigned long)(s[i] - '0')) / 10UL)
		{
			return -1;
		}
		v = v * 10UL + (unsigned long)(s[i] - '0');
	}
	*out = v;
	return 0;
}

int WG_Dc_ParseEntry(const char *s, wg_dc_entry_t *out)
{
	const char *f[4];       /* starts of the first four fields            */
	size_t     len[4];
	const char *p = s;
	int        i;
	char       tmp[16];

	if (!s || !out || strlen(s) >= WG_DC_LINE_MAX)
	{
		return -1;
	}
	memset(out, 0, sizeof(*out));

	/* Split off four comma-terminated fields; the reason is the rest
	 * (it may itself contain commas). */
	for (i = 0; i < 4; i++)
	{
		const char *c = strchr(p, ',');

		if (!c)
		{
			return -1;
		}
		f[i]   = p;
		len[i] = (size_t)(c - p);
		p      = c + 1;
	}

	/* 1. GUID hash: exactly 64 hex characters. */
	if (len[0] != 64 || WG_HexDecode(f[0], 64, out->hash, 32) != 0)
	{
		return -1;
	}

	/* 2. Ban id: "-" or empty = none (the "Ban ID pending" message),
	 *    otherwise the canonical public form. */
	if (!(len[1] == 0 || (len[1] == 1 && f[1][0] == '-')))
	{
		if (len[1] != 12)
		{
			return -1;
		}
		memcpy(out->banId, f[1], 12);
		out->banId[12] = '\0';
		if (!WG_Msg_ValidBanId(out->banId))
		{
			return -1;
		}
	}

	/* 3. Tier: only the two tiers that keep a player out. A KICK has no
	 *    lasting effect and does not belong into the cache. */
	if (len[2] >= sizeof(tmp))
	{
		return -1;
	}
	memcpy(tmp, f[2], len[2]);
	tmp[len[2]] = '\0';
	if (!strcmp(tmp, "TEMP_BAN") || !strcmp(tmp, "3"))
	{
		out->tier = WG_TIER_TEMP_BAN;
	}
	else if (!strcmp(tmp, "GLOBAL_BAN") || !strcmp(tmp, "4"))
	{
		out->tier = WG_TIER_GLOBAL_BAN;
	}
	else
	{
		return -1;
	}

	/* 4. End time; a temporary ban without an end is a contradiction
	 *    (it would silently become permanent). */
	if (wg_DcParseUlong(f[3], len[3], WG_MSG_TIME_MAX, &out->until) != 0
	    || (out->tier == WG_TIER_TEMP_BAN && out->until == 0))
	{
		return -1;
	}

	/* 5. Reason: rest of the line, cleaned like every public reason. */
	WG_Msg_SanitiseReason(p, out->reason, sizeof(out->reason));
	return 0;
}

/* Unsigned decimal without snprintf (C89 has none). */
static void wg_DcCatUlong(char *dst, size_t size, unsigned long v)
{
	char   tmp[24];
	int    n = 0;
	size_t l = strlen(dst);

	do
	{
		tmp[n++] = (char)('0' + (int)(v % 10UL));
		v       /= 10UL;
	}
	while (v && n < 20);
	while (n > 0 && l + 1 < size)
	{
		dst[l++] = tmp[--n];
	}
	dst[l] = '\0';
}

static void wg_DcCat(char *dst, size_t size, const char *src)
{
	size_t l = strlen(dst);

	while (*src && l + 1 < size)
	{
		dst[l++] = *src++;
	}
	dst[l] = '\0';
}

void WG_Dc_FormatEntry(const wg_dc_entry_t *e, char *out, size_t size)
{
	char hex[65];

	if (!size)
	{
		return;
	}
	out[0] = '\0';
	WG_HexEncode(e->hash, 32, hex);
	wg_DcCat(out, size, hex);
	wg_DcCat(out, size, ",");
	wg_DcCat(out, size, e->banId[0] ? e->banId : "-");
	wg_DcCat(out, size, e->tier == WG_TIER_GLOBAL_BAN ? ",GLOBAL_BAN," : ",TEMP_BAN,");
	wg_DcCatUlong(out, size, e->until);
	wg_DcCat(out, size, ",");
	wg_DcCat(out, size, e->reason);
}

/* ------------------------------------------------------------------ */
/* File                                                               */
/* ------------------------------------------------------------------ */

static void wg_DcErr(char *err, size_t size, const char *text)
{
	if (err && size)
	{
		err[0] = '\0';
		wg_DcCat(err, size, text);
	}
}

/* Write one line and feed it (with its newline) to the checksum. */
static int wg_DcWriteLine(FILE *f, wg_sha256_t *sha, const char *line)
{
	size_t n = strlen(line);

	WG_Sha256_Update(sha, line, n);
	WG_Sha256_Update(sha, "\n", 1);
	return (fwrite(line, 1, n, f) == n && fputc('\n', f) != EOF) ? 0 : -1;
}

int WG_Dc_Save(const wg_dc_table_t *t, const char *path, unsigned long now, char *err,
               size_t errSize)
{
	char          tmpPath[600], dir[600], line[WG_DC_LINE_MAX + 16];
	char          hex[65];
	unsigned char d[WG_SHA256_DIGEST];
	wg_sha256_t   sha;
	FILE          *f;
	char          *slash;
	int           i, bad = 0;

	if (strlen(path) + 5 >= sizeof(tmpPath))
	{
		wg_DcErr(err, errSize, "path too long");
		return -1;
	}

	/* The wolfguard/ directory below fs_homepath/<fs_game>; the game
	 * directory itself already exists (the engine writes its logs and
	 * configs there). */
	strcpy(dir, path);
	slash = strrchr(dir, '/');
	if (slash)
	{
		*slash = '\0';
		if (WGB_IO_MakeDir(dir) != 0)
		{
			wg_DcErr(err, errSize, "cannot create the directory");
			return -1;
		}
	}

	strcpy(tmpPath, path);
	strcat(tmpPath, ".tmp");
	f = fopen(tmpPath, "wb");
	if (!f)
	{
		wg_DcErr(err, errSize, "cannot write the temporary file");
		return -1;
	}

	WG_Sha256_Init(&sha);
	bad |= wg_DcWriteLine(f, &sha, WG_DC_HEADER);
	for (i = 0; i < t->n; i++)
	{
		/* Expired entries are not worth a line: the next load would
		 * drop them anyway. */
		if (t->e[i].until != 0 && t->e[i].until <= now)
		{
			continue;
		}
		WG_Dc_FormatEntry(&t->e[i], line, sizeof(line));
		bad |= wg_DcWriteLine(f, &sha, line);
	}
	WG_Sha256_Final(&sha, d);
	WG_HexEncode(d, sizeof(d), hex);
	strcpy(line, "sha256 ");
	strcat(line, hex);
	if (fputs(line, f) == EOF || fputc('\n', f) == EOF)
	{
		bad = 1;
	}
	/* fclose flushes: its result is part of "written completely". */
	if (fclose(f) != 0 || bad)
	{
		remove(tmpPath);
		wg_DcErr(err, errSize, "write failed (disk full?)");
		return -1;
	}
	if (WGB_IO_ReplaceFile(tmpPath, path) != 0)
	{
		wg_DcErr(err, errSize, "cannot replace the cache file");
		return -1;
	}
	return 0;
}

int WG_Dc_Load(wg_dc_table_t *t, const char *path, unsigned long now, char *err,
               size_t errSize)
{
	FILE          *f;
	char          line[WG_DC_LINE_MAX + 16];
	unsigned char want[WG_SHA256_DIGEST], got[WG_SHA256_DIGEST];
	wg_sha256_t   sha;
	wg_dc_entry_t e;
	int           first = 1, sealed = 0;

	WG_Dc_Clear(t);
	f = fopen(path, "rb");
	if (!f)
	{
		return 1;   /* no cache yet: normal on a fresh server */
	}

	WG_Sha256_Init(&sha);
	while (fgets(line, sizeof(line), f))
	{
		size_t n = strlen(line);

		/* Every line must end with a newline and fit the buffer; a
		 * longer one is not something this module wrote. */
		if (n == 0 || line[n - 1] != '\n' || sealed)
		{
			sealed = -1;
			break;
		}
		if (!strncmp(line, "sha256 ", 7))
		{
			WG_Sha256_Final(&sha, got);
			line[n - 1] = '\0';
			if (WG_HexDecode(line + 7, strlen(line + 7), want, sizeof(want)) != 0
			    || !WG_ConstTimeEqual(want, got, sizeof(want)))
			{
				sealed = -1;
				break;
			}
			sealed = 1;     /* nothing may follow the trailer */
			continue;
		}
		WG_Sha256_Update(&sha, line, n);
		line[n - 1] = '\0';
		if (n >= 2 && line[n - 2] == '\r')
		{
			line[n - 2] = '\0';
		}
		if (first)
		{
			first = 0;
			if (strcmp(line, WG_DC_HEADER) != 0)
			{
				sealed = -1;
				break;
			}
			continue;
		}
		if (WG_Dc_ParseEntry(line, &e) != 0 || WG_Dc_Put(t, &e) != 0)
		{
			sealed = -1;
			break;
		}
	}
	fclose(f);

	if (sealed != 1)
	{
		/* Truncated (no trailer), edited (checksum) or foreign: trust
		 * nothing from it. The caller warns once; the agent's next full
		 * sync rebuilds the cache. */
		WG_Dc_Clear(t);
		wg_DcErr(err, errSize, sealed == 0 ? "file is truncated (no checksum line)"
		         : "file is corrupt or was edited (bad line or checksum)");
		return -1;
	}
	WG_Dc_Prune(t, now);
	return 0;
}

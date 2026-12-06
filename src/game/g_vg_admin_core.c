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
 * g_vg_admin_core.c — SDK-free core of the admin system. The API and
 * the reasons behind each rule are documented in g_vg_admin_core.h;
 * the overall design is docs/ADMIN.md. Unit tests:
 * tests/admin/test_vg_admin.c.
 */

#include <string.h>

#include "g_vg_admin_core.h"

/* ------------------------------------------------------------------ */
/* Small string helpers (ASCII only, bounded)                          */
/* ------------------------------------------------------------------ */

static char vg_admin_lower(char c)
{
	return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static int vg_admin_isDigit(char c)
{
	return c >= '0' && c <= '9';
}

static int vg_admin_isHex(char c)
{
	c = vg_admin_lower(c);
	return vg_admin_isDigit(c) || (c >= 'a' && c <= 'f');
}

static int vg_admin_isBlank(char c)
{
	return c == ' ' || c == '\t';
}

/* Case-insensitive ASCII compare; 0 = equal. */
static int vg_admin_stricmp(const char *a, const char *b)
{
	for (;; a++, b++)
	{
		char ca = vg_admin_lower(*a);
		char cb = vg_admin_lower(*b);

		if (ca != cb)
		{
			return (unsigned char)ca - (unsigned char)cb;
		}
		if (!ca)
		{
			return 0;
		}
	}
}

/* Bounded copy that always terminates (strncpy does not). */
static void vg_admin_copy(char *out, const char *in, int size)
{
	int i = 0;

	if (size <= 0)
	{
		return;
	}
	if (in)
	{
		for (; in[i] && i < size - 1; i++)
		{
			out[i] = in[i];
		}
	}
	out[i] = '\0';
}

/* Append in to out (total buffer size), truncating. */
static void vg_admin_append(char *out, const char *in, int size)
{
	int len = (int)strlen(out);

	if (len < size - 1)
	{
		vg_admin_copy(out + len, in, size - len);
	}
}

/* Append a decimal integer (handles negative numbers). */
static void vg_admin_appendInt(char *out, int v, int size)
{
	char         tmp[16];
	int          i = 0;
	unsigned int u;
	int          neg = v < 0;

	/* Via unsigned so INT_MIN does not overflow on negation. */
	u = neg ? (unsigned int)(-(v + 1)) + 1u : (unsigned int)v;
	do
	{
		tmp[i++] = (char)('0' + (u % 10u));
		u       /= 10u;
	}
	while (u && i < (int)sizeof(tmp) - 2);
	if (neg)
	{
		tmp[i++] = '-';
	}
	{
		char rev[16];
		int  j;

		for (j = 0; j < i; j++)
		{
			rev[j] = tmp[i - 1 - j];
		}
		rev[i] = '\0';
		vg_admin_append(out, rev, size);
	}
}

/* Strict decimal parser: optional '-', digits only, no overflow.
 * Returns 0 on success. Used for every number read from a file or a
 * command line, so "12abc" or "99999999999" is an error, not 12 or a
 * wrapped value (atoi would silently accept both). */
static int vg_admin_parseInt(const char *s, int *out)
{
	long v   = 0;
	int  neg = 0;

	if (!s || !*s)
	{
		return -1;
	}
	if (*s == '-')
	{
		neg = 1;
		s++;
	}
	if (!*s)
	{
		return -1;
	}
	for (; *s; s++)
	{
		if (!vg_admin_isDigit(*s))
		{
			return -1;
		}
		/* Checked BEFORE the multiplication: long is 32 bits on
		 * Windows and on 32-bit Linux, so v * 10 itself must not
		 * overflow. */
		if (v > (2147483647L - (*s - '0')) / 10)
		{
			return -1;
		}
		v = v * 10 + (*s - '0');
	}
	*out = (int)(neg ? -v : v);
	return 0;
}

/* Trim blanks at both ends in place; returns the new start. */
static char *vg_admin_trim(char *s)
{
	int len;

	while (vg_admin_isBlank(*s))
	{
		s++;
	}
	len = (int)strlen(s);
	while (len > 0 && (vg_admin_isBlank(s[len - 1]) || s[len - 1] == '\r'))
	{
		s[--len] = '\0';
	}
	return s;
}

/* ------------------------------------------------------------------ */
/* Permissions                                                         */
/* ------------------------------------------------------------------ */

/* Names and letters, in vg_admin_perm_t order. The letters are
 * VanguardMod's own (docs/ADMIN.md): familiar mnemonics, not a copy of
 * another mod's table. Upper-case letters are the "bigger" sibling of
 * the lower-case one where that reads naturally (b ban / B showbans,
 * k kick / K lock, s setlevel / S spec999). */
static const struct
{
	const char *name;
	char       letter;
} vg_admin_perms[VG_PERM_COUNT] =
{
	{ "help",        'h' },
	{ "admintest",   'a' },
	{ "time",        't' },
	{ "listplayers", 'i' },
	{ "kick",        'k' },
	{ "ban",         'b' },
	{ "permban",     'P' },
	{ "unban",       'u' },
	{ "showbans",    'B' },
	{ "mute",        'm' },
	{ "warn",        'w' },
	{ "put",         'p' },
	{ "spec999",     'S' },
	{ "setlevel",    's' },
	{ "levlist",     'l' },
	{ "readconfig",  'G' },
	{ "lock",        'K' },
	{ "shuffle",     'f' },
	{ "swap",        'W' },
	{ "restart",     'r' },
	{ "map",         'M' },
	{ "nextmap",     'n' },
	{ "cancelvote",  'c' },
	{ "passvote",    'V' },
	{ "rename",      'R' },
	/* phase 2: letters chosen from the ones still free, with a
	 * mnemonic where possible (F finger, sE en, A dmin chat, T ell the
	 * admins = report) */
	{ "finger",      'F' },
	{ "seen",        'E' },
	{ "adminchat",   'A' },
	{ "report",      'T' },
	/* v0.13.0 fun commands: letters that were still free, mnemonic
	 * where possible (L launch, o thrOw, j "jolt" for pip, O pOp,
	 * U "burn", D "drop" grenades for lol, x/y slap/fling). */
	{ "slap",        'x' },
	{ "fling",       'y' },
	{ "launch",      'L' },
	{ "throw",       'o' },
	{ "pip",         'j' },
	{ "pop",         'O' },
	{ "burn",        'U' },
	{ "lol",         'D' },
	/* v0.14.0: letters still free; X = crossed swords (war),
	 * N = iNsanity. */
	{ "war",         'X' },
	{ "insanity",    'N' },
	/* v0.14.0 Omni-bot control: 'I' as in "AI players" - the
	 * upper-case sibling of 'i' (listplayers, the human players), in
	 * the spirit of b/B, k/K, s/S above. Still free before this. */
	{ "bot",         'I' },
	/* v0.16.0: letters still free. d = "display" (banners are
	 * messages displayed to everybody), C = "configure levels". */
	{ "banner",      'd' },
	{ "leveledit",   'C' },
	{ "immune",      '!' }
};

const char *vg_Admin_PermName(int perm)
{
	return (perm >= 0 && perm < VG_PERM_COUNT) ? vg_admin_perms[perm].name : NULL;
}

char vg_Admin_PermLetter(int perm)
{
	return (perm >= 0 && perm < VG_PERM_COUNT) ? vg_admin_perms[perm].letter : 0;
}

int vg_Admin_PermByName(const char *name)
{
	int i;

	if (!name)
	{
		return -1;
	}
	for (i = 0; i < VG_PERM_COUNT; i++)
	{
		if (!vg_admin_stricmp(name, vg_admin_perms[i].name))
		{
			return i;
		}
	}
	return -1;
}

int vg_Admin_PermByLetter(char letter)
{
	int i;

	for (i = 0; i < VG_PERM_COUNT; i++)
	{
		if (vg_admin_perms[i].letter == letter)
		{
			return i;
		}
	}
	return -1;
}

int vg_Admin_PermInStar(int perm)
{
	/* v0.16.0: LEVELEDIT joins IMMUNE outside of '*' - see its comment
	 * in g_vg_admin_core.h. */
	return perm >= 0 && perm < VG_PERM_COUNT && perm != VG_PERM_IMMUNE && perm != VG_PERM_LEVELEDIT;
}

/* Grant (value 1) or remove (value 0) everything '*' stands for. */
static void vg_admin_setAll(unsigned char perms[VG_PERM_COUNT], unsigned char value)
{
	int p;

	for (p = 0; p < VG_PERM_COUNT; p++)
	{
		if (vg_Admin_PermInStar(p))
		{
			perms[p] = value;
		}
	}
}

/* Remember the first unknown token for the caller's message. */
static void vg_admin_noteBad(int *unknown, char *bad, int badSize, const char *tok)
{
	if (!*unknown && bad && badSize > 0)
	{
		vg_admin_copy(bad, tok, badSize);
	}
	(*unknown)++;
}

int vg_Admin_ParseFlags(const char *letters, const char *flags, unsigned char perms[VG_PERM_COUNT], char *bad, int badSize)
{
	char          tok[64];
	int           unknown = 0;
	int           i;
	unsigned char value;

	for (i = 0; i < VG_PERM_COUNT; i++)
	{
		perms[i] = 0;
	}
	if (bad && badSize > 0)
	{
		bad[0] = '\0';
	}

	/* 1. letters */
	value = 1;
	for (; letters && *letters; letters++)
	{
		int p;

		if (vg_admin_isBlank(*letters))
		{
			continue;
		}
		if (*letters == '-')
		{
			value = 0;   /* everything after a '-' is removed */
			continue;
		}
		if (*letters == '*')
		{
			vg_admin_setAll(perms, value);
			continue;
		}
		p = vg_Admin_PermByLetter(*letters);
		if (p < 0)
		{
			tok[0] = *letters;
			tok[1] = '\0';
			vg_admin_noteBad(&unknown, bad, badSize, tok);
			continue;
		}
		perms[p] = value;
	}

	/* 2. flags (names) */
	while (flags && *flags)
	{
		int        n = 0;
		int        p;
		const char *t;

		while (vg_admin_isBlank(*flags) || *flags == ',')
		{
			flags++;
		}
		if (!*flags)
		{
			break;
		}
		while (*flags && !vg_admin_isBlank(*flags) && *flags != ',')
		{
			if (n < (int)sizeof(tok) - 1)
			{
				tok[n++] = *flags;
			}
			flags++;
		}
		tok[n] = '\0';

		t     = tok;
		value = 1;
		/* "-name" removes. A lone "-" is just an unknown token. */
		if (tok[0] == '-' && tok[1])
		{
			value = 0;
			t     = tok + 1;
		}
		if (!strcmp(t, "*"))
		{
			vg_admin_setAll(perms, value);
			continue;
		}
		p = vg_Admin_PermByName(t);
		if (p < 0)
		{
			vg_admin_noteBad(&unknown, bad, badSize, tok);
			continue;
		}
		perms[p] = value;
	}
	return unknown;
}

void vg_Admin_FormatPerms(const unsigned char perms[VG_PERM_COUNT], char *out, int size)
{
	int i;

	if (size <= 0)
	{
		return;
	}
	out[0] = '\0';
	for (i = 0; i < VG_PERM_COUNT; i++)
	{
		if (perms[i])
		{
			if (out[0])
			{
				vg_admin_append(out, " ", size);
			}
			vg_admin_append(out, vg_admin_perms[i].name, size);
		}
	}
}

void vg_Admin_FlagsFromPerms(const unsigned char perms[VG_PERM_COUNT], char *out, int size)
{
	int i;
	int lenList = 0;   /* length of the plain name list      */
	int lenStar = 1;   /* length of "* -missing ... extras"   */

	if (size <= 0)
	{
		return;
	}
	/* Two ways to write the same set; take the shorter one. Why: the
	 * names of all permissions together are longer than the "flags ="
	 * buffer (VG_ADMIN_FLAGS_MAX), so "everything but burn" written as
	 * a plain list would be CUT and silently lose permissions. The
	 * shorter of the two forms is at most about half of all names, far
	 * inside the buffer. Ties go to the "*" form: a level that had
	 * nearly everything keeps getting new permissions of later
	 * versions, like the shipped defaults do. */
	for (i = 0; i < VG_PERM_COUNT; i++)
	{
		int l = (int)strlen(vg_admin_perms[i].name) + 1;

		if (perms[i])
		{
			lenList += l;
		}
		if (vg_Admin_PermInStar(i) ? !perms[i] : perms[i])
		{
			lenStar += l + (vg_Admin_PermInStar(i) ? 1 : 0);
		}
	}
	out[0] = '\0';
	if (lenList < lenStar)
	{
		vg_Admin_FormatPerms(perms, out, size);
		return;
	}
	vg_admin_append(out, "*", size);
	for (i = 0; i < VG_PERM_COUNT; i++)
	{
		if (vg_Admin_PermInStar(i) && !perms[i])
		{
			vg_admin_append(out, " -", size);
			vg_admin_append(out, vg_admin_perms[i].name, size);
		}
		else if (!vg_Admin_PermInStar(i) && perms[i])
		{
			vg_admin_append(out, " ", size);
			vg_admin_append(out, vg_admin_perms[i].name, size);
		}
	}
}

void vg_Admin_PermLetters(const unsigned char perms[VG_PERM_COUNT], char *out, int size)
{
	int i;
	int n = 0;

	if (size <= 0)
	{
		return;
	}
	for (i = 0; i < VG_PERM_COUNT && n < size - 1; i++)
	{
		if (perms[i])
		{
			out[n++] = vg_admin_perms[i].letter;
		}
	}
	if (n == 0 && size >= 2)
	{
		out[n++] = '-';
	}
	out[n] = '\0';
}

/* ------------------------------------------------------------------ */
/* Text helpers                                                        */
/* ------------------------------------------------------------------ */

void vg_Admin_Sanitize(const char *in, char *out, int size)
{
	int  n = 0;
	char tmp[VG_ADMIN_LINE_MAX];

	if (size <= 0)
	{
		return;
	}
	if (!in)
	{
		out[0] = '\0';
		return;
	}
	/* Work in a local buffer so in and out may be the same string. */
	for (; *in && n < (int)sizeof(tmp) - 1 && n < size - 1; in++)
	{
		unsigned char c = (unsigned char)*in;

		if (c == '"')
		{
			c = '\'';   /* would end the quoted server command          */
		}
		else if (c == ';')
		{
			c = ',';    /* command separator of the console             */
		}
		else if (c == '\\')
		{
			c = '/';    /* info-string separator and escape character   */
		}
		else if (c < 0x20 || c == 0x7f)
		{
			c = ' ';    /* line breaks would forge log/database lines   */
		}
		tmp[n++] = (char)c;
	}
	tmp[n] = '\0';
	vg_admin_copy(out, vg_admin_trim(tmp), size);
}

void vg_Admin_CleanName(const char *in, char *out, int size)
{
	char tmp[VG_ADMIN_LINE_MAX];
	int  n = 0;

	if (size <= 0)
	{
		return;
	}
	if (!in)
	{
		out[0] = '\0';
		return;
	}
	for (; *in && n < (int)sizeof(tmp) - 1; in++)
	{
		/* ET color code: '^' followed by any character except NUL;
		 * the renderer swallows both characters, so dropping both
		 * gives the name as players read it. */
		if (*in == '^' && in[1])
		{
			in++;
			continue;
		}
		tmp[n++] = vg_admin_lower(*in);
	}
	tmp[n] = '\0';
	vg_Admin_Sanitize(tmp, out, size);
}

int vg_Admin_ParseInt(const char *s, int *out)
{
	return vg_admin_parseInt(s, out);
}

int vg_Admin_IdValid(const char *id)
{
	int i;

	if (!id)
	{
		return 0;
	}
	for (i = 0; i < VG_ADMIN_ID_LEN; i++)
	{
		char c = id[i];

		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
		{
			return 0;
		}
	}
	return id[VG_ADMIN_ID_LEN] == '\0';
}

void vg_Admin_ShortId(const char *id, char out[VG_ADMIN_SHORTID_LEN + 1])
{
	if (!vg_Admin_IdValid(id))
	{
		vg_admin_copy(out, "-", VG_ADMIN_SHORTID_LEN + 1);
		return;
	}
	vg_admin_copy(out, id, VG_ADMIN_SHORTID_LEN + 1);
}

int vg_Admin_ParseDuration(const char *s, int *secs)
{
	long total = 0;

	if (!s || !*s)
	{
		return -1;
	}
	if (!vg_admin_stricmp(s, "perm") || !vg_admin_stricmp(s, "permanent") || !strcmp(s, "0"))
	{
		*secs = 0;
		return 1;
	}
	while (*s)
	{
		long v = 0;
		long mult;
		int  digits = 0;

		while (vg_admin_isDigit(*s))
		{
			/* Pre-checked like vg_admin_parseInt: no overflow even
			 * with a 32-bit long. */
			if (v > (VG_ADMIN_DURATION_MAX - (*s - '0')) / 10)
			{
				return -1;
			}
			v = v * 10 + (*s - '0');
			s++;
			digits++;
		}
		/* Every group needs digits AND a unit: "7" and "m" alone are
		 * both invalid (see the header for why). */
		if (!digits || !*s)
		{
			return -1;
		}
		switch (vg_admin_lower(*s))
		{
		case 's': mult = 1; break;
		case 'm': mult = 60; break;
		case 'h': mult = 3600; break;
		case 'd': mult = 86400; break;
		case 'w': mult = 604800; break;
		default:
			return -1;
		}
		s++;
		/* Checked before multiplying so the product cannot overflow a
		 * 32-bit long (v <= DURATION_MAX, mult <= 604800 would). */
		if (v > VG_ADMIN_DURATION_MAX / mult)
		{
			return -1;
		}
		total += v * mult;
		if (total > VG_ADMIN_DURATION_MAX)
		{
			return -1;
		}
	}
	if (total <= 0)
	{
		return -1;   /* "0m" is not a duration; "0"/"perm" is handled above */
	}
	*secs = (int)total;
	return 0;
}

void vg_Admin_FormatDuration(int secs, char *out, int size)
{
	static const struct
	{
		int  len;
		char unit;
	} units[] =
	{
		{ 604800, 'w' }, { 86400, 'd' }, { 3600, 'h' }, { 60, 'm' }, { 1, 's' }
	};
	int i;
	int shown = 0;

	if (size <= 0)
	{
		return;
	}
	out[0] = '\0';
	if (secs <= 0)
	{
		vg_admin_copy(out, "permanent", size);
		return;
	}
	for (i = 0; i < (int)(sizeof(units) / sizeof(units[0])) && shown < 2; i++)
	{
		int v = secs / units[i].len;

		if (v > 0)
		{
			char u[2];

			if (shown)
			{
				vg_admin_append(out, " ", size);
			}
			vg_admin_appendInt(out, v, size);
			u[0] = units[i].unit;
			u[1] = '\0';
			vg_admin_append(out, u, size);
			secs -= v * units[i].len;
			shown++;
		}
		else if (shown)
		{
			/* Stop after the first gap: "1w 3h" would hide that the
			 * days are zero, "1w" is the honest rounding. */
			break;
		}
	}
}

void vg_Admin_FormatGreeting(const char *tmpl, const char *name, const char *levelName, char *out, int size)
{
	char tmp[VG_ADMIN_LINE_MAX];
	int  n = 0;

	if (size <= 0)
	{
		return;
	}
	tmp[0] = '\0';
	if (tmpl)
	{
		while (*tmpl && n < (int)sizeof(tmp) - 1)
		{
			const char *ins = NULL;

			if (tmpl[0] == '[' && tmpl[1] && tmpl[2] == ']')
			{
				if (tmpl[1] == 'n')
				{
					ins = name ? name : "";
				}
				else if (tmpl[1] == 'l')
				{
					ins = levelName ? levelName : "";
				}
			}
			if (ins)
			{
				for (; *ins && n < (int)sizeof(tmp) - 1; ins++)
				{
					tmp[n++] = *ins;
				}
				tmpl += 3;
				continue;
			}
			tmp[n++] = *tmpl++;
		}
		tmp[n] = '\0';
	}
	vg_Admin_Sanitize(tmp, out, size);
}

/* Whether name ends in ext (case-insensitive, ext includes the dot). */
static int vg_admin_hasExt(const char *name, const char *ext)
{
	const char *dot = strrchr(name, '.');

	return dot && !vg_admin_stricmp(dot, ext);
}

int vg_Admin_SafeFileName(const char *name)
{
	const char *c;
	int        len;

	if (!name)
	{
		return 0;
	}
	len = (int)strlen(name);
	if (len < 1 || len > 63)
	{
		return 0;
	}
	/* No absolute paths, no hidden/relative starts, no parent dirs. */
	if (name[0] == '/' || name[0] == '.' || strstr(name, ".."))
	{
		return 0;
	}
	for (c = name; *c; c++)
	{
		char ch = *c;

		if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || vg_admin_isDigit(ch)
		      || ch == '_' || ch == '.' || ch == '-' || ch == '/'))
		{
			return 0;
		}
	}
	if (name[len - 1] == '/')
	{
		return 0;
	}
	/* The engine aborts the whole server (Com_Error ERR_FATAL in
	 * FS_CheckFilenameIsMutable) when asked to write a library or pk3,
	 * so such names must never reach trap_FS_FOpenFile. */
	if (vg_admin_hasExt(name, ".pk3") || vg_admin_hasExt(name, ".so") || vg_admin_hasExt(name, ".dll")
	    || vg_admin_hasExt(name, ".dylib") || vg_admin_hasExt(name, ".exe"))
	{
		return 0;
	}
	return 1;
}

int vg_Admin_ValidMapName(const char *name)
{
	const char *c;
	int        len;

	if (!name)
	{
		return 0;
	}
	len = (int)strlen(name);
	if (len < 1 || len > 63)
	{
		return 0;
	}
	for (c = name; *c; c++)
	{
		char ch = *c;

		if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || vg_admin_isDigit(ch) || ch == '_' || ch == '-'))
		{
			return 0;
		}
	}
	return 1;
}

/* ------------------------------------------------------------------ */
/* Command line                                                        */
/* ------------------------------------------------------------------ */

int vg_Admin_Tokenize(const char *text, vg_admin_args_t *a)
{
	const char *p;

	a->argc = 0;
	vg_admin_copy(a->line, text ? text : "", sizeof(a->line));
	p = a->line;

	while (a->argc < VG_ADMIN_MAX_ARGS)
	{
		int n = 0;

		while (vg_admin_isBlank(*p))
		{
			p++;
		}
		if (!*p)
		{
			break;
		}
		a->start[a->argc] = (int)(p - a->line);
		if (*p == '"')
		{
			p++;
			while (*p && *p != '"')
			{
				if (n < VG_ADMIN_ARG_MAX - 1)
				{
					a->argv[a->argc][n++] = *p;
				}
				p++;
			}
			if (*p == '"')
			{
				p++;
			}
		}
		else
		{
			while (*p && !vg_admin_isBlank(*p))
			{
				if (n < VG_ADMIN_ARG_MAX - 1)
				{
					a->argv[a->argc][n++] = *p;
				}
				p++;
			}
		}
		a->argv[a->argc][n] = '\0';
		a->argc++;
	}

	if (a->argc > 0)
	{
		char *cmd = a->argv[0];
		int  i;

		if (cmd[0] == '!')
		{
			memmove(cmd, cmd + 1, strlen(cmd));
		}
		for (i = 0; cmd[i]; i++)
		{
			cmd[i] = vg_admin_lower(cmd[i]);
		}
	}
	return a->argc;
}

const char *vg_Admin_ArgsRest(const vg_admin_args_t *a, int i)
{
	if (i < 0 || i >= a->argc)
	{
		return "";
	}
	return a->line + a->start[i];
}

/* ------------------------------------------------------------------ */
/* Targets, protection, rate limit                                     */
/* ------------------------------------------------------------------ */

int vg_Admin_MatchTarget(const char *arg, const vg_admin_cand_t *cands, int n, int *matches, int maxMatches)
{
	int  i;
	int  count = 0;
	char want[VG_ADMIN_LINE_MAX];

	if (!arg || !*arg || n <= 0)
	{
		return 0;
	}

	/* 1. Slot number. */
	{
		const char *c = arg;

		while (vg_admin_isDigit(*c))
		{
			c++;
		}
		if (!*c)
		{
			int slot;

			if (vg_admin_parseInt(arg, &slot) < 0)
			{
				return 0;
			}
			for (i = 0; i < n; i++)
			{
				if (cands[i].slot == slot)
				{
					if (maxMatches > 0)
					{
						matches[0] = slot;
					}
					return 1;
				}
			}
			return 0;
		}
	}

	/* 2. Short id: '#' and at least 4 hex digits. Fewer digits would
	 * match too many players to be useful. */
	if (arg[0] == '#')
	{
		const char *h = arg + 1;
		int        len = (int)strlen(h);
		int        ok  = len >= 4 && len <= VG_ADMIN_ID_LEN;
		int        k;

		for (k = 0; ok && k < len; k++)
		{
			ok = vg_admin_isHex(h[k]);
		}
		if (ok)
		{
			for (i = 0; i < n; i++)
			{
				const char *id = cands[i].id;

				if (!id || !vg_Admin_IdValid(id))
				{
					continue;
				}
				for (k = 0; k < len; k++)
				{
					if (vg_admin_lower(h[k]) != id[k])
					{
						break;
					}
				}
				if (k == len)
				{
					if (count < maxMatches)
					{
						matches[count] = cands[i].slot;
					}
					count++;
				}
			}
			return count;
		}
		/* Not a valid short id: fall through and treat it as a name
		 * (names may start with '#'). */
	}

	/* 3. Name. */
	vg_Admin_CleanName(arg, want, sizeof(want));
	if (!want[0])
	{
		return 0;
	}
	/* Exact matches first: "bob" must hit "Bob" even if "Bobby" is on
	 * the server too. */
	for (i = 0; i < n; i++)
	{
		char have[VG_ADMIN_LINE_MAX];

		vg_Admin_CleanName(cands[i].name, have, sizeof(have));
		if (!strcmp(have, want))
		{
			if (count < maxMatches)
			{
				matches[count] = cands[i].slot;
			}
			count++;
		}
	}
	if (count > 0)
	{
		return count;
	}
	for (i = 0; i < n; i++)
	{
		char have[VG_ADMIN_LINE_MAX];

		vg_Admin_CleanName(cands[i].name, have, sizeof(have));
		if (strstr(have, want))
		{
			if (count < maxMatches)
			{
				matches[count] = cands[i].slot;
			}
			count++;
		}
	}
	return count;
}

int vg_Admin_CanTarget(int actorLevel, int actorIsConsole, int targetLevel, int targetImmune)
{
	if (actorIsConsole)
	{
		return 1;
	}
	if (targetImmune)
	{
		return 0;
	}
	return actorLevel > targetLevel;
}

int vg_Admin_PutAllowed(int targetIsBot, char team)
{
	/* Only the bot -> spectators move is refused; see the header for
	 * why stock Omni-bot cannot cope with a spectator bot. */
	if (targetIsBot && team == 's')
	{
		return 0;
	}
	return 1;
}

int vg_Admin_SetLevelAllowed(int actorLevel, int actorIsConsole, int targetLevel, int targetImmune, int newLevel)
{
	if (newLevel < 0 || newLevel > VG_ADMIN_LEVEL_MAX)
	{
		return 0;
	}
	if (actorIsConsole)
	{
		return 1;
	}
	if (!vg_Admin_CanTarget(actorLevel, 0, targetLevel, targetImmune))
	{
		return 0;
	}
	return newLevel < actorLevel;
}

int vg_Admin_RateCheck(vg_admin_rate_t *r, int nowMs)
{
	int i;
	int k = 0;

	/* Drop stamps that left the window (also stamps "from the future",
	 * which appear when level.time restarts at a map change). */
	for (i = 0; i < r->n; i++)
	{
		int age = nowMs - r->stamp[i];

		if (age >= 0 && age < VG_ADMIN_RATE_WINDOW_MS)
		{
			r->stamp[k++] = r->stamp[i];
		}
	}
	r->n = k;
	if (r->n >= VG_ADMIN_RATE_COUNT)
	{
		return 0;
	}
	r->stamp[r->n++] = nowMs;
	return 1;
}

/* ------------------------------------------------------------------ */
/* Database model                                                      */
/* ------------------------------------------------------------------ */

void vg_AdminDB_ClearData(vg_admin_db_t *db)
{
	db->numAdmins  = 0;
	db->numBans    = 0;
	db->numMutes   = 0;
	db->numWarns   = 0;
	db->numPlayers = 0;
	db->nextBanNum = 1;
}

void vg_AdminDB_ClearLevels(vg_admin_db_t *db)
{
	db->numLevels = 0;
}

void vg_AdminDB_Clear(vg_admin_db_t *db)
{
	vg_AdminDB_ClearLevels(db);
	vg_AdminDB_ClearData(db);
}

/* Insert or replace a level, kept sorted by number (so !levlist and
 * the written file are in order without a sort step). */
static int vg_admin_putLevel(vg_admin_db_t *db, const vg_admin_level_t *l)
{
	int i = vg_AdminDB_FindLevel(db, l->level);
	int j;

	if (i >= 0)
	{
		db->levels[i] = *l;
		return 0;
	}
	if (db->numLevels >= VG_ADMIN_MAX_LEVELS)
	{
		return -1;
	}
	for (i = 0; i < db->numLevels && db->levels[i].level < l->level; i++)
	{
	}
	for (j = db->numLevels; j > i; j--)
	{
		db->levels[j] = db->levels[j - 1];
	}
	db->levels[i] = *l;
	db->numLevels++;
	return 0;
}

static void vg_admin_defLevel(vg_admin_db_t *db, int level, const char *name, const char *greeting, const char *flags)
{
	vg_admin_level_t l;

	/* The defaults use names only (flags); letters stays empty. */
	memset(&l, 0, sizeof(l));
	l.level = level;
	vg_admin_copy(l.name, name, sizeof(l.name));
	vg_admin_copy(l.greeting, greeting, sizeof(l.greeting));
	vg_admin_copy(l.flags, flags, sizeof(l.flags));
	vg_Admin_ParseFlags(l.letters, l.flags, l.perms, NULL, 0);
	vg_admin_putLevel(db, &l);
}

void vg_AdminDB_DefaultLevels(vg_admin_db_t *db)
{
	/* Mirrors the table in docs/ADMIN.md ("Default levels"). Each level
	 * repeats the lower levels' flags instead of inheriting them:
	 * levels are independent in the file format (an admin can give a
	 * level 1 something level 2 lacks), so the defaults show that. */
	vg_AdminDB_ClearLevels(db);
	/* Phase 2: "report" is for everybody (a player must be able to
	 * call an admin), "seen" from Regular on (harmless: names and a
	 * date), "finger" and "adminchat" from Moderator on (finger shows
	 * warnings and aliases; adminchat also receives the reports). */
	vg_admin_defLevel(db, 0, "Guest", "",
	                  "help admintest time report");
	vg_admin_defLevel(db, 1, "Regular", "",
	                  "help admintest time report listplayers seen");
	vg_admin_defLevel(db, 2, "Moderator", "^3Moderator ^7[n] ^3has connected",
	                  "help admintest time report listplayers seen kick mute warn put spec999 showbans "
	                  "finger adminchat");
	vg_admin_defLevel(db, 3, "Admin", "^3Admin ^7[n] ^3has connected",
	                  "help admintest time report listplayers seen kick mute warn put spec999 showbans "
	                  "finger adminchat "
	                  "ban unban lock shuffle swap restart map nextmap cancelvote passvote rename levlist");
	vg_admin_defLevel(db, 4, "Senior Admin", "^3Senior Admin ^7[n] ^3has connected",
	                  "*");
	/* v0.16.0: "leveledit" (editing the levels themselves) only for
	 * the top level - it is not part of "*", see g_vg_admin_core.h. */
	vg_admin_defLevel(db, 5, "Server Owner", "^3Server Owner ^7[n] ^3has connected",
	                  "* immune leveledit");
}

int vg_AdminDB_FindLevel(const vg_admin_db_t *db, int level)
{
	int i;

	for (i = 0; i < db->numLevels; i++)
	{
		if (db->levels[i].level == level)
		{
			return i;
		}
	}
	return -1;
}

int vg_AdminDB_LevelHasPerm(const vg_admin_db_t *db, int level, int perm)
{
	int i;

	if (perm < 0 || perm >= VG_PERM_COUNT)
	{
		return 0;
	}
	i = vg_AdminDB_FindLevel(db, level);
	return i >= 0 && db->levels[i].perms[perm];
}

int vg_AdminDB_FindAdmin(const vg_admin_db_t *db, const char *id)
{
	int i;

	if (!vg_Admin_IdValid(id))
	{
		return -1;
	}
	for (i = 0; i < db->numAdmins; i++)
	{
		if (!strcmp(db->admins[i].id, id))
		{
			return i;
		}
	}
	return -1;
}

int vg_AdminDB_LevelOf(const vg_admin_db_t *db, const char *id)
{
	int i = vg_AdminDB_FindAdmin(db, id);

	return i >= 0 ? db->admins[i].level : 0;
}

static void vg_admin_removeAdmin(vg_admin_db_t *db, int i)
{
	for (; i < db->numAdmins - 1; i++)
	{
		db->admins[i] = db->admins[i + 1];
	}
	db->numAdmins--;
}

int vg_AdminDB_SetLevel(vg_admin_db_t *db, const char *id, const char *name, int level, const char *by, int now)
{
	int             i;
	vg_admin_user_t *u;

	if (!vg_Admin_IdValid(id) || level < 0 || level > VG_ADMIN_LEVEL_MAX)
	{
		return -1;
	}
	i = vg_AdminDB_FindAdmin(db, id);
	if (level == 0)
	{
		if (i >= 0)
		{
			vg_admin_removeAdmin(db, i);
		}
		return 0;
	}
	if (i < 0)
	{
		if (db->numAdmins >= VG_ADMIN_MAX_ADMINS)
		{
			return -1;
		}
		i = db->numAdmins++;
		memset(&db->admins[i], 0, sizeof(db->admins[i]));
		vg_admin_copy(db->admins[i].id, id, sizeof(db->admins[i].id));
	}
	u = &db->admins[i];
	vg_Admin_Sanitize(name, u->name, sizeof(u->name));
	vg_Admin_Sanitize(by, u->by, sizeof(u->by));
	u->level   = level;
	u->created = now;
	return 0;
}

int vg_AdminDB_TouchName(vg_admin_db_t *db, const char *id, const char *name)
{
	int  i = vg_AdminDB_FindAdmin(db, id);
	char clean[VG_ADMIN_NAME_MAX];

	if (i < 0)
	{
		return 0;
	}
	vg_Admin_Sanitize(name, clean, sizeof(clean));
	if (!strcmp(clean, db->admins[i].name))
	{
		return 0;
	}
	vg_admin_copy(db->admins[i].name, clean, sizeof(db->admins[i].name));
	return 1;
}

/* Fill a record from caller values (everything sanitised). */
static void vg_admin_fillRec(vg_admin_rec_t *r, const char *id, const char *name, const char *reason, const char *by, int now, int expires)
{
	memset(r, 0, sizeof(*r));
	vg_admin_copy(r->id, id, sizeof(r->id));
	vg_Admin_Sanitize(name, r->name, sizeof(r->name));
	vg_Admin_Sanitize(reason, r->reason, sizeof(r->reason));
	vg_Admin_Sanitize(by, r->by, sizeof(r->by));
	r->created = now;
	r->expires = expires;
}

static int vg_admin_active(const vg_admin_rec_t *r, int now)
{
	return r->expires == 0 || r->expires > now;
}

int vg_AdminDB_FindBan(const vg_admin_db_t *db, const char *id, int now)
{
	int i;

	if (!vg_Admin_IdValid(id))
	{
		return -1;
	}
	for (i = 0; i < db->numBans; i++)
	{
		if (!strcmp(db->bans[i].id, id) && vg_admin_active(&db->bans[i], now))
		{
			return i;
		}
	}
	return -1;
}

int vg_AdminDB_FindBanNum(const vg_admin_db_t *db, int num)
{
	int i;

	for (i = 0; i < db->numBans; i++)
	{
		if (db->bans[i].num == num)
		{
			return i;
		}
	}
	return -1;
}

int vg_AdminDB_AddBan(vg_admin_db_t *db, const char *id, const char *name, const char *reason, const char *by, int now, int expires)
{
	int i;
	int num;

	if (!vg_Admin_IdValid(id))
	{
		return -1;
	}
	/* Replace any ban of the same id (active or not): one record per
	 * player keeps !showbans readable and !unban unambiguous. */
	for (i = 0; i < db->numBans; i++)
	{
		if (!strcmp(db->bans[i].id, id))
		{
			break;
		}
	}
	if (i < db->numBans)
	{
		num = db->bans[i].num;
	}
	else
	{
		if (db->numBans >= VG_ADMIN_MAX_BANS)
		{
			return -1;
		}
		i   = db->numBans++;
		num = db->nextBanNum++;
	}
	vg_admin_fillRec(&db->bans[i], id, name, reason, by, now, expires);
	db->bans[i].num = num;
	return num;
}

void vg_AdminDB_RemoveBan(vg_admin_db_t *db, int i)
{
	if (i < 0 || i >= db->numBans)
	{
		return;
	}
	for (; i < db->numBans - 1; i++)
	{
		db->bans[i] = db->bans[i + 1];
	}
	db->numBans--;
}

int vg_AdminDB_SetMute(vg_admin_db_t *db, const char *id, const char *name, const char *reason, const char *by, int now, int expires)
{
	int i;

	if (!vg_Admin_IdValid(id))
	{
		return -1;
	}
	for (i = 0; i < db->numMutes; i++)
	{
		if (!strcmp(db->mutes[i].id, id))
		{
			break;
		}
	}
	if (i == db->numMutes)
	{
		if (db->numMutes >= VG_ADMIN_MAX_MUTES)
		{
			return -1;
		}
		db->numMutes++;
	}
	vg_admin_fillRec(&db->mutes[i], id, name, reason, by, now, expires);
	return 0;
}

int vg_AdminDB_FindMute(const vg_admin_db_t *db, const char *id, int now)
{
	int i;

	if (!vg_Admin_IdValid(id))
	{
		return -1;
	}
	for (i = 0; i < db->numMutes; i++)
	{
		if (!strcmp(db->mutes[i].id, id) && vg_admin_active(&db->mutes[i], now))
		{
			return i;
		}
	}
	return -1;
}

int vg_AdminDB_RemoveMute(vg_admin_db_t *db, const char *id)
{
	int i;

	for (i = 0; i < db->numMutes; i++)
	{
		if (!strcmp(db->mutes[i].id, id))
		{
			for (; i < db->numMutes - 1; i++)
			{
				db->mutes[i] = db->mutes[i + 1];
			}
			db->numMutes--;
			return 1;
		}
	}
	return 0;
}

int vg_AdminDB_AddWarn(vg_admin_db_t *db, const char *id, const char *name, const char *reason, const char *by, int now)
{
	if (!vg_Admin_IdValid(id))
	{
		return -1;
	}
	if (db->numWarns >= VG_ADMIN_MAX_WARNS)
	{
		int i;

		/* Records are appended in time order, so index 0 is oldest. */
		for (i = 0; i < db->numWarns - 1; i++)
		{
			db->warns[i] = db->warns[i + 1];
		}
		db->numWarns--;
	}
	vg_admin_fillRec(&db->warns[db->numWarns++], id, name, reason, by, now, 0);
	return 0;
}

int vg_AdminDB_CountWarns(const vg_admin_db_t *db, const char *id, int now, int expireSecs)
{
	int i;
	int n = 0;

	for (i = 0; i < db->numWarns; i++)
	{
		if (!strcmp(db->warns[i].id, id) && (expireSecs <= 0 || now - db->warns[i].created < expireSecs))
		{
			n++;
		}
	}
	return n;
}

int vg_AdminDB_ClearWarns(vg_admin_db_t *db, const char *id)
{
	int i;
	int k = 0;
	int removed;

	for (i = 0; i < db->numWarns; i++)
	{
		if (strcmp(db->warns[i].id, id))
		{
			db->warns[k++] = db->warns[i];
		}
	}
	removed      = db->numWarns - k;
	db->numWarns = k;
	return removed;
}

/* Compact a record table, keeping entries for which keep() says 1. */
static int vg_admin_pruneTable(vg_admin_rec_t *t, int *n, int now, int expireSecs, int isWarn)
{
	int i;
	int k = 0;
	int removed;

	for (i = 0; i < *n; i++)
	{
		int keep;

		if (isWarn)
		{
			keep = expireSecs <= 0 || now - t[i].created < expireSecs;
		}
		else
		{
			keep = vg_admin_active(&t[i], now);
		}
		if (keep)
		{
			t[k++] = t[i];
		}
	}
	removed = *n - k;
	*n      = k;
	return removed;
}

int vg_AdminDB_Prune(vg_admin_db_t *db, int now, int expireSecs)
{
	int removed = 0;

	removed += vg_admin_pruneTable(db->bans, &db->numBans, now, 0, 0);
	removed += vg_admin_pruneTable(db->mutes, &db->numMutes, now, 0, 0);
	removed += vg_admin_pruneTable(db->warns, &db->numWarns, now, expireSecs, 1);
	return removed;
}

/* ------------------------------------------------------------------ */
/* Text format: parser                                                 */
/* ------------------------------------------------------------------ */

static void vg_admin_error(vg_admin_parser_t *p, const char *msg)
{
	if (!p->errors)
	{
		p->firstError[0] = '\0';
		vg_admin_append(p->firstError, "line ", sizeof(p->firstError));
		vg_admin_appendInt(p->firstError, p->lineNo, sizeof(p->firstError));
		vg_admin_append(p->firstError, ": ", sizeof(p->firstError));
		vg_admin_append(p->firstError, msg, sizeof(p->firstError));
	}
	p->errors++;
}

/* Store the record collected so far (if any) and close it. */
static void vg_admin_commit(vg_admin_db_t *db, vg_admin_parser_t *p)
{
	if (!p->open)
	{
		return;
	}
	p->open = 0;

	switch (p->section)
	{
	case VG_ADMIN_SEC_LEVEL:
	{
		char bad[64];

		if (!p->haveLevel)
		{
			vg_admin_error(p, "[level] without a valid 'level =' dropped");
			return;
		}
		if (vg_Admin_ParseFlags(p->lvl.letters, p->lvl.flags, p->lvl.perms, bad, sizeof(bad)) > 0)
		{
			/* Kept (the known flags apply); only reported. */
			vg_admin_error(p, "unknown permission in letters/flags (ignored)");
		}
		if (vg_AdminDB_FindLevel(db, p->lvl.level) >= 0)
		{
			vg_admin_error(p, "duplicate level, the later one wins");
		}
		if (vg_admin_putLevel(db, &p->lvl) < 0)
		{
			vg_admin_error(p, "too many levels, record dropped");
		}
		return;
	}
	case VG_ADMIN_SEC_ADMIN:
		if (!vg_Admin_IdValid(p->usr.id) || p->usr.level < 0 || p->usr.level > VG_ADMIN_LEVEL_MAX)
		{
			vg_admin_error(p, "[admin] without a valid id/level dropped");
			return;
		}
		if (p->usr.level == 0)
		{
			return;   /* level 0 is the default; nothing to keep */
		}
		{
			int i = vg_AdminDB_FindAdmin(db, p->usr.id);

			if (i < 0)
			{
				if (db->numAdmins >= VG_ADMIN_MAX_ADMINS)
				{
					vg_admin_error(p, "too many admins, record dropped");
					return;
				}
				i = db->numAdmins++;
			}
			db->admins[i] = p->usr;
		}
		return;
	case VG_ADMIN_SEC_BAN:
		if (!vg_Admin_IdValid(p->rec.id))
		{
			vg_admin_error(p, "[ban] without a valid id dropped");
			return;
		}
		if (db->numBans >= VG_ADMIN_MAX_BANS)
		{
			vg_admin_error(p, "too many bans, record dropped");
			return;
		}
		/* A missing, invalid or duplicate number is repaired with a
		 * fresh one rather than dropping the ban: losing a ban is
		 * worse than renumbering it. */
		if (p->rec.num <= 0 || vg_AdminDB_FindBanNum(db, p->rec.num) >= 0)
		{
			p->rec.num = 0;
		}
		db->bans[db->numBans++] = p->rec;
		if (p->rec.num >= db->nextBanNum)
		{
			db->nextBanNum = p->rec.num + 1;
		}
		return;
	case VG_ADMIN_SEC_MUTE:
	case VG_ADMIN_SEC_WARN:
	{
		vg_admin_rec_t *t;
		int            *n;
		int            max;

		if (!vg_Admin_IdValid(p->rec.id))
		{
			vg_admin_error(p, "[mute]/[warn] without a valid id dropped");
			return;
		}
		if (p->section == VG_ADMIN_SEC_MUTE)
		{
			t   = db->mutes;
			n   = &db->numMutes;
			max = VG_ADMIN_MAX_MUTES;
		}
		else
		{
			t   = db->warns;
			n   = &db->numWarns;
			max = VG_ADMIN_MAX_WARNS;
		}
		if (*n >= max)
		{
			vg_admin_error(p, "too many mutes/warnings, record dropped");
			return;
		}
		t[(*n)++] = p->rec;
		return;
	}
	case VG_ADMIN_SEC_PLAYER:
	{
		int i;

		if (!vg_Admin_IdValid(p->pl.id))
		{
			vg_admin_error(p, "[player] without a valid id dropped");
			return;
		}
		/* A duplicate id (hand edit) replaces the earlier record. */
		i = vg_AdminDB_FindPlayer(db, p->pl.id);
		if (i < 0)
		{
			if (db->numPlayers >= VG_ADMIN_MAX_PLAYERS)
			{
				vg_admin_error(p, "too many [player] records, record dropped");
				return;
			}
			i = db->numPlayers++;
		}
		if (p->pl.last < p->pl.first)
		{
			p->pl.last = p->pl.first;   /* repair, not worth an error */
		}
		db->players[i] = p->pl;
		return;
	}
	default:
		return;
	}
}

void vg_AdminDB_ParseBegin(vg_admin_parser_t *p)
{
	memset(p, 0, sizeof(*p));
}

/* Store one "key = value" into the open record. */
static void vg_admin_setKey(vg_admin_parser_t *p, const char *key, const char *value)
{
	int v;

	switch (p->section)
	{
	case VG_ADMIN_SEC_LEVEL:
		if (!strcmp(key, "level"))
		{
			if (vg_admin_parseInt(value, &v) == 0 && v >= 0 && v <= VG_ADMIN_LEVEL_MAX)
			{
				p->lvl.level  = v;
				p->haveLevel  = 1;
			}
			else
			{
				vg_admin_error(p, "invalid level number");
			}
		}
		else if (!strcmp(key, "name"))
		{
			vg_Admin_Sanitize(value, p->lvl.name, sizeof(p->lvl.name));
		}
		else if (!strcmp(key, "greeting"))
		{
			vg_Admin_Sanitize(value, p->lvl.greeting, sizeof(p->lvl.greeting));
		}
		else if (!strcmp(key, "flags"))
		{
			vg_Admin_Sanitize(value, p->lvl.flags, sizeof(p->lvl.flags));
		}
		else if (!strcmp(key, "letters"))
		{
			vg_Admin_Sanitize(value, p->lvl.letters, sizeof(p->lvl.letters));
		}
		return;
	case VG_ADMIN_SEC_ADMIN:
		if (!strcmp(key, "id"))
		{
			vg_admin_copy(p->usr.id, value, sizeof(p->usr.id));
		}
		else if (!strcmp(key, "name"))
		{
			vg_Admin_Sanitize(value, p->usr.name, sizeof(p->usr.name));
		}
		else if (!strcmp(key, "level"))
		{
			if (vg_admin_parseInt(value, &v) == 0)
			{
				p->usr.level = v;
			}
			else
			{
				p->usr.level = -1;   /* makes the record invalid */
			}
		}
		else if (!strcmp(key, "by"))
		{
			vg_Admin_Sanitize(value, p->usr.by, sizeof(p->usr.by));
		}
		else if (!strcmp(key, "created") && vg_admin_parseInt(value, &v) == 0)
		{
			p->usr.created = v;
		}
		return;
	case VG_ADMIN_SEC_BAN:
	case VG_ADMIN_SEC_MUTE:
	case VG_ADMIN_SEC_WARN:
		if (!strcmp(key, "id"))
		{
			vg_admin_copy(p->rec.id, value, sizeof(p->rec.id));
		}
		else if (!strcmp(key, "num") && vg_admin_parseInt(value, &v) == 0)
		{
			p->rec.num = v;
		}
		else if (!strcmp(key, "name"))
		{
			vg_Admin_Sanitize(value, p->rec.name, sizeof(p->rec.name));
		}
		else if (!strcmp(key, "reason"))
		{
			vg_Admin_Sanitize(value, p->rec.reason, sizeof(p->rec.reason));
		}
		else if (!strcmp(key, "by"))
		{
			vg_Admin_Sanitize(value, p->rec.by, sizeof(p->rec.by));
		}
		else if (!strcmp(key, "created") && vg_admin_parseInt(value, &v) == 0)
		{
			p->rec.created = v;
		}
		else if (!strcmp(key, "expires"))
		{
			if (vg_admin_parseInt(value, &v) == 0 && v >= 0)
			{
				p->rec.expires = v;
			}
			else
			{
				/* A corrupt end time must not turn into "permanent"
				 * (0) silently, nor be dropped: keep the record and
				 * make it expire now, then report it. */
				p->rec.expires = 1;
				vg_admin_error(p, "invalid expires, record treated as expired");
			}
		}
		return;
	case VG_ADMIN_SEC_PLAYER:
		if (!strcmp(key, "id"))
		{
			vg_admin_copy(p->pl.id, value, sizeof(p->pl.id));
		}
		else if (!strcmp(key, "alias"))
		{
			/* Repeatable key, newest first as written; extra ones
			 * beyond VG_ADMIN_MAX_ALIASES are ignored (the oldest). */
			if (p->pl.numAliases < VG_ADMIN_MAX_ALIASES)
			{
				vg_Admin_Sanitize(value, p->pl.aliases[p->pl.numAliases], sizeof(p->pl.aliases[0]));
				if (p->pl.aliases[p->pl.numAliases][0])
				{
					p->pl.numAliases++;
				}
			}
		}
		else if (!strcmp(key, "first") && vg_admin_parseInt(value, &v) == 0 && v >= 0)
		{
			p->pl.first = v;
		}
		else if (!strcmp(key, "last") && vg_admin_parseInt(value, &v) == 0 && v >= 0)
		{
			p->pl.last = v;
		}
		return;
	default:
		return;
	}
}

void vg_AdminDB_ParseLine(vg_admin_db_t *db, vg_admin_parser_t *p, const char *line)
{
	char buf[VG_ADMIN_LINE_MAX];
	char *s;
	char *eq;

	p->lineNo++;
	vg_admin_copy(buf, line ? line : "", sizeof(buf));
	s = vg_admin_trim(buf);

	if (!*s || *s == '#')
	{
		return;   /* blank line or comment (also the version line) */
	}

	if (*s == '[')
	{
		char *end = strchr(s, ']');

		vg_admin_commit(db, p);
		if (!end)
		{
			vg_admin_error(p, "broken section header");
			p->section = VG_ADMIN_SEC_UNKNOWN;
			return;
		}
		*end = '\0';
		s++;
		if (!vg_admin_stricmp(s, "level"))
		{
			p->section = VG_ADMIN_SEC_LEVEL;
		}
		else if (!vg_admin_stricmp(s, "admin"))
		{
			p->section = VG_ADMIN_SEC_ADMIN;
		}
		else if (!vg_admin_stricmp(s, "ban"))
		{
			p->section = VG_ADMIN_SEC_BAN;
		}
		else if (!vg_admin_stricmp(s, "mute"))
		{
			p->section = VG_ADMIN_SEC_MUTE;
		}
		else if (!vg_admin_stricmp(s, "warn"))
		{
			p->section = VG_ADMIN_SEC_WARN;
		}
		else if (!vg_admin_stricmp(s, "player"))
		{
			p->section = VG_ADMIN_SEC_PLAYER;
		}
		else
		{
			/* Unknown section of a newer version: skip its keys
			 * quietly — that is what forward compatibility means. */
			p->section = VG_ADMIN_SEC_UNKNOWN;
			return;
		}
		p->open      = 1;
		p->haveLevel = 0;
		memset(&p->lvl, 0, sizeof(p->lvl));
		memset(&p->usr, 0, sizeof(p->usr));
		memset(&p->rec, 0, sizeof(p->rec));
		memset(&p->pl, 0, sizeof(p->pl));
		return;
	}

	eq = strchr(s, '=');
	if (!eq)
	{
		vg_admin_error(p, "line without '=' ignored");
		return;
	}
	if (!p->open)
	{
		if (p->section != VG_ADMIN_SEC_UNKNOWN)
		{
			vg_admin_error(p, "key outside of a section ignored");
		}
		return;
	}
	*eq = '\0';
	{
		char *key   = vg_admin_trim(s);
		char *value = vg_admin_trim(eq + 1);
		int  i;

		for (i = 0; key[i]; i++)
		{
			key[i] = vg_admin_lower(key[i]);
		}
		vg_admin_setKey(p, key, value);
	}
}

void vg_AdminDB_ParseEnd(vg_admin_db_t *db, vg_admin_parser_t *p)
{
	int i;

	vg_admin_commit(db, p);

	/* Give repaired bans (num 0) fresh numbers now that every valid
	 * number in the file is known. */
	for (i = 0; i < db->numBans; i++)
	{
		if (db->bans[i].num == 0)
		{
			db->bans[i].num = db->nextBanNum++;
		}
	}
}

int vg_AdminDB_ParseText(vg_admin_db_t *db, const char *text, vg_admin_parser_t *p)
{
	char line[VG_ADMIN_LINE_MAX];

	vg_AdminDB_ParseBegin(p);
	while (text && *text)
	{
		int n = 0;

		while (*text && *text != '\n')
		{
			if (n < (int)sizeof(line) - 1)
			{
				line[n++] = *text;
			}
			text++;
		}
		line[n] = '\0';
		if (*text == '\n')
		{
			text++;
		}
		vg_AdminDB_ParseLine(db, p, line);
	}
	vg_AdminDB_ParseEnd(db, p);
	return p->errors;
}

/* ------------------------------------------------------------------ */
/* Text format: writers                                                */
/* ------------------------------------------------------------------ */

static void vg_admin_kv(vg_admin_writefn_t fn, void *ctx, const char *key, const char *value)
{
	char line[VG_ADMIN_LINE_MAX];

	line[0] = '\0';
	vg_admin_append(line, key, sizeof(line));
	vg_admin_append(line, " = ", sizeof(line));
	vg_admin_append(line, value, sizeof(line));
	vg_admin_append(line, "\n", sizeof(line));
	fn(ctx, line);
}

static void vg_admin_kvInt(vg_admin_writefn_t fn, void *ctx, const char *key, int value)
{
	char num[16];

	num[0] = '\0';
	vg_admin_appendInt(num, value, sizeof(num));
	vg_admin_kv(fn, ctx, key, num);
}

static void vg_admin_writeRec(vg_admin_writefn_t fn, void *ctx, const char *section, const vg_admin_rec_t *r, int withNum, int withExpires)
{
	fn(ctx, "\n");
	fn(ctx, section);
	if (withNum)
	{
		vg_admin_kvInt(fn, ctx, "num", r->num);
	}
	vg_admin_kv(fn, ctx, "id", r->id);
	vg_admin_kv(fn, ctx, "name", r->name);
	vg_admin_kv(fn, ctx, "reason", r->reason);
	vg_admin_kv(fn, ctx, "by", r->by);
	vg_admin_kvInt(fn, ctx, "created", r->created);
	if (withExpires)
	{
		vg_admin_kvInt(fn, ctx, "expires", r->expires);
	}
}

void vg_AdminDB_WriteData(const vg_admin_db_t *db, vg_admin_writefn_t fn, void *ctx)
{
	int i;

	fn(ctx, "# vg_admindb 1\n");
	fn(ctx, "# VanguardMod admin database: admins, local bans, mutes, warnings,\n");
	fn(ctx, "# name history ([player]: hashed id, names, first/last visit; no IPs).\n");
	fn(ctx, "# Written by the server on every change (docs/ADMIN.md). Edit only\n");
	fn(ctx, "# while the server is stopped, or run !readconfig right after.\n");
	fn(ctx, "# Times are Unix seconds (UTC); expires = 0 means permanent.\n");

	for (i = 0; i < db->numAdmins; i++)
	{
		const vg_admin_user_t *u = &db->admins[i];

		fn(ctx, "\n");
		fn(ctx, "[admin]\n");
		vg_admin_kv(fn, ctx, "id", u->id);
		vg_admin_kv(fn, ctx, "name", u->name);
		vg_admin_kvInt(fn, ctx, "level", u->level);
		vg_admin_kv(fn, ctx, "by", u->by);
		vg_admin_kvInt(fn, ctx, "created", u->created);
	}
	for (i = 0; i < db->numBans; i++)
	{
		vg_admin_writeRec(fn, ctx, "[ban]\n", &db->bans[i], 1, 1);
	}
	for (i = 0; i < db->numMutes; i++)
	{
		vg_admin_writeRec(fn, ctx, "[mute]\n", &db->mutes[i], 0, 1);
	}
	for (i = 0; i < db->numWarns; i++)
	{
		vg_admin_writeRec(fn, ctx, "[warn]\n", &db->warns[i], 0, 0);
	}
	/* Name history last: it is the largest and least important part,
	 * so the records an admin edits by hand stay at the top. Older
	 * mod versions skip the unknown [player] section when reading. */
	for (i = 0; i < db->numPlayers; i++)
	{
		const vg_admin_player_t *pl = &db->players[i];
		int                     a;

		fn(ctx, "\n");
		fn(ctx, "[player]\n");
		vg_admin_kv(fn, ctx, "id", pl->id);
		vg_admin_kvInt(fn, ctx, "first", pl->first);
		vg_admin_kvInt(fn, ctx, "last", pl->last);
		for (a = 0; a < pl->numAliases; a++)
		{
			vg_admin_kv(fn, ctx, "alias", pl->aliases[a]);
		}
	}
}

void vg_AdminDB_WriteLevels(const vg_admin_db_t *db, vg_admin_writefn_t fn, void *ctx)
{
	int i;

	fn(ctx, "# vg_adminlevels 1\n");
	fn(ctx, "# VanguardMod admin levels (docs/ADMIN.md). Edit freely, then run\n");
	fn(ctx, "# !readconfig or change the map. letters: one letter per permission;\n");
	/* v0.16.0: '*' leaves out leveledit too (vg_Admin_PermInStar). */
	fn(ctx, "# flags: permission names. '*' = everything except immune and\n");
	fn(ctx, "# leveledit, '-name' (or '-' before letters) removes. [n] in a\n");
	fn(ctx, "# greeting is the player's name, [l] the level name. Permission\n");
	fn(ctx, "# table: docs/ADMIN.md.\n");

	for (i = 0; i < db->numLevels; i++)
	{
		const vg_admin_level_t *l = &db->levels[i];

		fn(ctx, "\n");
		fn(ctx, "[level]\n");
		vg_admin_kvInt(fn, ctx, "level", l->level);
		vg_admin_kv(fn, ctx, "name", l->name);
		vg_admin_kv(fn, ctx, "greeting", l->greeting);
		vg_admin_kv(fn, ctx, "letters", l->letters);
		vg_admin_kv(fn, ctx, "flags", l->flags);
	}
}

/* ------------------------------------------------------------------ */
/* Name history (phase 2)                                              */
/* ------------------------------------------------------------------ */

int vg_AdminDB_FindPlayer(const vg_admin_db_t *db, const char *id)
{
	int i;

	if (!vg_Admin_IdValid(id))
	{
		return -1;
	}
	for (i = 0; i < db->numPlayers; i++)
	{
		if (!strcmp(db->players[i].id, id))
		{
			return i;
		}
	}
	return -1;
}

int vg_AdminDB_TouchPlayer(vg_admin_db_t *db, const char *id, const char *name, int now)
{
	int               i;
	int               a;
	int               result = 1;
	vg_admin_player_t *pl;
	char              disp[VG_ADMIN_NAME_MAX];
	char              clean[VG_ADMIN_NAME_MAX];

	if (!vg_Admin_IdValid(id))
	{
		return 0;
	}
	vg_Admin_Sanitize(name ? name : "", disp, sizeof(disp));
	vg_Admin_CleanName(disp, clean, sizeof(clean));

	i = vg_AdminDB_FindPlayer(db, id);
	if (i < 0)
	{
		if (db->numPlayers < VG_ADMIN_MAX_PLAYERS)
		{
			i = db->numPlayers++;
		}
		else
		{
			/* Full: reuse the record seen longest ago. */
			int j;

			i = 0;
			for (j = 1; j < db->numPlayers; j++)
			{
				if (db->players[j].last < db->players[i].last)
				{
					i = j;
				}
			}
		}
		memset(&db->players[i], 0, sizeof(db->players[i]));
		vg_admin_copy(db->players[i].id, id, sizeof(db->players[i].id));
		db->players[i].first = now;
		result               = 2;
	}
	pl       = &db->players[i];
	pl->last = now;

	if (!clean[0])
	{
		return result;   /* an empty/invisible name is no alias */
	}

	/* Same name (by its clean form) already known: move it to the
	 * front and keep the newest spelling. */
	for (a = 0; a < pl->numAliases; a++)
	{
		char c2[VG_ADMIN_NAME_MAX];

		vg_Admin_CleanName(pl->aliases[a], c2, sizeof(c2));
		if (!strcmp(c2, clean))
		{
			break;
		}
	}
	if (a == 0 && pl->numAliases > 0)
	{
		vg_admin_copy(pl->aliases[0], disp, sizeof(pl->aliases[0]));
		return result;
	}
	if (a >= pl->numAliases)
	{
		/* New alias: the oldest falls off when the list is full. */
		if (pl->numAliases < VG_ADMIN_MAX_ALIASES)
		{
			pl->numAliases++;
		}
		a      = pl->numAliases - 1;
		result = 2;
	}
	for (; a > 0; a--)
	{
		vg_admin_copy(pl->aliases[a], pl->aliases[a - 1], sizeof(pl->aliases[a]));
	}
	vg_admin_copy(pl->aliases[0], disp, sizeof(pl->aliases[0]));
	return result;
}

int vg_AdminDB_PruneHistory(vg_admin_db_t *db, int now, int expireSecs)
{
	int i;
	int k = 0;
	int removed;

	if (expireSecs <= 0)
	{
		return 0;
	}
	for (i = 0; i < db->numPlayers; i++)
	{
		if (now - db->players[i].last < expireSecs)
		{
			if (k != i)
			{
				db->players[k] = db->players[i];
			}
			k++;
		}
	}
	removed        = db->numPlayers - k;
	db->numPlayers = k;
	return removed;
}

/* Collect one candidate id for vg_AdminDB_FindIdPrefix: counts it once
 * (an identity appears in several tables) and keeps the first. */
static void vg_admin_prefixHit(const char *id, const char *prefix, int plen, char first[VG_ADMIN_ID_LEN + 1], char second[VG_ADMIN_ID_LEN + 1], int *count)
{
	if (strncmp(id, prefix, (size_t)plen) != 0 || !vg_Admin_IdValid(id))
	{
		return;
	}
	if (*count >= 1 && !strcmp(first, id))
	{
		return;
	}
	if (*count >= 2 && !strcmp(second, id))
	{
		return;
	}
	if (*count == 0)
	{
		vg_admin_copy(first, id, VG_ADMIN_ID_LEN + 1);
	}
	else if (*count == 1)
	{
		vg_admin_copy(second, id, VG_ADMIN_ID_LEN + 1);
	}
	/* From the third distinct id on only "ambiguous" matters; a
	 * third id equal to one already counted after the second can be
	 * counted twice, which still reads as "more than one". */
	(*count)++;
}

int vg_AdminDB_FindIdPrefix(const vg_admin_db_t *db, const char *prefix, char idOut[VG_ADMIN_ID_LEN + 1])
{
	char pre[VG_ADMIN_ID_LEN + 1];
	char second[VG_ADMIN_ID_LEN + 1];
	int  plen  = 0;
	int  count = 0;
	int  i;

	idOut[0]  = '\0';
	second[0] = '\0';
	if (!prefix)
	{
		return 0;
	}
	if (*prefix == '#')
	{
		prefix++;
	}
	/* Hex only, folded to lower case (ids are stored lower-case, an
	 * admin may type "#1A2B3C4D"). */
	for (; prefix[plen]; plen++)
	{
		char c = vg_admin_lower(prefix[plen]);

		if (plen >= VG_ADMIN_ID_LEN || !vg_admin_isHex(c))
		{
			return 0;
		}
		pre[plen] = c;
	}
	pre[plen] = '\0';
	if (plen < VG_ADMIN_OFFLINE_ID_MIN)
	{
		return 0;
	}

	for (i = 0; i < db->numPlayers; i++)
	{
		vg_admin_prefixHit(db->players[i].id, pre, plen, idOut, second, &count);
	}
	for (i = 0; i < db->numAdmins; i++)
	{
		vg_admin_prefixHit(db->admins[i].id, pre, plen, idOut, second, &count);
	}
	for (i = 0; i < db->numBans; i++)
	{
		vg_admin_prefixHit(db->bans[i].id, pre, plen, idOut, second, &count);
	}
	for (i = 0; i < db->numMutes; i++)
	{
		vg_admin_prefixHit(db->mutes[i].id, pre, plen, idOut, second, &count);
	}
	for (i = 0; i < db->numWarns; i++)
	{
		vg_admin_prefixHit(db->warns[i].id, pre, plen, idOut, second, &count);
	}
	/* A full 64-digit id that is stored nowhere is still a valid
	 * target for an offline ban (e.g. copied from the website or from
	 * another server's log): it names exactly one identity. */
	if (count == 0 && plen == VG_ADMIN_ID_LEN)
	{
		vg_admin_copy(idOut, pre, VG_ADMIN_ID_LEN + 1);
		count = 1;
	}
	return count;
}

/* 1 if the clean form of hay contains the (already clean) needle. */
static int vg_admin_cleanContains(const char *hay, const char *needle)
{
	char c[VG_ADMIN_NAME_MAX];

	vg_Admin_CleanName(hay, c, sizeof(c));
	return strstr(c, needle) != NULL;
}

int vg_AdminDB_SearchName(const vg_admin_db_t *db, const char *name, int *matches, int maxMatches)
{
	char needle[VG_ADMIN_NAME_MAX];
	int  count = 0;
	int  i;

	vg_Admin_CleanName(name ? name : "", needle, sizeof(needle));
	if (!needle[0])
	{
		return 0;
	}
	for (i = 0; i < db->numPlayers; i++)
	{
		int a;
		int hit = 0;

		for (a = 0; a < db->players[i].numAliases && !hit; a++)
		{
			hit = vg_admin_cleanContains(db->players[i].aliases[a], needle);
		}
		if (!hit)
		{
			continue;
		}
		/* Insertion into the result list, newest visit first. */
		if (count < maxMatches)
		{
			int k = count;

			while (k > 0 && db->players[matches[k - 1]].last < db->players[i].last)
			{
				matches[k] = matches[k - 1];
				k--;
			}
			matches[k] = i;
		}
		else if (maxMatches > 0 && db->players[matches[maxMatches - 1]].last < db->players[i].last)
		{
			int k = maxMatches - 1;

			while (k > 0 && db->players[matches[k - 1]].last < db->players[i].last)
			{
				matches[k] = matches[k - 1];
				k--;
			}
			matches[k] = i;
		}
		count++;
	}
	return count;
}

/* Newest record of id in a record table (by created), or NULL. */
static const vg_admin_rec_t *vg_admin_newestRec(const vg_admin_rec_t *t, int n, const char *id)
{
	const vg_admin_rec_t *best = NULL;
	int                  i;

	for (i = 0; i < n; i++)
	{
		if (!strcmp(t[i].id, id) && t[i].name[0] && (!best || t[i].created >= best->created))
		{
			best = &t[i];
		}
	}
	return best;
}

const char *vg_AdminDB_KnownName(const vg_admin_db_t *db, const char *id)
{
	int                  i;
	const vg_admin_rec_t *r;

	if (!vg_Admin_IdValid(id))
	{
		return "";
	}
	i = vg_AdminDB_FindPlayer(db, id);
	if (i >= 0 && db->players[i].numAliases > 0)
	{
		return db->players[i].aliases[0];
	}
	i = vg_AdminDB_FindAdmin(db, id);
	if (i >= 0 && db->admins[i].name[0])
	{
		return db->admins[i].name;
	}
	if ((r = vg_admin_newestRec(db->bans, db->numBans, id)) != NULL
	    || (r = vg_admin_newestRec(db->mutes, db->numMutes, id)) != NULL
	    || (r = vg_admin_newestRec(db->warns, db->numWarns, id)) != NULL)
	{
		return r->name;
	}
	return "";
}

/* ------------------------------------------------------------------ */
/* Level editor (v0.16.0)                                              */
/* ------------------------------------------------------------------ */

/* The rules are listed in g_vg_admin_core.h ("Level editor"). Every
 * function checks ALL rules that apply to it, in the order of that
 * list, and changes nothing unless every check passed. */

int vg_AdminLvl_Top(const vg_admin_db_t *db)
{
	/* db->levels is kept sorted by number (vg_admin_putLevel). */
	return db->numLevels > 0 ? db->levels[db->numLevels - 1].level : -1;
}

int vg_AdminLvl_CountAdmins(const vg_admin_db_t *db, int level)
{
	int i;
	int n = 0;

	for (i = 0; i < db->numAdmins; i++)
	{
		if (db->admins[i].level == level)
		{
			n++;
		}
	}
	return n;
}

int vg_AdminLvl_CanEdit(const vg_admin_actor_t *a, int level)
{
	return a && (a->isConsole || level < a->level);
}

int vg_AdminLvl_GrantOk(const vg_admin_actor_t *a, const unsigned char oldp[VG_PERM_COUNT], const unsigned char newp[VG_PERM_COUNT], int *badPerm)
{
	int i;

	if (badPerm)
	{
		*badPerm = -1;
	}
	if (!a)
	{
		return 0;
	}
	if (a->isConsole)
	{
		return 1;
	}
	for (i = 0; i < VG_PERM_COUNT; i++)
	{
		/* Only NEW grants count: a permission the level already had
		 * may stay even if the actor lacks it (he may still remove
		 * it). */
		if (newp[i] && !oldp[i] && !(a->perms && a->perms[i]))
		{
			if (badPerm)
			{
				*badPerm = i;
			}
			return 0;
		}
	}
	return 1;
}

int vg_AdminLvl_Add(vg_admin_db_t *db, const vg_admin_actor_t *a, int level, const char *name)
{
	vg_admin_level_t l;
	char             nm[VG_ADMIN_LEVELNAME_MAX];

	if (level < 0 || level > VG_ADMIN_LEVEL_MAX)
	{
		return VG_LVLERR_RANGE;
	}
	if (!vg_AdminLvl_CanEdit(a, level))
	{
		return VG_LVLERR_RANK;
	}
	if (vg_AdminDB_FindLevel(db, level) >= 0)
	{
		return VG_LVLERR_EXISTS;
	}
	vg_Admin_Sanitize(name ? name : "", nm, sizeof(nm));
	if (!nm[0])
	{
		return VG_LVLERR_NAME;
	}
	if (db->numLevels >= VG_ADMIN_MAX_LEVELS)
	{
		return VG_LVLERR_FULL;
	}
	/* A new level starts with nothing: the safe default, and the GRANT
	 * rule then applies to everything the actor adds afterwards. */
	memset(&l, 0, sizeof(l));
	l.level = level;
	vg_admin_copy(l.name, nm, sizeof(l.name));
	return vg_admin_putLevel(db, &l) == 0 ? VG_LVLERR_OK : VG_LVLERR_FULL;
}

int vg_AdminLvl_Delete(vg_admin_db_t *db, const vg_admin_actor_t *a, int level)
{
	int i = vg_AdminDB_FindLevel(db, level);

	if (i < 0)
	{
		return VG_LVLERR_NOTFOUND;
	}
	if (!vg_AdminLvl_CanEdit(a, level))
	{
		return VG_LVLERR_RANK;
	}
	/* Rule 3 only while somebody holds the top level: an empty top
	 * level (e.g. a level 7 added by mistake from the console) locks
	 * nobody out and must stay removable. */
	if (level == vg_AdminLvl_Top(db) && vg_AdminLvl_CountAdmins(db, level) > 0)
	{
		return VG_LVLERR_TOP;
	}
	if (level == 0)
	{
		return VG_LVLERR_ZERO;
	}
	if (vg_AdminLvl_CountAdmins(db, level) > 0)
	{
		return VG_LVLERR_INUSE;
	}
	for (; i < db->numLevels - 1; i++)
	{
		db->levels[i] = db->levels[i + 1];
	}
	db->numLevels--;
	return VG_LVLERR_OK;
}

int vg_AdminLvl_Rename(vg_admin_db_t *db, const vg_admin_actor_t *a, int level, const char *name)
{
	int  i = vg_AdminDB_FindLevel(db, level);
	char nm[VG_ADMIN_LEVELNAME_MAX];

	if (i < 0)
	{
		return VG_LVLERR_NOTFOUND;
	}
	if (!vg_AdminLvl_CanEdit(a, level))
	{
		return VG_LVLERR_RANK;
	}
	vg_Admin_Sanitize(name ? name : "", nm, sizeof(nm));
	if (!nm[0])
	{
		return VG_LVLERR_NAME;
	}
	vg_admin_copy(db->levels[i].name, nm, sizeof(db->levels[i].name));
	return VG_LVLERR_OK;
}

int vg_AdminLvl_SetGreeting(vg_admin_db_t *db, const vg_admin_actor_t *a, int level, const char *greeting)
{
	int i = vg_AdminDB_FindLevel(db, level);

	if (i < 0)
	{
		return VG_LVLERR_NOTFOUND;
	}
	if (!vg_AdminLvl_CanEdit(a, level))
	{
		return VG_LVLERR_RANK;
	}
	vg_Admin_Sanitize(greeting ? greeting : "", db->levels[i].greeting, sizeof(db->levels[i].greeting));
	return VG_LVLERR_OK;
}

int vg_AdminLvl_SetPerms(vg_admin_db_t *db, const vg_admin_actor_t *a, int level, const unsigned char newp[VG_PERM_COUNT], int *badPerm)
{
	int              i = vg_AdminDB_FindLevel(db, level);
	int              p;
	vg_admin_level_t *l;

	if (badPerm)
	{
		*badPerm = -1;
	}
	if (i < 0)
	{
		return VG_LVLERR_NOTFOUND;
	}
	if (!vg_AdminLvl_CanEdit(a, level))
	{
		return VG_LVLERR_RANK;
	}
	l = &db->levels[i];
	if (!vg_AdminLvl_GrantOk(a, l->perms, newp, badPerm))
	{
		return VG_LVLERR_GRANT;
	}
	if (level == vg_AdminLvl_Top(db) && vg_AdminLvl_CountAdmins(db, level) > 0)
	{
		/* Rule 3: the owner's level may gain, never lose (while an
		 * admin holds it - see vg_AdminLvl_Delete). */
		for (p = 0; p < VG_PERM_COUNT; p++)
		{
			if (l->perms[p] && !newp[p])
			{
				if (badPerm)
				{
					*badPerm = p;
				}
				return VG_LVLERR_TOP;
			}
		}
	}
	/* Stored as names only: letters cleared, flags rebuilt, then
	 * parsed back so perms is exactly what the file will say. */
	l->letters[0] = '\0';
	vg_Admin_FlagsFromPerms(newp, l->flags, sizeof(l->flags));
	vg_Admin_ParseFlags(l->letters, l->flags, l->perms, NULL, 0);
	return VG_LVLERR_OK;
}

/* ------------------------------------------------------------------ */
/* !bot: Omni-bot control (v0.14.0)                                    */
/* ------------------------------------------------------------------ */

/* Word tables of the parser: every accepted word maps to one integer.
 * Lists, not "starts with" matching: "a" must not silently mean
 * "allies" when an admin meant "axis" (or "auto"). */
typedef struct
{
	const char *word;
	int        value;
} vg_admin_botword_t;

static const vg_admin_botword_t vg_admin_botSubs[] =
{
	{ "status",       VG_BOT_STATUS     },
	{ "add",          VG_BOT_ADD        },
	{ "kick",         VG_BOT_KICK       },
	{ "kickall",      VG_BOT_KICKALL    },
	{ "minbots",      VG_BOT_MINBOTS    },
	{ "min",          VG_BOT_MINBOTS    },
	{ "maxbots",      VG_BOT_MAXBOTS    },
	{ "max",          VG_BOT_MAXBOTS    },
	{ "difficulty",   VG_BOT_DIFFICULTY },
	{ "diff",         VG_BOT_DIFFICULTY },
	{ "moveskill",    VG_BOT_MOVESKILL  },
	{ "balance",      VG_BOT_BALANCE    },
	{ "balanceteams", VG_BOT_BALANCE    },
	{ "versus",       VG_BOT_VERSUS     },
	{ "vs",           VG_BOT_VERSUS     },
	{ NULL,           0                 }
};

/* Teams. "auto" only makes sense for add; versus refuses it (see
 * vg_Admin_BotParse). r/b and red/blue: the !put words admins know. */
static const vg_admin_botword_t vg_admin_botTeams[] =
{
	{ "auto",   VG_BOT_TEAM_AUTO   },
	{ "any",    VG_BOT_TEAM_AUTO   },
	{ "0",      VG_BOT_TEAM_AUTO   },
	{ "axis",   VG_BOT_TEAM_AXIS   },
	{ "r",      VG_BOT_TEAM_AXIS   },
	{ "red",    VG_BOT_TEAM_AXIS   },
	{ "1",      VG_BOT_TEAM_AXIS   },
	{ "allies", VG_BOT_TEAM_ALLIES },
	{ "b",      VG_BOT_TEAM_ALLIES },
	{ "blue",   VG_BOT_TEAM_ALLIES },
	{ "2",      VG_BOT_TEAM_ALLIES },
	{ NULL,     0                  }
};

/* Classes in Omni-bot's numbering (ET_CLASS_SOLDIER = 1 ...). The
 * one-letter forms are the class initials ET players use. */
static const vg_admin_botword_t vg_admin_botClasses[] =
{
	{ "any",       VG_BOT_CLASS_ANY },
	{ "random",    VG_BOT_CLASS_ANY },
	{ "0",         VG_BOT_CLASS_ANY },
	{ "soldier",   1 },
	{ "s",         1 },
	{ "1",         1 },
	{ "medic",     2 },
	{ "m",         2 },
	{ "2",         2 },
	{ "engineer",  3 },
	{ "engi",      3 },
	{ "e",         3 },
	{ "3",         3 },
	{ "fieldops",  4 },
	{ "fops",      4 },
	{ "f",         4 },
	{ "4",         4 },
	{ "covertops", 5 },
	{ "cvops",     5 },
	{ "c",         5 },
	{ "5",         5 },
	{ NULL,        0 }
};

static const vg_admin_botword_t vg_admin_botOnOff[] =
{
	{ "on",    1 },
	{ "1",     1 },
	{ "yes",   1 },
	{ "true",  1 },
	{ "off",   0 },
	{ "0",     0 },
	{ "no",    0 },
	{ "false", 0 },
	{ NULL,    0 }
};

/* Look a word up in a table: 0 and *value set, or -1. */
static int vg_admin_botWord(const vg_admin_botword_t *t, const char *w, int *value)
{
	for (; t->word; t++)
	{
		if (!vg_admin_stricmp(t->word, w))
		{
			*value = t->value;
			return 0;
		}
	}
	return -1;
}

/* Strict number of argument i, clamped into [lo, hi]. */
static int vg_admin_botNumber(const vg_admin_args_t *a, int i, int lo, int hi, vg_admin_botreq_t *r)
{
	int v;

	if (i >= a->argc)
	{
		return VG_BOTERR_MISSING;
	}
	if (vg_admin_parseInt(a->argv[i], &v) != 0)
	{
		return VG_BOTERR_NUMBER;
	}
	r->requested = v;
	r->value     = v < lo ? lo : (v > hi ? hi : v);
	r->clamped   = r->value != v;
	return VG_BOTERR_OK;
}

int vg_Admin_BotParse(const vg_admin_args_t *a, int first, int maxClients, vg_admin_botreq_t *r)
{
	int i = first + 1;   /* first argument after the subcommand */
	int maxBots;
	int err;

	memset(r, 0, sizeof(*r));
	r->sub       = VG_BOT_STATUS;
	r->targetArg = -1;

	/* "!bot" alone is the status: the harmless default, so a typo-free
	 * "what is going on" needs no subcommand. */
	if (first >= a->argc)
	{
		return VG_BOTERR_OK;
	}
	if (vg_admin_botWord(vg_admin_botSubs, a->argv[first], &r->sub) != 0)
	{
		r->sub = VG_BOT_INVALID;
		return VG_BOTERR_SUB;
	}

	/* Upper bound of the bot count. Omni-bot's server manager clamps
	 * MaxBots to MaxPlayers - 1 itself (server_manager.gm MinAndMaxBots);
	 * clamping here too means the reply names the value that really
	 * applies. A server with fewer than 2 slots has room for no bot. */
	maxBots = maxClients - 1;
	if (maxBots < 0)
	{
		maxBots = 0;
	}

	switch (r->sub)
	{
	case VG_BOT_STATUS:
	case VG_BOT_KICKALL:
		break;

	case VG_BOT_ADD:
		r->team = VG_BOT_TEAM_AUTO;
		r->cls  = VG_BOT_CLASS_ANY;
		if (i < a->argc)
		{
			if (vg_admin_botWord(vg_admin_botTeams, a->argv[i], &r->team) != 0)
			{
				return VG_BOTERR_TEAM;
			}
			i++;
		}
		if (i < a->argc)
		{
			if (vg_admin_botWord(vg_admin_botClasses, a->argv[i], &r->cls) != 0)
			{
				return VG_BOTERR_CLASS;
			}
			i++;
		}
		break;

	case VG_BOT_KICK:
		if (i >= a->argc)
		{
			return VG_BOTERR_MISSING;
		}
		/* Only the position is kept: the glue resolves the target with
		 * the normal matcher and puts the SLOT NUMBER into the console
		 * line, never the typed text. */
		r->targetArg = i++;
		break;

	case VG_BOT_MINBOTS:
	case VG_BOT_MAXBOTS:
		err = vg_admin_botNumber(a, i++, -1, maxBots, r);
		if (err != VG_BOTERR_OK)
		{
			return err;
		}
		break;

	case VG_BOT_DIFFICULTY:
		err = vg_admin_botNumber(a, i++, VG_BOT_DIFF_MIN, VG_BOT_DIFF_MAX, r);
		if (err != VG_BOTERR_OK)
		{
			return err;
		}
		break;

	case VG_BOT_MOVESKILL:
		err = vg_admin_botNumber(a, i++, VG_BOT_MOVE_MIN, VG_BOT_MOVE_MAX, r);
		if (err != VG_BOTERR_OK)
		{
			return err;
		}
		break;

	case VG_BOT_BALANCE:
		if (i >= a->argc)
		{
			return VG_BOTERR_MISSING;
		}
		if (vg_admin_botWord(vg_admin_botOnOff, a->argv[i++], &r->value) != 0)
		{
			return VG_BOTERR_ONOFF;
		}
		break;

	case VG_BOT_VERSUS:
	{
		int off;

		if (i >= a->argc)
		{
			return VG_BOTERR_MISSING;
		}
		/* "off" (or another off-word) ends the mode; otherwise a real
		 * team - "auto" is no bot team. */
		if (vg_admin_botWord(vg_admin_botOnOff, a->argv[i], &off) == 0 && off == 0)
		{
			r->team = 0;
			i++;
			break;
		}
		if (vg_admin_botWord(vg_admin_botTeams, a->argv[i], &r->team) != 0 || r->team == VG_BOT_TEAM_AUTO)
		{
			return VG_BOTERR_TEAM;
		}
		i++;
		r->value = VG_BOT_RATIO_DEFAULT;
		r->requested = VG_BOT_RATIO_DEFAULT;
		if (i < a->argc)
		{
			err = vg_admin_botNumber(a, i++, VG_BOT_RATIO_MIN, VG_BOT_RATIO_MAX, r);
			if (err != VG_BOTERR_OK)
			{
				return err;
			}
		}
		break;
	}

	default:
		r->sub = VG_BOT_INVALID;
		return VG_BOTERR_SUB;
	}

	/* Trailing words are an error, not ignored: "!bot add axis medic
	 * 5" probably meant something the parser cannot do. */
	if (i < a->argc)
	{
		return VG_BOTERR_EXTRA;
	}
	return VG_BOTERR_OK;
}

/* One console line "bot <word> [n ...]\n" from a word and up to three
 * integers (count = how many are used). */
static void vg_admin_botLine(char *out, int size, const char *word, int count, int v1, int v2, int v3)
{
	vg_admin_append(out, "bot ", size);
	vg_admin_append(out, word, size);
	if (count >= 1)
	{
		vg_admin_append(out, " ", size);
		vg_admin_appendInt(out, v1, size);
	}
	if (count >= 2)
	{
		vg_admin_append(out, " ", size);
		vg_admin_appendInt(out, v2, size);
	}
	if (count >= 3)
	{
		vg_admin_append(out, " ", size);
		vg_admin_appendInt(out, v3, size);
	}
	vg_admin_append(out, "\n", size);
}

int vg_Admin_BotConsole(const vg_admin_botreq_t *r, char *out, int size)
{
	/* The longest text (KICKALL) is 45 bytes; refuse a buffer that
	 * could truncate a line - a cut "bot minbots -1" would become
	 * "bot minbots -" or worse. */
	if (!out || size < 64)
	{
		return -1;
	}
	out[0] = '\0';

	switch (r->sub)
	{
	case VG_BOT_ADD:
		if (r->team < VG_BOT_TEAM_AUTO || r->team > VG_BOT_TEAM_ALLIES || r->cls < VG_BOT_CLASS_ANY || r->cls > VG_BOT_CLASS_MAX)
		{
			return -1;
		}
		/* Without team and class Omni-bot picks both itself (its
		 * OnBotAutoJoin balances the teams). With a class, team 0 is
		 * Omni-bot's "auto team" (verified on the rig: "addbot 0 3"
		 * joins the smaller team as an engineer). */
		if (r->team == VG_BOT_TEAM_AUTO && r->cls == VG_BOT_CLASS_ANY)
		{
			vg_admin_botLine(out, size, "addbot", 0, 0, 0, 0);
		}
		else
		{
			vg_admin_botLine(out, size, "addbot", 2, r->team, r->cls, 0);
		}
		return 0;

	case VG_BOT_KICK:
		/* 0..63 = MAX_CLIENTS; the glue has checked it is a bot. */
		if (r->value < 0 || r->value > 63)
		{
			return -1;
		}
		vg_admin_botLine(out, size, "kickbot", 1, r->value, 0, 0);
		return 0;

	case VG_BOT_KICKALL:
		/* "kickall" alone is undone within seconds: Omni-bot's server
		 * manager adds bots again up to minbots/maxbots. Switch both
		 * off first - the same sequence as the stock vote menu's
		 * KICK ALL BOTS (ui/ingame_vote_bot.menu). */
		vg_admin_botLine(out, size, "minbots", 1, -1, 0, 0);
		vg_admin_botLine(out, size, "maxbots", 1, -1, 0, 0);
		vg_admin_botLine(out, size, "kickall", 0, 0, 0, 0);
		return 0;

	case VG_BOT_MINBOTS:
	case VG_BOT_MAXBOTS:
		/* 63 = MAX_CLIENTS - 1, the hard ceiling whatever maxClients
		 * the parser was given. */
		if (r->value < -1 || r->value > 63)
		{
			return -1;
		}
		vg_admin_botLine(out, size, r->sub == VG_BOT_MINBOTS ? "minbots" : "maxbots", 1, r->value, 0, 0);
		return 0;

	case VG_BOT_DIFFICULTY:
		if (r->value < VG_BOT_DIFF_MIN || r->value > VG_BOT_DIFF_MAX)
		{
			return -1;
		}
		vg_admin_botLine(out, size, "difficulty", 1, r->value, 0, 0);
		return 0;

	case VG_BOT_MOVESKILL:
		if (r->value < VG_BOT_MOVE_MIN || r->value > VG_BOT_MOVE_MAX)
		{
			return -1;
		}
		vg_admin_botLine(out, size, "moveskill", 1, r->value, 0, 0);
		return 0;

	case VG_BOT_BALANCE:
		if (r->value != 0 && r->value != 1)
		{
			return -1;
		}
		vg_admin_botLine(out, size, "balanceteams", 1, r->value, 0, 0);
		return 0;

	case VG_BOT_VERSUS:
		if (r->team == 0)
		{
			vg_admin_botLine(out, size, "botwar", 1, -1, 0, 0);
			return 0;
		}
		if ((r->team != VG_BOT_TEAM_AXIS && r->team != VG_BOT_TEAM_ALLIES) || r->value < VG_BOT_RATIO_MIN || r->value > VG_BOT_RATIO_MAX)
		{
			return -1;
		}
		/* bot team, human team (the other one), bots per human */
		vg_admin_botLine(out, size, "botwar", 3, r->team, r->team == VG_BOT_TEAM_AXIS ? VG_BOT_TEAM_ALLIES : VG_BOT_TEAM_AXIS, r->value);
		return 0;

	default:
		return -1;   /* STATUS needs no console command; INVALID none */
	}
}

int vg_Admin_BotKickAllowed(int targetConnected, int targetIsBot)
{
	return targetConnected && targetIsBot ? 1 : 0;
}

int vg_Admin_BotParseState(const char *text, int vals[VG_BOT_STATE_FIELDS])
{
	int n = 0;

	if (!text)
	{
		return -1;
	}
	for (;;)
	{
		char tok[16];
		int  len = 0;

		while (vg_admin_isBlank(*text))
		{
			text++;
		}
		if (!*text)
		{
			break;
		}
		while (*text && !vg_admin_isBlank(*text))
		{
			if (len >= (int)sizeof(tok) - 1)
			{
				return -1;   /* no integer is that long */
			}
			tok[len++] = *text++;
		}
		tok[len] = '\0';
		if (n >= VG_BOT_STATE_FIELDS || vg_admin_parseInt(tok, &vals[n]) != 0)
		{
			return -1;
		}
		n++;
	}
	return n == VG_BOT_STATE_FIELDS ? 0 : -1;
}

int vg_Admin_BotEffectiveCount(int sub, int value, int curMin, int curMax)
{
	/* Same order of checks as the gm commands: Omni-bot compares with
	 * the OTHER value as it is now, not as it will be. */
	if (sub == VG_BOT_MINBOTS && value > curMax)
	{
		return curMax;
	}
	if (sub == VG_BOT_MAXBOTS && value < curMin)
	{
		return curMin;
	}
	return value;
}

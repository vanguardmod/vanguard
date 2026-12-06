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
 * g_vg_banner_core.c — SDK-free core of the server banners (v0.16.0).
 * See g_vg_banner_core.h for the model and the reasons; pinned by
 * tests/banners/test_vg_banner.c.
 */

#include <string.h>

#include "g_vg_banner_core.h"

/* ------------------------------------------------------------------ */
/* Small helpers (ASCII only, no <ctype.h>: the formats are ASCII)     */
/* ------------------------------------------------------------------ */

static int vg_bnr_lower(int c)
{
	return (c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c;
}

static int vg_bnr_stricmp(const char *a, const char *b)
{
	while (*a && *b)
	{
		int ca = vg_bnr_lower((unsigned char)*a);
		int cb = vg_bnr_lower((unsigned char)*b);

		if (ca != cb)
		{
			return ca - cb;
		}
		a++;
		b++;
	}
	return vg_bnr_lower((unsigned char)*a) - vg_bnr_lower((unsigned char)*b);
}

static int vg_bnr_isBlank(int c)
{
	return c == ' ' || c == '\t';
}

/* Bounded copy that always terminates. */
static void vg_bnr_copy(char *dst, const char *src, int size)
{
	int n = 0;

	if (size <= 0)
	{
		return;
	}
	if (src)
	{
		while (src[n] && n < size - 1)
		{
			dst[n] = src[n];
			n++;
		}
	}
	dst[n] = '\0';
}

/* Append src to dst (bounded). */
static void vg_bnr_append(char *dst, const char *src, int size)
{
	int n = (int)strlen(dst);

	while (src && *src && n < size - 1)
	{
		dst[n++] = *src++;
	}
	if (n < size)
	{
		dst[n] = '\0';
	}
}

static void vg_bnr_appendInt(char *dst, int v, int size)
{
	char         tmp[16];
	int          n   = 0;
	int          neg = v < 0;
	unsigned int u   = neg ? (unsigned int)(-(v + 1)) + 1u : (unsigned int)v;

	do
	{
		tmp[n++] = (char)('0' + (int)(u % 10u));
		u       /= 10u;
	}
	while (u && n < (int)sizeof(tmp) - 2);
	if (neg)
	{
		tmp[n++] = '-';
	}
	{
		char rev[16];
		int  i;

		for (i = 0; i < n; i++)
		{
			rev[i] = tmp[n - 1 - i];
		}
		rev[n] = '\0';
		vg_bnr_append(dst, rev, size);
	}
}

/* Strict decimal (optional '-', digits only, no overflow). */
static int vg_bnr_parseInt(const char *s, int *out)
{
	int  neg = 0;
	long v   = 0;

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
		if (*s < '0' || *s > '9')
		{
			return -1;
		}
		v = v * 10 + (*s - '0');
		if (v > 1000000000L)
		{
			return -1;
		}
	}
	*out = (int)(neg ? -v : v);
	return 0;
}

/* Remove leading/trailing blanks and a trailing '\r' in place. */
static char *vg_bnr_trim(char *s)
{
	int len;

	while (vg_bnr_isBlank((unsigned char)*s))
	{
		s++;
	}
	len = (int)strlen(s);
	while (len > 0 && (vg_bnr_isBlank((unsigned char)s[len - 1]) || s[len - 1] == '\r'))
	{
		s[--len] = '\0';
	}
	return s;
}

/* ------------------------------------------------------------------ */
/* Names                                                               */
/* ------------------------------------------------------------------ */

/* Position names in vg_banner_pos_t order, and the stock ETLegacy
 * server command each one uses. "vgcon" is VanguardMod's own: the
 * stock "print" also lands in the notify lines at the top left
 * (cgame CG_Printf "[cgnotify]"), so "console only" needs a command
 * whose handler prints with "[skipnotify]" (cg_servercmds.c). */
static const char *const vg_bnr_posNames[VG_BPOS_COUNT]    = { "chat", "center", "top", "popup", "console" };
static const char *const vg_bnr_posCommands[VG_BPOS_COUNT] = { "chat", "cp", "bp", "cpm", "vgcon" };
static const char *const vg_bnr_phaseNames[VG_BPHASE_COUNT] = { "any", "warmup", "match", "intermission" };
static const char *const vg_bnr_modeNames[VG_BMODE_COUNT]   = { "any", "cup", "fun" };
static const char *const vg_bnr_teamNames[VG_BTEAM_COUNT]   = { "any", "axis", "allies", "spectators" };

const char *vg_Banner_PosName(int pos)
{
	return (pos >= 0 && pos < VG_BPOS_COUNT) ? vg_bnr_posNames[pos] : "?";
}

const char *vg_Banner_PosCommand(int pos)
{
	return (pos >= 0 && pos < VG_BPOS_COUNT) ? vg_bnr_posCommands[pos] : NULL;
}

const char *vg_Banner_PhaseName(int phase)
{
	return (phase >= 0 && phase < VG_BPHASE_COUNT) ? vg_bnr_phaseNames[phase] : "?";
}

const char *vg_Banner_ModeName(int mode)
{
	return (mode >= 0 && mode < VG_BMODE_COUNT) ? vg_bnr_modeNames[mode] : "?";
}

const char *vg_Banner_TeamName(int team)
{
	return (team >= 0 && team < VG_BTEAM_COUNT) ? vg_bnr_teamNames[team] : "?";
}

/* Index of name in a table, or -1. */
static int vg_bnr_find(const char *const *table, int n, const char *name)
{
	int i;

	if (!name)
	{
		return -1;
	}
	for (i = 0; i < n; i++)
	{
		if (!vg_bnr_stricmp(table[i], name))
		{
			return i;
		}
	}
	return -1;
}

int vg_Banner_PosByName(const char *name)
{
	int i = vg_bnr_find(vg_bnr_posNames, VG_BPOS_COUNT, name);

	if (i >= 0 || !name)
	{
		return i;
	}
	/* Aliases: the ETL command names admins know from scripts, and
	 * the obvious other spellings. */
	if (!vg_bnr_stricmp(name, "cp") || !vg_bnr_stricmp(name, "centre"))
	{
		return VG_BPOS_CENTER;
	}
	if (!vg_bnr_stricmp(name, "bp") || !vg_bnr_stricmp(name, "banner"))
	{
		return VG_BPOS_TOP;
	}
	if (!vg_bnr_stricmp(name, "cpm") || !vg_bnr_stricmp(name, "notify"))
	{
		return VG_BPOS_POPUP;
	}
	if (!vg_bnr_stricmp(name, "print") || !vg_bnr_stricmp(name, "vgcon"))
	{
		return VG_BPOS_CONSOLE;
	}
	return -1;
}

int vg_Banner_PhaseByName(const char *name)
{
	int i = vg_bnr_find(vg_bnr_phaseNames, VG_BPHASE_COUNT, name);

	if (i < 0 && name && !vg_bnr_stricmp(name, "playing"))
	{
		i = VG_BPHASE_MATCH;
	}
	return i;
}

int vg_Banner_ModeByName(const char *name)
{
	return vg_bnr_find(vg_bnr_modeNames, VG_BMODE_COUNT, name);
}

int vg_Banner_TeamByName(const char *name)
{
	int i = vg_bnr_find(vg_bnr_teamNames, VG_BTEAM_COUNT, name);

	if (i >= 0 || !name)
	{
		return i;
	}
	if (!vg_bnr_stricmp(name, "red") || !vg_bnr_stricmp(name, "r"))
	{
		return VG_BTEAM_AXIS;
	}
	if (!vg_bnr_stricmp(name, "blue") || !vg_bnr_stricmp(name, "b"))
	{
		return VG_BTEAM_ALLIES;
	}
	if (!vg_bnr_stricmp(name, "spec") || !vg_bnr_stricmp(name, "s") || !vg_bnr_stricmp(name, "spectator"))
	{
		return VG_BTEAM_SPECTATORS;
	}
	return -1;
}

/* ------------------------------------------------------------------ */
/* Text                                                                */
/* ------------------------------------------------------------------ */

int vg_Banner_CleanText(const char *in, char *out, int size)
{
	int n = 0;
	int start;

	if (size <= 0)
	{
		return 0;
	}
	if (!in)
	{
		out[0] = '\0';
		return 0;
	}
	/* Leading blanks (and control bytes, which become blanks) go. */
	while (*in && ((unsigned char)*in <= ' ' || (unsigned char)*in == 127))
	{
		in++;
	}
	start = 0;
	for (; *in && n < size - 1; in++)
	{
		unsigned char c = (unsigned char)*in;

		if (c == '"')
		{
			c = '\'';
		}
		else if (c == '\\')
		{
			c = '/';
		}
		else if (c < 32 || c == 127)
		{
			/* Includes 0x1d-0x1f: a text must never carry vg_Tr
			 * framing bytes of its own (a fake "translation"). */
			c = ' ';
		}
		/* Never end on a lone '^': cut before the pair instead, so
		 * a cut text cannot colour whatever the client appends. */
		if (c == '^' && n == size - 2)
		{
			break;
		}
		out[n++] = (char)c;
	}
	out[n] = '\0';
	/* Trailing blanks go. */
	while (n > start && out[n - 1] == ' ')
	{
		out[--n] = '\0';
	}
	return n;
}

/* Copy the value of one placeholder, or return 0 for an unknown name. */
static int vg_bnr_var(const char *name, const vg_banner_vars_t *v, char *out, int size)
{
	out[0] = '\0';
	if (!vg_bnr_stricmp(name, "hostname"))
	{
		vg_bnr_copy(out, v->hostname, size);
	}
	else if (!vg_bnr_stricmp(name, "map"))
	{
		vg_bnr_copy(out, v->map, size);
	}
	else if (!vg_bnr_stricmp(name, "nextmap"))
	{
		vg_bnr_copy(out, (v->nextmap && v->nextmap[0]) ? v->nextmap : "-", size);
	}
	else if (!vg_bnr_stricmp(name, "version"))
	{
		vg_bnr_copy(out, v->version, size);
	}
	else if (!vg_bnr_stricmp(name, "time"))
	{
		vg_bnr_copy(out, v->time, size);
	}
	else if (!vg_bnr_stricmp(name, "players"))
	{
		vg_bnr_appendInt(out, v->players, size);
	}
	else if (!vg_bnr_stricmp(name, "maxplayers"))
	{
		vg_bnr_appendInt(out, v->maxplayers, size);
	}
	else
	{
		return 0;
	}
	return 1;
}

int vg_Banner_Expand(const char *in, const vg_banner_vars_t *v, char *out, int size)
{
	char raw[VG_BANNER_TEXT_MAX * 4];
	int  n = 0;

	if (size <= 0)
	{
		return 0;
	}
	raw[0] = '\0';
	while (in && *in && n < (int)sizeof(raw) - 1)
	{
		if (in[0] == '{' && in[1] == '{')
		{
			raw[n++] = '{';
			in      += 2;
			continue;
		}
		if (in[0] == '{')
		{
			const char *end = strchr(in + 1, '}');

			if (end && end - in - 1 > 0 && end - in - 1 < 16)
			{
				char name[16];
				char val[128];

				memcpy(name, in + 1, (size_t)(end - in - 1));
				name[end - in - 1] = '\0';
				if (vg_bnr_var(name, v, val, sizeof(val)))
				{
					int k;

					/* The colour of the text before the value would
					 * otherwise run into a hostname with its own
					 * codes; that is what the admin sees in the
					 * server browser too, so it is kept as is. */
					for (k = 0; val[k] && n < (int)sizeof(raw) - 1; k++)
					{
						raw[n++] = val[k];
					}
					in = end + 1;
					continue;
				}
			}
		}
		raw[n++] = *in++;
	}
	raw[n] = '\0';
	return vg_Banner_CleanText(raw, out, size);
}

void vg_Banner_NextMap(const char *nextmapValue, vg_banner_lookup_fn lookup, void *ctx, char *out, int size)
{
	char cur[256];
	int  hop;

	if (size <= 0)
	{
		return;
	}
	out[0] = '\0';
	vg_bnr_copy(cur, nextmapValue, sizeof(cur));
	/* At most 8 hops: a rotation that points at itself must not
	 * hang the server. */
	for (hop = 0; hop < 8; hop++)
	{
		const char *s = cur;
		char       next[64];

		next[0] = '\0';
		/* Walk the ';'-separated commands of this value. */
		while (*s)
		{
			char word[16];
			char arg[64];
			int  w = 0;
			int  a = 0;

			while (*s == ' ' || *s == '\t' || *s == ';' || *s == '"')
			{
				s++;
			}
			while (*s && *s != ' ' && *s != '\t' && *s != ';' && *s != '"' && w < (int)sizeof(word) - 1)
			{
				word[w++] = *s++;
			}
			word[w] = '\0';
			while (*s == ' ' || *s == '\t')
			{
				s++;
			}
			while (*s && *s != ' ' && *s != '\t' && *s != ';' && *s != '"' && a < (int)sizeof(arg) - 1)
			{
				arg[a++] = *s++;
			}
			arg[a] = '\0';
			/* Skip the rest of this command. */
			while (*s && *s != ';')
			{
				s++;
			}
			if ((!vg_bnr_stricmp(word, "map") || !vg_bnr_stricmp(word, "devmap")) && arg[0])
			{
				vg_bnr_copy(out, arg, size);
				return;
			}
			if (!vg_bnr_stricmp(word, "vstr") && arg[0] && !next[0])
			{
				vg_bnr_copy(next, arg, sizeof(next));
			}
		}
		if (!next[0] || !lookup)
		{
			return;
		}
		vg_bnr_copy(cur, lookup(ctx, next), sizeof(cur));
	}
}

/* ------------------------------------------------------------------ */
/* Conditions and rotation                                             */
/* ------------------------------------------------------------------ */

int vg_Banner_Matches(const vg_banner_t *b, const vg_banner_state_t *s)
{
	if (!b || !s || !b->enabled || !b->text[0])
	{
		return 0;
	}
	if (b->minPlayers > 0 && s->players < b->minPlayers)
	{
		return 0;
	}
	if (b->maxPlayers > 0 && s->players > b->maxPlayers)
	{
		return 0;
	}
	if (b->phase != VG_BPHASE_ANY && b->phase != s->phase)
	{
		return 0;
	}
	if (b->mode == VG_BMODE_CUP && s->fun)
	{
		return 0;
	}
	if (b->mode == VG_BMODE_FUN && !s->fun)
	{
		return 0;
	}
	return 1;
}

int vg_Banner_TeamMatches(const vg_banner_t *b, int playerTeam)
{
	return b && (b->team == VG_BTEAM_ANY || b->team == playerTeam);
}

/* Numerical Recipes' LCG: tiny, portable, and good enough to pick a
 * line of text. Not rand(): the core has no libc state and the tests
 * need a reproducible sequence. */
static unsigned int vg_bnr_rand(unsigned int *seed)
{
	*seed = *seed * 1664525u + 1013904223u;
	return *seed >> 8;
}

int vg_Banner_Next(const vg_banner_list_t *l, const vg_banner_state_t *s, int last, int random, unsigned int *seed)
{
	int i;

	if (!l || l->num <= 0)
	{
		return -1;
	}
	if (!random)
	{
		int start = (last >= 0 && last < l->num) ? last + 1 : 0;

		for (i = 0; i < l->num; i++)
		{
			int k = (start + i) % l->num;

			if (vg_Banner_Matches(&l->b[k], s))
			{
				return k;
			}
		}
		return -1;
	}
	else
	{
		int          cand[VG_BANNER_MAX];
		int          n = 0;
		unsigned int dummy = 1u;

		for (i = 0; i < l->num; i++)
		{
			if (vg_Banner_Matches(&l->b[i], s))
			{
				cand[n++] = i;
			}
		}
		if (n == 0)
		{
			return -1;
		}
		if (n == 1)
		{
			return cand[0];
		}
		/* Drop `last` from the candidates so a line never repeats
		 * back to back while there is an alternative. */
		for (i = 0; i < n; i++)
		{
			if (cand[i] == last)
			{
				cand[i] = cand[n - 1];
				n--;
				break;
			}
		}
		return cand[vg_bnr_rand(seed ? seed : &dummy) % (unsigned int)n];
	}
}

/* ------------------------------------------------------------------ */
/* Editing                                                             */
/* ------------------------------------------------------------------ */

void vg_Banner_Default(vg_banner_t *b)
{
	memset(b, 0, sizeof(*b));
	b->enabled = 1;
	b->pos     = VG_BPOS_CHAT;
	b->phase   = VG_BPHASE_ANY;
	b->mode    = VG_BMODE_ANY;
	b->team    = VG_BTEAM_ANY;
}

static int vg_bnr_clamp(int v, int lo, int hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

int vg_Banner_Validate(vg_banner_t *b)
{
	char tmp[VG_BANNER_TEXT_MAX];

	if (!b)
	{
		return 0;
	}
	b->enabled = b->enabled ? 1 : 0;
	if (b->pos < 0 || b->pos >= VG_BPOS_COUNT)
	{
		b->pos = VG_BPOS_CHAT;
	}
	if (b->phase < 0 || b->phase >= VG_BPHASE_COUNT)
	{
		b->phase = VG_BPHASE_ANY;
	}
	if (b->mode < 0 || b->mode >= VG_BMODE_COUNT)
	{
		b->mode = VG_BMODE_ANY;
	}
	if (b->team < 0 || b->team >= VG_BTEAM_COUNT)
	{
		b->team = VG_BTEAM_ANY;
	}
	b->minPlayers = vg_bnr_clamp(b->minPlayers, 0, VG_BANNER_PLAYERS_MAX);
	b->maxPlayers = vg_bnr_clamp(b->maxPlayers, 0, VG_BANNER_PLAYERS_MAX);
	/* "between 10 and 4 players" can never match; treat it as the
	 * admin's obvious intent of a minimum only. */
	if (b->maxPlayers > 0 && b->maxPlayers < b->minPlayers)
	{
		b->maxPlayers = 0;
	}
	b->text[sizeof(b->text) - 1]     = '\0';
	b->textDe[sizeof(b->textDe) - 1] = '\0';
	vg_Banner_CleanText(b->text, tmp, sizeof(tmp));
	memcpy(b->text, tmp, sizeof(tmp));
	vg_Banner_CleanText(b->textDe, tmp, sizeof(tmp));
	memcpy(b->textDe, tmp, sizeof(tmp));
	return b->text[0] ? 1 : 0;
}

int vg_Banner_Add(vg_banner_list_t *l, const vg_banner_t *b)
{
	vg_banner_t v;

	if (!l || !b || l->num >= VG_BANNER_MAX)
	{
		return -1;
	}
	v = *b;
	if (!vg_Banner_Validate(&v))
	{
		return -1;
	}
	l->b[l->num] = v;
	return l->num++;
}

int vg_Banner_Replace(vg_banner_list_t *l, int i, const vg_banner_t *b)
{
	vg_banner_t v;

	if (!l || !b || i < 0 || i >= l->num)
	{
		return -1;
	}
	v = *b;
	if (!vg_Banner_Validate(&v))
	{
		return -1;
	}
	l->b[i] = v;
	return 0;
}

int vg_Banner_Delete(vg_banner_list_t *l, int i)
{
	if (!l || i < 0 || i >= l->num)
	{
		return -1;
	}
	for (; i < l->num - 1; i++)
	{
		l->b[i] = l->b[i + 1];
	}
	l->num--;
	return 0;
}

int vg_Banner_Move(vg_banner_list_t *l, int from, int to)
{
	vg_banner_t tmp;

	if (!l || from < 0 || from >= l->num || to < 0 || to >= l->num)
	{
		return -1;
	}
	tmp = l->b[from];
	if (from < to)
	{
		for (; from < to; from++)
		{
			l->b[from] = l->b[from + 1];
		}
	}
	else
	{
		for (; from > to; from--)
		{
			l->b[from] = l->b[from - 1];
		}
	}
	l->b[to] = tmp;
	return 0;
}

/* ------------------------------------------------------------------ */
/* File format                                                         */
/* ------------------------------------------------------------------ */

static void vg_bnr_error(vg_banner_parser_t *p, const char *msg)
{
	if (!p->errors)
	{
		char num[16];

		p->firstError[0] = '\0';
		num[0]           = '\0';
		vg_bnr_appendInt(num, p->lineNo, sizeof(num));
		vg_bnr_append(p->firstError, "line ", sizeof(p->firstError));
		vg_bnr_append(p->firstError, num, sizeof(p->firstError));
		vg_bnr_append(p->firstError, ": ", sizeof(p->firstError));
		vg_bnr_append(p->firstError, msg, sizeof(p->firstError));
	}
	p->errors++;
}

/* Close the record being collected and add it if it is usable. */
static void vg_bnr_commit(vg_banner_list_t *l, vg_banner_parser_t *p)
{
	if (p->open && p->inBanner)
	{
		if (!p->cur.text[0])
		{
			vg_bnr_error(p, "banner without text dropped");
		}
		else if (l->num >= VG_BANNER_MAX)
		{
			vg_bnr_error(p, "too many banners, the rest is ignored");
		}
		else
		{
			vg_Banner_Add(l, &p->cur);
		}
	}
	p->open = 0;
}

void vg_Banner_ParseBegin(vg_banner_list_t *l, vg_banner_parser_t *p)
{
	memset(p, 0, sizeof(*p));
	if (l)
	{
		l->num = 0;
	}
}

void vg_Banner_ParseLine(vg_banner_list_t *l, vg_banner_parser_t *p, const char *line)
{
	char buf[640];
	char *s;
	char *eq;
	char *key;
	char *val;
	int  n;

	p->lineNo++;
	vg_bnr_copy(buf, line ? line : "", sizeof(buf));
	s = vg_bnr_trim(buf);
	if (!*s || *s == '#')
	{
		return;   /* blank line, comment, version line */
	}
	if (*s == '[')
	{
		char *end = strchr(s, ']');

		vg_bnr_commit(l, p);
		p->inBanner = 0;
		if (!end)
		{
			vg_bnr_error(p, "broken section header");
			return;
		}
		*end = '\0';
		if (!vg_bnr_stricmp(s + 1, "banner"))
		{
			p->inBanner = 1;
			p->open     = 1;
			vg_Banner_Default(&p->cur);
		}
		/* Any other section: a newer version's; skipped quietly. */
		return;
	}
	eq = strchr(s, '=');
	if (!eq)
	{
		vg_bnr_error(p, "line without '=' ignored");
		return;
	}
	if (!p->open || !p->inBanner)
	{
		return;   /* outside [banner]: unknown section or before any */
	}
	*eq = '\0';
	key = vg_bnr_trim(s);
	val = vg_bnr_trim(eq + 1);

	if (!vg_bnr_stricmp(key, "text"))
	{
		vg_Banner_CleanText(val, p->cur.text, sizeof(p->cur.text));
	}
	else if (!vg_bnr_stricmp(key, "text_de"))
	{
		vg_Banner_CleanText(val, p->cur.textDe, sizeof(p->cur.textDe));
	}
	else if (!vg_bnr_stricmp(key, "position"))
	{
		n = vg_Banner_PosByName(val);
		if (n < 0)
		{
			vg_bnr_error(p, "unknown position, using chat");
			n = VG_BPOS_CHAT;
		}
		p->cur.pos = n;
	}
	else if (!vg_bnr_stricmp(key, "phase"))
	{
		n = vg_Banner_PhaseByName(val);
		if (n < 0)
		{
			vg_bnr_error(p, "unknown phase, using any");
			n = VG_BPHASE_ANY;
		}
		p->cur.phase = n;
	}
	else if (!vg_bnr_stricmp(key, "mode"))
	{
		n = vg_Banner_ModeByName(val);
		if (n < 0)
		{
			vg_bnr_error(p, "unknown mode, using any");
			n = VG_BMODE_ANY;
		}
		p->cur.mode = n;
	}
	else if (!vg_bnr_stricmp(key, "team"))
	{
		n = vg_Banner_TeamByName(val);
		if (n < 0)
		{
			vg_bnr_error(p, "unknown team, using any");
			n = VG_BTEAM_ANY;
		}
		p->cur.team = n;
	}
	else if (!vg_bnr_stricmp(key, "enabled") || !vg_bnr_stricmp(key, "minplayers") || !vg_bnr_stricmp(key, "maxplayers"))
	{
		if (vg_bnr_parseInt(val, &n) != 0)
		{
			vg_bnr_error(p, "not a number");
			return;
		}
		if (!vg_bnr_stricmp(key, "enabled"))
		{
			p->cur.enabled = n ? 1 : 0;
		}
		else if (!vg_bnr_stricmp(key, "minplayers"))
		{
			p->cur.minPlayers = n;
		}
		else
		{
			p->cur.maxPlayers = n;
		}
	}
	/* Unknown keys: skipped (forward compatible). */
}

void vg_Banner_ParseEnd(vg_banner_list_t *l, vg_banner_parser_t *p)
{
	vg_bnr_commit(l, p);
}

int vg_Banner_ParseText(vg_banner_list_t *l, const char *text, vg_banner_parser_t *p)
{
	char line[640];
	int  n = 0;

	vg_Banner_ParseBegin(l, p);
	while (text && *text)
	{
		if (*text == '\n')
		{
			line[n] = '\0';
			vg_Banner_ParseLine(l, p, line);
			n = 0;
		}
		else if (n < (int)sizeof(line) - 1)
		{
			line[n++] = *text;
		}
		text++;
	}
	if (n > 0)
	{
		line[n] = '\0';
		vg_Banner_ParseLine(l, p, line);
	}
	vg_Banner_ParseEnd(l, p);
	return p->errors;
}

static void vg_bnr_kv(vg_banner_writefn_t fn, void *ctx, const char *key, const char *value)
{
	char line[VG_BANNER_TEXT_MAX + 32];

	line[0] = '\0';
	vg_bnr_append(line, key, sizeof(line));
	vg_bnr_append(line, " = ", sizeof(line));
	vg_bnr_append(line, value, sizeof(line));
	vg_bnr_append(line, "\n", sizeof(line));
	fn(ctx, line);
}

static void vg_bnr_kvInt(vg_banner_writefn_t fn, void *ctx, const char *key, int value)
{
	char num[16];

	num[0] = '\0';
	vg_bnr_appendInt(num, value, sizeof(num));
	vg_bnr_kv(fn, ctx, key, num);
}

void vg_Banner_Write(const vg_banner_list_t *l, vg_banner_writefn_t fn, void *ctx)
{
	int i;

	fn(ctx, "# vg_banners 1\n");
	fn(ctx, "# VanguardMod server banners (docs/ADMIN.md \"Server banners\"). Edit\n");
	fn(ctx, "# freely, then run !banner reload or change the map; the admin menu's\n");
	fn(ctx, "# BANNERS page and !banner rewrite this file. position: chat, center,\n");
	fn(ctx, "# top, popup or console. text_de: optional German text for players\n");
	fn(ctx, "# with cl_lang de. Placeholders: {hostname} {map} {nextmap} {players}\n");
	fn(ctx, "# {maxplayers} {version} {time}. phase: any, warmup, match,\n");
	fn(ctx, "# intermission. mode: any, cup, fun. team: any, axis, allies,\n");
	fn(ctx, "# spectators. minplayers/maxplayers: 0 = no limit.\n");
	for (i = 0; l && i < l->num; i++)
	{
		const vg_banner_t *b = &l->b[i];

		fn(ctx, "\n");
		fn(ctx, "[banner]\n");
		vg_bnr_kvInt(fn, ctx, "enabled", b->enabled);
		vg_bnr_kv(fn, ctx, "position", vg_Banner_PosName(b->pos));
		vg_bnr_kv(fn, ctx, "text", b->text);
		if (b->textDe[0])
		{
			vg_bnr_kv(fn, ctx, "text_de", b->textDe);
		}
		vg_bnr_kv(fn, ctx, "phase", vg_Banner_PhaseName(b->phase));
		vg_bnr_kv(fn, ctx, "mode", vg_Banner_ModeName(b->mode));
		vg_bnr_kv(fn, ctx, "team", vg_Banner_TeamName(b->team));
		vg_bnr_kvInt(fn, ctx, "minplayers", b->minPlayers);
		vg_bnr_kvInt(fn, ctx, "maxplayers", b->maxPlayers);
	}
}

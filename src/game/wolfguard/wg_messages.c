/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_messages.c — player-visible WolfGuard texts and the checks they
 * rely on. See wg_messages.h for why this is one SDK-free module.
 */

#include <string.h>

#include "wg_interface.h"   /* WG_TIER_* (plain C, no SDK) */
#include "wg_messages.h"

/* ------------------------------------------------------------------ */
/* THE TEMPLATES — change the wording here and nowhere else.           */
/* ------------------------------------------------------------------ */

/*
 * Source: WolfGuard design §6.10.5 (proposal, owner decision D21 still
 * open). Rules every template must keep:
 *   - English only: the server does not know the player's language;
 *   - ASCII only, no colour codes in id or URL (the ET disconnect
 *     dialog shows the raw text and copy-typing a URL must work);
 *   - no double quote, backslash or percent sign: the text travels
 *     inside a quoted server command ("disconnect \"...\"");
 *   - about 160 characters at most with the longest inputs, so the
 *     dialog shows the whole message.
 *
 * Placeholders, replaced by wg_MsgExpand:
 *   {reason}  sanitised public reason (<= 48 chars)
 *   {until}   ban end, "YYYY-MM-DD HH:MM" UTC
 *   {id}      ban id WG-XXXX-XXXX
 *   {url}     appeal URL = appeal base + id
 *   {site}    appeal base without the trailing slash (no id yet)
 *   {name}    player name (chat line only; colour codes kept)
 */
#define WG_TXT_KICK               "Kicked by WolfGuard: {reason}"
#define WG_TXT_KICK_NOREASON      "Kicked by WolfGuard."
#define WG_TXT_TEMP_BAN           "Banned from this server by WolfGuard until {until} UTC. " \
	                              "Ban ID {id}. Appeal: {url}"
#define WG_TXT_TEMP_BAN_PENDING   "Banned from this server by WolfGuard until {until} UTC. " \
	                              "Ban ID pending. See {site}"
#define WG_TXT_GLOBAL_BAN         "Banned from all VanguardMod servers by WolfGuard. " \
	                              "Ban ID {id}. Appeal: {url}"
#define WG_TXT_GLOBAL_BAN_PENDING "Banned from all VanguardMod servers by WolfGuard. " \
	                              "Ban ID pending. See {site}"

/* Chat lines for the other players (cvar wg_announce). "^7" resets the
 * colour after a coloured name, as the game's own join/leave lines do. */
#define WG_TXT_ANNOUNCE_KICK      "{name}^7 was kicked by WolfGuard."
#define WG_TXT_ANNOUNCE_BAN       "{name}^7 was banned by WolfGuard ({id})."
#define WG_TXT_ANNOUNCE_BAN_NOID  "{name}^7 was banned by WolfGuard."

/* ------------------------------------------------------------------ */
/* Template expansion                                                 */
/* ------------------------------------------------------------------ */

typedef struct
{
	const char *key;    /* placeholder name without braces              */
	const char *value;  /* replacement, NULL = empty                    */
} wg_msg_var_t;

/* Copy tmpl into out, replacing {key} by the matching value. Unknown
 * placeholders are copied literally (a template typo stays visible in
 * testing instead of silently vanishing). Always terminates; output
 * longer than size is cut. */
static void wg_MsgExpand(const char *tmpl, const wg_msg_var_t *vars, int nVars, char *out,
                         size_t size)
{
	size_t o = 0;

	if (!size)
	{
		return;
	}
	while (*tmpl && o + 1 < size)
	{
		if (*tmpl == '{')
		{
			const char *end = strchr(tmpl, '}');
			int         i, done = 0;

			if (end)
			{
				size_t klen = (size_t)(end - tmpl - 1);

				for (i = 0; i < nVars; i++)
				{
					if (strlen(vars[i].key) == klen && !strncmp(tmpl + 1, vars[i].key, klen))
					{
						const char *v = vars[i].value ? vars[i].value : "";

						while (*v && o + 1 < size)
						{
							out[o++] = *v++;
						}
						tmpl = end + 1;
						done = 1;
						break;
					}
				}
			}
			if (done)
			{
				continue;
			}
		}
		out[o++] = *tmpl++;
	}
	out[o] = '\0';
}

/* ------------------------------------------------------------------ */
/* Input checks                                                       */
/* ------------------------------------------------------------------ */

int WG_Msg_ValidBanId(const char *s)
{
	int i;

	if (!s || strlen(s) != 12 || s[0] != 'W' || s[1] != 'G' || s[2] != '-' || s[7] != '-')
	{
		return 0;
	}
	for (i = 3; i < 12; i++)
	{
		char c = s[i];

		if (i == 7)
		{
			continue;
		}
		/* Crockford base32: 0-9 and A-Z without I, L, O, U (those are
		 * left out because they are easily confused when typed). */
		if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z')) || c == 'I' || c == 'L'
		    || c == 'O' || c == 'U')
		{
			return 0;
		}
	}
	return 1;
}

void WG_Msg_SanitiseReason(const char *in, char *out, size_t size)
{
	size_t o = 0;

	if (!out || !size)
	{
		return;
	}
	if (in)
	{
		while (*in && o + 1 < size && o < WG_MSG_REASON_MAX)
		{
			unsigned char c = (unsigned char)*in;

			/* ^X is an ET colour code: drop both characters. A lone
			 * trailing '^' is dropped by the character test below. */
			if (c == '^' && in[1])
			{
				in += 2;
				continue;
			}
			if (c >= 0x20 && c <= 0x7e && c != '"' && c != '\\' && c != '%' && c != ';'
			    && c != '^' && !(o == 0 && c == ' '))
			{
				out[o++] = (char)c;
			}
			in++;
		}
	}
	/* Trailing blanks would show as odd spacing before a full stop. */
	while (o > 0 && out[o - 1] == ' ')
	{
		o--;
	}
	out[o] = '\0';
}

int WG_Msg_ValidAppealBase(const char *s)
{
	size_t n, i;

	if (!s)
	{
		return 0;
	}
	n = strlen(s);
	if (n > WG_MSG_APPEAL_MAX || (strncmp(s, "https://", 8) != 0 && strncmp(s, "http://", 7) != 0))
	{
		return 0;
	}
	for (i = 0; i < n; i++)
	{
		unsigned char c = (unsigned char)s[i];

		if (c <= 0x20 || c > 0x7e || c == '"' || c == '\\' || c == '%' || c == ';' || c == '^'
		    || c == '\'')
		{
			return 0;
		}
	}
	return 1;
}

/* Two decimal digits (or four for the year) without snprintf, which C89
 * lacks and which would pull in locale handling. */
static void wg_MsgDigits(char *out, unsigned long v, int n)
{
	while (n-- > 0)
	{
		out[n] = (char)('0' + (int)(v % 10UL));
		v     /= 10UL;
	}
}

int WG_Msg_FormatUtc(unsigned long t, char *out, size_t size)
{
	unsigned long days, secs, z, era, doe, yoe, y, doy, mp, d, m;

	if (!out || size < 17)
	{
		if (out && size)
		{
			out[0] = '\0';
		}
		return -1;
	}
	if (t == 0 || t > WG_MSG_TIME_MAX)
	{
		out[0] = '-';
		out[1] = '\0';
		return -1;
	}

	/* Days since 1970-01-01 -> civil date (proleptic Gregorian), the
	 * well-known "days from civil" inversion by eras of 400 years. Done
	 * by hand instead of gmtime(): no time-zone database, no static
	 * buffer, identical on every platform. */
	days = t / 86400UL;
	secs = t % 86400UL;
	z    = days + 719468UL;            /* shift the epoch to 0000-03-01 */
	era  = z / 146097UL;
	doe  = z - era * 146097UL;                                   /* [0, 146096] */
	yoe  = (doe - doe / 1460UL + doe / 36524UL - doe / 146096UL) / 365UL; /* [0, 399] */
	y    = yoe + era * 400UL;
	doy  = doe - (365UL * yoe + yoe / 4UL - yoe / 100UL);        /* [0, 365] */
	mp   = (5UL * doy + 2UL) / 153UL;                            /* [0, 11], March = 0 */
	d    = doy - (153UL * mp + 2UL) / 5UL + 1UL;                 /* [1, 31] */
	m    = mp < 10UL ? mp + 3UL : mp - 9UL;                      /* [1, 12] */
	if (m <= 2UL)
	{
		y++;
	}

	wg_MsgDigits(out, y, 4);
	out[4] = '-';
	wg_MsgDigits(out + 5, m, 2);
	out[7] = '-';
	wg_MsgDigits(out + 8, d, 2);
	out[10] = ' ';
	wg_MsgDigits(out + 11, secs / 3600UL, 2);
	out[13] = ':';
	wg_MsgDigits(out + 14, (secs % 3600UL) / 60UL, 2);
	out[16] = '\0';
	return 0;
}

/* Ban ends are shown rounded up to the full minute everywhere (see
 * wg_messages.h). One helper instead of "+ 59" at every caller: the
 * rc1 regression found the wg_denycache list formatting the raw end
 * (rounded down) while the player message rounded up, so the operator
 * and the player saw different times for the same ban. WG_MSG_TIME_MAX
 * is itself a full minute, so rounding never pushes an accepted end
 * past it. */
int WG_Msg_FormatUtcCeil(unsigned long t, char *out, size_t size)
{
	return WG_Msg_FormatUtc(t ? t + 59UL : 0UL, out, size);
}

/* ------------------------------------------------------------------ */
/* Messages                                                           */
/* ------------------------------------------------------------------ */

int WG_Msg_Player(int tier, const char *banId, const char *reason, unsigned long until,
                  const char *appealBase, char *out, size_t size)
{
	char         url[WG_MSG_APPEAL_MAX + WG_MSG_BANID_SIZE + 1];
	char         site[WG_MSG_APPEAL_MAX + 1];
	char         when[20];
	const char   *tmpl;
	int          haveId = (banId && banId[0]) ? 1 : 0;
	size_t       n;
	wg_msg_var_t vars[5];

	if (!out || !size)
	{
		return -1;
	}
	out[0] = '\0';
	if (!appealBase || !appealBase[0])
	{
		appealBase = WG_MSG_APPEAL_DEFAULT;
	}

	/* {url} = base + id; {site} = base without the trailing slash, for
	 * the "pending" variant that has no id to append. */
	strncpy(url, appealBase, sizeof(url) - 1);
	url[sizeof(url) - 1] = '\0';
	n                    = strlen(url);
	if (haveId && n + strlen(banId) < sizeof(url))
	{
		strcpy(url + n, banId);
	}
	strncpy(site, appealBase, sizeof(site) - 1);
	site[sizeof(site) - 1] = '\0';
	n                      = strlen(site);
	if (n > 0 && site[n - 1] == '/')
	{
		site[n - 1] = '\0';
	}
	/* Shown with minute precision, rounded UP: "until 22:31" for a ban
	 * that ends at 22:30:26, so a player who waits until the shown time
	 * is never refused once more (rounding down would show a time at
	 * which he is still banned). Same helper as the log line and the
	 * wg_denycache list, so all three show the same minute. */
	WG_Msg_FormatUtcCeil(until, when, sizeof(when));

	switch (tier)
	{
	case WG_TIER_KICK:
		tmpl = (reason && reason[0]) ? WG_TXT_KICK : WG_TXT_KICK_NOREASON;
		break;
	case WG_TIER_TEMP_BAN:
		tmpl = haveId ? WG_TXT_TEMP_BAN : WG_TXT_TEMP_BAN_PENDING;
		break;
	case WG_TIER_GLOBAL_BAN:
		tmpl = haveId ? WG_TXT_GLOBAL_BAN : WG_TXT_GLOBAL_BAN_PENDING;
		break;
	default:
		return -1;   /* OBSERVED/FLAGGED never reach the player */
	}

	vars[0].key = "reason";
	vars[0].value = reason;
	vars[1].key = "until";
	vars[1].value = when;
	vars[2].key = "id";
	vars[2].value = banId;
	vars[3].key = "url";
	vars[3].value = url;
	vars[4].key = "site";
	vars[4].value = site;
	wg_MsgExpand(tmpl, vars, 5, out, size);
	return 0;
}

int WG_Msg_Announce(int tier, const char *name, const char *banId, char *out, size_t size)
{
	const char   *tmpl;
	wg_msg_var_t vars[2];

	if (!out || !size)
	{
		return -1;
	}
	out[0] = '\0';
	switch (tier)
	{
	case WG_TIER_KICK:
		tmpl = WG_TXT_ANNOUNCE_KICK;
		break;
	case WG_TIER_TEMP_BAN:
	case WG_TIER_GLOBAL_BAN:
		tmpl = (banId && banId[0]) ? WG_TXT_ANNOUNCE_BAN : WG_TXT_ANNOUNCE_BAN_NOID;
		break;
	default:
		return -1;
	}
	vars[0].key   = "name";
	vars[0].value = name;
	vars[1].key   = "id";
	vars[1].value = banId;
	wg_MsgExpand(tmpl, vars, 2, out, size);
	return 0;
}

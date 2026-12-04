/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_messages.h — the texts a player sees when WolfGuard acts on them
 * (v0.9.0, enforcement path), plus the input checks those texts depend
 * on (ban id form, public reason, appeal URL, UTC time stamp).
 *
 * WHY ONE MODULE: the wording of the kick / ban messages is an owner
 * decision that is still open (D21: the English templates of the
 * WolfGuard design are the proposal). Every player-visible WolfGuard
 * sentence is therefore defined exactly once, at the top of
 * wg_messages.c, so changing the wording is a one-file commit and the
 * disconnect message, the connect-time rejection and the chat line can
 * never drift apart.
 *
 * WHY SDK-FREE: the same checks are used by the game host (wg_host.c,
 * which formats and executes every action — the trust boundary of
 * docs/WOLFGUARD.md), by the bridge provider and by the deny cache
 * (both deliberately free of game headers), and by the standalone unit
 * test in tests/wolfguard/. Plain C89, no allocation, no locale, no
 * time-zone database (the UTC conversion is done by hand so the result
 * is the same on every platform and never depends on the server's TZ).
 */

#ifndef VANGUARD_GAME_WOLFGUARD_WG_MESSAGES_H
#define VANGUARD_GAME_WOLFGUARD_WG_MESSAGES_H

#include <stddef.h>   /* size_t */

/* Public reason: at most this many characters after sanitising
 * (DESIGN §6.10.5). Short on purpose: it is a category such as
 * "cheat detection", never a detection detail. */
#define WG_MSG_REASON_MAX   48

/* Longest appeal URL base accepted. Keeps the longest ban message
 * (template + id + base) at about 160 characters, which the ET
 * disconnect dialog shows without cutting. */
#define WG_MSG_APPEAL_MAX   64

/* Compiled-in appeal URL base; the ban id is appended. The website's
 * short /bans/WG-... route is part of the open decision D21. */
#define WG_MSG_APPEAL_DEFAULT "https://vanguardmod.com/bans/"

/* Buffer size that always holds a formatted player message or chat
 * line (longest template + 48-char reason / 36-char name + id + URL). */
#define WG_MSG_TEXT_MAX     256

/* Ban ids are WG-XXXX-XXXX: 12 characters + NUL. */
#define WG_MSG_BANID_SIZE   13

/* Latest accepted Unix time for a ban end (2100-01-01 00:00 UTC). Far
 * enough for any real ban, small enough for a 32-bit unsigned long and
 * the hand-written date conversion. */
#define WG_MSG_TIME_MAX     4102444800UL

/* 1 if s is a canonical public ban id: "WG-" + 4 + "-" + 4 characters
 * of upper-case Crockford base32 (digits and letters without I, L, O,
 * U), the form the website issues. 0 otherwise (also for NULL). */
int WG_Msg_ValidBanId(const char *s);

/* Reduce an untrusted public reason to something safe to show: only
 * printable ASCII, ET colour codes (^X) removed, the characters that
 * would break a quoted server command or a format string (" \ % ;)
 * removed, leading/trailing blanks trimmed, at most WG_MSG_REASON_MAX
 * characters. A buggy or hostile agent can therefore not inject
 * colours, newlines or extra commands into a kick message. out always
 * terminated; in may be NULL. */
void WG_Msg_SanitiseReason(const char *in, char *out, size_t size);

/* 1 if s is usable as appeal URL base: starts with https:// or
 * http://, at most WG_MSG_APPEAL_MAX characters, printable ASCII
 * without blanks, quotes, backslash, percent, semicolon or '^'. */
int WG_Msg_ValidAppealBase(const char *s);

/* "YYYY-MM-DD HH:MM" (UTC) for a Unix time. Returns 0 on success, -1
 * when t is 0 or above WG_MSG_TIME_MAX (out is then "-"). size >= 17. */
int WG_Msg_FormatUtc(unsigned long t, char *out, size_t size);

/* The same, rounded UP to the next full minute (a time that already is
 * a full minute stays as it is): the one form in which a ban end is
 * shown anywhere — player message, enforcement log line and the
 * wg_denycache list (v0.9.0, fixed after rc1: the list used
 * WG_Msg_FormatUtc and showed 00:18 for a ban the player was told ends
 * at 00:19). Rounding up so a player who waits until the shown time is
 * never refused once more. 0 stays "no end" (returns -1, out "-"). */
int WG_Msg_FormatUtcCeil(unsigned long t, char *out, size_t size);

/* The text the player sees on the disconnect / connect-rejection screen
 * for tier (WG_TIER_KICK, WG_TIER_TEMP_BAN, WG_TIER_GLOBAL_BAN as int).
 * banId may be NULL/"" (-> the "Ban ID pending" variant), reason must
 * already be sanitised, until is the ban end (TEMP_BAN; shown rounded
 * up to the next full minute), appealBase a
 * validated base (NULL -> WG_MSG_APPEAL_DEFAULT). Returns 0, or -1 for
 * a tier without a player message (out is then empty). */
int WG_Msg_Player(int tier, const char *banId, const char *reason, unsigned long until,
                  const char *appealBase, char *out, size_t size);

/* The optional chat line for the other players (wg_announce): name is
 * the player's netname (colour codes kept; the template resets the
 * colour after it). Returns 0, or -1 for a tier that is never
 * announced (out is then empty). */
int WG_Msg_Announce(int tier, const char *name, const char *banId, char *out, size_t size);

#endif /* VANGUARD_GAME_WOLFGUARD_WG_MESSAGES_H */

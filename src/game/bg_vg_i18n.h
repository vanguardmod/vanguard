/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * bg_vg_i18n.h — translatable server-to-client texts (VanguardMod i18n).
 *
 * THE PROBLEM: VanguardMod's own player-visible texts must be readable
 * in English and German (owner rule, docs/I18N.md). ETLegacy already
 * translates in the client: cgame/ui look every msgid up in the mod
 * catalogue locale/mod/<cl_lang>.po (src/qcommon/i18n.c). But the
 * server does not know a client's language (cl_lang is a local,
 * latched cvar and not part of the userinfo), and ETLegacy's own way to
 * mark server texts ("[lon]"/"[lof]" in CG_LocalizeServerCommand) can
 * only translate fixed fragments around the variable parts — a whole
 * German sentence with the player name in the middle is impossible.
 *
 * THE SOLUTION: the server still sends English, but wraps every
 * translatable sentence into a small SEGMENT that carries the English
 * sentence (the msgid) and its arguments separately:
 *
 *     GS msgid { US arg } RS
 *
 * GS/US/RS are the ASCII control bytes 0x1D/0x1F/0x1E. They are never
 * typed by players, survive the network path unchanged (only '%' and,
 * with stripping, bytes > 127 are rewritten by Q_SafeNetString) and
 * are kept inside a quoted command argument by Cmd_TokenizeString.
 * The cgame finds the segment in "print", "cpm", "cp" and console
 * "chat" commands, translates the msgid with __() and puts the
 * arguments back in. A client without German (or English) simply
 * shows the English msgid with the arguments, so the fallback is
 * always the English text.
 *
 * MSGID FORM: '%' cannot travel over the network (Q_SafeNetString turns
 * it into '.'), so the printf format of the source code is turned into
 * a msgid with numbered placeholders: every conversion ("%s", "%-8s",
 * "%d", ...) becomes "{1}", "{2}", ... in order, "%%" becomes "{pct}" (a
 * literal percent sign would not survive the network either).
 * The arguments are formatted on the server with their ORIGINAL
 * conversion (padding and precision stay exact). Translators may
 * reorder the placeholders ("{2} ... {1}"), which a printf format
 * would not allow. tools/vg_i18n_extract.py applies the very same
 * rule to the literals in the source when it writes the .pot, and
 * tests/i18n checks that both sides agree.
 *
 * ONLY SENTENCES ARE SEGMENTS: a format without any letter outside
 * its conversions and colour codes (table rows like "  %4d %s") is not
 * a sentence; it is sent as plain formatted text without a segment, so
 * the catalogue is not filled with entries that have nothing to
 * translate. The extractor uses the same rule (vg_TrIsSentence).
 *
 * NESTING: an argument may itself be a segment (vg_TrStr of a marked
 * help text inside a vg_Tr line); the decoder translates it
 * recursively (up to VG_TR_MAX_DEPTH levels).
 *
 * WHY SDK-FREE (only libc): the file is compiled into qagame (encoder)
 * and cgame (decoder) through the bg_*.c glob, and the standalone test
 * tests/i18n/test_vg_i18n.c builds it without the game. Plain C89 +
 * vsnprintf/snprintf (available in every toolchain we build with,
 * the mod builds with gnu90).
 */

#ifndef VANGUARD_GAME_BG_VG_I18N_H
#define VANGUARD_GAME_BG_VG_I18N_H

#include <stdarg.h>   /* va_list */
#include <stddef.h>   /* size_t */

/* Segment framing bytes (ASCII group/record/unit separator). */
#define VG_TR_GS  '\x1d'  /* segment start: GS msgid ...      */
#define VG_TR_RS  '\x1e'  /* segment end:   ... RS            */
#define VG_TR_US  '\x1f'  /* separates msgid and arguments    */

/* At most nine arguments per sentence ("{1}".."{9}"): one digit keeps
 * the placeholder unambiguous for translators and for the decoder.
 * The longest admin table row has six. A format with more conversions
 * is sent as plain text (see vg_TrEncodeV). */
#define VG_TR_MAX_ARGS   9

/* Nested segments deeper than this are shown untranslated. */
#define VG_TR_MAX_DEPTH  4

/* Size of one encoded/decoded text. A server command is at most
 * MAX_STRING_CHARS (1024) bytes including "print \"...\"". */
#define VG_TR_TEXT_MAX   1024

/* Translation callback of the decoder: msgid -> translated text, or
 * NULL / msgid itself when there is no translation. The cgame passes
 * CG_TranslateString, the server's English rendering passes NULL. */
typedef const char *(*vg_tr_translate_fn)(const char *msgid);

/*
 * vg_TrIsSentence — 1 if the printf format contains at least one ASCII
 * letter outside its conversions and outside colour codes ("^3"),
 * i.e. it is worth translating; 0 otherwise.
 */
int vg_TrIsSentence(const char *fmt);

/*
 * vg_TrMsgid — the catalogue msgid of a printf format: conversions
 * become {1}..{9}, "%%" becomes "{pct}" (a
 * literal percent sign would not survive the network either). Returns the number of
 * conversions, or -1 if the format has more than VG_TR_MAX_ARGS or an
 * unsupported conversion (then out holds the format unchanged).
 */
int vg_TrMsgid(const char *fmt, char *out, size_t size);

/*
 * vg_TrEncodeV / vg_TrEncode — format fmt with its arguments into out.
 * Sentences (vg_TrIsSentence) become one segment; everything else is
 * plain formatted text. Supported conversions: d i u o x X c s e E f
 * F g G p, flags "-+ #0", width/precision as digits or '*', length
 * modifiers h and l. out is always terminated; too long output is cut
 * (a cut segment is still decoded, see vg_TrDecode). Returns strlen.
 */
int vg_TrEncodeV(char *out, size_t size, const char *fmt, va_list ap);
int vg_TrEncode(char *out, size_t size, const char *fmt, ...);

/*
 * vg_TrEncodeStr — a fixed text (no format processing at all, '%' in
 * it is harmless) as a segment. Used for texts that come from tables
 * (help texts marked with VG_N_) or are passed through variables.
 */
int vg_TrEncodeStr(char *out, size_t size, const char *msgid);

/*
 * vg_TrDecode — render text that may contain segments: every segment
 * is replaced by translate(msgid) (or the msgid if translate is NULL
 * or has no translation) with {1}..{9} filled in and "{pct}" as '%';
 * text outside segments is copied; stray framing bytes are dropped.
 * Never reads or writes out of bounds, also for malformed input.
 * Returns strlen(out).
 */
int vg_TrDecode(const char *in, char *out, size_t size, vg_tr_translate_fn translate);

/*
 * vg_TrHasSegment — 1 if text contains a segment start byte. Lets the
 * cgame keep ETLegacy's own [lon]/[lof] path for every other text.
 */
int vg_TrHasSegment(const char *text);

/*
 * Convenience for qagame call sites, in the style of va(): the result
 * lives in one of 8 rotating static buffers, so up to 8 results can be
 * used in one expression. Example:
 *
 *     CP(va("print \"%s\n\"", vg_Tr("Please wait %d seconds.", n)));
 *
 * vg_Tr's first argument MUST be a string literal: that is how
 * tools/vg_i18n_extract.py finds it for the .pot.
 */
const char *vg_Tr(const char *fmt, ...);
const char *vg_TrStr(const char *msgid);

/*
 * vg_TrEnglish — vg_TrDecode without translation into a rotating
 * buffer: the plain English text for the server console and logs.
 */
const char *vg_TrEnglish(const char *text);

/*
 * v0.16.0 — BILINGUAL FREE TEXT. Texts an admin writes (server banners,
 * g_vg_banner.c) are not in any catalogue, so they cannot be translated
 * by msgid. Instead the server sends BOTH variants in one segment with
 * the reserved msgid VG_TR_LANG_MSGID:
 *
 *     GS "{lang}" US english US german RS
 *
 * and the decoder shows the German one if the language set with
 * vg_TrSetLanguage starts with "de" and the German text is not empty,
 * otherwise the English one. "{lang}" is only ever written by
 * vg_TrEncodeLang (never through vg_Tr/VG_N_), so the extractor never
 * sees it and it is never put into a .po file. Old decoders would show "{lang}"; every
 * client of this mod has the same cgame as its server (pure pk3).
 */
#define VG_TR_LANG_MSGID "{lang}"

/*
 * vg_TrEncodeLang — en/de as a bilingual segment; with an empty de the
 * plain English text without a segment. Returns strlen(out).
 */
int vg_TrEncodeLang(char *out, size_t size, const char *en, const char *de);

/*
 * vg_TrSetLanguage — language for the bilingual segments of this
 * module (cgame: the player's cl_lang, set before decoding). Default
 * "en"; qagame never calls it, so the console gets English.
 */
void vg_TrSetLanguage(const char *lang);

/*
 * VG_N_ — marks a string literal for the extractor without doing
 * anything at compile time (gettext's N_). For tables whose entries
 * are sent later with vg_TrStr.
 */
#define VG_N_(x) x

#endif /* VANGUARD_GAME_BG_VG_I18N_H */

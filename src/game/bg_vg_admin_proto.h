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
 * bg_vg_admin_proto.h — the small wire protocol between the admin
 * system on the server (qagame, g_vg_admin.c) and the in-game admin
 * menu on the client (cgame cg_vg_admin.c, ui ui_vg_admin.c). Design:
 * docs/ADMIN.md "Admin menu protocol".
 *
 * Why a bg_ file: the bg_ prefix is compiled into both cgame and
 * qagame (cmake/ETLSources.cmake), so the writer and the reader share
 * one definition of the format and one validator, and
 * tests/admin/test_vg_admin.c compiles it alone (only <string.h>, C90,
 * no SDK header) to pin it.
 *
 * Server -> client commands:
 *
 *   vgadm_perms <level> [command ...]
 *       Sent at every ClientBegin and whenever the client's level or
 *       the levels file changes: the client's admin level and the
 *       admin commands it may use (names without '!'). cgame
 *       registers "!name" for console tab completion and tells the UI
 *       the level (the admin menu opens only for level > 0). Purely
 *       cosmetic: the server checks the permission of every command
 *       again, the client is never trusted.
 *
 *   vgadm_list <first> [<slot>:<level>:<shortid>:<marks> ...]
 *       Answer to the client command "vgadm_list" (needs the
 *       listplayers permission): one entry per connected player, at
 *       most VG_ADMPROTO_PER_CHUNK per command so every command stays
 *       far below the 1024-byte limit of a server command. first = 1
 *       on the first chunk (the client clears its table), 0 on the
 *       following ones. shortid = first 8 hex characters of the
 *       player's guid_sha256, "-" for none (bot, no cl_guid). marks =
 *       "-" or letters: M muted, B bot, W<n> n active warnings.
 *
 * Admin panel (v0.12.0). Sent only to clients whose cgame announced
 * that it understands them: the userinfo key "cg_vgadmpanel" >= 1
 * (a USERINFO cvar cgame registers, so an older client never sees an
 * unknown server command). The console and chat output of every
 * command is unchanged; these come IN ADDITION:
 *
 *   vgadm_out <command> "<text>"
 *       The reply to an admin command THIS client issued, the same
 *       text (vg_Tr segments included, lines separated by '\n') as the
 *       "print" it also gets. <command> = the command's name
 *       ([a-z0-9], vg_AdmProto_ValidCmdName) or "-". The panel shows
 *       it under a "!command" header.
 *
 *   vgadm_chat <kind> "<text>"
 *       An admin chat line (kind "ac") or a player report (kind
 *       "report"), sent with the normal "chat" line to every admin
 *       whose level holds the adminchat permission.
 *
 *   vgadm_fun <tyranny> <all>                                (v0.13.0)
 *       Sent right after vgadm_perms to admins (level > 0): tyranny =
 *       1 if the admin fun commands (!slap ... !lol) can run at all
 *       (vg_fun 1 and vg_fun_tyranny 1; always 0 on a cup server),
 *       all = 1 if they also accept "all" as target
 *       (vg_fun_tyranny_all 1). Each value 0 or 1; cgame passes them
 *       on to the UI as "vgadm_ui_fun <tyranny> <all>" (FUN panel of
 *       the admin menu). Cosmetic: the server checks again on use.
 *
 *   vgadm_bot <on> <bots> <axisbots> <alliesbots> <humans> <maxclients>
 *             <minbots> <maxbots> <difficulty> <moveskill> <balance>
 *             <versusteam> <ratio>                           (v0.14.0)
 *       Sent right after vgadm_fun to admins (level > 0), and pushed
 *       to admins whose level holds the bot permission whenever one of
 *       the values changes (g_vg_admin_bot.c polls Omni-bot every 2 s):
 *       the BOTS panel's status line and the state of the admin menu's
 *       BOTS button. on = 0 Omni-bot is not running (button greyed),
 *       1 running but its settings are not read yet, 2 running and
 *       every value valid. minbots/maxbots -1 = off, difficulty -1 =
 *       random (0..6), moveskill 0..4 (4 = random), balance 0/1,
 *       versusteam 0 = humans vs bots off, else the bots' team (1 Axis,
 *       2 Allies), ratio = bots per human. All 13 fields are integers;
 *       cgame range-checks every one (a line with a bad field is
 *       dropped whole) and passes them on as "vgadm_ui_bot ...".
 *
 *   vgadm_bans <page> <pages> <total>
 *   vgadm_ban <num> <shortid> <secsleft> "<name>" "<by>" "<reason>"
 *       Answer to the client command "vgadm_bans <page>" (permission
 *       showbans): a header, then one command per ban of the page
 *       (VG_ADMPROTO_BANS_PER_PAGE). secsleft -1 = permanent,
 *       0 = expired, else seconds until the ban ends.
 *
 * BANNERS page (v0.16.0, g_vg_banner.c; requested with the client
 * command "vgadm_banners", permission banner, and pushed to the issuer
 * after every !banner change):
 *
 *   vgadm_bnrs <on> <interval> <order> <count> <writable>
 *       on 0/1 (vg_banners), interval 10..3600 s, order 0 sequential /
 *       1 random, count 0..32 banners, writable 0 = the file could not
 *       be read at map start and will not be overwritten.
 *   vgadm_bnr <num> <enabled> <pos> <phase> <mode> <team> <min> <max>
 *             "<text>" "<text_de>"
 *       One banner; num 1..32 (the number !banner uses), the enums as
 *       in g_vg_banner_core.h (pos 0..4 chat/center/top/popup/console,
 *       phase 0..3, mode 0..2, team 0..3), min/max players 0..64; the
 *       texts raw, colour codes and placeholders included.
 *
 * LEVELS page (v0.16.0, g_vg_admin_levels.c):
 *
 *   vgadm_lvls <mylevel> <canedit> <writable> <count> <myletters>
 *       Answer to "vgadm_levels" (permission levlist or leveledit):
 *       the admin's level, whether it holds leveledit, 1, the number of
 *       levels and the admin's own permission letters (the page greys
 *       what he could not grant). Followed by one line per level:
 *   vgadm_lvl <level> <admins> <letters> "<name>" "<greeting>"
 *       letters = the level's permissions, one letter each
 *       (vg_Admin_PermLetters; "-" = none), checked with
 *       vg_AdmProto_ValidLetters.
 *   vgadm_lvlah <level> <page> <pages> <total>
 *   vgadm_lvla <level> <shortid> <slot> "<name>"
 *       Answer to "vgadm_lvladm <level> <page>" (permission setlevel or
 *       leveledit): one page of the stored admins of a level; slot -1 =
 *       not connected.
 *
 * Every line of these lists is sent a few per server frame
 * (vg_AdminGui_Frame), so a full list never floods the client's
 * reliable command buffer.
 *
 * cgame validates every field (numbers by range, names by class), runs
 * the texts through vg_TrDecode (the player's language) and
 * vg_AdmProto_CleanText, and hands them to the UI module HEX-ENCODED
 * (vg_AdmProto_HexEncode): a console command line can then never be
 * broken by a ';', quote or line break in a player name or reason, and
 * the text arrives byte for byte (colour codes included). The UI
 * decodes (vg_AdmProto_HexDecode) and cleans again.
 *
 * Client -> server: "vgadm_perms" (send vgadm_perms + vgadm_fun again;
 * at most once per second), "vgadm_list" (request the list), "vgadm_bans
 * <page>" (one page of local bans); every action of the menu and the
 * panel is a normal "!command <slot> ..." client command and goes
 * through the same permission check, protection rule, rate limit and
 * log as typed commands.
 */

#ifndef VANGUARD_GAME_BG_VG_ADMIN_PROTO_H
#define VANGUARD_GAME_BG_VG_ADMIN_PROTO_H

#define VG_ADMPROTO_PER_CHUNK   16   /* list entries per vgadm_list      */
#define VG_ADMPROTO_SID_LEN     8    /* = VG_ADMIN_SHORTID_LEN            */
#define VG_ADMPROTO_MARKS_MAX   16   /* marks buffer incl. NUL            */
#define VG_ADMPROTO_CMD_MAX     24   /* command name buffer incl. NUL     */
#define VG_ADMPROTO_MAX_SLOTS   64   /* = MAX_CLIENTS                     */
#define VG_ADMPROTO_LEVEL_MAX   999999
#define VG_ADMPROTO_TEXT_MAX    320  /* one panel text field incl. NUL   */
#define VG_ADMPROTO_HEX_MAX     (2 * VG_ADMPROTO_TEXT_MAX)  /* its hex form + NUL */
#define VG_ADMPROTO_BANS_PER_PAGE 10 /* vgadm_ban rows per vgadm_bans page */
#define VG_ADMPROTO_SECS_MAX    630720000  /* 20 years: secsleft upper bound */
#define VG_ADMPROTO_BANNUM_MAX  999999
#define VG_ADMPROTO_BOT_FIELDS  13   /* integers of vgadm_bot (v0.14.0)  */
/* v0.16.0 BANNERS / LEVELS pages */
#define VG_ADMPROTO_BNRHDR_FIELDS 5  /* integers of vgadm_bnrs           */
#define VG_ADMPROTO_BNR_FIELDS  8    /* integers of vgadm_bnr            */
#define VG_ADMPROTO_LETTERS_MAX 64   /* permission letters incl. NUL     */

/**
 * @brief Validate the 13 integer fields of vgadm_bot (v0.14.0).
 *
 * Ranges (inclusive): on 0..2; bots, axisbots, alliesbots, humans
 * 0..64; maxclients 1..64; minbots, maxbots -1..64; difficulty -1..6;
 * moveskill 0..4; balance 0..1; versusteam 0..2; ratio 0..99. Each
 * field is a strict decimal (vg_AdmProto_ParseInt). The client
 * rebuilds its UI command from the values, so this is the fence that
 * keeps a broken or hostile server line out of the console.
 *
 * @param fields the 13 argument strings, in protocol order
 * @param vals   receives the values
 * @return 0 if all valid, -1 if any is not (vals then undefined)
 */
int vg_AdmProto_ParseBot(const char *const fields[VG_ADMPROTO_BOT_FIELDS], int vals[VG_ADMPROTO_BOT_FIELDS]);

/**
 * @brief Validate and split one "<slot>:<level>:<shortid>:<marks>" entry
 *        of vgadm_list.
 *
 * Strict on purpose: the client rebuilds console text from these
 * fields (to hand them to the UI module), so every field must be
 * proven harmless here — slot 0..63, level 0..VG_ADMPROTO_LEVEL_MAX
 * (digits only), shortid exactly 8 lower-case hex digits or "-", marks
 * "-" or 1..15 characters of [A-Z0-9]. A hostile or broken server can
 * therefore never smuggle "; quit" or a quote through a field.
 *
 * @return 0 if valid (all out fields set; marks "" for "-"), -1 if not
 */
int vg_AdmProto_ParseListEntry(const char *entry, int *slot, int *level, char sid[VG_ADMPROTO_SID_LEN + 1], char marks[VG_ADMPROTO_MARKS_MAX]);

/**
 * @brief Format one vgadm_list entry (the server side of the above).
 *        sid "" or invalid is written as "-", marks "" as "-".
 */
void vg_AdmProto_FormatListEntry(int slot, int level, const char *sid, const char *marks, char *out, int size);

/**
 * @brief 1 if s is a plausible admin command name for vgadm_perms:
 *        1..23 characters of [a-z0-9]. The client registers "!name" as
 *        a console command for tab completion, so the rule is strict.
 */
int vg_AdmProto_ValidCmdName(const char *s);

/**
 * @brief 1 if s is "-" or exactly 8 lower-case hex digits (a short id).
 */
int vg_AdmProto_ValidSid(const char *s);

/**
 * @brief Strict decimal integer in [min, max]: optional '-' then 1..10
 *        digits, nothing else ("1e3", "+1", " 1", "" refused).
 * @return 0 and *out set if valid, -1 if not
 */
int vg_AdmProto_ParseInt(const char *s, int min, int max, int *out);

/**
 * @brief 1 if s is a vgadm_chat kind the panel knows: "ac" or "report".
 */
int vg_AdmProto_ValidChatKind(const char *s);

/**
 * @brief Copy a display text, made harmless for a quoted command
 *        argument and for drawing: control bytes (0..31, 127) are
 *        dropped (a tab becomes a blank), '"' becomes '\''. Colour codes
 *        (^1) stay. The copy is cut to size-1 bytes, never in the middle
 *        of a "^x" pair. Used on texts AFTER vg_TrDecode (the segment
 *        bytes 0x1d-0x1f are control bytes and would be dropped).
 * @return length of out
 */
int vg_AdmProto_CleanText(const char *in, char *out, int size);

/**
 * @brief Lower-case hex form of in ("" becomes "-", so the argument is
 *        never empty). Only whole bytes are written: an input too long
 *        for out is cut at a byte boundary.
 */
void vg_AdmProto_HexEncode(const char *in, char *out, int size);

/**
 * @brief Reverse of vg_AdmProto_HexEncode. "-" decodes to "". Refuses
 *        (returns -1, out "") odd length, any character outside
 *        [0-9a-f], a NUL byte and output that does not fit.
 * @return 0 if valid
 */
int vg_AdmProto_HexDecode(const char *in, char *out, int size);

/**
 * @brief Validate the 5 integers of vgadm_bnrs (v0.16.0): on 0..1,
 *        interval 10..3600, order 0..1, count 0..32, writable 0..1.
 * @return 0 if all valid (vals set), -1 if not
 */
int vg_AdmProto_ParseBannerHdr(const char *const fields[VG_ADMPROTO_BNRHDR_FIELDS], int vals[VG_ADMPROTO_BNRHDR_FIELDS]);

/**
 * @brief Validate the 8 integers of vgadm_bnr (v0.16.0): num 1..32,
 *        enabled 0..1, pos 0..4, phase 0..3, mode 0..2, team 0..3,
 *        min 0..64, max 0..64. The client rebuilds its UI command from
 *        the values, so this keeps a hostile line out of the console.
 * @return 0 if all valid (vals set), -1 if not
 */
int vg_AdmProto_ParseBanner(const char *const fields[VG_ADMPROTO_BNR_FIELDS], int vals[VG_ADMPROTO_BNR_FIELDS]);

/**
 * @brief 1 if s is "-" or 1..63 permission letters: [A-Za-z!], each at
 *        most once (v0.16.0, vgadm_lvls / vgadm_lvl). Strict because
 *        the client copies the letters into a console command for the
 *        UI.
 */
int vg_AdmProto_ValidLetters(const char *s);

#endif /* VANGUARD_GAME_BG_VG_ADMIN_PROTO_H */

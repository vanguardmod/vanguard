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
 * Client -> server: "vgadm_list" (request the list); every action of
 * the menu is a normal "!command <slot> ..." client command and goes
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

#endif /* VANGUARD_GAME_BG_VG_ADMIN_PROTO_H */

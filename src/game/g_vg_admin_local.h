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
 * g_vg_admin_local.h — private interface between the admin system's
 * game glue (g_vg_admin.c: dispatch, files, clients, the basic
 * commands) and the moderation/match commands (g_vg_admin_cmds.c).
 * Nothing outside these two files includes it; the rest of qagame
 * only sees the vg_Admin_* hooks in g_vanguard.h. Design:
 * docs/ADMIN.md.
 */

#ifndef VANGUARD_GAME_G_VG_ADMIN_LOCAL_H
#define VANGUARD_GAME_G_VG_ADMIN_LOCAL_H

#include "g_local.h"
#include "g_vanguard.h"
#include "g_vg_admin_core.h"
#include "bg_vg_admin_proto.h"
/* vg_Tr / vg_TrStr / VG_N_: replies and announcements are translatable
 * segments (docs/I18N.md). */
#include "bg_vg_i18n.h"

/* Size of the buffered reply. Replies to a client are sent as "print"
 * server commands; one command must stay below MAX_STRING_CHARS
 * (1024) including the quoting, and every command takes a slot in the
 * client's reliable command buffer (64 slots — overflowing it drops
 * the client!). So output is collected and sent in chunks of up to
 * this size instead of one command per line. */
#define VG_ADMIN_OUT_CHUNK 900

/* One running command: who issued it, with which rights, and its
 * arguments. Built by the dispatcher, passed to every handler. */
typedef struct
{
	gentity_t       *ent;                       /* NULL = server console/rcon  */
	int             clientNum;                  /* -1 = console                */
	int             level;                      /* VG_ADMIN_CONSOLE_LEVEL for console */
	char            name[VG_ADMIN_NAME_MAX];    /* sanitised display name      */
	char            shortId[VG_ADMIN_SHORTID_LEN + 1];
	vg_admin_args_t args;                       /* argv[0] = command name      */
	char            out[VG_ADMIN_OUT_CHUNK + 256];
	int             outLen;
} vg_admin_ctx_t;

typedef void (*vg_admin_fn_t)(vg_admin_ctx_t *ctx);

/* A command: name (without '!'), the permission it needs, handler,
 * syntax and one-line help for !help. */
typedef struct
{
	const char    *name;
	int           perm;
	vg_admin_fn_t fn;
	const char    *syntax;
	const char    *help;
} vg_admin_cmd_t;

/* The moderation and match commands of g_vg_admin_cmds.c, appended to
 * the dispatcher's own table. */
extern const vg_admin_cmd_t vg_admin_modCmds[];
extern const int            vg_admin_numModCmds;
/* v0.13.0 fun-mode commands (g_vg_fun_admin.c), third table of the
 * dispatcher. */
extern const vg_admin_cmd_t vg_admin_funCmds[];
extern const int            vg_admin_numFunCmds;
/* v0.14.0 !war / !insanity handlers (g_vg_fun_warcmds.c), listed in
 * vg_admin_funCmds. */
void vg_admin_cmdWar(vg_admin_ctx_t *ctx);
void vg_admin_cmdInsanity(vg_admin_ctx_t *ctx);
/* v0.16.0 !hns (g_vg_fun_warcmds.c), permission "insanity". */
void vg_admin_cmdHns(vg_admin_ctx_t *ctx);
/* v0.14.0: state line of the FUN panel's WAR / INSANITY rows (vgadm_war),
 * sent by vg_admin_sendPerms right after vgadm_fun. */
void vg_FunWar_SendState(int slot);

/* -------- shared helpers, implemented in g_vg_admin.c -------- */

/** @brief The loaded database (levels, admins, bans, mutes, warnings). */
vg_admin_db_t *vg_Admin_DB(void);

/** @brief Current Unix time (seconds, UTC), from the engine clock. */
int vg_Admin_Now(void);

/** @brief now + secs, clamped so it cannot overflow an int. */
int vg_Admin_ExpiryFrom(int now, int secs);

/** @brief Whether the issuer is the server console/rcon. */
qboolean vg_Admin_IsConsole(const vg_admin_ctx_t *ctx);

/** @brief Whether the issuer holds a permission (console: always). */
qboolean vg_Admin_Has(const vg_admin_ctx_t *ctx, int perm);

/**
 * @brief Append text to the issuer's reply (buffered, see
 *        VG_ADMIN_OUT_CHUNK); a line break is added. printf-style.
 */
void QDECL vg_Admin_Reply(vg_admin_ctx_t *ctx, const char *fmt, ...) _attribute((format(printf, 2, 3)));

/** @brief Send what is buffered (also done after every command). */
void vg_Admin_Flush(vg_admin_ctx_t *ctx);

/**
 * @brief Whether a slot's cgame understands the v0.12.0 admin panel
 *        messages (vgadm_out, vgadm_chat, vgadm_bans/vgadm_ban): its
 *        userinfo carries cg_vgadmpanel >= 1. Bots never do.
 */
qboolean vg_Admin_PanelClient(int slot);

/**
 * @brief Public message to every player (chat area) and the server
 *        console. The text must already be sanitised.
 */
void QDECL vg_Admin_Announce(const char *fmt, ...) _attribute((format(printf, 1, 2)));

/**
 * @brief Resolve argument argIndex to a connected player and apply the
 *        protection rule. Prints the reason to the issuer and returns
 *        -1 if there is no single match or the target is protected.
 * @param allowSelf whether the issuer may target themself
 */
int vg_Admin_Target(vg_admin_ctx_t *ctx, int argIndex, qboolean allowSelf);

/** @brief guid_sha256 of a slot ("" = none: bot, no cl_guid). */
const char *vg_Admin_SlotId(int slot);

/** @brief Admin level of a slot (0 if none). */
int vg_Admin_SlotLevel(int slot);

/** @brief Re-read the level of a slot from the database. */
void vg_Admin_RefreshSlot(int slot);

/** @brief Sanitised display name of a slot. */
void vg_Admin_SlotName(int slot, char *out, int size);

/**
 * @brief Write the database (atomic: temp file + rename). Refused (with
 *        a console warning) while the file on disk could not be read,
 *        so a read error can never be turned into data loss.
 * @return qtrue if written
 */
qboolean vg_Admin_SaveDB(void);

/**
 * @brief One line in the admin log (vg_adminlog) and games.log.
 * @param result  "ok", "denied", "failed", "usage", ...
 * @param target  slot of the target or -1
 * @param detail  extra text (sanitised here), may be NULL
 */
void vg_Admin_Log(const vg_admin_ctx_t *ctx, const char *result, int target, const char *detail);

/** @brief Per-slot warning counter for players without an id (bots). */
int vg_Admin_BumpLocalWarn(int slot);

/* -------- phase 2 helpers, implemented in g_vg_admin.c -------- */

/**
 * @brief Like vg_Admin_Target, but WITHOUT the protection rule: for
 *        read-only or player-side commands (!finger, !report) where a
 *        higher level of the target must not hide him. Prints the
 *        reason and returns -1 on no/ambiguous match or a refused self
 *        target.
 */
int vg_Admin_Resolve(vg_admin_ctx_t *ctx, int argIndex, qboolean allowSelf);

/* Results of vg_Admin_TargetAny. */
#define VG_ADMIN_TGT_NONE    0   /* nothing usable (message printed)  */
#define VG_ADMIN_TGT_ONLINE  1   /* *slot is a connected player        */
#define VG_ADMIN_TGT_OFFLINE 2   /* id is a stored identity, not here  */

/**
 * @brief Target resolution that also reaches players who are not
 *        connected: a "#id" argument (VG_ADMIN_OFFLINE_ID_MIN+ hex
 *        digits, or the full 64) that matches no connected player is
 *        looked up in the stored tables (vg_AdminDB_FindIdPrefix).
 *        Every other argument resolves exactly like vg_Admin_Target /
 *        vg_Admin_Resolve.
 *
 * @param protect apply the protection rule (the offline target's level
 *                comes from the admin table) — qtrue for !ban
 * @param slot    receives the slot for VG_ADMIN_TGT_ONLINE, else -1
 * @param id      receives the guid_sha256 ("" for an online player
 *                without identity)
 * @return VG_ADMIN_TGT_*
 */
int vg_Admin_TargetAny(vg_admin_ctx_t *ctx, int argIndex, qboolean allowSelf, qboolean protect, int *slot, char id[VG_ADMIN_ID_LEN + 1]);

/**
 * @brief vg_Admin_Log for a target that is not connected: the target
 *        is given by id (logged as its short id, never in full) and
 *        name.
 */
void vg_Admin_LogId(const vg_admin_ctx_t *ctx, const char *result, const char *id, const char *name, const char *detail);

/**
 * @brief Send "vgadm_perms <level> <commands...>" to a connected human
 *        player (see bg_vg_admin_proto.h): drives the admin menu and
 *        the /! tab completion on the client. Call whenever the
 *        player's level or the levels may have changed.
 */
void vg_Admin_SendPerms(int slot);

/** @brief Slot of the connected player with this id, or -1. */
int vg_Admin_SlotOfId(const char *id);

/** @brief Warning lifetime in seconds from vg_admin_warnexpire (0 = forever). */
int vg_Admin_WarnSecs(void);

/**
 * @brief Whether the name history is switched on
 *        (vg_admin_historyexpire is not "off").
 */
qboolean vg_Admin_HistoryOn(void);

/**
 * @brief Report cooldown of a slot: qtrue (and the cooldown restarted)
 *        if the slot may send a report now. The console always may.
 */
qboolean vg_Admin_ReportAllowed(int slot);

/**
 * @brief "2026-12-05 14:03" (UTC) for a Unix time, "?" on error.
 */
void vg_Admin_FormatDate(int t, char *out, int size);

/* -------- v0.14.0 !bot, implemented in g_vg_admin_bot.c -------- */

/** @brief The !bot command handler (entry in vg_admin_modCmds). */
void vg_admin_cmdBot(vg_admin_ctx_t *ctx);

/**
 * @brief Send "vgadm_bot ..." (the BOTS panel's state, see
 *        bg_vg_admin_proto.h) to one admin. Called by vg_Admin_SendPerms.
 */
void vg_AdminBot_SendState(int slot);

/**
 * @brief Poll Omni-bot's settings (every 2 s, sooner after a change)
 *        and push changed state to the admins with the bot permission.
 *        Called every frame by vg_Admin_Frame while vg_admin is on.
 */
void vg_AdminBot_Frame(int levelTime);

/**
 * @brief Omni-bot's answer to the state query, from the print hook of
 *        etbot/g_etbot_interface.cpp (declared again there, C linkage).
 */
void vg_AdminBot_OnState(const char *text);

/* -------- v0.16.0: configuration files, implemented in g_vg_admin.c -------- */

/* Emitter of vg_Admin_WriteTextFile: writes the whole file through fn
 * (one complete line per call). */
typedef void (*vg_admin_emit_fn)(vg_admin_writefn_t fn, void *fnCtx, void *emitCtx);

/**
 * @brief Rewrite a configuration file safely: refuse a read-only file
 *        (with err set), keep a timestamped backup of the old content
 *        ("<name>.YYYYMMDD-HHMM.bak", at most one per minute), then
 *        write a temp file and rename it over the old one (atomic).
 * @param err receives the reason on failure (English, for the reply
 *            and the server console)
 * @return qtrue if written
 */
qboolean vg_Admin_WriteTextFile(const char *name, vg_admin_emit_fn emit, void *emitCtx, char *err, int errSize);

/** @brief vg_Admin_WriteTextFile for the levels file (vg_adminlevels). */
qboolean vg_Admin_SaveLevels(char *err, int errSize);

/** @brief The levels file name in use (vg_adminlevels or its default). */
const char *vg_Admin_LevelsFileName(void);

/**
 * @brief Reload the levels file and the database from disk and send
 *        every connected player his (maybe new) level and command list
 *        - the body of !readconfig.
 */
void vg_Admin_ReloadAll(void);

/* -------- v0.16.0: server banners (g_vg_banner.c) -------- */

/**
 * @brief Load the banners file (vg_banners_file). Called by
 *        vg_Admin_Init once per map, also with vg_admin 0.
 */
void vg_Banner_Init(void);

/**
 * @brief Show the next banner when the interval is up. Called every
 *        frame by vg_Admin_Frame, also with vg_admin 0.
 */
void vg_Banner_Frame(int levelTime);

/** @brief The !banner command handler (entry in vg_admin_modCmds). */
void vg_admin_cmdBanner(vg_admin_ctx_t *ctx);

/**
 * @brief Client command "vgadm_banners": queue the banner list for the
 *        admin menu's BANNERS page (permission banner, at most once per
 *        second; sent a few lines per frame, see vg_AdminGui_Frame).
 */
void vg_Banner_ClientRequest(gentity_t *ent);

/** @brief Rows of the BANNERS page list (= number of banners). */
int vg_Banner_GuiCount(void);

/**
 * @brief Send one line of the BANNERS page data to slot: row -1 the
 *        header "vgadm_bnrs", else "vgadm_bnr" for banner row (0-based).
 */
void vg_Banner_GuiSend(int slot, int row);

/* -------- v0.16.0: level editor (g_vg_admin_levels.c) -------- */

/** @brief The !level command handler (entry in vg_admin_modCmds). */
void vg_admin_cmdLevel(vg_admin_ctx_t *ctx);

/**
 * @brief Client commands "vgadm_levels" (levels for the LEVELS page,
 *        permission levlist) and "vgadm_lvladm <level> <page>" (one
 *        page of stored admins of a level, permission setlevel or
 *        leveledit). Queued like the banner list.
 */
void vg_AdminLvl_ClientRequest(gentity_t *ent, const char *cmd);

/**
 * @brief Paced sending of the GUI lists (banners, levels, admins): a
 *        few server commands per client and frame, so a long list can
 *        never overflow a client's reliable command buffer (64 slots;
 *        an overflow drops the client). Called every frame.
 */
void vg_AdminGui_Frame(void);

/** @brief Queue the banner list (header + rows) for slot. */
void vg_AdminGui_QueueBanners(int slot);

/** @brief Drop a slot's queued GUI lists (disconnect, map change). */
void vg_AdminGui_Reset(int slot);

#endif /* VANGUARD_GAME_G_VG_ADMIN_LOCAL_H */

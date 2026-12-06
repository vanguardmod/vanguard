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
 * g_vg_admin_cmds.c — the moderation and match commands of the admin
 * system (kick, ban, unban, showbans, mute, unmute, warn, put, spec999,
 * lock, unlock, shuffle, swap, restart, map, nextmap, cancelvote,
 * passvote, rename; phase 2: finger, seen, ac, report and the offline
 * form of ban). Dispatch, permissions, rate limit, targeting and
 * logging are in g_vg_admin.c; the decisions (durations, protection,
 * sanitising) in the SDK-free core g_vg_admin_core.c. Design:
 * docs/ADMIN.md.
 *
 * Console injection rule (docs/ADMIN.md "Security"): commands act
 * through game functions. Where an existing console command is reused
 * (forceteam, shuffle_teams, swap_teams, map_restart, map, vstr
 * nextmap) the text is built from FIXED strings and validated
 * integers only; the single user value that reaches the console is
 * the map name of !map, which vg_Admin_ValidMapName restricts to
 * [A-Za-z0-9_-] and which must exist as maps/<name>.bsp.
 */

#include "g_vg_admin_local.h"
#include "../../etmain/ui/menudef.h"   /* CV_SVS_LOCKTEAMS, like g_referee.c */

/* The usual reply prefix: "^3!kick:^7 ". The extractor
 * (tools/vg_i18n_extract.py) expands this macro, so replies written as
 * VG_ADMIN_PFX "..." still get their full msgid in the .pot. */
#define VG_ADMIN_PFX "^3!%s:^7 "

/* i18n (docs/I18N.md): vg_Admin_Reply / vg_Admin_Announce translate
 * their format themselves. Values that are words (durations, team
 * names) are passed as nested vg_TrStr segments, and sentences are
 * never assembled from English fragments ("un" + "locked", "player" +
 * "s"): a translation needs the whole sentence. */

/* "permanent" from vg_Admin_FormatDuration is a word, not a number:
 * send it translatable; "30m"/"2h" stay as they are. */
static const char *vg_admin_trDur(const char *dur)
{
	return !strcmp(dur, "permanent") ? vg_TrStr(VG_N_("permanent")) : dur;
}

/* Sanitised "rest of the line" from argument i, or def if empty. */
static void vg_admin_reason(const vg_admin_ctx_t *ctx, int i, const char *def, char *out, int size)
{
	vg_Admin_Sanitize(vg_Admin_ArgsRest(&ctx->args, i), out, size);
	if (!out[0] && def)
	{
		Q_strncpyz(out, def, size);
	}
}

/* Warning lifetime in seconds from vg_admin_warnexpire (0 = forever).
 * Since phase 2 shared with g_vg_admin.c (vgadm_list, !finger). */
static int vg_admin_warnSecs(void)
{
	return vg_Admin_WarnSecs();
}

/* ------------------------------------------------------------------ */
/* !kick                                                               */
/* ------------------------------------------------------------------ */

static void vg_admin_cmdKick(vg_admin_ctx_t *ctx)
{
	int  t;
	char reason[VG_ADMIN_REASON_MAX];
	char nm[VG_ADMIN_NAME_MAX];

	if (ctx->args.argc < 2)
	{
		vg_Admin_Reply(ctx, "^3usage:^7 !kick <player> [reason]");
		return;
	}
	t = vg_Admin_Target(ctx, 1, qfalse);
	if (t < 0)
	{
		return;
	}
	vg_admin_reason(ctx, 2, "kicked by an admin", reason, sizeof(reason));
	vg_Admin_SlotName(t, nm, sizeof(nm));

	/* Log before the drop: ClientDisconnect clears the slot. */
	vg_Admin_Log(ctx, "ok", t, reason);
	vg_Admin_Announce("^3kick:^7 %s^7 was kicked by %s^7: %s", nm, ctx->name, reason);
	/* length 0: a plain kick, no engine temp-ban (that is what !ban
	 * is for; mixing both would make "kick" mean different things on
	 * different servers). */
	trap_DropClient(t, va("kicked: %s", reason), 0);
}

/* ------------------------------------------------------------------ */
/* !ban / !unban / !showbans                                           */
/* ------------------------------------------------------------------ */

/* Phase 2: ban an identity that is not connected (!ban #<id> ...).
 * The decisions (duration, permban, protection) were made by the
 * caller exactly as for a connected player; here only the record is
 * written. Nobody is dropped; the ban applies at his next connect. */
static void vg_admin_banOffline(vg_admin_ctx_t *ctx, const char *id, int kind, int secs, int reasonArg)
{
	char reason[VG_ADMIN_REASON_MAX];
	char nm[VG_ADMIN_NAME_MAX];
	char dur[32];
	char sid[VG_ADMIN_SHORTID_LEN + 1];
	int  now = vg_Admin_Now();
	int  num;

	Q_strncpyz(nm, vg_AdminDB_KnownName(vg_Admin_DB(), id), sizeof(nm));
	if (!nm[0])
	{
		Q_strncpyz(nm, "(offline player)", sizeof(nm));
	}
	vg_admin_reason(ctx, reasonArg, "banned by an admin", reason, sizeof(reason));
	num = vg_AdminDB_AddBan(vg_Admin_DB(), id, nm, reason, ctx->name, now, kind == 1 ? 0 : vg_Admin_ExpiryFrom(now, secs));
	if (num < 0)
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "failed: the ban table is full (%d); remove old bans with !unban", "ban", VG_ADMIN_MAX_BANS);
		vg_Admin_LogId(ctx, "failed", id, nm, "ban table full");
		return;
	}
	vg_Admin_SaveDB();
	vg_Admin_FormatDuration(kind == 1 ? 0 : secs, dur, sizeof(dur));
	vg_Admin_ShortId(id, sid);
	vg_Admin_LogId(ctx, "ok", id, nm, va("offline #%d %s %s", num, dur, reason));
	/* Not announced to everybody: the player is not here, and naming
	 * an absent player in public chat helps nobody. The issuer gets
	 * the confirmation with ban number and short id. */
	vg_Admin_Reply(ctx, VG_ADMIN_PFX "%s^7 (%s, offline) banned (%s), local ban #%d: %s", "ban", nm, sid, vg_admin_trDur(dur), num, reason);
}

static void vg_admin_cmdBan(vg_admin_ctx_t *ctx)
{
	int        t;
	int        secs = 0;
	int        kind;
	int        reasonArg = 2;
	int        now;
	int        num;
	char       reason[VG_ADMIN_REASON_MAX];
	char       nm[VG_ADMIN_NAME_MAX];
	char       dur[32];
	const char *id;
	int        kindT;
	char       offId[VG_ADMIN_ID_LEN + 1];

	if (ctx->args.argc < 2)
	{
		vg_Admin_Reply(ctx, "^3usage:^7 !ban <player|#id> [duration] [reason]   duration: 30m 2h 7d 1w ... or perm");
		return;
	}

	/* Optional duration as the 2nd argument. A word that starts with a
	 * digit MUST be a valid duration: "!ban foo 7 cheating" is refused
	 * instead of silently becoming a permanent ban with reason
	 * "7 cheating" (see vg_Admin_ParseDuration). */
	kind = -1;
	if (ctx->args.argc > 2)
	{
		kind = vg_Admin_ParseDuration(ctx->args.argv[2], &secs);
		if (kind < 0 && ctx->args.argv[2][0] >= '0' && ctx->args.argv[2][0] <= '9')
		{
			char arg[32];

			vg_Admin_Sanitize(ctx->args.argv[2], arg, sizeof(arg));
			vg_Admin_Reply(ctx, VG_ADMIN_PFX "'%s' is not a duration; use a unit: 30m, 2h, 7d, 1w (or perm)", "ban", arg);
			return;
		}
		if (kind >= 0)
		{
			reasonArg = 3;
		}
	}
	if (kind < 0)
	{
		kind = 1;   /* no duration given: permanent */
	}
	if (kind == 1 && !vg_Admin_Has(ctx, VG_PERM_PERMBAN))
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "you may only ban for a limited time: !ban <player> <duration> [reason]", "ban");
		vg_Admin_Log(ctx, "denied", -1, "permanent ban without permban");
		return;
	}

	/* Phase 2: "#id" also reaches players who are not connected (from
	 * !seen, !finger, the log or the website). The protection rule
	 * applies to them as well: their level comes from the admin
	 * table. */
	kindT = vg_Admin_TargetAny(ctx, 1, qfalse, qtrue, &t, offId);
	if (kindT == VG_ADMIN_TGT_NONE)
	{
		return;
	}
	if (kindT == VG_ADMIN_TGT_OFFLINE)
	{
		vg_admin_banOffline(ctx, offId, kind, secs, reasonArg);
		return;
	}
	vg_Admin_SlotName(t, nm, sizeof(nm));
	id = vg_Admin_SlotId(t);
	if (!id[0])
	{
		/* No identity, nothing to ban. Bots, and clients without a
		 * cl_guid; an IP ban (engine addip) is the fallback for the
		 * latter, deliberately not automatic (shared IPs). */
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "%s^7 has no valid cl_guid (bot or old client) and cannot be banned; use !kick", "ban", nm);
		vg_Admin_Log(ctx, "failed", t, "no identity");
		return;
	}

	vg_admin_reason(ctx, reasonArg, "banned by an admin", reason, sizeof(reason));
	now = vg_Admin_Now();
	num = vg_AdminDB_AddBan(vg_Admin_DB(), id, level.clients[t].pers.netname, reason, ctx->name, now,
	                        kind == 1 ? 0 : vg_Admin_ExpiryFrom(now, secs));
	if (num < 0)
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "failed: the ban table is full (%d); remove old bans with !unban", "ban", VG_ADMIN_MAX_BANS);
		vg_Admin_Log(ctx, "failed", t, "ban table full");
		return;
	}
	vg_Admin_SaveDB();
	vg_Admin_FormatDuration(kind == 1 ? 0 : secs, dur, sizeof(dur));

	vg_Admin_Log(ctx, "ok", t, va("#%d %s %s", num, dur, reason));
	vg_Admin_Announce("^3ban:^7 %s^7 was banned (%s) by %s^7: %s", nm, vg_admin_trDur(dur), ctx->name, reason);
	trap_DropClient(t, va("banned from this server (local ban #%d, %s): %s", num, dur, reason), 0);
}

static void vg_admin_cmdUnban(vg_admin_ctx_t *ctx)
{
	int            num;
	int            i;
	vg_admin_rec_t ban;

	if (ctx->args.argc < 2 || vg_Admin_ParseInt(ctx->args.argv[1][0] == '#' ? ctx->args.argv[1] + 1 : ctx->args.argv[1], &num) != 0)
	{
		vg_Admin_Reply(ctx, "^3usage:^7 !unban <ban number>   (numbers: !showbans)");
		return;
	}
	i = vg_AdminDB_FindBanNum(vg_Admin_DB(), num);
	if (i < 0)
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "there is no local ban #%d", "unban", num);
		return;
	}
	ban = vg_Admin_DB()->bans[i];
	vg_AdminDB_RemoveBan(vg_Admin_DB(), i);
	vg_Admin_SaveDB();
	vg_Admin_Reply(ctx, VG_ADMIN_PFX "local ban #%d of %s^7 (%.8s) removed", "unban", num, ban.name, ban.id);
	vg_Admin_Log(ctx, "ok", -1, va("#%d %.8s %s", num, ban.id, ban.name));
}

/* Bans per !showbans page: fits one reply chunk comfortably. */
#define VG_ADMIN_BANS_PER_PAGE 10

static void vg_admin_cmdShowbans(vg_admin_ctx_t *ctx)
{
	vg_admin_db_t *db   = vg_Admin_DB();
	int           page  = 1;
	int           pages;
	int           i;
	int           now   = vg_Admin_Now();

	if (ctx->args.argc > 1 && (vg_Admin_ParseInt(ctx->args.argv[1], &page) != 0 || page < 1))
	{
		vg_Admin_Reply(ctx, "^3usage:^7 !showbans [page]");
		return;
	}
	if (db->numBans == 0)
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "no local bans", "showbans");
		return;
	}
	pages = (db->numBans + VG_ADMIN_BANS_PER_PAGE - 1) / VG_ADMIN_BANS_PER_PAGE;
	if (page > pages)
	{
		page = pages;
	}
	vg_Admin_Reply(ctx, VG_ADMIN_PFX "local bans, page %d/%d (newest last)", "showbans", page, pages);
	for (i = (page - 1) * VG_ADMIN_BANS_PER_PAGE; i < db->numBans && i < page * VG_ADMIN_BANS_PER_PAGE; i++)
	{
		const vg_admin_rec_t *b = &db->bans[i];
		char                 left[32];
		char                 sid[VG_ADMIN_SHORTID_LEN + 1];

		if (b->expires == 0)
		{
			Q_strncpyz(left, "permanent", sizeof(left));
		}
		else
		{
			vg_Admin_FormatDuration(b->expires - now, left, sizeof(left));
			if (b->expires - now <= 0)
			{
				Q_strncpyz(left, "expired", sizeof(left));
			}
		}
		vg_Admin_ShortId(b->id, sid);
		vg_Admin_Reply(ctx, "  #%-4d %-8s %-10s %s^7 by %s^7: %s", b->num, sid, left, b->name, b->by, b->reason);
	}
	if (page < pages)
	{
		vg_Admin_Reply(ctx, "  more: !showbans %d", page + 1);
	}
}

/* ------------------------------------------------------------------ */
/* !mute / !unmute / !warn                                             */
/* ------------------------------------------------------------------ */

static void vg_admin_cmdMute(vg_admin_ctx_t *ctx)
{
	int        t;
	int        secs = 0;
	int        kind = 1;
	int        reasonArg = 2;
	int        now;
	char       reason[VG_ADMIN_REASON_MAX];
	char       nm[VG_ADMIN_NAME_MAX];
	char       dur[32];
	const char *id;

	if (ctx->args.argc < 2)
	{
		vg_Admin_Reply(ctx, "^3usage:^7 !mute <player> [duration] [reason]");
		return;
	}
	if (ctx->args.argc > 2)
	{
		int k = vg_Admin_ParseDuration(ctx->args.argv[2], &secs);

		if (k < 0 && ctx->args.argv[2][0] >= '0' && ctx->args.argv[2][0] <= '9')
		{
			vg_Admin_Reply(ctx, VG_ADMIN_PFX "not a duration; use a unit: 30s, 10m, 1h (or perm)", "mute");
			return;
		}
		if (k >= 0)
		{
			kind      = k;
			reasonArg = 3;
		}
	}
	t = vg_Admin_Target(ctx, 1, qfalse);
	if (t < 0)
	{
		return;
	}
	vg_Admin_SlotName(t, nm, sizeof(nm));
	vg_admin_reason(ctx, reasonArg, "", reason, sizeof(reason));

	/* Stored for players with an identity, so leaving and rejoining
	 * does not lift it. Bots/no-GUID players are muted for the
	 * session only (there is nothing to store it under). */
	id  = vg_Admin_SlotId(t);
	now = vg_Admin_Now();
	if (id[0])
	{
		if (vg_AdminDB_SetMute(vg_Admin_DB(), id, level.clients[t].pers.netname, reason, ctx->name, now,
		                       kind == 1 ? 0 : vg_Admin_ExpiryFrom(now, secs)) != 0)
		{
			vg_Admin_Reply(ctx, VG_ADMIN_PFX "the mute table is full; muted for this session only", "mute");
		}
		else
		{
			vg_Admin_SaveDB();
		}
	}
	else if (kind == 0)
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "%s^7 has no identity: muted until !unmute or disconnect (no timer)", "mute", nm);
	}

	level.clients[t].sess.muted = qtrue;
	ClientUserinfoChanged(t);
	vg_Admin_FormatDuration(kind == 1 ? 0 : secs, dur, sizeof(dur));
	/* i18n: with and without reason are two sentences (no ": " glued
	 * in), the duration is a nested segment. */
	{
		const char *d = kind == 1 ? vg_TrStr(VG_N_("until unmuted")) : vg_admin_trDur(dur);

		if (reason[0])
		{
			trap_SendServerCommand(t, va("cpm \"%s\"", vg_Tr("^3You have been muted (%s): %s", d, reason)));
			vg_Admin_Announce("^3mute:^7 %s^7 was muted (%s) by %s^7: %s", nm, d, ctx->name, reason);
		}
		else
		{
			trap_SendServerCommand(t, va("cpm \"%s\"", vg_Tr("^3You have been muted (%s)", d)));
			vg_Admin_Announce("^3mute:^7 %s^7 was muted (%s) by %s^7", nm, d, ctx->name);
		}
	}
	vg_Admin_Log(ctx, "ok", t, va("%s %s", dur, reason));
}

static void vg_admin_cmdUnmute(vg_admin_ctx_t *ctx)
{
	int        t;
	char       nm[VG_ADMIN_NAME_MAX];
	const char *id;
	qboolean   had;

	if (ctx->args.argc < 2)
	{
		vg_Admin_Reply(ctx, "^3usage:^7 !unmute <player>");
		return;
	}
	/* The protection rule applies like for every targeted command:
	 * one rule for all is easier to reason about than exceptions. */
	t = vg_Admin_Target(ctx, 1, qfalse);
	if (t < 0)
	{
		return;
	}
	vg_Admin_SlotName(t, nm, sizeof(nm));
	id  = vg_Admin_SlotId(t);
	had = level.clients[t].sess.muted;
	if (id[0] && vg_AdminDB_RemoveMute(vg_Admin_DB(), id))
	{
		had = qtrue;
		vg_Admin_SaveDB();
	}
	if (!had)
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "%s^7 is not muted", "unmute", nm);
		return;
	}
	level.clients[t].sess.muted = qfalse;
	ClientUserinfoChanged(t);
	trap_SendServerCommand(t, va("cpm \"%s\"", vg_Tr("^2You have been unmuted")));  /* i18n */
	vg_Admin_Announce("^3unmute:^7 %s^7 was unmuted by %s^7", nm, ctx->name);
	vg_Admin_Log(ctx, "ok", t, NULL);
}

static void vg_admin_cmdWarn(vg_admin_ctx_t *ctx)
{
	int        t;
	int        count;
	char       reason[VG_ADMIN_REASON_MAX];
	char       nm[VG_ADMIN_NAME_MAX];
	const char *id;

	if (ctx->args.argc < 3)
	{
		vg_Admin_Reply(ctx, "^3usage:^7 !warn <player> <reason>");
		return;
	}
	t = vg_Admin_Target(ctx, 1, qfalse);
	if (t < 0)
	{
		return;
	}
	vg_Admin_SlotName(t, nm, sizeof(nm));
	vg_admin_reason(ctx, 2, "", reason, sizeof(reason));
	id = vg_Admin_SlotId(t);
	if (id[0])
	{
		int now = vg_Admin_Now();

		vg_AdminDB_AddWarn(vg_Admin_DB(), id, level.clients[t].pers.netname, reason, ctx->name, now);
		vg_Admin_SaveDB();
		count = vg_AdminDB_CountWarns(vg_Admin_DB(), id, now, vg_admin_warnSecs());
	}
	else
	{
		count = vg_Admin_BumpLocalWarn(t);
	}

	/* Center print: a warning must be seen, not lost in the chat. */
	trap_SendServerCommand(t, va("cp \"%s\"", vg_Tr("^1WARNING ^7(%d)^1: ^7%s", count, reason)));  /* i18n */
	vg_Admin_Announce("^3warn:^7 %s^7 was warned by %s^7 (%d): %s", nm, ctx->name, count, reason);
	vg_Admin_Log(ctx, "ok", t, va("(%d) %s", count, reason));

	if (vg_admin_warnlimit.integer > 0 && count >= vg_admin_warnlimit.integer)
	{
		vg_Admin_Announce("^3warn:^7 %s^7 reached %d warnings and is kicked", nm, count);
		vg_Admin_Log(ctx, "warnlimit-kick", t, NULL);
		trap_DropClient(t, va("kicked: too many warnings (%d)", count), 0);
	}
}

/* ------------------------------------------------------------------ */
/* !put / !spec999                                                     */
/* ------------------------------------------------------------------ */

/* Team letter for forceteam from what the admin typed, or NULL. */
static const char *vg_admin_teamArg(const char *s)
{
	if (!Q_stricmp(s, "r") || !Q_stricmp(s, "red") || !Q_stricmp(s, "axis"))
	{
		return "r";
	}
	if (!Q_stricmp(s, "b") || !Q_stricmp(s, "blue") || !Q_stricmp(s, "allies"))
	{
		return "b";
	}
	if (!Q_stricmp(s, "s") || !Q_stricmp(s, "spec") || !Q_stricmp(s, "spectator") || !Q_stricmp(s, "spectators"))
	{
		return "s";
	}
	return NULL;
}

static void vg_admin_cmdPut(vg_admin_ctx_t *ctx)
{
	int        t;
	const char *team;
	char       nm[VG_ADMIN_NAME_MAX];

	if (ctx->args.argc < 3 || !(team = vg_admin_teamArg(ctx->args.argv[2])))
	{
		vg_Admin_Reply(ctx, "^3usage:^7 !put <player> <r|b|s>   (axis, allies, spectators)");
		return;
	}
	t = vg_Admin_Target(ctx, 1, qtrue);   /* putting yourself is fine */
	if (t < 0)
	{
		return;
	}
	if (level.clients[t].pers.connected != CON_CONNECTED)
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "that player is still connecting", "put");
		return;
	}
	/* Bots never go to the spectators (vg_Admin_PutAllowed explains
	 * why): the admin menu's "PUT SPEC" button on a bot used to end in
	 * Omni-bot script errors, the bot being kicked and a different bot
	 * joining. Refuse with a hint instead; the console is refused too,
	 * because the result would be just as broken. The stock rcon
	 * command forceteam is left untouched (upstream behaviour). */
	if (!vg_Admin_PutAllowed((g_entities[t].r.svFlags & SVF_BOT) ? 1 : 0, team[0]))
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "bots cannot be spectators (Omni-bot would drop and replace the bot); lower the bot count with 'bot maxbots' instead", "put");
		vg_Admin_Log(ctx, "denied", t, team);
		return;
	}
	vg_Admin_SlotName(t, nm, sizeof(nm));
	/* Reuse the engine-side forceteam (keeps weapon selection logic
	 * in one place). Only a slot number and a fixed letter go into the
	 * console text. */
	trap_SendConsoleCommand(EXEC_APPEND, va("forceteam %d %s\n", t, team));
	/* i18n: team names are nested segments (German: Achsenmaechte,
	 * Alliierte, die Zuschauer). */
	vg_Admin_Announce("^3put:^7 %s^7 was moved to %s by %s^7", nm,
	                  vg_TrStr(team[0] == 'r' ? VG_N_("^1Axis^7") : team[0] == 'b' ? VG_N_("^4Allies^7") : VG_N_("the spectators")),
	                  ctx->name);
	vg_Admin_Log(ctx, "ok", t, team);
}

static void vg_admin_cmdSpec999(vg_admin_ctx_t *ctx)
{
	int i;
	int moved = 0;

	for (i = 0; i < MAX_CLIENTS; i++)
	{
		gclient_t *cl = &level.clients[i];

		if (cl->pers.connected != CON_CONNECTED || (g_entities[i].r.svFlags & SVF_BOT))
		{
			continue;
		}
		if (cl->sess.sessionTeam != TEAM_AXIS && cl->sess.sessionTeam != TEAM_ALLIES)
		{
			continue;
		}
		if (cl->ps.ping < 999)
		{
			continue;
		}
		/* Not a targeted command (no protection check): a 999 ping
		 * player is gone, whatever his level. */
		trap_SendConsoleCommand(EXEC_APPEND, va("forceteam %d s\n", i));
		moved++;
	}
	if (moved)
	{
		/* i18n: singular and plural are separate sentences. */
		if (moved == 1)
		{
			vg_Admin_Announce("^3spec999:^7 1 player with ping 999 moved to the spectators by %s^7", ctx->name);
		}
		else
		{
			vg_Admin_Announce("^3spec999:^7 %d players with ping 999 moved to the spectators by %s^7", moved, ctx->name);
		}
	}
	else
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "nobody has ping 999", "spec999");
	}
	vg_Admin_Log(ctx, "ok", -1, va("%d moved", moved));
}

/* ------------------------------------------------------------------ */
/* Teams and match                                                     */
/* ------------------------------------------------------------------ */

/* Lock or unlock both teams. Same effect as the referee command
 * (g_referee.c G_refLockTeams_cmd), with an admin message. */
static void vg_admin_lockTeams(vg_admin_ctx_t *ctx, qboolean fLock)
{
	/* An empty team cannot be locked (nobody could join it again
	 * without an invite) — the referee command has the same rule. */
	teamInfo[TEAM_AXIS].team_lock   = (TeamCount(-1, TEAM_AXIS)) ? fLock : qfalse;
	teamInfo[TEAM_ALLIES].team_lock = (TeamCount(-1, TEAM_ALLIES)) ? fLock : qfalse;
	if (fLock)
	{
		level.server_settings |= CV_SVS_LOCKTEAMS;
	}
	else
	{
		level.server_settings &= ~CV_SVS_LOCKTEAMS;
	}
	trap_SetConfigstring(CS_SERVERTOGGLES, va("%d", level.server_settings));
	/* i18n: two whole sentences instead of "%slocked" + "un". */
	if (fLock)
	{
		vg_Admin_Announce("^3lock:^7 teams were locked by %s^7", ctx->name);
	}
	else
	{
		vg_Admin_Announce("^3unlock:^7 teams were unlocked by %s^7", ctx->name);
	}
	vg_Admin_Log(ctx, "ok", -1, NULL);
}

static void vg_admin_cmdLock(vg_admin_ctx_t *ctx)
{
	vg_admin_lockTeams(ctx, qtrue);
}

static void vg_admin_cmdUnlock(vg_admin_ctx_t *ctx)
{
	vg_admin_lockTeams(ctx, qfalse);
}

/* Commands that only run a fixed console command. `what` is a
 * VG_N_-marked phrase, sent as a nested translatable segment. */
static void vg_admin_fixedConsole(vg_admin_ctx_t *ctx, const char *text, const char *what)
{
	trap_SendConsoleCommand(EXEC_APPEND, text);
	vg_Admin_Announce("^3%s:^7 %s by %s^7", ctx->args.argv[0], vg_TrStr(what), ctx->name);
	vg_Admin_Log(ctx, "ok", -1, NULL);
}

static void vg_admin_cmdShuffle(vg_admin_ctx_t *ctx)
{
	/* shuffle_teams = by XP, with a map restart (the stock command). */
	vg_admin_fixedConsole(ctx, "shuffle_teams\n", VG_N_("teams shuffled"));
}

static void vg_admin_cmdSwap(vg_admin_ctx_t *ctx)
{
	vg_admin_fixedConsole(ctx, "swap_teams\n", VG_N_("teams swapped"));
}

static void vg_admin_cmdRestart(vg_admin_ctx_t *ctx)
{
	vg_admin_fixedConsole(ctx, "map_restart 0\n", VG_N_("map restarted"));
}

static void vg_admin_cmdNextmap(vg_admin_ctx_t *ctx)
{
	vg_admin_fixedConsole(ctx, "vstr nextmap\n", VG_N_("next map"));
}

static void vg_admin_cmdMap(vg_admin_ctx_t *ctx)
{
	fileHandle_t f;
	int          len;
	char         path[MAX_QPATH];

	if (ctx->args.argc < 2)
	{
		vg_Admin_Reply(ctx, "^3usage:^7 !map <mapname>");
		return;
	}
	/* The only user text that ever reaches the console: validated
	 * strictly, then checked to exist (a typo must not drop every
	 * player to a "could not load map" error). */
	if (!vg_Admin_ValidMapName(ctx->args.argv[1]))
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "invalid map name (letters, digits, _ and - only)", "map");
		return;
	}
	Com_sprintf(path, sizeof(path), "maps/%s.bsp", ctx->args.argv[1]);
	len = trap_FS_FOpenFile(path, &f, FS_READ);
	if (len < 0 || !f)
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "map '%s' is not installed on this server", "map", ctx->args.argv[1]);
		return;
	}
	trap_FS_FCloseFile(f);
	trap_SendConsoleCommand(EXEC_APPEND, va("map %s\n", ctx->args.argv[1]));
	vg_Admin_Announce("^3map:^7 changing to %s by %s^7", ctx->args.argv[1], ctx->name);
	vg_Admin_Log(ctx, "ok", -1, ctx->args.argv[1]);
}

static void vg_admin_vote(vg_admin_ctx_t *ctx, qboolean pass)
{
	if (!level.voteInfo.voteTime)
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "no vote is running", ctx->args.argv[0]);
		return;
	}
	/* Same flags the console commands passvote/cancelvote set; the
	 * vote code acts on them in its next check. */
	if (pass)
	{
		level.voteInfo.votePassed = 1;
	}
	else
	{
		level.voteInfo.voteCanceled = 1;
	}
	/* i18n: whole sentences instead of a "passed"/"cancelled" word. */
	if (pass)
	{
		vg_Admin_Announce("^3%s:^7 the vote was passed by %s^7", ctx->args.argv[0], ctx->name);
	}
	else
	{
		vg_Admin_Announce("^3%s:^7 the vote was cancelled by %s^7", ctx->args.argv[0], ctx->name);
	}
	vg_Admin_Log(ctx, "ok", -1, NULL);
}

static void vg_admin_cmdCancelvote(vg_admin_ctx_t *ctx)
{
	vg_admin_vote(ctx, qfalse);
}

static void vg_admin_cmdPassvote(vg_admin_ctx_t *ctx)
{
	vg_admin_vote(ctx, qtrue);
}

/* ------------------------------------------------------------------ */
/* !rename                                                             */
/* ------------------------------------------------------------------ */

static void vg_admin_cmdRename(vg_admin_ctx_t *ctx)
{
	int  t;
	char newName[VG_ADMIN_NAME_MAX];
	char oldName[VG_ADMIN_NAME_MAX];
	char clean[VG_ADMIN_NAME_MAX];
	char userinfo[MAX_INFO_STRING];

	if (ctx->args.argc < 3)
	{
		vg_Admin_Reply(ctx, "^3usage:^7 !rename <player> <new name>");
		return;
	}
	t = vg_Admin_Target(ctx, 1, qtrue);
	if (t < 0)
	{
		return;
	}
	/* Sanitised: no '\\' (would break the userinfo string), no '"' or
	 * control characters; and it must still contain something visible. */
	vg_Admin_Sanitize(vg_Admin_ArgsRest(&ctx->args, 2), newName, sizeof(newName));
	vg_Admin_CleanName(newName, clean, sizeof(clean));
	if (!clean[0])
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "the new name is empty", "rename");
		return;
	}
	vg_Admin_SlotName(t, oldName, sizeof(oldName));
	trap_GetUserinfo(t, userinfo, sizeof(userinfo));
	Info_SetValueForKey(userinfo, "name", newName);
	trap_SetUserinfo(t, userinfo);
	ClientUserinfoChanged(t);
	/* Like in every admin system without a client-side hook: the
	 * player's own name cvar is unchanged, so his next userinfo update
	 * (e.g. /name) can set another name again. */
	vg_Admin_Announce("^3rename:^7 %s^7 was renamed to %s^7 by %s^7", oldName, newName, ctx->name);
	vg_Admin_Log(ctx, "ok", t, newName);
}

/* ------------------------------------------------------------------ */
/* Phase 2: !finger / !seen                                            */
/* ------------------------------------------------------------------ */

/* Ages for "last seen": "3d 4h ago", "now". */
/* i18n: out receives a vg_Tr segment ("just now", "<d> ago"), which
 * is plain bytes and can be copied; the player's cgame translates it
 * when it is shown as a value inside a reply. Callers size out with
 * VG_ADMIN_TRVAL_MAX for the segment overhead. */
#define VG_ADMIN_TRVAL_MAX 96

static void vg_admin_ago(int then, int now, char *out, int size)
{
	char d[32];

	if (then <= 0)
	{
		Q_strncpyz(out, "?", size);
		return;
	}
	if (now - then < 60)
	{
		Q_strncpyz(out, vg_TrStr(VG_N_("just now")), size);
		return;
	}
	vg_Admin_FormatDuration(now - then, d, sizeof(d));
	Q_strncpyz(out, vg_Tr("%s ago", d), size);
}

/* The aliases of a history record as one line: "a, b, c". */
static void vg_admin_aliasLine(const vg_admin_player_t *pl, int from, char *out, int size)
{
	int a;

	out[0] = '\0';
	for (a = from; a < pl->numAliases; a++)
	{
		if (out[0])
		{
			Q_strcat(out, size, "^7, ");
		}
		Q_strcat(out, size, pl->aliases[a]);
	}
}

static void vg_admin_cmdFinger(vg_admin_ctx_t *ctx)
{
	vg_admin_db_t *db = vg_Admin_DB();
	int           t;
	int           kind;
	int           lvl;
	int           li;
	int           now = vg_Admin_Now();
	int           i;
	char          id[VG_ADMIN_ID_LEN + 1];
	char          nm[VG_ADMIN_NAME_MAX];
	char          sid[VG_ADMIN_SHORTID_LEN + 1];
	const char    *shown;

	if (ctx->args.argc < 2)
	{
		vg_Admin_Reply(ctx, "^3usage:^7 !finger <player|#id>");
		return;
	}
	/* Read-only: no protection rule (a higher level must not hide
	 * someone from a moderator's look-up), self allowed. */
	kind = vg_Admin_TargetAny(ctx, 1, qtrue, qfalse, &t, id);
	if (kind == VG_ADMIN_TGT_NONE)
	{
		return;
	}
	if (kind == VG_ADMIN_TGT_ONLINE)
	{
		vg_Admin_SlotName(t, nm, sizeof(nm));
		lvl = vg_Admin_SlotLevel(t);
	}
	else
	{
		Q_strncpyz(nm, vg_AdminDB_KnownName(db, id), sizeof(nm));
		lvl = vg_AdminDB_LevelOf(db, id);
	}
	li = vg_AdminDB_FindLevel(db, lvl);
	/* i18n: one whole sentence per case instead of a glued "where"
	 * part; placeholder words go as nested vg_TrStr segments. */
	shown = nm[0] ? nm : vg_TrStr(VG_N_("(unknown name)"));
	if (kind == VG_ADMIN_TGT_ONLINE)
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "%s^7 (online, slot %d)", "finger", shown, t);
	}
	else
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "%s^7 (offline)", "finger", shown);
	}
	/* Level names are configured by the server admin: shown as written. */
	vg_Admin_Reply(ctx, "  level:    %d %s^7", lvl, li >= 0 ? db->levels[li].name : vg_TrStr(VG_N_("(undefined)")));
	if (!id[0])
	{
		/* Online without identity: only the session counter exists. */
		vg_Admin_Reply(ctx, "  id:       - (bot or no valid cl_guid: nothing is stored)");
		/* Session warnings of id-less players are shown by
		 * !listplayers (W<n>); nothing else exists to show here. */
		return;
	}
	vg_Admin_ShortId(id, sid);
	vg_Admin_Reply(ctx, "  id:       %s", sid);

	i = vg_AdminDB_FindPlayer(db, id);
	if (i >= 0)
	{
		char d1[32];
		char d2[32];
		char ago[VG_ADMIN_TRVAL_MAX];
		char al[512];

		vg_Admin_FormatDate(db->players[i].first, d1, sizeof(d1));
		vg_Admin_FormatDate(db->players[i].last, d2, sizeof(d2));
		vg_admin_ago(db->players[i].last, now, ago, sizeof(ago));
		vg_Admin_Reply(ctx, "  seen:     first %s UTC, last %s UTC (%s)", d1, d2, ago);
		vg_admin_aliasLine(&db->players[i], 0, al, sizeof(al));
		if (al[0])
		{
			vg_Admin_Reply(ctx, "  aliases:  %s^7", al);
		}
		else
		{
			vg_Admin_Reply(ctx, "  aliases:  (none)");
		}
	}
	else
	{
		vg_Admin_Reply(ctx, "  seen:     no name history stored");
	}

	vg_Admin_Reply(ctx, "  warnings: %d active", vg_AdminDB_CountWarns(db, id, now, vg_admin_warnSecs()));

	i = vg_AdminDB_FindMute(db, id, now);
	if (i >= 0)
	{
		char       buf[32];
		const char *left;

		if (db->mutes[i].expires == 0)
		{
			left = vg_TrStr(VG_N_("until unmuted"));
		}
		else
		{
			vg_Admin_FormatDuration(db->mutes[i].expires - now, buf, sizeof(buf));
			left = buf;
		}
		vg_Admin_Reply(ctx, "  muted:    %s, by %s^7: %s", left, db->mutes[i].by, db->mutes[i].reason);
	}
	i = vg_AdminDB_FindBan(db, id, now);
	if (i >= 0)
	{
		char       buf[32];
		const char *left;

		if (db->bans[i].expires == 0)
		{
			left = vg_TrStr(VG_N_("permanent"));
		}
		else
		{
			vg_Admin_FormatDuration(db->bans[i].expires - now, buf, sizeof(buf));
			left = buf;
		}
		vg_Admin_Reply(ctx, "  banned:   local ban #%d (%s), by %s^7: %s", db->bans[i].num, left, db->bans[i].by, db->bans[i].reason);
	}
}

/* Most !seen results per answer: enough to find someone, short enough
 * for one reply chunk. */
#define VG_ADMIN_SEEN_MAX 5

/* One !seen line for history record i. */
static void vg_admin_seenLine(vg_admin_ctx_t *ctx, int i, int now)
{
	const vg_admin_player_t *pl = &vg_Admin_DB()->players[i];
	char                    sid[VG_ADMIN_SHORTID_LEN + 1];
	char                    when[VG_ADMIN_TRVAL_MAX];
	char                    al[256];
	int                     slot = vg_Admin_SlotOfId(pl->id);

	vg_Admin_ShortId(pl->id, sid);
	if (slot >= 0)
	{
		Q_strncpyz(when, vg_Tr("online now (slot %d)", slot), sizeof(when));
	}
	else
	{
		vg_admin_ago(pl->last, now, when, sizeof(when));
	}
	vg_admin_aliasLine(pl, 1, al, sizeof(al));
	/* i18n: two formats instead of a glued " - also: " */
	if (al[0])
	{
		vg_Admin_Reply(ctx, "  %-8s %s^7 - %s - also: %s^7", sid, pl->numAliases > 0 ? pl->aliases[0] : "?", when, al);
	}
	else
	{
		vg_Admin_Reply(ctx, "  %-8s %s^7 - %s^7", sid, pl->numAliases > 0 ? pl->aliases[0] : "?", when);
	}
}

static void vg_admin_cmdSeen(vg_admin_ctx_t *ctx)
{
	vg_admin_db_t *db = vg_Admin_DB();
	int           m[VG_ADMIN_SEEN_MAX];
	int           n;
	int           i;
	int           now = vg_Admin_Now();

	if (ctx->args.argc < 2)
	{
		vg_Admin_Reply(ctx, "^3usage:^7 !seen <name|#id>");
		return;
	}
	if (!vg_Admin_HistoryOn())
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "the name history is switched off on this server (vg_admin_historyexpire off)", "seen");
		return;
	}
	if (ctx->args.argv[1][0] == '#')
	{
		char id[VG_ADMIN_ID_LEN + 1];

		n = vg_AdminDB_FindIdPrefix(db, ctx->args.argv[1], id);
		i = n == 1 ? vg_AdminDB_FindPlayer(db, id) : -1;
		if (i < 0)
		{
			/* i18n: whole sentences as the literal format */
			if (n > 1)
			{
				vg_Admin_Reply(ctx, VG_ADMIN_PFX "more than one stored player has that id, give more digits", "seen");
			}
			else
			{
				vg_Admin_Reply(ctx, VG_ADMIN_PFX "no name history for that id (at least 8 hex digits)", "seen");
			}
			return;
		}
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "id  name - last seen", "seen");
		vg_admin_seenLine(ctx, i, now);
		return;
	}
	/* The rest of the line is the name, so "!seen Big Boss" works
	 * without quotes. */
	n = vg_AdminDB_SearchName(db, vg_Admin_ArgsRest(&ctx->args, 1), m, VG_ADMIN_SEEN_MAX);
	if (n == 0)
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "nobody with that name in the history", "seen");
		return;
	}
	/* i18n: singular and plural as separate sentences */
	if (n == 1)
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "id  name - last seen (1 match)", "seen");
	}
	else
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "id  name - last seen (%d matches, newest first)", "seen", n);
	}
	for (i = 0; i < n && i < VG_ADMIN_SEEN_MAX; i++)
	{
		vg_admin_seenLine(ctx, m[i], now);
	}
	if (n > VG_ADMIN_SEEN_MAX)
	{
		vg_Admin_Reply(ctx, "  ... %d more; use a longer part of the name", n - VG_ADMIN_SEEN_MAX);
	}
}

/* ------------------------------------------------------------------ */
/* Phase 2: admin chat and reports                                     */
/* ------------------------------------------------------------------ */

/* Send a chat line to every connected human whose level holds the
 * adminchat permission. Returns how many received it. The text is
 * sanitised by the caller. kind ("ac" or "report") tags the extra
 * vgadm_chat copy for the admin panel (v0.12.0); the chat line itself
 * is unchanged. */
static int vg_admin_toAdmins(const char *kind, const char *text)
{
	int i;
	int n = 0;

	for (i = 0; i < MAX_CLIENTS; i++)
	{
		if (level.clients[i].pers.connected != CON_CONNECTED || (g_entities[i].r.svFlags & SVF_BOT))
		{
			continue;
		}
		if (!vg_AdminDB_LevelHasPerm(vg_Admin_DB(), vg_Admin_SlotLevel(i), VG_PERM_ADMINCHAT))
		{
			continue;
		}
		trap_SendServerCommand(i, va("chat \"%s\"", text));
		/* The panel's ADMIN CHAT view: the same (still vg_Tr-encoded,
		 * quote-free) text; cgame translates and cleans it. */
		if (vg_Admin_PanelClient(i))
		{
			trap_SendServerCommand(i, va("vgadm_chat %s \"%s\"", kind, text));
		}
		n++;
	}
	/* The server console always reads along (and so does rcon's log);
	 * it gets the plain English text, not the i18n segment bytes. */
	G_Printf("%s\n", vg_TrEnglish(text));
	return n;
}

static void vg_admin_cmdAc(vg_admin_ctx_t *ctx)
{
	char msg[VG_ADMIN_REASON_MAX];

	vg_Admin_Sanitize(vg_Admin_ArgsRest(&ctx->args, 1), msg, sizeof(msg));
	if (!msg[0])
	{
		vg_Admin_Reply(ctx, "^3usage:^7 !ac <message>   (or /ac <message>)");
		return;
	}
	/* "(admins)" tag in cyan so it never looks like public chat. The
	 * issuer holds adminchat (that is why he got here) and so sees his
	 * own line like everybody else; the console only via G_Printf. */
	vg_admin_toAdmins("ac", vg_Tr("^5(admins) ^7%s^7: ^5%s", ctx->name, msg));  /* i18n: the tag is translated */
	vg_Admin_Log(ctx, "ok", -1, msg);
}

static void vg_admin_cmdReport(vg_admin_ctx_t *ctx)
{
	int  t;
	int  n;
	char reason[VG_ADMIN_REASON_MAX];
	char nm[VG_ADMIN_NAME_MAX];
	char sid[VG_ADMIN_SHORTID_LEN + 1];

	if (ctx->args.argc < 3)
	{
		vg_Admin_Reply(ctx, "^3usage:^7 !report <player> <reason>   (slot numbers: /players or the scoreboard)");
		return;
	}
	/* No protection rule: reporting an admin must be possible. No
	 * self-report (pointless, and a cheap way to ping the admins). */
	t = vg_Admin_Resolve(ctx, 1, qfalse);
	if (t < 0)
	{
		return;
	}
	if (!vg_Admin_ReportAllowed(ctx->clientNum))
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "one report per 30 seconds, please", "report");
		return;
	}
	vg_admin_reason(ctx, 2, "", reason, sizeof(reason));
	vg_Admin_SlotName(t, nm, sizeof(nm));
	vg_Admin_ShortId(vg_Admin_SlotId(t), sid);
	n = vg_admin_toAdmins("report", vg_Tr("^1(report) ^7%s^7 reports ^7%s^7 (slot %d, %s): ^3%s", ctx->name, nm, t, sid, reason));  /* i18n */
	vg_Admin_Log(ctx, "ok", t, reason);
	if (n > 0)
	{
		/* i18n: singular and plural as separate sentences */
		if (n == 1)
		{
			vg_Admin_Reply(ctx, VG_ADMIN_PFX "thank you, one admin received your report", "report");
		}
		else
		{
			vg_Admin_Reply(ctx, VG_ADMIN_PFX "thank you, %d admins received your report", "report", n);
		}
	}
	else
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "thank you; no admin is online, your report was logged for later", "report");
	}
}

/* ------------------------------------------------------------------ */
/* Table                                                               */
/* ------------------------------------------------------------------ */

/* Help texts are VG_N_-marked: !help sends them with vg_TrStr, so
 * they appear in the .pot and are shown in the player's language. The
 * syntax column stays English (it is what the player types). */
const vg_admin_cmd_t vg_admin_modCmds[] =
{
	{ "kick",       VG_PERM_KICK,       vg_admin_cmdKick,       "<player> [reason]",            VG_N_("remove a player from the server (no ban)") },
	{ "ban",        VG_PERM_BAN,        vg_admin_cmdBan,        "<player|#id> [duration] [reason]", VG_N_("local ban; without duration permanent (needs permban); #id also bans offline players") },
	{ "unban",      VG_PERM_UNBAN,      vg_admin_cmdUnban,      "<ban number>",                 VG_N_("remove a local ban (numbers: !showbans)") },
	{ "showbans",   VG_PERM_SHOWBANS,   vg_admin_cmdShowbans,   "[page]",                       VG_N_("list the local bans") },
	{ "mute",       VG_PERM_MUTE,       vg_admin_cmdMute,       "<player> [duration] [reason]", VG_N_("mute chat and voice chat, also after reconnect") },
	{ "unmute",     VG_PERM_MUTE,       vg_admin_cmdUnmute,     "<player>",                     VG_N_("lift a mute") },
	{ "warn",       VG_PERM_WARN,       vg_admin_cmdWarn,       "<player> <reason>",            VG_N_("warn a player (counted, see vg_admin_warnlimit)") },
	{ "put",        VG_PERM_PUT,        vg_admin_cmdPut,        "<player> <r|b|s>",             VG_N_("move a player to axis, allies or spectators") },
	{ "spec999",    VG_PERM_SPEC999,    vg_admin_cmdSpec999,    "",                             VG_N_("move players with ping 999 to the spectators") },
	{ "lock",       VG_PERM_LOCK,       vg_admin_cmdLock,       "",                             VG_N_("lock both teams") },
	{ "unlock",     VG_PERM_LOCK,       vg_admin_cmdUnlock,     "",                             VG_N_("unlock both teams") },
	{ "shuffle",    VG_PERM_SHUFFLE,    vg_admin_cmdShuffle,    "",                             VG_N_("shuffle the teams by XP (restarts the map)") },
	{ "swap",       VG_PERM_SWAP,       vg_admin_cmdSwap,       "",                             VG_N_("swap the teams") },
	{ "restart",    VG_PERM_RESTART,    vg_admin_cmdRestart,    "",                             VG_N_("restart the map") },
	{ "map",        VG_PERM_MAP,        vg_admin_cmdMap,        "<mapname>",                    VG_N_("change the map") },
	{ "nextmap",    VG_PERM_NEXTMAP,    vg_admin_cmdNextmap,    "",                             VG_N_("go to the next map of the rotation") },
	{ "cancelvote", VG_PERM_CANCELVOTE, vg_admin_cmdCancelvote, "",                             VG_N_("cancel the running vote") },
	{ "passvote",   VG_PERM_PASSVOTE,   vg_admin_cmdPassvote,   "",                             VG_N_("pass the running vote") },
	{ "rename",     VG_PERM_RENAME,     vg_admin_cmdRename,     "<player> <new name>",          VG_N_("change a player's name") },
	/* phase 2 */
	{ "finger",     VG_PERM_FINGER,     vg_admin_cmdFinger,     "<player|#id>",                 VG_N_("level, id, first/last seen, aliases, warnings, mute/ban of a player") },
	{ "seen",       VG_PERM_SEEN,       vg_admin_cmdSeen,       "<name|#id>",                   VG_N_("when a player was last here (searches all known names)") },
	{ "ac",         VG_PERM_ADMINCHAT,  vg_admin_cmdAc,         "<message>",                    VG_N_("chat with the online admins only (also /ac)") },
	{ "report",     VG_PERM_REPORT,     vg_admin_cmdReport,     "<player> <reason>",            VG_N_("report a player to the online admins") },
	/* v0.14.0: Omni-bot control (g_vg_admin_bot.c). Last in the
	 * moderation table, so !help lists it after the player commands
	 * and before the fun-mode commands. */
	{ "bot",        VG_PERM_BOT,        vg_admin_cmdBot,        "[status|add|kick|kickall|minbots|maxbots|difficulty|moveskill|balance|versus] ...", VG_N_("Omni-bot control: show the bots, add or kick bots, set minbots, maxbots and difficulty") },
	/* v0.16.0: server banners (g_vg_banner.c) and the level editor
	 * (g_vg_admin_levels.c), both also driven by the admin menu's
	 * BANNERS and LEVELS pages. */
	{ "banner",     VG_PERM_BANNER,     vg_admin_cmdBanner,     "[list|add|set|edit|del|move|test|on|off|interval|order|reload] ...", VG_N_("server banners: list, add, edit, delete, move and test the rotating messages") },
	{ "level",      VG_PERM_LEVELEDIT,  vg_admin_cmdLevel,      "[list|add|del|name|greeting|perms|grant|revoke] <level> ...", VG_N_("edit the admin levels: add, delete, rename, greeting, permissions") }
};

const int vg_admin_numModCmds = (int)(sizeof(vg_admin_modCmds) / sizeof(vg_admin_modCmds[0]));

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
 * g_vg_admin_bot.c — !bot, Omni-bot control for admins (v0.14.0), and
 * the server side of the admin menu's BOTS panel (vgadm_bot). Design:
 * docs/ADMIN.md "!bot - Omni-bot control".
 *
 * Why: before this, bots could only be managed with the rcon password
 * ("rcon bot maxbots 8"), which a community hands out far less readily
 * than an admin level. !bot gives a level exactly the bot commands an
 * operator needs and nothing else of the console.
 *
 * Console rule (docs/ADMIN.md "Security"): the Omni-bot commands are
 * server console commands ("bot ..."). The text sent to the console is
 * built ONLY by vg_Admin_BotConsole in the SDK-free core, from a
 * whitelisted subcommand, fixed words and integers that core parsed and
 * clamped (tests/admin/test_vg_admin.c pins it). Nothing an admin types
 * is ever copied into a console line; the kick target is resolved here
 * to a slot NUMBER first.
 *
 * Reading Omni-bot's settings: Omni-bot keeps minbots, maxbots,
 * difficulty, ... inside its own script machine (and in omni-bot.cfg,
 * outside the game's file system). Its query commands ("bot maxbots"
 * without a value) only print, one server frame later, to the server
 * console - nothing the game could read back. So the state is asked for
 * directly: Bot_Vg_QueryState (etbot/g_etbot_interface.cpp) runs one
 * fixed script snippet through Omni-bot's own "script_run" command,
 * which prints the values on one tagged line synchronously; the
 * interface's print hook hands that line to vg_AdminBot_OnState below
 * instead of the console. The snippet is a constant in the C++ file;
 * no admin input ever reaches it. Asked every VG_ABOT_POLL_MS while
 * Omni-bot runs and shortly after every !bot change, so !bot status and
 * the panel always show values at most a few seconds old.
 *
 * Without FEATURE_OMNIBOT (or with omnibot_enable 0, or when the
 * library failed to load) every subcommand answers "Omni-bot is not
 * running on this server" and the panel's BOTS button is greyed.
 *
 * Cup mode: !bot works on cup servers too (vg_fun 0). Bots are server
 * management like !map and !restart, not a fun feature; a cup operator
 * who wants no bot commands simply gives no level the "bot" permission
 * (by default only Senior Admin and Server Owner have it, through "*").
 */

#include "g_vg_admin_local.h"
#ifdef FEATURE_OMNIBOT
#include "g_etbot_interface.h"
#endif

/* Poll interval of the state query while Omni-bot runs. 2 s: the panel
 * status line follows bots joining and leaving closely enough, and one
 * tiny script snippet every 2 s costs nothing measurable. */
#define VG_ABOT_POLL_MS    2000
/* Delay of the extra query after a !bot change: the console command
 * runs in the next server frame and Omni-bot applies it in its next
 * update, so 300 ms later the new values are there. */
#define VG_ABOT_AFTER_MS   300

/* What the admins see. Integers only. */
typedef struct
{
	int on;            /* 0 Omni-bot not running, 1 running but the
	                    * settings are not read yet, 2 running + known */
	int bots;          /* connected bots                                */
	int axisBots;
	int alliesBots;
	int humans;        /* connected human players (any team)            */
	int maxClients;    /* sv_maxclients                                 */
	int minBots;       /* Omni-bot MinBots, -1 = off                    */
	int maxBots;       /* Omni-bot MaxBots, -1 = off                    */
	int difficulty;    /* -1 random, 0..6                               */
	int moveSkill;     /* 0..3, 4 random                                */
	int balance;       /* bot team balancing 0/1                        */
	int versusTeam;    /* humans vs bots: bot team 1/2, 0 = off         */
	int ratio;         /* bots per human (versus)                       */
} vg_abot_state_t;

static vg_abot_state_t vg_abot;          /* current state              */
static vg_abot_state_t vg_abotSent;      /* last state pushed to admins */
static qboolean        vg_abotSentValid;
static int             vg_abotNextQuery; /* level.time of the next query */
static qboolean        vg_abotWarned;    /* "could not read" logged once */
/* Values read from Omni-bot by the latest query (vg_AdminBot_OnState). */
static int             vg_abotRaw[VG_BOT_STATE_FIELDS];
static qboolean        vg_abotRawValid;

/* ------------------------------------------------------------------ */
/* Omni-bot access                                                     */
/* ------------------------------------------------------------------ */

static qboolean vg_abot_loaded(void)
{
#ifdef FEATURE_OMNIBOT
	return Bot_Vg_Loaded();
#else
	return qfalse;
#endif
}

/* Called by the interface's print hook (g_etbot_interface.cpp) with the
 * text after the tag of the state line. C linkage: declared in the
 * extern "C" block of the C++ file. */
void vg_AdminBot_OnState(const char *text)
{
	int vals[VG_BOT_STATE_FIELDS];

	if (vg_Admin_BotParseState(text, vals) != 0)
	{
		/* A garbled line is never shown as state; logged once per map
		 * so a future Omni-bot that prints differently is noticed. */
		if (!vg_abotWarned)
		{
			vg_abotWarned = qtrue;
			G_Printf("^3vg_admin: unexpected Omni-bot state line, !bot status shows no settings\n");
		}
		return;
	}
	memcpy(vg_abotRaw, vals, sizeof(vg_abotRaw));
	vg_abotRawValid = qtrue;
}

/* Count bots and humans (game side: always exact) and fold in the
 * latest Omni-bot values. */
static void vg_abot_build(vg_abot_state_t *s)
{
	int i;

	memset(s, 0, sizeof(*s));
	s->maxClients = level.maxclients;
	for (i = 0; i < level.maxclients; i++)
	{
		gclient_t *cl = &level.clients[i];

		if (cl->pers.connected == CON_DISCONNECTED)
		{
			continue;
		}
		if (g_entities[i].r.svFlags & SVF_BOT)
		{
			s->bots++;
			if (cl->sess.sessionTeam == TEAM_AXIS)
			{
				s->axisBots++;
			}
			else if (cl->sess.sessionTeam == TEAM_ALLIES)
			{
				s->alliesBots++;
			}
		}
		else
		{
			s->humans++;
		}
	}
	if (!vg_abot_loaded())
	{
		s->on = 0;
		return;
	}
	if (!vg_abotRawValid)
	{
		s->on = 1;
		return;
	}
	s->on         = 2;
	s->minBots    = vg_abotRaw[0];
	s->maxBots    = vg_abotRaw[1];
	s->balance    = vg_abotRaw[2] ? 1 : 0;
	s->difficulty = vg_abotRaw[3];
	s->moveSkill  = vg_abotRaw[4];
	/* Omni-bot runs humans vs bots only with two different real teams
	 * and a ratio >= 1 (server_manager.gm ManagePlayers); anything else
	 * is "off", whatever the single values are. */
	if ((vg_abotRaw[5] == VG_BOT_TEAM_AXIS || vg_abotRaw[5] == VG_BOT_TEAM_ALLIES)
	    && (vg_abotRaw[6] == VG_BOT_TEAM_AXIS || vg_abotRaw[6] == VG_BOT_TEAM_ALLIES)
	    && vg_abotRaw[5] != vg_abotRaw[6] && vg_abotRaw[7] >= 1)
	{
		s->versusTeam = vg_abotRaw[5];
		s->ratio      = vg_abotRaw[7];
	}
}

/* Ask Omni-bot for its settings now (synchronous, see the top). */
static void vg_abot_query(void)
{
#ifdef FEATURE_OMNIBOT
	if (Bot_Vg_Loaded())
	{
		vg_abotRawValid = qfalse;
		Bot_Vg_QueryState();
	}
#endif
	vg_abot_build(&vg_abot);
}

/*
 * v0.16.0, for Hide 'n Seek (g_vg_fun_hns.c), which switches Omni-bot's
 * bot count and team balancing off while it runs and has to put them
 * back afterwards. Reads the current values with the same synchronous
 * query as the BOTS panel. Returns -1 when Omni-bot is not running, 0
 * when it runs but did not answer (values untouched), 1 when read.
 */
int vg_AdminBot_ReadCounts(int *minBots, int *maxBots, int *balance)
{
	if (!vg_abot_loaded())
	{
		return -1;
	}
	vg_abot_query();
	if (!vg_abotRawValid)
	{
		return 0;
	}
	*minBots = vg_abotRaw[0];
	*maxBots = vg_abotRaw[1];
	*balance = vg_abotRaw[2] ? 1 : 0;
	return 1;
}

/* ------------------------------------------------------------------ */
/* vgadm_bot: the BOTS panel's data (bg_vg_admin_proto.h)              */
/* ------------------------------------------------------------------ */

static void vg_abot_sendTo(int slot)
{
	const vg_abot_state_t *s = &vg_abot;

	trap_SendServerCommand(slot, va("vgadm_bot %d %d %d %d %d %d %d %d %d %d %d %d %d",
	                                s->on, s->bots, s->axisBots, s->alliesBots, s->humans, s->maxClients,
	                                s->minBots, s->maxBots, s->difficulty, s->moveSkill, s->balance,
	                                s->versusTeam, s->ratio));
}

void vg_AdminBot_SendState(int slot)
{
	/* From vg_Admin_SendPerms (the menu asks on open): built fresh, the
	 * Omni-bot values are at most one poll old. */
	vg_abot_build(&vg_abot);
	vg_abot_sendTo(slot);
}

/* Push the state to every admin whose level holds "bot" and whose
 * cgame speaks the panel protocol - only when something changed, so a
 * quiet server sends nothing. Admins without the permission get the
 * state with their next vgadm_perms (menu open). */
static void vg_abot_push(void)
{
	int i;

	if (vg_abotSentValid && !memcmp(&vg_abot, &vg_abotSent, sizeof(vg_abot)))
	{
		return;
	}
	vg_abotSent      = vg_abot;
	vg_abotSentValid = qtrue;
	for (i = 0; i < level.maxclients; i++)
	{
		if (level.clients[i].pers.connected != CON_CONNECTED || !vg_Admin_PanelClient(i))
		{
			continue;
		}
		if (!vg_AdminDB_LevelHasPerm(vg_Admin_DB(), vg_Admin_SlotLevel(i), VG_PERM_BOT))
		{
			continue;
		}
		vg_abot_sendTo(i);
	}
}

void vg_AdminBot_Frame(int levelTime)
{
	if (levelTime < vg_abotNextQuery)
	{
		return;
	}
	vg_abotNextQuery = levelTime + VG_ABOT_POLL_MS;
	vg_abot_query();
	vg_abot_push();
}

/* ------------------------------------------------------------------ */
/* !bot                                                                */
/* ------------------------------------------------------------------ */

/* "off" / "random" / the number, as a value of a sentence. */
static const char *vg_abot_countWord(int v)
{
	return v < 0 ? vg_TrStr(VG_N_("off")) : va("%d", v);
}

static const char *vg_abot_teamWord(int team)
{
	return vg_TrStr(team == VG_BOT_TEAM_AXIS ? VG_N_("^1Axis^7") : team == VG_BOT_TEAM_ALLIES ? VG_N_("^4Allies^7") : VG_N_("auto team"));
}

static const char *vg_abot_classWord(int cls)
{
	static const char *const names[VG_BOT_CLASS_MAX + 1] =
	{
		VG_N_("any class"), VG_N_("soldier"), VG_N_("medic"), VG_N_("engineer"), VG_N_("field ops"), VG_N_("covert ops")
	};

	return vg_TrStr(names[(cls >= 0 && cls <= VG_BOT_CLASS_MAX) ? cls : 0]);
}

static const char *vg_abot_diffWord(int d)
{
	return d < 0 ? vg_TrStr(VG_N_("random")) : va("%d", d);
}

static const char *vg_abot_moveWord(int m)
{
	return m >= VG_BOT_MOVE_MAX ? vg_TrStr(VG_N_("random")) : va("%d", m);
}

static void vg_abot_status(vg_admin_ctx_t *ctx)
{
	const vg_abot_state_t *s = &vg_abot;

	/* Fresh counts, Omni-bot values from the latest poll (<= 2 s). */
	vg_abot_build(&vg_abot);
	vg_Admin_Reply(ctx, "^3!bot:^7 %d bots (Axis %d, Allies %d), %d human players, %d slots",
	               s->bots, s->axisBots, s->alliesBots, s->humans, s->maxClients);
	if (s->on < 2)
	{
		vg_Admin_Reply(ctx, "^3!bot:^7 Omni-bot settings not read yet - try again in a moment");
		return;
	}
	vg_Admin_Reply(ctx, "^3!bot:^7 minbots %s, maxbots %s, difficulty %s, move skill %s",
	               vg_abot_countWord(s->minBots), vg_abot_countWord(s->maxBots),
	               vg_abot_diffWord(s->difficulty), vg_abot_moveWord(s->moveSkill));
	if (s->versusTeam)
	{
		vg_Admin_Reply(ctx, "^3!bot:^7 team balance %s, humans vs bots: bots on %s, %d per human",
		               vg_TrStr(s->balance ? VG_N_("on") : VG_N_("off")), vg_abot_teamWord(s->versusTeam), s->ratio);
	}
	else
	{
		vg_Admin_Reply(ctx, "^3!bot:^7 team balance %s, humans vs bots off",
		               vg_TrStr(s->balance ? VG_N_("on") : VG_N_("off")));
	}
}

static void vg_abot_usage(vg_admin_ctx_t *ctx)
{
	/* Command syntax stays English (docs/I18N.md "technical values");
	 * the one sentence around it is translated. */
	vg_Admin_Reply(ctx, "^3usage:^7 !bot [status]   !bot add [auto|axis|allies] [class]   !bot kick <bot>   !bot kickall");
	vg_Admin_Reply(ctx, "^3usage:^7 !bot minbots|maxbots <n|-1>   !bot difficulty <-1..6>   !bot moveskill <0..4>");
	vg_Admin_Reply(ctx, "^3usage:^7 !bot balance <on|off>   !bot versus <axis|allies> [bots per human] | off");
}

/* The clamp note: the admin typed a number outside the range. */
static void vg_abot_clampNote(vg_admin_ctx_t *ctx, const vg_admin_botreq_t *r, int lo, int hi)
{
	if (r->clamped)
	{
		vg_Admin_Reply(ctx, "^3!bot:^7 %d is outside %d..%d, using %d", r->requested, lo, hi, r->value);
	}
}

void vg_admin_cmdBot(vg_admin_ctx_t *ctx)
{
	vg_admin_botreq_t r;
	char              cmd[128];
	char              detail[96];
	int               err;
	int               maxBots;

	err = vg_Admin_BotParse(&ctx->args, 1, level.maxclients, &r);
	if (err != VG_BOTERR_OK)
	{
		switch (err)
		{
		case VG_BOTERR_SUB:
			vg_Admin_Reply(ctx, "^3!bot:^7 unknown subcommand '%s'", ctx->args.argv[1]);
			break;
		case VG_BOTERR_NUMBER:
			vg_Admin_Reply(ctx, "^3!bot:^7 that is not a number");
			break;
		case VG_BOTERR_TEAM:
			vg_Admin_Reply(ctx, "^3!bot:^7 team must be auto, axis or allies");
			break;
		case VG_BOTERR_CLASS:
			vg_Admin_Reply(ctx, "^3!bot:^7 class must be soldier, medic, engineer, fieldops, covertops or any");
			break;
		case VG_BOTERR_ONOFF:
			vg_Admin_Reply(ctx, "^3!bot:^7 use on or off");
			break;
		default:
			break;   /* MISSING / EXTRA: the usage says it all */
		}
		vg_abot_usage(ctx);
		vg_Admin_Log(ctx, "usage", -1, vg_Admin_ArgsRest(&ctx->args, 1));
		return;
	}

	/* Every subcommand, status included, needs a running Omni-bot:
	 * without it there is nothing to show or change. */
	if (!vg_abot_loaded())
	{
		vg_Admin_Reply(ctx, "^3!bot:^7 Omni-bot is not running on this server.");
		vg_Admin_Log(ctx, "failed", -1, "omni-bot not running");
		return;
	}

	if (r.sub == VG_BOT_STATUS)
	{
		vg_abot_status(ctx);
		return;   /* reading is no admin action: not logged, like !time */
	}

	if (r.sub == VG_BOT_KICK)
	{
		char nm[VG_ADMIN_NAME_MAX];
		int  t = vg_Admin_Resolve(ctx, r.targetArg, qfalse);

		if (t < 0)
		{
			return;   /* no / several matches: Resolve has answered */
		}
		vg_Admin_SlotName(t, nm, sizeof(nm));
		if (!vg_Admin_BotKickAllowed(level.clients[t].pers.connected != CON_DISCONNECTED,
		                             (g_entities[t].r.svFlags & SVF_BOT) ? 1 : 0))
		{
			/* Humans have !kick, with the protection rule, a reason
			 * and its own permission; !bot must not be a way around
			 * them. */
			vg_Admin_Reply(ctx, "^3!bot:^7 %s^7 is not a bot - use !kick for players", nm);
			vg_Admin_Log(ctx, "denied", t, "not a bot");
			return;
		}
		r.value = t;
		if (vg_Admin_BotConsole(&r, cmd, sizeof(cmd)) != 0)
		{
			return;
		}
		/* Log before the kick: the slot is empty afterwards. */
		vg_Admin_Log(ctx, "ok", t, "kick");
		trap_SendConsoleCommand(EXEC_APPEND, cmd);
		vg_Admin_Announce("^3bot:^7 %s^7 was kicked by %s^7", nm, ctx->name);
		/* Omni-bot's server manager refills to minbots/maxbots; say
		 * so, otherwise a "new" bot a moment later looks like the kick
		 * failed. */
		vg_abot_build(&vg_abot);
		if (vg_abot.on == 2 && (vg_abot.minBots > 0 || vg_abot.maxBots > 0))
		{
			vg_Admin_Reply(ctx, "^3!bot:^7 Omni-bot keeps the count at minbots/maxbots and may add another bot; lower maxbots to keep it down");
		}
		vg_abotNextQuery = level.time + VG_ABOT_AFTER_MS;
		return;
	}

	if (vg_Admin_BotConsole(&r, cmd, sizeof(cmd)) != 0)
	{
		/* Cannot happen for a request the parser accepted; refuse
		 * rather than send something half-built. */
		vg_Admin_Reply(ctx, "^3!bot:^7 internal error, nothing was changed");
		vg_Admin_Log(ctx, "failed", -1, "console text");
		return;
	}

	maxBots = level.maxclients - 1 < 0 ? 0 : level.maxclients - 1;
	detail[0] = '\0';
	switch (r.sub)
	{
	case VG_BOT_ADD:
		vg_Admin_Announce("^3bot:^7 %s^7 added a bot (%s, %s)", ctx->name, vg_abot_teamWord(r.team), vg_abot_classWord(r.cls));
		Com_sprintf(detail, sizeof(detail), "add team=%d class=%d", r.team, r.cls);
		/* Omni-bot kicks bots above maxbots again (server_manager.gm
		 * MinAndMaxBots), so an extra bot on a "full" server lives for
		 * a moment only. Warn instead of letting it look broken. */
		vg_abot_build(&vg_abot);
		if (vg_abot.on == 2 && vg_abot.maxBots >= 0 && vg_abot.bots + vg_abot.humans >= vg_abot.maxBots)
		{
			vg_Admin_Reply(ctx, "^3!bot:^7 maxbots is %d: Omni-bot may remove the extra bot again - raise maxbots for more bots", vg_abot.maxBots);
		}
		break;
	case VG_BOT_KICKALL:
		vg_Admin_Announce("^3bot:^7 all bots were kicked by %s^7 (minbots and maxbots off)", ctx->name);
		Q_strncpyz(detail, "kickall", sizeof(detail));
		break;
	case VG_BOT_MINBOTS:
	case VG_BOT_MAXBOTS:
		vg_abot_clampNote(ctx, &r, -1, maxBots);
		/* Omni-bot ties minbots to maxbots (vg_Admin_BotEffectiveCount);
		 * use the value it will really take, so the console line, the
		 * announcement and the log agree with the next !bot status. */
		vg_abot_build(&vg_abot);
		if (vg_abot.on == 2)
		{
			int eff = vg_Admin_BotEffectiveCount(r.sub, r.value, vg_abot.minBots, vg_abot.maxBots);

			if (eff != r.value)
			{
				if (r.sub == VG_BOT_MINBOTS)
				{
					vg_Admin_Reply(ctx, "^3!bot:^7 minbots cannot be higher than maxbots (%s): using %s - raise maxbots first", vg_abot_countWord(vg_abot.maxBots), vg_abot_countWord(eff));
				}
				else
				{
					vg_Admin_Reply(ctx, "^3!bot:^7 maxbots cannot be lower than minbots (%d): using %d - lower minbots first", vg_abot.minBots, eff);
				}
				r.value = eff;
				if (vg_Admin_BotConsole(&r, cmd, sizeof(cmd)) != 0)
				{
					return;
				}
			}
		}
		if (r.sub == VG_BOT_MINBOTS)
		{
			if (r.value < 0)
			{
				vg_Admin_Announce("^3bot:^7 minbots switched off by %s^7", ctx->name);
			}
			else
			{
				vg_Admin_Announce("^3bot:^7 minbots set to %d by %s^7", r.value, ctx->name);
			}
		}
		else
		{
			if (r.value < 0)
			{
				vg_Admin_Announce("^3bot:^7 maxbots switched off by %s^7", ctx->name);
			}
			else
			{
				vg_Admin_Announce("^3bot:^7 maxbots set to %d by %s^7", r.value, ctx->name);
			}
		}
		Com_sprintf(detail, sizeof(detail), "%s %d", r.sub == VG_BOT_MINBOTS ? "minbots" : "maxbots", r.value);
		break;
	case VG_BOT_DIFFICULTY:
		vg_abot_clampNote(ctx, &r, VG_BOT_DIFF_MIN, VG_BOT_DIFF_MAX);
		vg_Admin_Announce("^3bot:^7 bot difficulty set to %s by %s^7", vg_abot_diffWord(r.value), ctx->name);
		Com_sprintf(detail, sizeof(detail), "difficulty %d", r.value);
		break;
	case VG_BOT_MOVESKILL:
		vg_abot_clampNote(ctx, &r, VG_BOT_MOVE_MIN, VG_BOT_MOVE_MAX);
		vg_Admin_Announce("^3bot:^7 bot move skill set to %s by %s^7", vg_abot_moveWord(r.value), ctx->name);
		Com_sprintf(detail, sizeof(detail), "moveskill %d", r.value);
		break;
	case VG_BOT_BALANCE:
		if (r.value)
		{
			vg_Admin_Announce("^3bot:^7 bot team balance switched on by %s^7", ctx->name);
		}
		else
		{
			vg_Admin_Announce("^3bot:^7 bot team balance switched off by %s^7", ctx->name);
		}
		Com_sprintf(detail, sizeof(detail), "balance %d", r.value);
		break;
	case VG_BOT_VERSUS:
		if (r.team)
		{
			vg_abot_clampNote(ctx, &r, VG_BOT_RATIO_MIN, VG_BOT_RATIO_MAX);
			vg_Admin_Announce("^3bot:^7 humans vs bots: bots on %s, %d per human (by %s^7)", vg_abot_teamWord(r.team), r.value, ctx->name);
			/* The game's team balance would refuse the bots their
			 * team as soon as it has more players than the humans'
			 * (g_teamForceBalance, SetTeam); the stock vote menu's
			 * AXIS/ALLIED BOTS switch it off for that reason. Not
			 * changed here - a server cvar is the operator's choice -
			 * but said. */
			if (g_teamForceBalance.integer)
			{
				vg_Admin_Reply(ctx, "^3!bot:^7 g_teamForceBalance is on: it can keep bots out of their team - set it to 0 for humans vs bots");
			}
		}
		else
		{
			vg_Admin_Announce("^3bot:^7 humans vs bots switched off by %s^7", ctx->name);
		}
		Com_sprintf(detail, sizeof(detail), "versus team=%d ratio=%d", r.team, r.team ? r.value : 0);
		break;
	default:
		break;
	}
	trap_SendConsoleCommand(EXEC_APPEND, cmd);
	vg_Admin_Log(ctx, "ok", -1, detail);
	vg_abotNextQuery = level.time + VG_ABOT_AFTER_MS;
}

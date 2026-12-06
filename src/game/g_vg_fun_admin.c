/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 *
 * VanguardMod is built on ETLegacy (https://www.etlegacy.com),
 * which is licensed under GPL-3.0-or-later.
 *
 * VanguardMod is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * VanguardMod is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with VanguardMod. If not, see <https://www.gnu.org/licenses/>.
 */

/*
 * g_vg_fun_admin.c — admin fun commands ("tyranny") of the fun mode
 * (group C, v0.13.0): !slap, !fling, !launch, !throw, !pip, !pop,
 * !burn, !lol.
 *
 * Gates (all must pass, checked on every use):
 *   1. the admin system's own permission for the command (one
 *      permission per command: slap, fling, launch, throw, pip, pop,
 *      burn, lol; levels file / !levinfo / docs/ADMIN.md);
 *   2. fun mode (vg_fun 1) AND the dedicated switch vg_fun_tyranny 1.
 *      vg_fun_tyranny is read through vg_Fun_GetInt, so on a cup server
 *      it is always 0, whatever the cvar says: these commands can never
 *      run on a cup server. It is deliberately NOT map-settable (not in
 *      the funmap whitelist): whether admins may play with players is
 *      the operator's decision, not a map's;
 *   3. a per-admin cooldown (vg_fun_tyranny_cooldown) on top of the
 *      admin system's general rate limit, and "all" as target only with
 *      vg_fun_tyranny_all 1;
 *   4. the protection rule of the admin system: a player with a higher
 *      (or equal) level, or with "immune", is never affected — also
 *      not by "all".
 *
 * Every use is announced to everybody (players should know an admin
 * did it, not a bug) and written to the admin log, like every other
 * admin command (vg_Admin_Log). Replies go through vg_Admin_Reply, so
 * they also reach the admin panel (v0.12.0).
 *
 * The effects use what the game already has: velocity changes with the
 * stock knockback timer (PMF_TIME_KNOCKBACK, so ground friction does
 * not eat the push and cgame rebases on the next snapshot), G_Damage,
 * the stock helmet-loss event, the stock spark event, the flamethrower
 * burn and ordinary grenades. No new asset.
 *
 * Clean-room note: the command family comes from shrubmod and lives on
 * in ETPub/Jaymod; only their public command descriptions were used.
 */

#include "g_vg_admin_local.h"

/* ------------------------------------------------------------------ */
/* Settings                                                           */
/* ------------------------------------------------------------------ */

/* Next allowed use per issuer slot (console: no cooldown). Reset with
 * the module on every map load; a stale value only means a shorter
 * wait. */
static int s_faNext[MAX_CLIENTS];

void vg_FunAdmin_RegisterCvars(void)
{
	/* The switch (default off) and the tunables of the commands. Read
	 * on use (commands are rare), clamped in vg_FA_*. */
	vg_Fun_RegisterCvar("vg_fun_tyranny",              "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_tyranny_cooldown",     "2000", CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_tyranny_all",          "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_tyranny_slap_damage",  "10",   CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_tyranny_slap_kill",    "0",    CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_tyranny_slap_force",   "400",  CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_tyranny_fling_speed",  "1500", CVAR_ARCHIVE);
	vg_Fun_RegisterCvar("vg_fun_tyranny_lol_count",    "6",    CVAR_ARCHIVE);
	/* Runs on every map start: forget the cooldowns of the last map
	 * (level.time starts again near 0). */
	memset(s_faNext, 0, sizeof(s_faNext));
}

qboolean vg_FunAdmin_On(void)
{
	/* vg_Fun_GetInt returns the cup default 0 while vg_fun is 0. */
	return vg_Fun_GetInt("vg_fun_tyranny", 0) ? qtrue : qfalse;
}

static int vg_FA_Clamp(int v, int lo, int hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}


/* Free entity slots !lol keeps: its grenades must never be the reason
 * G_Spawn runs out ("no free entities" ends the server). */
#define VG_FA_ENTITY_RESERVE 128

/**
 * @brief The common gates (see the file comment). Prints the reason to
 *        the issuer and returns qfalse when the command may not run.
 */
static qboolean vg_FA_Ready(vg_admin_ctx_t *ctx)
{
	int cd;

	if (!vg_Fun_GetInt("vg_fun_tyranny", 0))
	{
		/* Both cases in one sentence: on a cup server the admin may not
		 * know that vg_fun 0 also locks vg_fun_tyranny. */
		vg_Admin_Reply(ctx, "^3!%s:^7 fun commands are off on this server (needs vg_fun 1 and vg_fun_tyranny 1)", ctx->args.argv[0]);
		return qfalse;
	}
	if (level.intermissiontime)
	{
		vg_Admin_Reply(ctx, "^3!%s:^7 not during the intermission", ctx->args.argv[0]);
		return qfalse;
	}
	if (ctx->args.argc < 2)
	{
		vg_Admin_Reply(ctx, "^3usage:^7 !%s <player|all>", ctx->args.argv[0]);
		return qfalse;
	}
	if (ctx->clientNum >= 0 && ctx->clientNum < MAX_CLIENTS)
	{
		cd = vg_FA_Clamp(vg_Fun_GetInt("vg_fun_tyranny_cooldown", 2000), 0, 60000);
		if (s_faNext[ctx->clientNum] > level.time && s_faNext[ctx->clientNum] - level.time <= cd)
		{
			vg_Admin_Reply(ctx, "^3!%s:^7 wait %d more seconds", ctx->args.argv[0],
			               (s_faNext[ctx->clientNum] - level.time + 999) / 1000);
			return qfalse;
		}
		s_faNext[ctx->clientNum] = level.time + cd;
	}
	return qtrue;
}

/**
 * @brief Can this slot be affected right now: a connected player on a
 *        team, alive unless allowDead.
 */
static qboolean vg_FA_Usable(int slot, qboolean allowDead)
{
	gentity_t *e = &g_entities[slot];

	if (!e->inuse || !e->client || e->client->pers.connected != CON_CONNECTED
	    || (e->client->sess.sessionTeam != TEAM_AXIS && e->client->sess.sessionTeam != TEAM_ALLIES)
	    || (e->client->ps.pm_flags & PMF_LIMBO))
	{
		return qfalse;
	}
	if (!allowDead && (e->health <= 0 || e->client->ps.pm_type == PM_DEAD))
	{
		return qfalse;
	}
	return qtrue;
}

/**
 * @brief Resolve the target argument into slots.
 *
 * "all": every usable player the issuer may target (the protection
 * rule applied silently per player; the issuer himself included — it
 * is fun, and he asked for it), only with vg_fun_tyranny_all 1.
 * Anything else: one player through the admin system's normal
 * targeting (name part or slot, protection rule with a message), self
 * allowed.
 *
 * @return number of slots written to out, 0 = nothing to do (message
 *         printed), *all set to qtrue for "all"
 */
static int vg_FA_Targets(vg_admin_ctx_t *ctx, qboolean allowDead, int out[MAX_CLIENTS], qboolean *all)
{
	int i, n = 0, t;

	*all = qfalse;
	if (!Q_stricmp(ctx->args.argv[1], "all") || !strcmp(ctx->args.argv[1], "-1"))
	{
		if (!vg_Fun_GetInt("vg_fun_tyranny_all", 0))
		{
			vg_Admin_Reply(ctx, "^3!%s:^7 'all' is off on this server (vg_fun_tyranny_all 0)", ctx->args.argv[0]);
			return 0;
		}
		*all = qtrue;
		for (i = 0; i < MAX_CLIENTS; i++)
		{
			int lvl;

			if (!vg_FA_Usable(i, allowDead))
			{
				continue;
			}
			if (i != ctx->clientNum && !vg_Admin_IsConsole(ctx))
			{
				lvl = vg_Admin_SlotLevel(i);
				if (lvl >= ctx->level || vg_AdminDB_LevelHasPerm(vg_Admin_DB(), lvl, VG_PERM_IMMUNE))
				{
					continue;   /* protection rule, silently for "all" */
				}
			}
			out[n++] = i;
		}
		if (!n)
		{
			vg_Admin_Reply(ctx, "^3!%s:^7 nobody to do that to right now", ctx->args.argv[0]);
		}
		return n;
	}

	t = vg_Admin_Target(ctx, 1, qtrue);
	if (t < 0)
	{
		return 0;
	}
	if (!vg_FA_Usable(t, allowDead))
	{
		vg_Admin_Reply(ctx, "^3!%s:^7 that player is not alive on a team", ctx->args.argv[0]);
		return 0;
	}
	out[0] = t;
	return 1;
}

/**
 * @brief Add a velocity kick with the stock knockback timer, so ground
 *        friction does not stop it at once and the client follows on
 *        the next snapshot (the same as for explosion knockback).
 */
static void vg_FA_Kick(gentity_t *e, const vec3_t vel)
{
	VectorAdd(e->client->ps.velocity, vel, e->client->ps.velocity);
	e->client->ps.pm_time   = 200;
	e->client->ps.pm_flags |= PMF_TIME_KNOCKBACK;
}

/* ------------------------------------------------------------------ */
/* The commands                                                       */
/* ------------------------------------------------------------------ */

/*
 * Every command follows the same shape: gates, targets, effect per
 * target, ONE announcement (a sentence per command, for the
 * translation), one log line per target.
 */

static void vg_FA_LogTargets(vg_admin_ctx_t *ctx, const int *t, int n, const char *detail)
{
	int i;

	for (i = 0; i < n; i++)
	{
		vg_Admin_Log(ctx, "ok", t[i], detail);
	}
}

/* !slap: a little damage and a push in a random direction. Never kills
 * unless vg_fun_tyranny_slap_kill 1. */
static void vg_admin_cmdSlap(vg_admin_ctx_t *ctx)
{
	int      t[MAX_CLIENTS], n, i, dmg, force;
	qboolean all;
	char     nm[VG_ADMIN_NAME_MAX];

	if (!vg_FA_Ready(ctx) || !(n = vg_FA_Targets(ctx, qfalse, t, &all)))
	{
		return;
	}
	force = vg_FA_Clamp(vg_Fun_GetInt("vg_fun_tyranny_slap_force", 400), 0, 2000);
	for (i = 0; i < n; i++)
	{
		gentity_t *e = &g_entities[t[i]];
		vec3_t    v;
		float     yaw = random() * 2.0f * M_PI;

		dmg = vg_FA_Clamp(vg_Fun_GetInt("vg_fun_tyranny_slap_damage", 10), 0, 100);
		if (!vg_Fun_GetInt("vg_fun_tyranny_slap_kill", 0) && dmg >= e->health)
		{
			dmg = e->health - 1;
		}
		if (dmg > 0)
		{
			/* No attacker: world damage, no kill credit, no XP. Self
			 * kills by a lethal slap show as "died". */
			G_Damage(e, NULL, NULL, NULL, NULL, dmg, DAMAGE_NO_PROTECTION | DAMAGE_NO_KNOCKBACK, MOD_UNKNOWN);
		}
		if (e->health > 0)
		{
			VectorSet(v, cos(yaw) * force, sin(yaw) * force, force * 0.5f);
			vg_FA_Kick(e, v);
		}
	}
	if (all)
	{
		vg_Admin_Announce("^3slap:^7 %s^7 slapped everybody", ctx->name);
	}
	else
	{
		vg_Admin_SlotName(t[0], nm, sizeof(nm));
		vg_Admin_Announce("^3slap:^7 %s^7 was slapped by %s", nm, ctx->name);
	}
	vg_FA_LogTargets(ctx, t, n, "slap");
}

/* !fling / !throw / !launch share one effect: a velocity of
 * vg_fun_tyranny_fling_speed, random sideways (fling), along the view
 * (throw) or straight up (launch). The fall afterwards can hurt or
 * kill: that is the joke, and fall damage rules apply as usual. */
#define VG_FA_FLING  0
#define VG_FA_THROW  1
#define VG_FA_LAUNCH 2

static void vg_FA_Fling(vg_admin_ctx_t *ctx, int how)
{
	int      t[MAX_CLIENTS], n, i, speed;
	qboolean all;
	char     nm[VG_ADMIN_NAME_MAX];

	if (!vg_FA_Ready(ctx) || !(n = vg_FA_Targets(ctx, qfalse, t, &all)))
	{
		return;
	}
	speed = vg_FA_Clamp(vg_Fun_GetInt("vg_fun_tyranny_fling_speed", 1500), 100, 3000);
	for (i = 0; i < n; i++)
	{
		gentity_t *e = &g_entities[t[i]];
		vec3_t    dir;

		if (how == VG_FA_THROW)
		{
			AngleVectors(e->client->ps.viewangles, dir, NULL, NULL);
			dir[2] = 0.25f;
		}
		else if (how == VG_FA_LAUNCH)
		{
			VectorSet(dir, 0, 0, 1);
		}
		else
		{
			float yaw = random() * 2.0f * M_PI;

			VectorSet(dir, cos(yaw), sin(yaw), 0.2f);
		}
		VectorNormalize(dir);
		VectorScale(dir, (float)speed, dir);
		vg_FA_Kick(e, dir);
	}
	vg_Admin_SlotName(t[0], nm, sizeof(nm));
	/* One sentence per command and target kind (i18n: no glued verbs). */
	switch (how)
	{
	case VG_FA_THROW:
		if (all)
		{
			vg_Admin_Announce("^3throw:^7 %s^7 threw everybody", ctx->name);
		}
		else
		{
			vg_Admin_Announce("^3throw:^7 %s^7 was thrown by %s", nm, ctx->name);
		}
		vg_FA_LogTargets(ctx, t, n, "throw");
		break;
	case VG_FA_LAUNCH:
		if (all)
		{
			vg_Admin_Announce("^3launch:^7 %s^7 launched everybody into the air", ctx->name);
		}
		else
		{
			vg_Admin_Announce("^3launch:^7 %s^7 was launched into the air by %s", nm, ctx->name);
		}
		vg_FA_LogTargets(ctx, t, n, "launch");
		break;
	default:
		if (all)
		{
			vg_Admin_Announce("^3fling:^7 %s^7 flung everybody", ctx->name);
		}
		else
		{
			vg_Admin_Announce("^3fling:^7 %s^7 was flung by %s", nm, ctx->name);
		}
		vg_FA_LogTargets(ctx, t, n, "fling");
		break;
	}
}

static void vg_admin_cmdFling(vg_admin_ctx_t *ctx)
{
	vg_FA_Fling(ctx, VG_FA_FLING);
}

static void vg_admin_cmdThrow(vg_admin_ctx_t *ctx)
{
	vg_FA_Fling(ctx, VG_FA_THROW);
}

static void vg_admin_cmdLaunch(vg_admin_ctx_t *ctx)
{
	vg_FA_Fling(ctx, VG_FA_LAUNCH);
}

/* !pip: a shower of sparks at the player's feet (the stock EV_SPARKS
 * event, harmless). Works on wounded players too. */
static void vg_admin_cmdPip(vg_admin_ctx_t *ctx)
{
	int      t[MAX_CLIENTS], n, i;
	qboolean all;
	char     nm[VG_ADMIN_NAME_MAX];

	if (!vg_FA_Ready(ctx) || !(n = vg_FA_Targets(ctx, qtrue, t, &all)))
	{
		return;
	}
	for (i = 0; i < n; i++)
	{
		gentity_t *e  = &g_entities[t[i]];
		gentity_t *te = G_TempEntity(e->r.currentOrigin, EV_SPARKS);

		/* Event parameters of EV_SPARKS (cgame CG_AddSparks): spread
		 * and count of the sparks, their speed and lifetime. */
		VectorCopy(e->r.currentOrigin, te->s.origin);
		VectorCopy(e->r.currentAngles, te->s.angles);
		te->s.origin[2] -= 6;
		te->s.density    = 5000;
		te->s.frame      = 6000;
		te->s.angles2[0] = 18;
		te->s.angles2[1] = 18;
		te->s.angles2[2] = .5f;
	}
	if (all)
	{
		vg_Admin_Announce("^3pip:^7 %s^7 pipped everybody", ctx->name);
	}
	else
	{
		vg_Admin_SlotName(t[0], nm, sizeof(nm));
		vg_Admin_Announce("^3pip:^7 %s^7 was pipped by %s", nm, ctx->name);
	}
	vg_FA_LogTargets(ctx, t, n, "pip");
}

/* !pop: knock the helmet off (the stock headshot helmet loss, without
 * the headshot). A player whose helmet is already gone is skipped. */
static void vg_admin_cmdPop(vg_admin_ctx_t *ctx)
{
	int      t[MAX_CLIENTS], n, i, done = 0;
	qboolean all;
	char     nm[VG_ADMIN_NAME_MAX];
	vec3_t   up;

	if (!vg_FA_Ready(ctx) || !(n = vg_FA_Targets(ctx, qfalse, t, &all)))
	{
		return;
	}
	VectorSet(up, 0, 0, 1);
	for (i = 0; i < n; i++)
	{
		gentity_t *e = &g_entities[t[i]];

		if (e->client->ps.eFlags & EF_HEADSHOT)
		{
			continue;
		}
		G_AddEvent(e, EV_LOSE_HAT, DirToByte(up));
		e->client->ps.eFlags |= EF_HEADSHOT;
		t[done++] = t[i];
	}
	if (!done)
	{
		vg_Admin_Reply(ctx, "^3!pop:^7 no helmet left to pop");
		return;
	}
	if (all)
	{
		vg_Admin_Announce("^3pop:^7 %s^7 popped everybody's helmet", ctx->name);
	}
	else
	{
		vg_Admin_SlotName(t[0], nm, sizeof(nm));
		vg_Admin_Announce("^3pop:^7 %s^7 lost the helmet to %s", nm, ctx->name);
	}
	vg_FA_LogTargets(ctx, t, done, "pop");
}

/* !burn: set the player on fire like a flamethrower hit (stock burn
 * damage over time, can kill; the burn counts as self-inflicted). */
static void vg_admin_cmdBurn(vg_admin_ctx_t *ctx)
{
	int      t[MAX_CLIENTS], n, i;
	qboolean all;
	char     nm[VG_ADMIN_NAME_MAX];

	if (!vg_FA_Ready(ctx) || !(n = vg_FA_Targets(ctx, qfalse, t, &all)))
	{
		return;
	}
	for (i = 0; i < n; i++)
	{
		G_BurnMeGood(&g_entities[t[i]], &g_entities[t[i]], NULL, qtrue);
	}
	if (all)
	{
		vg_Admin_Announce("^3burn:^7 %s^7 set everybody on fire", ctx->name);
	}
	else
	{
		vg_Admin_SlotName(t[0], nm, sizeof(nm));
		vg_Admin_Announce("^3burn:^7 %s^7 was set on fire by %s", nm, ctx->name);
	}
	vg_FA_LogTargets(ctx, t, n, "burn");
}

/* !lol: the player drops a ring of live grenades of his own team
 * (vg_fun_tyranny_lol_count, 1..16). They are his grenades: they hurt
 * him and, with friendly fire, his team, and his kills count for him.
 * Refused when the server is low on entity slots. */
static void vg_admin_cmdLol(vg_admin_ctx_t *ctx)
{
	int      t[MAX_CLIENTS], n, i, k, count;
	qboolean all;
	char     nm[VG_ADMIN_NAME_MAX];

	if (!vg_FA_Ready(ctx) || !(n = vg_FA_Targets(ctx, qfalse, t, &all)))
	{
		return;
	}
	count = vg_FA_Clamp(vg_Fun_GetInt("vg_fun_tyranny_lol_count", 6), 1, 16);
	if (level.num_entities + n * count > MAX_GENTITIES - VG_FA_ENTITY_RESERVE)
	{
		vg_Admin_Reply(ctx, "^3!lol:^7 the server is too busy right now (entities), try again later");
		vg_Admin_Log(ctx, "refused", -1, "lol: entity budget");
		return;
	}
	for (i = 0; i < n; i++)
	{
		gentity_t *e = &g_entities[t[i]];
		int       w  = e->client->sess.sessionTeam == TEAM_AXIS ? WP_GRENADE_LAUNCHER : WP_GRENADE_PINEAPPLE;

		for (k = 0; k < count; k++)
		{
			vec3_t    start, vel;
			float     a = (float)k * 2.0f * M_PI / (float)count;
			gentity_t *g;

			VectorCopy(e->r.currentOrigin, start);
			start[2] += 40;
			VectorSet(vel, cos(a) * 160.0f, sin(a) * 160.0f, 200.0f);
			g = fire_missile(e, start, vel, w);
			if (!g)
			{
				break;
			}
		}
	}
	if (all)
	{
		vg_Admin_Announce("^3lol:^7 %s^7 made everybody drop grenades", ctx->name);
	}
	else
	{
		vg_Admin_SlotName(t[0], nm, sizeof(nm));
		vg_Admin_Announce("^3lol:^7 %s^7 dropped a few grenades, thanks to %s", nm, ctx->name);
	}
	vg_FA_LogTargets(ctx, t, n, "lol");
}

/* ------------------------------------------------------------------ */
/* Table                                                              */
/* ------------------------------------------------------------------ */

/* Appended to the dispatcher's tables (g_vg_admin.c,
 * vg_admin_numCmds/vg_admin_cmdAt), so !help, the tab completion
 * (vgadm_perms) and the admin log treat them like every other command.
 * Help texts VG_N_-marked for the .pot. */
const vg_admin_cmd_t vg_admin_funCmds[] =
{
	{ "slap",   VG_PERM_SLAP,   vg_admin_cmdSlap,   "<player|all>", VG_N_("fun mode: slap a player (a little damage and a push)") },
	{ "fling",  VG_PERM_FLING,  vg_admin_cmdFling,  "<player|all>", VG_N_("fun mode: fling a player in a random direction") },
	{ "throw",  VG_PERM_THROW,  vg_admin_cmdThrow,  "<player|all>", VG_N_("fun mode: throw a player forward") },
	{ "launch", VG_PERM_LAUNCH, vg_admin_cmdLaunch, "<player|all>", VG_N_("fun mode: launch a player into the air") },
	{ "pip",    VG_PERM_PIP,    vg_admin_cmdPip,    "<player|all>", VG_N_("fun mode: sparks at a player's feet (harmless)") },
	{ "pop",    VG_PERM_POP,    vg_admin_cmdPop,    "<player|all>", VG_N_("fun mode: knock a player's helmet off") },
	{ "burn",   VG_PERM_BURN,   vg_admin_cmdBurn,   "<player|all>", VG_N_("fun mode: set a player on fire") },
	{ "lol",    VG_PERM_LOL,    vg_admin_cmdLol,    "<player|all>", VG_N_("fun mode: a player drops a ring of live grenades") },
	/* v0.14.0 server-setting commands (g_vg_fun_warcmds.c): no target,
	 * no vg_fun_tyranny needed, only fun mode and their permission. */
	{ "war",      VG_PERM_WAR,      vg_admin_cmdWar,      "[mode|off]",      VG_N_("fun mode: show or set the weapon war (vg_fun_weaponwar)") },
	{ "insanity", VG_PERM_INSANITY, vg_admin_cmdInsanity, "[feature] [0|1]", VG_N_("fun mode: list or switch the insanity features (instant spawn, unlimited ammo, cams, ...)") },
	/* v0.16.0 (g_vg_fun_warcmds.c): the "insanity" permission, because
	 * !insanity hns switches the very same cvar: a permission of its own
	 * would protect nothing. */
	{ "hns",      VG_PERM_INSANITY, vg_admin_cmdHns,      "[on|off|restart]", VG_N_("fun mode: Hide 'n Seek status, switch it on or off, or restart the round") }
};

const int vg_admin_numFunCmds = (int)(sizeof(vg_admin_funCmds) / sizeof(vg_admin_funCmds[0]));

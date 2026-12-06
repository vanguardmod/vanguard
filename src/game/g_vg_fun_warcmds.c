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
 * g_vg_fun_warcmds.c — admin commands !war and !insanity (v0.14.0).
 *
 *   !war                    show the running weapon war and the modes
 *   !war <mode|off>         set vg_fun_weaponwar (next spawn)
 *   !insanity               list the switchable fun features + state
 *   !insanity <feat> <0|1>  switch one of them
 *
 * What they may touch: ONLY the cvars in the tables of bg_vg_funwar.c
 * (the war modes and the !insanity feature whitelist). The command
 * never takes a cvar name from the player, so it cannot be abused to
 * set anything else (rcon passwords, g_* settings, other vg_fun_*
 * tunables). tests/funwar pins the whitelist.
 *
 * Gates, checked on every use:
 *   1. the admin permission of the command ("war" / "insanity", one
 *      each, so an operator can hand out weapon wars without the
 *      "insanity" switches; levels file / !levinfo / docs/ADMIN.md);
 *   2. fun mode: vg_fun must be 1 (the latched, current value). On a cup
 *      server every vg_fun_* cvar is ignored anyway (vg_Fun_Get* returns
 *      the cup default), so setting them would only plant a surprise for
 *      the day the server goes fun; the command refuses with a clear
 *      reason instead. Unlike the "tyranny" commands they need no extra
 *      vg_fun_tyranny switch: they change server settings, exactly what
 *      rcon would, nobody is hurt by an admin;
 *   3. not during the intermission (the change would only show up on
 *      the next map anyway; refusing avoids "it did nothing").
 *
 * Every change is announced to everybody (players should know why
 * everyone suddenly has a flamethrower) and written to the admin log
 * (vg_Admin_Log). Replies go through vg_Admin_Reply, so the admin panel
 * shows them as well.
 *
 * Map settings: a map may suggest a value for these cvars
 * (g_vg_funmap.c). An operator change during the map normally drops the
 * map's value; if the effective value still differs after the change
 * (the admin wrote the cvar's previous value, which does not count as a
 * change), the reply says so instead of pretending success.
 *
 * Clean-room note: !war / !insanity with one button per mode are the
 * community's wish, modelled on what they saw in NoQuarter's admin
 * menu. Only the idea was taken; the tables and code are ours.
 */

#include "g_vg_admin_local.h"
#include "g_vg_fun_venom.h"   /* Venom gate + refusal text (v0.14.0) */
#include "g_vg_fun_hns.h"     /* !hns status and round restart (v0.16.0) */

/* "^3!war:^7 " — the reply prefix of the other admin commands
 * (expanded by tools/vg_i18n_extract.py, so the msgids stay whole). */
#define VG_ADMIN_PFX "^3!%s:^7 "

/**
 * @brief Gates 2 and 3 (permission = gate 1 is checked by the
 *        dispatcher). Prints the reason and returns qfalse when the
 *        command may not change anything.
 */
static qboolean vg_FW_Ready(vg_admin_ctx_t *ctx)
{
	if (!vg_fun.integer)
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "this is a cup server (vg_fun 0): fun settings have no effect here", ctx->args.argv[0]);
		vg_Admin_Log(ctx, "refused", -1, "cup mode");
		return qfalse;
	}
	if (level.intermissiontime)
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "not during the intermission", ctx->args.argv[0]);
		return qfalse;
	}
	return qtrue;
}

/**
 * @brief Space-separated list of all war mode words, for usage lines.
 */
static const char *vg_FW_ModeList(void)
{
	static char buf[256];
	int         i;

	buf[0] = '\0';
	for (i = VG_WW_NONE + 1; i < VG_WW_COUNT; i++)
	{
		Q_strcat(buf, sizeof(buf), vg_WW_Name(i));
		Q_strcat(buf, sizeof(buf), " ");
	}
	Q_strcat(buf, sizeof(buf), "off");
	return buf;
}

/**
 * @brief After a change: send the new state to the admin who made it,
 *        if his FUN panel can show it (it is open while he clicks), so
 *        the green frames move at once. The panel's own refresh request
 *        (vgadm_perms) is rate-limited to one per second and would often
 *        be dropped right after the panel opened. Other admins get the
 *        state the next time they open the panel.
 */
static void vg_FW_PushState(const vg_admin_ctx_t *ctx)
{
	if (ctx->clientNum >= 0 && ctx->level > 0 && vg_Admin_PanelClient(ctx->clientNum))
	{
		vg_FunWar_SendState(ctx->clientNum);
	}
}

/*
 * !war [mode|off]
 *
 * Writes the canonical mode word (aliases like "mp40" become "smg") or
 * "off". "off" rather than "": a map setting can only be overridden by a
 * value different from the cvar's baseline (see the file comment), and
 * "" is usually that baseline.
 */
void vg_admin_cmdWar(vg_admin_ctx_t *ctx)
{
	char           cur[32];
	vg_weaponwar_t mode;
	int            known;
	const char     *name;

	vg_Fun_GetString("vg_fun_weaponwar", "", cur, sizeof(cur));
	if (ctx->args.argc < 2)
	{
		/* v0.15.0: the mode word through vg_TrStr like the announcement
		 * (the words are catalogued in g_vg_funmods.c's VG_N_ list);
		 * v0.14.0 showed German admins "Waffenkrieg: smg". */
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "weapon war: %s", ctx->args.argv[0], vg_TrStr(vg_WW_Name(vg_WW_Parse(cur, NULL))));
		vg_Admin_Reply(ctx, "^3usage:^7 !war <%s>", vg_FW_ModeList());
		return;
	}
	if (!vg_FW_Ready(ctx))
	{
		return;
	}

	mode = vg_WW_Parse(ctx->args.argv[1], &known);
	if (!known)
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "unknown mode \"%s\" (use: %s)", ctx->args.argv[0], ctx->args.argv[1], vg_FW_ModeList());
		return;
	}
	/* v0.14.0: the Venom war needs the Venom's assets (and fun mode,
	 * already checked above). Refuse before touching the cvar so a
	 * running war is not replaced by a silent "no war". */
	if (mode == VG_WW_VENOM && !vg_FunVenom_Allowed())
	{
		/* vg_FW_Ready ruled out cup mode, so the missing assets are the
		 * reason. The format itself is the msgid (vg_Admin_Reply encodes
		 * it as a vg_Tr segment), the same text as
		 * vg_FunVenom_RefuseText's, so de.po has it once. */
		vg_Admin_Reply(ctx, "^3Venom:^7 Venom assets not installed. The weapon stays off until its models and sounds are in the mod pk3.");
		vg_Admin_Log(ctx, "refused", -1, "war venom (assets not installed)");
		return;
	}
	name = vg_WW_Name(mode);
	trap_Cvar_Set("vg_fun_weaponwar", name);

	/* Effective value after the change (cup lock, map setting). */
	vg_Fun_GetString("vg_fun_weaponwar", "", cur, sizeof(cur));
	if (vg_WW_Parse(cur, NULL) != mode)
	{
		/* v0.15.0: translated mode word, see the status reply above. */
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "this map's settings keep the weapon war at %s", ctx->args.argv[0], vg_TrStr(vg_WW_Name(vg_WW_Parse(cur, NULL))));
		vg_Admin_Log(ctx, "overridden", -1, va("war %s (map keeps %s)", name, cur));
		vg_FW_PushState(ctx);
		return;
	}

	if (mode == VG_WW_NONE)
	{
		vg_Admin_Announce("^3war:^7 the weapon war was ended by %s^7 (from the next spawn)", ctx->name);
	}
	else
	{
		vg_Admin_Announce("^3war:^7 %s^7 started a weapon war: %s (from the next spawn)", ctx->name, vg_TrStr(name));
	}
	vg_Admin_Log(ctx, "ok", -1, va("war %s", name));
	vg_FW_PushState(ctx);
}

/*
 * !hns [on|off|restart] (v0.16.0)
 *
 * Without arguments: the Hide 'n Seek state (switch, round, phase, time
 * left, seeking team, hiders left, round wins). on/off switch vg_fun_hns
 * exactly like "!insanity hns 1/0" (same permission, same gates, same
 * map-settings rule). restart voids the running round (it is logged as
 * aborted) and the next one starts after the short countdown; useful
 * when a hider is stuck in a wall or the teams changed a lot.
 */
void vg_admin_cmdHns(vg_admin_ctx_t *ctx)
{
	const char *line;
	int        i, on;

	if (ctx->args.argc < 2 || !Q_stricmp(ctx->args.argv[1], "status"))
	{
		for (i = 0; (line = vg_FunHns_StatusLine(i)) != NULL; i++)
		{
			/* The line is already a translated segment (vg_Tr). */
			vg_Admin_Reply(ctx, "^3!hns:^7 %s", line);
		}
		vg_Admin_Reply(ctx, "^3usage:^7 !hns [on|off|restart]");
		return;
	}
	if (!vg_FW_Ready(ctx))
	{
		return;
	}
	if (!Q_stricmp(ctx->args.argv[1], "restart"))
	{
		if (!vg_Fun_GetInt("vg_fun_hns", 0))
		{
			vg_Admin_Reply(ctx, VG_ADMIN_PFX "Hide 'n Seek is off (!hns on)", ctx->args.argv[0]);
			return;
		}
		if (!vg_FunHns_RestartRound())
		{
			vg_Admin_Reply(ctx, VG_ADMIN_PFX "no round to restart yet (waiting for players or the match)", ctx->args.argv[0]);
			return;
		}
		vg_Admin_Announce("^3hns:^7 %s^7 restarted the Hide 'n Seek round", ctx->name);
		vg_Admin_Log(ctx, "ok", -1, "hns restart");
		return;
	}
	on = vg_INS_ParseSwitch(ctx->args.argv[1]);
	if (on < 0)
	{
		vg_Admin_Reply(ctx, "^3usage:^7 !hns [on|off|restart]");
		return;
	}
	if (on && g_gametype.integer == GT_WOLF_LMS)
	{
		/* Last Man Standing ends rounds by itself; see bg_vg_hns.h. */
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "Hide 'n Seek does not run in Last Man Standing", ctx->args.argv[0]);
		return;
	}
	trap_Cvar_Set("vg_fun_hns", on ? "1" : "0");
	if ((vg_Fun_GetInt("vg_fun_hns", 0) ? 1 : 0) != on)
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "this map's settings keep %s as it is", ctx->args.argv[0], vg_TrStr(VG_N_("Hide 'n Seek")));
		vg_Admin_Log(ctx, "overridden", -1, va("hns %d", on));
		vg_FW_PushState(ctx);
		return;
	}
	/* The same announcement as "!insanity hns", so de.po has it once. */
	if (on)
	{
		vg_Admin_Announce("^3insanity:^7 %s^7 switched on: %s", ctx->name, vg_TrStr(VG_N_("Hide 'n Seek")));
	}
	else
	{
		vg_Admin_Announce("^3insanity:^7 %s^7 switched off: %s", ctx->name, vg_TrStr(VG_N_("Hide 'n Seek")));
	}
	vg_Admin_Log(ctx, "ok", -1, va("hns %d", on));
	vg_FW_PushState(ctx);
}

/**
 * @brief One listing line of !insanity: "ammo      ON  (vg_fun_infiniteammo 3)".
 */
static void vg_FW_InsanityLine(vg_admin_ctx_t *ctx, const vg_ins_feature_t *f)
{
	int v = vg_Fun_GetInt(f->cvar, 0);

	/* v0.14.0: the Venom switch can be "on" in the cvar while the gun
	 * stays off (assets missing, e.g. an archived value from an earlier
	 * install): say so instead of a plain "on". */
	if (!Q_stricmp(f->cvar, "vg_fun_venom") && vg_INS_IsOn(f, v) && !vg_FunVenom_Allowed())
	{
		vg_Admin_Reply(ctx, "  %-13s %s^7  (%s %d, assets not installed)", f->name, "^3on ", f->cvar, v);
		return;
	}
	vg_Admin_Reply(ctx, "  %-13s %s^7  (%s %d)", f->name, vg_INS_IsOn(f, v) ? "^2on " : "^1off", f->cvar, v);
}

/*
 * !insanity [feature 0|1]
 *
 * Without arguments: the list with the current state of every feature
 * (effective values: on a map that forces a feature, the map's value).
 * With a feature and 0/1: switch it. BITS features only touch their own
 * bits of a bitmask cvar, VALUE features (guided / homing rockets share
 * one cvar) switch "their" value and leave another one alone.
 */
void vg_admin_cmdInsanity(vg_admin_ctx_t *ctx)
{
	const vg_ins_feature_t *f;
	int                    idx, on, cur, nv, i;

	if (ctx->args.argc < 2)
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "fun switches (use !insanity <name> <0|1>):", ctx->args.argv[0]);
		for (i = 0; i < vg_INS_Count(); i++)
		{
			vg_FW_InsanityLine(ctx, vg_INS_Get(i));
		}
		return;
	}

	idx = vg_INS_Find(ctx->args.argv[1]);
	if (idx < 0)
	{
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "\"%s\" is not one of the switches (!insanity lists them)", ctx->args.argv[0], ctx->args.argv[1]);
		return;
	}
	f = vg_INS_Get(idx);

	if (ctx->args.argc < 3)
	{
		vg_FW_InsanityLine(ctx, f);
		return;
	}
	on = vg_INS_ParseSwitch(ctx->args.argv[2]);
	if (on < 0)
	{
		vg_Admin_Reply(ctx, "^3usage:^7 !insanity %s <0|1>", f->name);
		return;
	}
	if (!vg_FW_Ready(ctx))
	{
		return;
	}

	/* v0.14.0: switching the Venom on needs its assets; off always works. */
	if (on && !Q_stricmp(f->cvar, "vg_fun_venom") && !vg_FunVenom_Allowed())
	{
		/* vg_FW_Ready ruled out cup mode, so the missing assets are the
		 * reason. The format itself is the msgid (vg_Admin_Reply encodes
		 * it as a vg_Tr segment), the same text as
		 * vg_FunVenom_RefuseText's, so de.po has it once. */
		vg_Admin_Reply(ctx, "^3Venom:^7 Venom assets not installed. The weapon stays off until its models and sounds are in the mod pk3.");
		vg_Admin_Log(ctx, "refused", -1, "insanity venom 1 (assets not installed)");
		return;
	}

	cur = vg_Fun_GetInt(f->cvar, 0);
	nv  = vg_INS_NewValue(f, cur, on);
	trap_Cvar_Set(f->cvar, va("%d", nv));

	if (vg_INS_IsOn(f, vg_Fun_GetInt(f->cvar, 0)) != on)
	{
		/* v0.15.0: the translated label, not the raw command word (see
		 * the announcement below). */
		vg_Admin_Reply(ctx, VG_ADMIN_PFX "this map's settings keep %s as it is", ctx->args.argv[0], vg_TrStr(f->label));
		vg_Admin_Log(ctx, "overridden", -1, va("insanity %s %d", f->name, on));
		vg_FW_PushState(ctx);
		return;
	}

	/* v0.15.0 (v0.14.0 release QA): the feature goes out as its label
	 * wrapped in vg_TrStr - a nested segment the cgame translates like
	 * the war mode in !war's announcement. v0.14.0 sent f->name, the
	 * untranslated command word, so every player (German ones too) read
	 * "switched killercam on". The label comes last, after a colon, so
	 * the translations can use the label as it is (nominative) instead
	 * of needing an inflected form of every feature name. */
	if (on)
	{
		vg_Admin_Announce("^3insanity:^7 %s^7 switched on: %s", ctx->name, vg_TrStr(f->label));
	}
	else
	{
		vg_Admin_Announce("^3insanity:^7 %s^7 switched off: %s", ctx->name, vg_TrStr(f->label));
	}
	vg_Admin_Log(ctx, "ok", -1, va("insanity %s %d (%s %d -> %d)", f->name, on, f->cvar, cur, nv));
	vg_FW_PushState(ctx);
}

/*
 * vgadm_war <funmode 0|1> <mode index> <insanity bits> (v0.14.0)
 *
 * State line for the WEAPON WAR / INSANITY rows of the admin menu's FUN
 * panel (etmain/ui/vg_adminfun.menu). Sent by g_vg_admin.c right after
 * vgadm_fun, to the same admins (level > 0, panel-capable cgame), so the
 * panel can frame the running war mode and every switch that is on.
 *
 *   funmode   vg_fun (the commands refuse on a cup server, so the
 *             buttons are greyed there);
 *   mode      index into the war table of bg_vg_funwar.c (0 = off);
 *             an index, not the word, so cgame can range-check it
 *             against VG_WW_COUNT and the UI never sees server text;
 *   bits      bit i = !insanity feature i (vg_INS_Get order) is on,
 *             from the effective values (map settings included).
 *
 * Purely cosmetic like every vgadm_* line: the commands check all gates
 * again. Only sent to clients that announced the panel protocol
 * (vg_Admin_PanelClient), like vgadm_fun; their cgame comes from this
 * server's mod pk3, so it knows the line (cg_vg_admin.c).
 */
void vg_FunWar_SendState(int slot)
{
	char cur[32];
	int  bits = 0;
	int  i;

	vg_Fun_GetString("vg_fun_weaponwar", "", cur, sizeof(cur));
	for (i = 0; i < vg_INS_Count() && i < 30; i++)
	{
		const vg_ins_feature_t *f = vg_INS_Get(i);

		if (vg_INS_IsOn(f, vg_Fun_GetInt(f->cvar, 0)))
		{
			bits |= 1 << i;
		}
	}
	trap_SendServerCommand(slot, va("vgadm_war %d %d %d", vg_fun.integer ? 1 : 0,
	                                (int)vg_WW_Parse(cur, NULL), bits));
}

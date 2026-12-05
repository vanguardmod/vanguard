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
 * g_vg_fun_hurtspeed.c — fun mode "wounded players are slower"
 * (vg_fun_hurtspeed, _start, _floor, _classes).
 *
 * Below vg_fun_hurtspeed_start % of his maximum health a player moves
 * slower, linearly down to vg_fun_hurtspeed_floor x normal speed at
 * 0 HP (formula and clamps: vg_FunDCore_HurtSpeedScale,
 * g_vg_fun_d_core.c, unit-tested).
 *
 * How it reaches the movement code — and why prediction stays exact
 * --------------------------------------------------------------
 * ClientThink_real sets ps.speed every command (g_speed x the objective
 * carrier's speedScale) right before Pmove. vg_FunD_PreMove (one hook
 * line after that) multiplies ps.speed by this factor. Every pmove
 * speed (run, sprint, crouch, prone, swim, ladder) is derived from
 * ps.speed (PM_CmdScale and friends), so all of them slow down by the
 * same factor and nothing in bg_pmove.c changes.
 *
 * ps.speed is a networked playerState field (16 bits), and cgame's
 * prediction starts every frame from the last snapshot's playerState,
 * so the client always predicts with the server's value — the same
 * mechanism low gravity uses with ps.gravity. Health only changes on
 * the server (damage, healing), so client and server never disagree
 * about the input either; the factor is fixed between two snapshots.
 * No CS_VG_FUN key and no shared-code change are needed, which is why
 * this was preferred over a bg_pmove.c implementation.
 *
 * Cup lock: vg_fun_hurtspeed defaults to 0 and vg_Fun_GetInt returns 0
 * with vg_fun 0, so the factor is always 1.0 and ps.speed is not
 * touched (vg_FunD_PreMove only writes when the factor is below 1).
 *
 * Clean-room note: the idea exists in ETPub (g_healthSpeedStart /
 * g_healthSpeedBottom). Only the public cvar description was used.
 */

#include "g_vg_fun_d.h"

float vg_FunHS_SpeedScale(gentity_t *ent)
{
	const vg_fund_cfg_t *cfg = vg_FunD_Cfg();
	gclient_t           *cl  = ent->client;

	if (!cfg->hsOn || ent->health <= 0 || cl->ps.pm_type != PM_NORMAL)
	{
		return 1.0f;
	}
	if (!vg_FunDCore_ClassAllowed(cfg->hsClasses, cl->sess.playerType))
	{
		return 1.0f;
	}
	/* STAT_MAX_HEALTH is the networked maximum (class + team medic
	 * bonus), ent->health the authoritative current value. */
	return vg_FunDCore_HurtSpeedScale(ent->health, cl->ps.stats[STAT_MAX_HEALTH],
	                                  cfg->hsStartPct, cfg->hsFloor);
}

/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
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
 * g_vg_fun_d_core.c — SDK-free rules for play dead, poison, dog tags
 * and hurt speed. See g_vg_fun_d_core.h for the why of every function;
 * this file must stay free of SDK headers (it is built stand-alone by
 * tests/fun_d/run_tests.sh).
 */

#include "g_vg_fun_d_core.h"

int vg_FunDCore_ClampInt(int v, int lo, int hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

float vg_FunDCore_ClampFloat(float v, float lo, float hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

int vg_FunDCore_ClassAllowed(int mask, int playerClass)
{
	if (mask == 0)
	{
		return 1;
	}
	/* Guard the shift: 1 << 31 and beyond is undefined for int. */
	if (playerClass < 0 || playerClass >= 31)
	{
		return 0;
	}
	return (mask & (1 << playerClass)) ? 1 : 0;
}

float vg_FunDCore_HurtSpeedScale(int hp, int maxHp, int startPct, float floorScale)
{
	float start;

	if (maxHp <= 0 || hp >= maxHp)
	{
		return 1.0f;
	}
	startPct   = vg_FunDCore_ClampInt(startPct, 1, 100);
	floorScale = vg_FunDCore_ClampFloat(floorScale, 0.1f, 1.0f);
	if (hp < 0)
	{
		hp = 0;
	}

	/* Health below which the slowdown starts, in HP (may be fractional:
	 * 33 % of 140 HP = 46.2). */
	start = (float)maxHp * (float)startPct / 100.0f;
	if ((float)hp >= start)
	{
		return 1.0f;
	}
	/* hp / start runs from 1 (just below the threshold) to 0 (dead):
	 * map it onto floor..1. */
	return floorScale + (1.0f - floorScale) * ((float)hp / start);
}

int vg_FunDCore_PoisonTickDamage(int hp, int tickDamage, int lethal)
{
	if (tickDamage <= 0)
	{
		return 0;
	}
	if (lethal)
	{
		return tickDamage;
	}
	/* Non-lethal: keep at least 1 HP. */
	if (hp <= 1)
	{
		return 0;
	}
	if (hp - tickDamage < 1)
	{
		return hp - 1;
	}
	return tickDamage;
}

int vg_FunDCore_PoisonCredit(int connected, int connectTimeNow, int connectTimeAtInject, int teamNow, int teamAtInject)
{
	return (connected && connectTimeNow == connectTimeAtInject && teamNow == teamAtInject) ? 1 : 0;
}

int vg_FunDCore_PoisonExpired(int now, int endTime)
{
	if (endTime == 0)
	{
		return 0;
	}
	return now >= endTime ? 1 : 0;
}

vg_pd_state_t vg_FunDCore_PlaydeadState(int now, int startTime, int minMs, int maxSec)
{
	int elapsed = now - startTime;

	/* Maximum first: an admin who sets max below min still gets the
	 * automatic get-up (a player can never be stuck on the floor). */
	if (maxSec > 0 && elapsed >= maxSec * 1000)
	{
		return VG_PD_FORCE_GET_UP;
	}
	if (minMs > 0 && elapsed < minMs)
	{
		return VG_PD_STAY;
	}
	return VG_PD_MAY_GET_UP;
}

vg_tag_outcome_t vg_FunDCore_TagOutcome(int collectorTeam, int victimTeam, int collectorIsVictim, int denyAllowed)
{
	if (collectorTeam <= 0 || victimTeam <= 0)
	{
		return VG_TAG_IGNORE;
	}
	/* Identity before team: the victim counts like a team mate of his
	 * own tag (documented rule, VG_FUN_MODE.md), whatever team he is on
	 * now. Up to v0.13.x only the teams were compared, so a player (or
	 * bot) who switched sides after his death "confirmed" his own tag -
	 * a free +1 and XP for a team switch. The tag stores the victim's
	 * identity (client number + connect time), not just his team. */
	if (collectorIsVictim)
	{
		return denyAllowed ? VG_TAG_DENY : VG_TAG_IGNORE;
	}
	if (collectorTeam == victimTeam)
	{
		return denyAllowed ? VG_TAG_DENY : VG_TAG_IGNORE;
	}
	return VG_TAG_CONFIRM;
}

void vg_FunDCore_RankDescending(const int *counts, int n, int *order)
{
	int i, j, cur;

	for (i = 0; i < n; i++)
	{
		order[i] = i;
	}
	/* Insertion sort, strictly-greater comparison = stable. */
	for (i = 1; i < n; i++)
	{
		cur = order[i];
		j   = i - 1;
		while (j >= 0 && counts[order[j]] < counts[cur])
		{
			order[j + 1] = order[j];
			j--;
		}
		order[j + 1] = cur;
	}
}

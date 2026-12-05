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
 * g_vg_fun_a_core.c — SDK-free helpers of fun-mode group A, see
 * g_vg_fun_a_core.h for the contract of every function. Only <math.h>:
 * this file is compiled into qagame AND into the unit test
 * (tests/fun_a/run_tests.sh), so it must not include any SDK header.
 */

#include <math.h>
#include "g_vg_fun_a_core.h"

/* Our own pi: M_PI is not part of C90, and qagame builds with
 * C_STANDARD 90 (-std=c90 hides M_PI on glibc). */
#define VG_FUNA_PI 3.14159265358979323846

int vg_FunACore_ClampInt(int v, int lo, int hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

float vg_FunACore_ClampFloat(float v, float lo, float hi)
{
	/* NaN (e.g. a garbage float cvar) fails both comparisons; map it to
	 * the low end instead of letting it through into velocities. */
	if (!(v >= lo))
	{
		return lo;
	}
	return v > hi ? hi : v;
}

int vg_FunACore_ClassAllowed(int mask, int cls)
{
	if (cls < 0 || cls >= VG_FUNA_NUM_CLASSES)
	{
		return 0;
	}
	if (mask == 0)
	{
		return 1;   /* fun-mode convention: 0 = every class */
	}
	return (mask & (1 << cls)) ? 1 : 0;
}

/**
 * @brief Wrap an angle difference into -180..180 degrees.
 */
static double vg_FunACore_WrapDeg(double a)
{
	/* fmod keeps the sign of the dividend, so one correction step each
	 * way is enough after it. */
	a = fmod(a, 360.0);
	if (a > 180.0)
	{
		a -= 360.0;
	}
	else if (a < -180.0)
	{
		a += 360.0;
	}
	return a;
}

int vg_FunACore_IsBehind(float victimYaw, const float *victimPos, const float *thiefPos, float coneDeg)
{
	double dx = (double)thiefPos[0] - (double)victimPos[0];
	double dy = (double)thiefPos[1] - (double)victimPos[1];
	double toThief, back, diff;

	/* Same spot (or numerically indistinguishable): no direction, and a
	 * thief inside the victim cannot sensibly be "behind" him. */
	if (dx * dx + dy * dy < 0.0001)
	{
		return 0;
	}

	/* Yaw convention of the SDK (AngleVectors): yaw 0 looks along +x,
	 * yaw 90 along +y, so atan2(dy, dx) is the yaw from the victim
	 * towards the thief. The victim's back points to yaw + 180. */
	toThief = atan2(dy, dx) * 180.0 / VG_FUNA_PI;
	back    = (double)victimYaw + 180.0;
	diff    = vg_FunACore_WrapDeg(toThief - back);

	return fabs(diff) <= (double)coneDeg * 0.5 ? 1 : 0;
}

void vg_FunACore_PackVelocity(float pitchDeg, float yawDeg, float pitchMax, float scale,
                              float upAdd, float randomUp, float *out)
{
	double p, y, cp;

	/* Clamp the pitch exactly like the stock Weapon_Medic /
	 * Weapon_MagicAmmo do with their fixed 30 degrees. */
	if (pitchDeg < -pitchMax)
	{
		pitchDeg = -pitchMax;
	}
	else if (pitchDeg > pitchMax)
	{
		pitchDeg = pitchMax;
	}

	p  = (double)pitchDeg * VG_FUNA_PI / 180.0;
	y  = (double)yawDeg * VG_FUNA_PI / 180.0;
	cp = cos(p);

	/* AngleVectors' forward vector (roll does not matter for it):
	 * pitch is positive when looking DOWN, hence the minus on z. */
	out[0] = (float)(cp * cos(y) * 75.0 * (double)scale);
	out[1] = (float)(cp * sin(y) * 75.0 * (double)scale);
	out[2] = (float)(-sin(p) * 75.0 * (double)scale);

	/* The stock upward add (50 + crandom() * 25) plus our extra lift. */
	out[2] += 50.0f + randomUp + upAdd;
}

int vg_FunACore_ChargeSpend(int now, int classWeaponTime, int chargeTime, float coeff, int *newTime)
{
	int t;

	/* Same comparison as bg_pmove.c: not enough charge yet. */
	if ((float)(now - classWeaponTime) < (float)chargeTime * coeff)
	{
		return 0;
	}

	if (coeff != 1.0f)
	{
		/* Partial cost: the bar can hold at most one full charge, so a
		 * long-idle bar first counts as exactly full, then the cost is
		 * added (pmove's "weaponChargeTime += coeff * chargeTime"). */
		t = classWeaponTime;
		if (now - t > chargeTime)
		{
			t = now - chargeTime;
		}
		t += (int)(coeff * (float)chargeTime);
	}
	else
	{
		t = now;    /* full cost: the bar restarts empty */
	}

	*newTime = t;
	return 1;
}

int vg_FunACore_HoldPercent(int startTime, int now, int durationMs)
{
	int pct;

	if (durationMs <= 0)
	{
		return 100;
	}
	/* 64-bit-free on purpose (C90 has no long long): durations are at
	 * most a minute and level.time differences fit easily in an int
	 * after the clamp below. */
	if (now - startTime >= durationMs)
	{
		return 100;
	}
	if (now <= startTime)
	{
		return 0;
	}
	pct = (int)(((double)(now - startTime) * 100.0) / (double)durationMs);
	return vg_FunACore_ClampInt(pct, 0, 100);
}

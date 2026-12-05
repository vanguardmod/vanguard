/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * bg_vg_skel.c — renderer-exact skeleton helpers for the multi-region
 * hitbox. See bg_vg_skel.h for why they exist. SDK-free on purpose (unit
 * tested standalone by tests/hitbox/), compiled into qagame and cgame.
 */

#include <math.h>

#include "bg_vg_skel.h"

#define BG_VG_SKEL_DEG2RAD 0.017453292519943295

float BG_VgSkelNormalize180(float angle)
{
	/* fmod keeps this exact for any input; the engine's version wraps
	 * through AngleMod (360/65536 quantisation) first, which is below a
	 * hundredth of a degree and irrelevant for capsule placement. */
	angle = (float)fmod((double)angle, 360.0);
	if (angle > 180.0f)
	{
		angle -= 360.0f;
	}
	else if (angle <= -180.0f)
	{
		angle += 360.0f;
	}
	return angle;
}

void BG_VgSkelLerpAngles(const float newAngles[3], const float oldAngles[3], float backlerp, float out[3])
{
	int j;

	for (j = 0; j < 3; j++)
	{
		/* Shortest route: 179 -> -179 passes 180, not 0. */
		out[j] = newAngles[j] - backlerp * BG_VgSkelNormalize180(newAngles[j] - oldAngles[j]);
	}
}

void BG_VgSkelBlendTorsoAngles(float angles[3], const float tangles[3], float torsoWeight)
{
	int j;

	for (j = 0; j < 3; j++)
	{
		float diff = tangles[j] - angles[j];

		/* Same test as R_CalcBone(Lerp): only wrap when the plain
		 * difference is longer than half a turn. */
		if (fabs((double)diff) > 180.0)
		{
			diff = BG_VgSkelNormalize180(diff);
		}
		angles[j] += torsoWeight * diff;
	}
}

void BG_VgSkelDir(float pitch, float yaw, float dir[3])
{
	double p = (double)pitch * BG_VG_SKEL_DEG2RAD;
	double y = (double)yaw * BG_VG_SKEL_DEG2RAD;

	/* LocalAngleVector / AngleVectors forward: x = cp*cy, y = cp*sy,
	 * z = -sp (Quake pitch is positive downwards). */
	dir[0] = (float)(cos(p) * cos(y));
	dir[1] = (float)(cos(p) * sin(y));
	dir[2] = (float)(-sin(p));
}

void BG_VgSkelSlerpNormal(const float from[3], const float to[3], float tt, float out[3])
{
	float  ft = 1.0f - tt;
	float  v[3];
	double len;

	v[0] = from[0] * ft + to[0] * tt;
	v[1] = from[1] * ft + to[1] * tt;
	v[2] = from[2] * ft + to[2] * tt;

	len = sqrt((double)v[0] * v[0] + (double)v[1] * v[1] + (double)v[2] * v[2]);
	if (len > 0.0)
	{
		v[0] = (float)(v[0] / len);
		v[1] = (float)(v[1] / len);
		v[2] = (float)(v[2] / len);
	}
	/* (len == 0 only for exactly opposite inputs at tt = 0.5; the
	 * renderer's VectorNormalizeFast would return garbage there, we keep
	 * the zero vector - never happens between neighbouring frames.) */

	out[0] = v[0];
	out[1] = v[1];
	out[2] = v[2];
}

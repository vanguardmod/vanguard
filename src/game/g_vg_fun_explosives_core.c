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
 * g_vg_fun_explosives_core.c — SDK-free maths for the explosives &
 * projectiles fun group. See the header for what each function does and
 * why the file must stay free of SDK headers (unit tests build it alone).
 *
 * Clean-room note: written from the behaviour descriptions in the
 * fun-feature catalogue only (vanguard-dev research); plain vector maths.
 */

#include <math.h>
#include <stddef.h>

#include "g_vg_fun_explosives_core.h"

/* Below this length a vector counts as zero (directions are unit-ish,
 * distances are in game units, so 1e-6 is far below anything real). */
#define VG_FBC_EPS 1e-6f

/* ------------------------------------------------------------------ */
/* Small vector helpers (static: the game has its own, this file must  */
/* not depend on them)                                                */
/* ------------------------------------------------------------------ */

static float vg_FBC_Dot(const float a[3], const float b[3])
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static float vg_FBC_Len(const float a[3])
{
	return (float)sqrt((double)vg_FBC_Dot(a, a));
}

/**
 * @brief Normalise in into out; returns the original length (0 leaves
 *        out as a copy of in, which is the zero vector then).
 */
static float vg_FBC_Normalize(const float in[3], float out[3])
{
	float len = vg_FBC_Len(in);

	if (len < VG_FBC_EPS)
	{
		out[0] = in[0];
		out[1] = in[1];
		out[2] = in[2];
		return 0.0f;
	}
	out[0] = in[0] / len;
	out[1] = in[1] / len;
	out[2] = in[2] / len;
	return len;
}

/* ------------------------------------------------------------------ */
/* Party-panzer pattern                                               */
/* ------------------------------------------------------------------ */

/** @brief Cell character -> 1 rocket, 0 empty, -1 not a cell char. */
static int vg_FBC_CellKind(char c)
{
	switch (c)
	{
	case '1': case 'x': case 'X': case 'o': case 'O': case '*':
		return 1;
	case '0': case '.': case '-':
		return 0;
	default:
		return -1;
	}
}

/** @brief Row separator? ('+' for map settings, see the header). */
static int vg_FBC_IsSep(char c)
{
	return (c == '/' || c == '+' || c == ',' || c == ';'
	        || c == ' ' || c == '\t' || c == '\n' || c == '\r') ? 1 : 0;
}

int vg_FBC_PatternNeedsParse(int parsed, const char *cached, const char *text)
{
	const char *a = cached ? cached : "";
	const char *b = text ? text : "";

	if (!parsed)
	{
		return 1;   /* first frame of the map: always parse once */
	}
	/* Case-insensitive like the cvar compare in the game (Q_stricmp);
	 * the pattern alphabet is 0/1 and the separators, so case only
	 * matters for garbage texts, which stay invalid either way. */
	while (*a && *b)
	{
		char ca = *a, cb = *b;

		if (ca >= 'A' && ca <= 'Z')
		{
			ca = (char)(ca - 'A' + 'a');
		}
		if (cb >= 'A' && cb <= 'Z')
		{
			cb = (char)(cb - 'A' + 'a');
		}
		if (ca != cb)
		{
			return 1;
		}
		a++;
		b++;
	}
	return (*a || *b) ? 1 : 0;
}

int vg_FBC_ParsePattern(const char *pattern, vg_fbc_cell_t *out, int maxCells, int *dropped)
{
	/* First pass into a fixed grid: grid[r][c] = 1/0, rowLen[r]. A
	 * second pass then centres every row and the rows as a block. Two
	 * passes because the number of rows (and so the vertical centre) is
	 * only known at the end. */
	char       grid[VG_FBC_PATTERN_MAX_ROWS][VG_FBC_PATTERN_MAX_COLS];
	int        rowLen[VG_FBC_PATTERN_MAX_ROWS];
	int        rows = 0, col = 0, inRow = 0;
	int        r, c, n = 0, extra = 0, rockets = 0;
	const char *p;

	if (dropped)
	{
		*dropped = 0;
	}
	if (!pattern || !out || maxCells <= 0)
	{
		return 0;
	}

	for (p = pattern; *p; p++)
	{
		int kind;

		if (vg_FBC_IsSep(*p))
		{
			/* Several separators in a row ("1//1", trailing "/") do not
			 * create empty rows: an empty row would only shift the
			 * vertical centre, which nobody writes on purpose. */
			if (inRow)
			{
				rowLen[rows] = col;
				rows++;
				inRow = 0;
				col   = 0;
			}
			continue;
		}

		kind = vg_FBC_CellKind(*p);
		if (kind < 0)
		{
			return 0;   /* typo: refuse the whole pattern */
		}
		if (!inRow)
		{
			if (rows >= VG_FBC_PATTERN_MAX_ROWS)
			{
				return 0;   /* sixth row */
			}
			inRow = 1;
		}
		if (col >= VG_FBC_PATTERN_MAX_COLS)
		{
			return 0;   /* sixth column */
		}
		grid[rows][col++] = (char)kind;
		rockets          += kind;
	}
	if (inRow)
	{
		rowLen[rows] = col;
		rows++;
	}

	if (rows == 0 || rockets == 0)
	{
		return 0;
	}

	for (r = 0; r < rows; r++)
	{
		/* Centre of this row and of the block: (count - 1) / 2, so an
		 * odd count has an exact middle cell and an even count sits
		 * half a step either side of the aim. */
		float cy = (float)(rows - 1) * 0.5f;
		float cx = (float)(rowLen[r] - 1) * 0.5f;

		for (c = 0; c < rowLen[r]; c++)
		{
			if (!grid[r][c])
			{
				continue;
			}
			if (n >= maxCells)
			{
				extra++;
				continue;
			}
			/* Row below the centre = aim lower = positive pitch.
			 * Column left of the centre = positive yaw (Quake yaw turns
			 * counter-clockwise, i.e. to the left). */
			out[n].pitchSteps = (float)r - cy;
			out[n].yawSteps   = cx - (float)c;
			n++;
		}
	}

	if (dropped)
	{
		*dropped = extra;
	}
	return n;
}

/* ------------------------------------------------------------------ */
/* Steering                                                           */
/* ------------------------------------------------------------------ */

float vg_FBC_Steer(const float cur[3], const float want[3], float maxAngle, float out[3])
{
	float a[3], b[3], perp[3];
	float cosAng, ang, plen, turn;

	if (vg_FBC_Normalize(cur, a) == 0.0f)
	{
		/* No current direction (should not happen for a moving rocket):
		 * take the wanted one as it is. */
		if (vg_FBC_Normalize(want, out) == 0.0f)
		{
			out[0] = 1.0f;
			out[1] = 0.0f;
			out[2] = 0.0f;
		}
		return 0.0f;
	}
	if (vg_FBC_Normalize(want, b) == 0.0f || maxAngle <= 0.0f)
	{
		out[0] = a[0];
		out[1] = a[1];
		out[2] = a[2];
		return 0.0f;
	}

	cosAng = vg_FBC_Dot(a, b);
	if (cosAng > 1.0f)
	{
		cosAng = 1.0f;
	}
	else if (cosAng < -1.0f)
	{
		cosAng = -1.0f;
	}
	ang = (float)acos((double)cosAng);

	if (ang <= maxAngle)
	{
		out[0] = b[0];
		out[1] = b[1];
		out[2] = b[2];
		return ang;
	}

	/* perp = the part of b orthogonal to a, normalised: together with a
	 * it spans the turning plane. new = a*cos(t) + perp*sin(t). */
	perp[0] = b[0] - a[0] * cosAng;
	perp[1] = b[1] - a[1] * cosAng;
	perp[2] = b[2] - a[2] * cosAng;
	plen    = vg_FBC_Normalize(perp, perp);

	if (plen < 1e-4f)
	{
		/* b is (almost) exactly opposite a: every perpendicular axis is
		 * as good as another. Pick one that is not parallel to a: cross
		 * a with world up, or with world x when a is vertical. */
		if (a[0] * a[0] + a[1] * a[1] > 1e-4f)
		{
			perp[0] = -a[1];
			perp[1] = a[0];
			perp[2] = 0.0f;
		}
		else
		{
			perp[0] = 0.0f;
			perp[1] = -a[2];
			perp[2] = a[1];
		}
		vg_FBC_Normalize(perp, perp);
	}

	turn   = maxAngle;
	out[0] = a[0] * (float)cos((double)turn) + perp[0] * (float)sin((double)turn);
	out[1] = a[1] * (float)cos((double)turn) + perp[1] * (float)sin((double)turn);
	out[2] = a[2] * (float)cos((double)turn) + perp[2] * (float)sin((double)turn);
	vg_FBC_Normalize(out, out);
	return turn;
}

/* ------------------------------------------------------------------ */
/* Hit tests                                                          */
/* ------------------------------------------------------------------ */

int vg_FBC_SegmentHitsSphere(const float start[3], const float end[3], const float center[3], float radius, float *fraction)
{
	float d[3], m[3], closest[3], diff[3];
	float len2, t;

	d[0] = end[0] - start[0];
	d[1] = end[1] - start[1];
	d[2] = end[2] - start[2];
	m[0] = center[0] - start[0];
	m[1] = center[1] - start[1];
	m[2] = center[2] - start[2];

	len2 = vg_FBC_Dot(d, d);
	if (len2 < VG_FBC_EPS)
	{
		t = 0.0f;
	}
	else
	{
		/* Parameter of the closest point on the infinite line, clamped
		 * to the segment: a projectile behind the muzzle (t < 0) or
		 * beyond the wall the bullet hit (t > 1) is not hit. */
		t = vg_FBC_Dot(m, d) / len2;
		if (t < 0.0f)
		{
			t = 0.0f;
		}
		else if (t > 1.0f)
		{
			t = 1.0f;
		}
	}

	closest[0] = start[0] + d[0] * t;
	closest[1] = start[1] + d[1] * t;
	closest[2] = start[2] + d[2] * t;
	diff[0]    = center[0] - closest[0];
	diff[1]    = center[1] - closest[1];
	diff[2]    = center[2] - closest[2];

	if (vg_FBC_Dot(diff, diff) > radius * radius)
	{
		return 0;
	}
	if (fraction)
	{
		*fraction = t;
	}
	return 1;
}

int vg_FBC_InViewCone(const float eye[3], const float dir[3], const float point[3], float maxAngleDeg, float range, float *dist)
{
	float to[3], n[3];
	float len, cosLimit;

	to[0] = point[0] - eye[0];
	to[1] = point[1] - eye[1];
	to[2] = point[2] - eye[2];
	len   = vg_FBC_Normalize(to, n);

	if (dist)
	{
		*dist = len;
	}
	if (len > range)
	{
		return 0;
	}
	if (len < VG_FBC_EPS)
	{
		return 1;   /* standing exactly on it: counts as "looking at it" */
	}

	cosLimit = (float)cos((double)maxAngleDeg * 3.14159265358979323846 / 180.0);
	/* dir is normalised here too, so a caller passing a raw forward
	 * vector scaled by anything still gets the right angle. */
	{
		float d[3];

		if (vg_FBC_Normalize(dir, d) == 0.0f)
		{
			return 0;
		}
		return vg_FBC_Dot(n, d) >= cosLimit ? 1 : 0;
	}
}

float vg_FBC_SplashFalloff(float damage, float radius, float dist)
{
	if (radius <= 0.0f || dist >= radius || damage <= 0.0f)
	{
		return 0.0f;
	}
	if (dist < 0.0f)
	{
		dist = 0.0f;
	}
	return damage * (1.0f - dist / radius);
}

int vg_FBC_DynamiteKickBit(int armed)
{
	/* See the header: armed dynamite has its own opt-in bit. */
	return armed ? VG_FBC_KICK_DYNARMED : VG_FBC_KICK_DYNAMITE;
}

int vg_FBC_KickUnplants(int armed, int planted)
{
	/* Only an armed dynamite can carry the planted flag in the stock
	 * code; the armed test also guards against a stale flag. */
	return (armed && planted) ? 1 : 0;
}

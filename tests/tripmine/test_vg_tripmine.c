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
 * test_vg_tripmine.c — pins the SDK-free trip mine rules
 * (src/game/bg_vg_tripmine.c). Every check names the rule it guards so
 * a failure reads like a broken promise of docs/VG_FUN_MODE.md.
 */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "bg_vg_tripmine.h"

static int s_failed, s_passed;

static void check(int ok, const char *what)
{
	if (ok)
	{
		s_passed++;
	}
	else
	{
		s_failed++;
		printf("FAIL: %s\n", what);
	}
}

static void test_settings(void)
{
	int i;

	check(vg_TM_Setting(-1) == NULL, "settings: index -1 is NULL");
	check(vg_TM_Setting(VG_TM_NUM_SETTINGS) == NULL, "settings: index past end is NULL");
	for (i = 0; i < VG_TM_NUM_SETTINGS; i++)
	{
		const vg_tm_setting_def_t *d = vg_TM_Setting(i);
		int                       def;

		check(d != NULL && d->cvar != NULL, "settings: every row has a cvar");
		check(strncmp(d->cvar, "vg_fun_tripmines", 16) == 0, "settings: every cvar is vg_fun_tripmines*");
		def = 0;
		sscanf(d->def, "%d", &def);
		check(vg_TM_Clamp(i, def) == def, "settings: default lies inside its range");
		check(vg_TM_Clamp(i, d->min - 1) == d->min, "settings: below min clamps to min");
		check(vg_TM_Clamp(i, d->max + 1) == d->max, "settings: above max clamps to max");
	}
	check(strcmp(vg_TM_Setting(VG_TM_ON)->def, "0") == 0, "settings: feature is off by default");
	/* Deprecated but still registered with its old default and range, so
	 * old configs keep loading without warnings from the engine. */
	check(strcmp(vg_TM_Setting(VG_TM_CLASSES)->def, "4") == 0, "settings: deprecated classes keeps its old default 4");
	check(strcmp(vg_TM_Setting(VG_TM_CLASSES)->cvar, "vg_fun_tripmines_classes") == 0
	      && vg_TM_Setting(VG_TM_CLASSES)->min == 0 && vg_TM_Setting(VG_TM_CLASSES)->max == 31,
	      "settings: deprecated classes keeps its name and range 0..31");
	check(strcmp(vg_TM_Setting(VG_TM_ARM)->def, "2000") == 0, "settings: arms after 2 s");
	check(strcmp(vg_TM_Setting(VG_TM_WIRE)->def, "512") == 0, "settings: wire up to 512 units");
	check(strcmp(vg_TM_Setting(VG_TM_DAMAGE)->def, "250") == 0, "settings: landmine damage");
	check(strcmp(vg_TM_Setting(VG_TM_RADIUS)->def, "250") == 0, "settings: landmine radius");
	check(vg_TM_Setting(VG_TM_WIRE)->min == VG_TM_WIRE_MIN, "settings: wire never shorter than the placement minimum");
	check(vg_TM_Clamp(VG_TM_NUM_SETTINGS, 5) == 0, "settings: clamp of a bad index is 0");
}

static void test_gate(void)
{
	int cls, mask;

	check(VG_TM_CLASS == 2 && VG_TM_CLASS_BIT == 4, "class: the engineer is PC_ENGINEER 2, bit 4");

	check(vg_TM_Gate(0, 1, 2, 0) == VG_TM_NO_FUN, "gate: cup mode wins over everything");
	check(vg_TM_Gate(1, 0, 2, 0) == VG_TM_OFF, "gate: switch off");
	check(vg_TM_Gate(1, 1, 2, 1) == VG_TM_WAR, "gate: a weapon war removes it");
	check(vg_TM_Gate(1, 1, 2, 0) == VG_TM_OK, "gate: engineer in fun mode ok");
	/* Engineer only: every other class, and every out-of-range value, is
	 * refused - there is no setting left that could widen it. */
	for (cls = -1; cls <= 6; cls++)
	{
		if (cls == 2)
		{
			continue;
		}
		check(vg_TM_Gate(1, 1, cls, 0) == VG_TM_NO_CLASS, "gate: only the engineer, every other class refused");
	}
	check(vg_TM_Gate(1, 1, 0, 1) == VG_TM_WAR, "gate: the war reason comes before the class reason");

	/* Deprecation warning: silent only for the old default (engineer
	 * bit alone), loud for every other value of the old mask. */
	check(!vg_TM_ClassesDeprecatedWarn(4), "deprecated: old default 4 stays silent");
	check(vg_TM_ClassesDeprecatedWarn(0), "deprecated: 0 (= all classes before) warns");
	check(vg_TM_ClassesDeprecatedWarn(1) && vg_TM_ClassesDeprecatedWarn(5) && vg_TM_ClassesDeprecatedWarn(31),
	      "deprecated: any other class bit warns");
	for (mask = 0; mask <= 31; mask++)
	{
		check(vg_TM_ClassesDeprecatedWarn(mask) == (mask != 4), "deprecated: warns for every mask except 4");
	}

	/* Limbo loadout: playing teams only, same gate as the server. */
	check(vg_TM_LimboShows(1, 1, 1, 2, 0) && vg_TM_LimboShows(1, 1, 2, 2, 0), "limbo: engineer of axis / allies sees it");
	check(!vg_TM_LimboShows(1, 1, 3, 2, 0) && !vg_TM_LimboShows(1, 1, 0, 2, 0), "limbo: spectator / free team never");
	for (cls = 0; cls <= 4; cls++)
	{
		check(vg_TM_LimboShows(1, 1, 1, cls, 0) == (cls == 2), "limbo: only the engineer card gets the trip mine");
		check(!vg_TM_LimboShows(1, 0, 1, cls, 0), "limbo: trip mines off - no class sees it");
		check(!vg_TM_LimboShows(0, 1, 1, cls, 0), "limbo: cup mode - no class sees it");
		check(!vg_TM_LimboShows(1, 1, 2, cls, 1), "limbo: weapon war - no class sees it");
	}
}

static void test_place(void)
{
	/* HUD count (ps.ammo of the trip mine): the smaller free slot count,
	 * never negative, 0 exactly when vg_TM_JudgeLimits refuses. */
	check(vg_TM_Remaining(0, 0, 2, 6) == 2, "remaining: fresh player, player limit 2");
	check(vg_TM_Remaining(1, 1, 2, 6) == 1, "remaining: one placed");
	check(vg_TM_Remaining(0, 5, 2, 6) == 1, "remaining: team limit is the smaller one");
	check(vg_TM_Remaining(2, 2, 2, 6) == 0, "remaining: player limit reached");
	check(vg_TM_Remaining(3, 9, 2, 6) == 0, "remaining: limit lowered below the placed mines - 0, not negative");
	{
		int own, team;

		for (own = 0; own <= 4; own++)
		{
			for (team = 0; team <= 8; team++)
			{
				check((vg_TM_Remaining(own, team, 2, 6) == 0) == (vg_TM_JudgeLimits(own, team, 2, 6) != VG_TM_PLACE_OK),
				      "remaining: 0 exactly when the placement is refused");
			}
		}
	}

	check(vg_TM_JudgeWall(1.f, 0.f, 1, 0) == VG_TM_PLACE_NO_WALL, "wall: nothing in reach");
	check(vg_TM_JudgeWall(0.5f, 0.f, 1, 0) == VG_TM_PLACE_OK, "wall: vertical world wall ok");
	check(vg_TM_JudgeWall(0.5f, 0.7f, 1, 0) == VG_TM_PLACE_OK, "wall: 45 deg slope still a wall (inclusive)");
	check(vg_TM_JudgeWall(0.5f, -0.7f, 1, 0) == VG_TM_PLACE_OK, "wall: overhang 45 deg still a wall");
	check(vg_TM_JudgeWall(0.5f, 0.71f, 1, 0) == VG_TM_PLACE_NOT_WALL, "wall: steeper than 45 deg is floor");
	check(vg_TM_JudgeWall(0.5f, 1.f, 1, 0) == VG_TM_PLACE_NOT_WALL, "wall: floor refused");
	check(vg_TM_JudgeWall(0.5f, -1.f, 1, 0) == VG_TM_PLACE_NOT_WALL, "wall: ceiling refused");
	check(vg_TM_JudgeWall(0.5f, 0.f, 0, 0) == VG_TM_PLACE_BAD_SURFACE, "wall: movers / entities refused");
	check(vg_TM_JudgeWall(0.5f, 0.f, 1, 1) == VG_TM_PLACE_BAD_SURFACE, "wall: sky refused");

	check(vg_TM_JudgeWire(0, 512.f, 0) == VG_TM_PLACE_NO_OPPOSITE, "wire: no opposite wall");
	check(vg_TM_JudgeWire(1, 200.f, 0) == VG_TM_PLACE_OK, "wire: corridor ok");
	check(vg_TM_JudgeWire(1, (float)VG_TM_WIRE_MIN, 0) == VG_TM_PLACE_OK, "wire: exactly the minimum ok");
	check(vg_TM_JudgeWire(1, (float)VG_TM_WIRE_MIN - 1.f, 0) == VG_TM_PLACE_TOO_SHORT, "wire: too short");
	check(vg_TM_JudgeWire(1, 200.f, 1) == VG_TM_PLACE_TOO_SHORT, "wire: starting inside a brush refused");

	check(vg_TM_JudgeLimits(0, 0, 2, 6) == VG_TM_PLACE_OK, "limits: first mine");
	check(vg_TM_JudgeLimits(1, 5, 2, 6) == VG_TM_PLACE_OK, "limits: one below both limits");
	check(vg_TM_JudgeLimits(2, 2, 2, 6) == VG_TM_PLACE_PLAYER_LIMIT, "limits: player limit reached");
	check(vg_TM_JudgeLimits(1, 6, 2, 6) == VG_TM_PLACE_TEAM_LIMIT, "limits: team limit reached");
	check(vg_TM_JudgeLimits(2, 6, 2, 6) == VG_TM_PLACE_PLAYER_LIMIT, "limits: player limit reported first");
}

static void test_segment(void)
{
	/* A player box (stock standing hull -18..18, -24..48) at the origin. */
	float mins[3] = { -18.f, -18.f, -24.f };
	float maxs[3] = { 18.f, 18.f, 48.f };
	float a[3], b[3];

	/* Wire along x through the box at knee height. */
	a[0] = -200.f; a[1] = 0.f; a[2] = 0.f;
	b[0] = 200.f;  b[1] = 0.f; b[2] = 0.f;
	check(vg_TM_SegmentHitsBox(a, b, mins, maxs), "segment: wire through the body");

	/* Same wire, body 30 units to the side: no hit. */
	a[1] = b[1] = 30.f;
	check(!vg_TM_SegmentHitsBox(a, b, mins, maxs), "segment: wire beside the body");

	/* Grazing the face exactly: counts (inclusive). */
	a[1] = b[1] = 18.f;
	check(vg_TM_SegmentHitsBox(a, b, mins, maxs), "segment: wire touching the face counts");

	/* Above the head (jumped over / wire too high). */
	a[1] = b[1] = 0.f;
	a[2] = b[2] = 49.f;
	check(!vg_TM_SegmentHitsBox(a, b, mins, maxs), "segment: wire above the head");

	/* Wire ends before the body (the opposite wall is in front of him). */
	a[2] = b[2] = 0.f;
	a[0] = -200.f; b[0] = -19.f;
	check(!vg_TM_SegmentHitsBox(a, b, mins, maxs), "segment: wire ends before the body");
	b[0] = -18.f;
	check(vg_TM_SegmentHitsBox(a, b, mins, maxs), "segment: wire ending at the face counts");

	/* Diagonal wire (mine on a slanted wall) through a corner region. */
	a[0] = -100.f; a[1] = -100.f; a[2] = 0.f;
	b[0] = 100.f;  b[1] = 100.f;  b[2] = 10.f;
	check(vg_TM_SegmentHitsBox(a, b, mins, maxs), "segment: diagonal wire through the body");
	a[0] = -100.f; a[1] = 0.f; b[0] = 0.f; b[1] = 100.f;
	check(!vg_TM_SegmentHitsBox(a, b, mins, maxs), "segment: diagonal wire past the corner");

	/* Degenerate segment = point test. */
	a[0] = b[0] = 0.f; a[1] = b[1] = 0.f; a[2] = b[2] = 0.f;
	check(vg_TM_SegmentHitsBox(a, b, mins, maxs), "segment: point inside");
	a[0] = b[0] = 50.f;
	check(!vg_TM_SegmentHitsBox(a, b, mins, maxs), "segment: point outside");

	/* Reversed direction gives the same answer. */
	a[0] = 200.f; a[1] = 0.f; a[2] = 0.f;
	b[0] = -200.f; b[1] = 0.f; b[2] = 0.f;
	check(vg_TM_SegmentHitsBox(a, b, mins, maxs), "segment: direction does not matter");
}

static void test_trigger_defuse(void)
{
	check(vg_TM_Triggers(1, 2, 1), "trigger: living enemy triggers");
	check(!vg_TM_Triggers(1, 1, 1), "trigger: teammate never triggers");
	check(!vg_TM_Triggers(1, 2, 0), "trigger: dead enemy does not");
	check(!vg_TM_Triggers(1, 3, 1), "trigger: spectator does not");
	check(!vg_TM_Triggers(1, 0, 1), "trigger: no team does not");

	check(vg_TM_CanDefuse(1, 5, 1, 5), "defuse: owner may take it back");
	check(vg_TM_CanDefuse(1, 5, 2, 7), "defuse: enemy may defuse");
	check(!vg_TM_CanDefuse(1, 5, 1, 6), "defuse: other teammate may not");
	check(!vg_TM_CanDefuse(1, 5, 3, 5), "defuse: owner as spectator may not");

	check(vg_TM_DefuseStep(0, 0) == VG_TM_DISARM_RATE, "defuse: one step");
	check(vg_TM_DefuseStep(0, 1) == 2 * VG_TM_DISARM_RATE, "defuse: skilled engineer twice as fast");
	check(vg_TM_DefuseStep(VG_TM_DISARM_DONE - 1, 0) == VG_TM_DISARM_DONE, "defuse: capped at done");
	{
		int p = 0, n = 0;

		while (p < VG_TM_DISARM_DONE && n < 1000)
		{
			p = vg_TM_DefuseStep(p, 0);
			n++;
		}
		check(n == 85, "defuse: 85 pliers hits like a landmine (255 / 3)");
	}
}

static void test_charge(void)
{
	check(vg_TM_ChargeCoeff(50, 0) == 0.5f, "charge: 50 % = half bar");
	check(vg_TM_ChargeCoeff(100, 0) == 1.f, "charge: 100 % = full bar");
	check(vg_TM_ChargeCoeff(0, 1) == 0.f, "charge: 0 = free");
	check(vg_TM_ChargeCoeff(150, 0) == 1.f, "charge: above 100 clamps");
	check(vg_TM_ChargeCoeff(-5, 0) == 0.f, "charge: below 0 clamps");
	check(vg_TM_ChargeCoeff(50, 1) < 0.34f && vg_TM_ChargeCoeff(50, 1) > 0.32f, "charge: upgrade like the landmine (.5 -> .33)");
}

/* Mock file system for the asset checks. */
static const char *s_files[16];
static int         s_nfiles;

static int mock_exists(const char *path)
{
	int i;

	for (i = 0; i < s_nfiles; i++)
	{
		if (!strcmp(s_files[i], path))
		{
			return 1;
		}
	}
	return 0;
}

static void test_assets(void)
{
	const char *missing = "x";
	int        rh, rt, oh, ot, i;

	s_nfiles = 0;
	check(!vg_TM_AssetsPresent(mock_exists, &missing), "assets: nothing installed");
	check(missing && !strcmp(missing, VG_TM_MODEL), "assets: first missing is the model");
	check(!vg_TM_AssetsPresent(NULL, NULL), "assets: NULL callback is 'nothing'");

	/* The 2026-12-06 partial delivery: wire pair + selection icon. */
	s_files[s_nfiles++] = VG_TM_WIRE_TEX_AXIS;
	s_files[s_nfiles++] = VG_TM_WIRE_TEX_ALLIES;
	s_files[s_nfiles++] = VG_TM_ICON_SELECT;
	vg_TM_AssetsSummary(mock_exists, &rh, &rt, &oh, &ot);
	/* v0.16.0: the optional LED texture left the contract (the delivered
	 * model has no LED surface), so 8 required + 4 optional. */
	check(rt == 8 && ot == 4, "assets: 8 required + 4 optional in the contract");
	check(rh == 1 && oh == 2, "assets: partial delivery counted");
	check(!vg_TM_AssetsPresent(mock_exists, NULL), "assets: partial set is not complete");
	check(vg_TM_WireChoice(mock_exists(VG_TM_WIRE_TEX), mock_exists(VG_TM_WIRE_TEX_AXIS), mock_exists(VG_TM_WIRE_TEX_ALLIES)) == 2,
	      "assets: team wire pair used when the single wire is missing");

	/* Every required file -> complete. */
	s_nfiles = 0;
	for (i = 0; i < vg_TM_AssetCount(); i++)
	{
		if (vg_TM_Asset(i)->required == VG_TM_ASSET_REQUIRED)
		{
			s_files[s_nfiles++] = vg_TM_Asset(i)->path;
		}
	}
	check(vg_TM_AssetsPresent(mock_exists, &missing) && missing == NULL, "assets: complete required set");
	check(vg_TM_Asset(-1) == NULL && vg_TM_Asset(vg_TM_AssetCount()) == NULL, "assets: out of range is NULL");

	check(vg_TM_WireChoice(1, 1, 1) == 1, "wire: single wire wins over the pair");
	check(vg_TM_WireChoice(0, 1, 0) == 0, "wire: one team colour alone is not used");
	check(vg_TM_WireChoice(0, 0, 1) == 0, "wire: one team colour alone is not used (allies)");
	check(vg_TM_WireChoice(0, 0, 0) == 0, "wire: stock beam without files");
}

/* ------------------------------------------------------------------ */
/* Orientation (v0.16.0 fix: "die stolper miene sind nicht richtig     */
/* ausgerichtet")                                                     */
/* ------------------------------------------------------------------ */

static int fnear(float a, float b)
{
	return fabs((double)(a - b)) < 1e-4;
}

static int vnear(const float a[3], float x, float y, float z)
{
	return fnear(a[0], x) && fnear(a[1], y) && fnear(a[2], z);
}

static float dot3(const float a[3], const float b[3])
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

/* Every frame must be orthonormal and right-handed (axis[0] x axis[1] =
 * axis[2], the AnglesToAxis layout the renderer expects), with axis[0]
 * exactly the normal: that is what puts the model's front out of the
 * surface. */
static void check_frame(const float n[3], const char *name)
{
	float axis[3][3], c[3];
	char  what[160];
	int   ok;

	ok = vg_TM_AxisFromNormal(n, axis);
	sprintf(what, "orientation %s: frame built", name);
	check(ok == 1, what);
	sprintf(what, "orientation %s: axis[0] is the normal (front out of the surface)", name);
	check(vnear(axis[0], n[0], n[1], n[2]), what);
	sprintf(what, "orientation %s: axes are unit length", name);
	check(fnear(dot3(axis[0], axis[0]), 1.f) && fnear(dot3(axis[1], axis[1]), 1.f) && fnear(dot3(axis[2], axis[2]), 1.f), what);
	sprintf(what, "orientation %s: axes are perpendicular", name);
	check(fnear(dot3(axis[0], axis[1]), 0.f) && fnear(dot3(axis[0], axis[2]), 0.f) && fnear(dot3(axis[1], axis[2]), 0.f), what);
	c[0] = axis[0][1] * axis[1][2] - axis[0][2] * axis[1][1];
	c[1] = axis[0][2] * axis[1][0] - axis[0][0] * axis[1][2];
	c[2] = axis[0][0] * axis[1][1] - axis[0][1] * axis[1][0];
	sprintf(what, "orientation %s: right-handed (x cross y = z)", name);
	check(vnear(c, axis[2][0], axis[2][1], axis[2][2]), what);
}

static void test_orientation(void)
{
	static const float walls[4][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 } };
	static const char  *wallName[4] = { "wall +X", "wall -X", "wall +Y", "wall -Y" };
	const float        s45          = (float)(1.0 / sqrt(2.0));
	float              floorN[3]    = { 0, 0, 1 };
	float              ceilN[3]     = { 0, 0, -1 };
	float              slope[3];
	float              zero[3]      = { 0, 0, 0 };
	float              origin[3]    = { 100, 200, 50 };
	float              axis[3][3], e[3], mins[3], maxs[3], end[3], srvEnd[3], start[3];
	int                i;

	/* Walls in all four directions: front out of the wall, model "up"
	 * is world up (so the fuse lever sits above the axis, never at a
	 * random roll), no sinking: the emitter is EMIT_X out of the wall. */
	for (i = 0; i < 4; i++)
	{
		char what[160];

		check_frame(walls[i], wallName[i]);
		vg_TM_AxisFromNormal(walls[i], axis);
		sprintf(what, "orientation %s: model up is world up", wallName[i]);
		check(vnear(axis[2], 0, 0, 1), what);
		vg_TM_Emitter(origin, walls[i], e);
		sprintf(what, "orientation %s: emitter EMIT_X out of the wall, EMIT_Z up", wallName[i]);
		check(vnear(e, origin[0] + VG_TM_EMIT_X * walls[i][0], origin[1] + VG_TM_EMIT_X * walls[i][1],
		            origin[2] + VG_TM_EMIT_Z), what);
	}
	/* The +X wall exactly as AnglesToAxis(0 0 0): forward, left, up. */
	vg_TM_AxisFromNormal(walls[0], axis);
	check(vnear(axis[1], 0, 1, 0), "orientation wall +X: axis[1] is world +Y (as AnglesToAxis(0,0,0))");

	/* Floor and ceiling: the gameplay refuses them (VG_TM_WALL_MAX_NZ),
	 * but the math must still give a sane, deterministic frame. */
	check_frame(floorN, "floor");
	vg_TM_AxisFromNormal(floorN, axis);
	check(vnear(axis[2], 1, 0, 0), "orientation floor: model up falls back to world +X");
	check_frame(ceilN, "ceiling");
	vg_TM_AxisFromNormal(ceilN, axis);
	check(vnear(axis[2], 1, 0, 0), "orientation ceiling: model up falls back to world +X");
	vg_TM_Emitter(origin, ceilN, e);
	check(fnear(e[2], origin[2] - VG_TM_EMIT_X), "orientation ceiling: emitter hangs below the ceiling");

	/* 45 degree slope facing +X and up: up along the slope. */
	slope[0] = s45;
	slope[1] = 0;
	slope[2] = s45;
	check_frame(slope, "slope 45");
	vg_TM_AxisFromNormal(slope, axis);
	check(vnear(axis[2], -s45, 0, s45), "orientation slope 45: model up points up the slope");
	/* 45 degree overhang (normal facing down) as well. */
	slope[2] = -s45;
	check_frame(slope, "overhang 45");

	/* A non-unit normal is normalised; a zero one is refused. */
	{
		float big[3] = { 0, 0, 0 };

		big[1] = 5.f;
		vg_TM_AxisFromNormal(big, axis);
		check(vnear(axis[0], 0, 1, 0), "orientation: non-unit normal is normalised");
	}
	check(vg_TM_AxisFromNormal(zero, axis) == 0, "orientation: zero normal refused");
	check(vg_TM_Emitter(origin, zero, e) == 0 && vnear(e, origin[0], origin[1], origin[2]),
	      "orientation: zero normal emitter = origin");

	/* Box: covers the model (base on the wall up to DEPTH out, RADIUS
	 * around), nothing behind the wall beyond float noise. */
	vg_TM_Bounds(walls[0], mins, maxs);
	check(fnear(mins[0], 0.f) && fnear(maxs[0], VG_TM_MODEL_DEPTH), "bounds wall +X: from the wall to the model's front");
	check(fnear(mins[1], -VG_TM_MODEL_RADIUS) && fnear(maxs[2], VG_TM_MODEL_RADIUS), "bounds wall +X: radius around the axis");
	vg_TM_Bounds(walls[3], mins, maxs);
	check(fnear(mins[1], -VG_TM_MODEL_DEPTH) && fnear(maxs[1], 0.f), "bounds wall -Y: from the wall to the model's front");
	vg_TM_Bounds(ceilN, mins, maxs);
	check(fnear(mins[2], -VG_TM_MODEL_DEPTH) && fnear(maxs[2], 0.f), "bounds ceiling: hangs down");
	vg_TM_Emitter(origin, walls[2], e);
	vg_TM_Bounds(walls[2], mins, maxs);
	check(e[0] >= origin[0] + mins[0] && e[0] <= origin[0] + maxs[0] && e[1] >= origin[1] + mins[1]
	      && e[1] <= origin[1] + maxs[1] && e[2] >= origin[2] + mins[2] && e[2] <= origin[2] + maxs[2],
	      "bounds: the emitter lies inside the box");

	/* Drawn wire end: with the server's own emitter as start it is the
	 * server's end itself (trace and picture are one line). */
	vg_TM_Emitter(origin, walls[0], start);
	srvEnd[0] = start[0] + 300.f;
	srvEnd[1] = start[1];
	srvEnd[2] = start[2];
	vg_TM_WireEnd(start, walls[0], srvEnd, end);
	check(vnear(end, srvEnd[0], srvEnd[1], srvEnd[2]), "wire end: emitter start gives the server's end");
	/* An off-line start (own model's tag_wire 2 units higher) stays
	 * parallel to the normal and ends on the same far plane. */
	start[2] += 2.f;
	vg_TM_WireEnd(start, walls[0], srvEnd, end);
	check(vnear(end, srvEnd[0], srvEnd[1], srvEnd[2] + 2.f), "wire end: off-line tag gives a parallel wire");
}

/* ------------------------------------------------------------------ */
/* The delivered model (v0.16.0): flush on the wall, wire from the     */
/* igniter, box around everything that is drawn                       */
/* ------------------------------------------------------------------ */

/* The delivered tripmine.md3's vertex bounds in md3 coordinates
 * (measured from the file shipped as models/vanguard/tripmine/
 * tripmine.md3; frame 0 of the only surface "s-mine"). */
#define MD3_MIN_X (-1.17f)
#define MD3_MAX_X 16.97f
#define MD3_MIN_Y (-4.23f)
#define MD3_MAX_Y 4.39f
#define MD3_MIN_Z (-4.28f)
#define MD3_MAX_Z 4.34f
/* The stock landmine.md3 (the fallback): x 0..15.31, y -4.09..4.38,
 * z -4.34..4.61. */
#define LM_MAX_X 15.31f
#define LM_MAX_R 4.61f

/* Distance of p from the wall plane through `wall` with normal n. */
static float wall_dist(const float p[3], const float wall[3], const float n[3])
{
	return (p[0] - wall[0]) * n[0] + (p[1] - wall[1]) * n[1] + (p[2] - wall[2]) * n[2];
}

static int inside(const float p[3], const float o[3], const float mins[3], const float maxs[3])
{
	int k;

	for (k = 0; k < 3; k++)
	{
		if (p[k] < o[k] + mins[k] - 1e-3f || p[k] > o[k] + maxs[k] + 1e-3f)
		{
			return 0;
		}
	}
	return 1;
}

static void test_real_model(void)
{
	const float s45     = (float)(1.0 / sqrt(2.0));
	float       n[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 0 }, { 0, 0, 0 } };
	const char  *name[6] = { "wall +X", "wall -X", "wall +Y", "wall -Y", "wall tilted (yaw 45, 30 deg slope)", "overhang 45" };
	float       wall[3] = { -300, 40, 96 };
	int         i, cx, cy, cz;

	/* A diagonal wall leaning back 30 degrees, and a 45 degree overhang:
	 * the "tilted wall" of the rig test. */
	n[4][0] = (float)(sqrt(3.0) * 0.5) * s45;
	n[4][1] = (float)(sqrt(3.0) * 0.5) * s45;
	n[4][2] = 0.5f;   /* sin 30 deg; cos 30 = sqrt(3)/2 */
	n[5][0] = s45;
	n[5][1] = 0;
	n[5][2] = -s45;

	for (i = 0; i < 6; i++)
	{
		float axis[3][3], org[3], e[3], se[3], mins[3], maxs[3], back = 1e9f, front = -1e9f;
		char  what[200];

		vg_TM_AxisFromNormal(n[i], axis);

		/* Flush: the model origin is VG_TM_OWN_BASE_X out of the wall, so
		 * the back face (md3 x = -1.17) lies ON the wall, nothing sinks
		 * in and nothing floats. */
		vg_TM_ModelOrigin(wall, n[i], 1, org);
		sprintf(what, "real model %s: origin VG_TM_OWN_BASE_X out of the wall", name[i]);
		check(fnear(wall_dist(org, wall, n[i]), VG_TM_OWN_BASE_X), what);

		/* Every corner of the model's vertex box: nearest to the wall
		 * exactly on it, all inside the entity box (pliers find the
		 * whole drawn model). */
		vg_TM_Bounds(n[i], mins, maxs);
		for (cx = 0; cx < 2; cx++)
		{
			for (cy = 0; cy < 2; cy++)
			{
				for (cz = 0; cz < 2; cz++)
				{
					float l[3], w[3], d;

					l[0] = cx ? MD3_MAX_X : MD3_MIN_X;
					l[1] = cy ? MD3_MAX_Y : MD3_MIN_Y;
					l[2] = cz ? MD3_MAX_Z : MD3_MIN_Z;
					vg_TM_LocalToWorld(org, axis, l, w);
					d = wall_dist(w, wall, n[i]);
					if (d < back)
					{
						back = d;
					}
					if (d > front)
					{
						front = d;
					}
					sprintf(what, "real model %s: corner %d%d%d inside the entity box", name[i], cx, cy, cz);
					check(inside(w, wall, mins, maxs), what);
				}
			}
		}
		sprintf(what, "real model %s: back face flush on the wall", name[i]);
		check(fabs((double)back) < 1e-3, what);
		sprintf(what, "real model %s: igniter prongs end 18.14 out", name[i]);
		check(fabs((double)(front - (MD3_MAX_X + VG_TM_OWN_BASE_X))) < 1e-3, what);

		/* The wire leaves the igniter tip: md3 (16, 0, 0) of the drawn
		 * model is the server's emitter. */
		{
			float tip[3] = { 16.f, 0.f, 0.f }, w[3];

			vg_TM_LocalToWorld(org, axis, tip, w);
			vg_TM_Emitter(wall, n[i], e);
			sprintf(what, "real model %s: emitter is the drawn igniter tip", name[i]);
			check(fnear(e[0], w[0]) && fnear(e[1], w[1]) && fnear(e[2], w[2]), what);
			sprintf(what, "real model %s: emitter inside the entity box", name[i]);
			check(inside(e, wall, mins, maxs), what);
		}

		/* Fallback: the landmine sits with its base on the wall, its box
		 * fits the same entity box, its fuse wire runs parallel to the
		 * server's line. */
		vg_TM_ModelOrigin(wall, n[i], 0, org);
		sprintf(what, "fallback %s: landmine base on the wall", name[i]);
		check(fnear(org[0], wall[0]) && fnear(org[1], wall[1]) && fnear(org[2], wall[2]), what);
		{
			float tipL[3], tipW[3];

			tipL[0] = LM_MAX_X;
			tipL[1] = LM_MAX_R;
			tipL[2] = LM_MAX_R;
			vg_TM_LocalToWorld(org, axis, tipL, tipW);
			sprintf(what, "fallback %s: landmine corner inside the entity box", name[i]);
			check(inside(tipW, wall, mins, maxs), what);
		}
		vg_TM_StandinEmitter(wall, n[i], se);
		{
			float srvEnd[3], end[3], d[3], along;
			int   k;

			for (k = 0; k < 3; k++)
			{
				srvEnd[k] = e[k] + 200.f * n[i][k];
			}
			vg_TM_WireEnd(se, n[i], srvEnd, end);
			for (k = 0; k < 3; k++)
			{
				d[k] = end[k] - se[k];
			}
			along = dot3(d, n[i]);
			sprintf(what, "fallback %s: wire from the landmine fuse is parallel to the normal", name[i]);
			check(fnear(d[0], along * n[i][0]) && fnear(d[1], along * n[i][1]) && fnear(d[2], along * n[i][2]), what);
			sprintf(what, "fallback %s: wire ends on the server's far plane", name[i]);
			check(fabs((double)(wall_dist(end, wall, n[i]) - wall_dist(srvEnd, wall, n[i]))) < 1e-3, what);
		}
	}

	/* Zero normal: everything stays at the wall point. */
	{
		float zero[3] = { 0, 0, 0 }, o[3];

		check(vg_TM_ModelOrigin(wall, zero, 1, o) == 0 && vnear(o, wall[0], wall[1], wall[2]),
		      "real model: zero normal keeps the origin");
		check(vg_TM_StandinEmitter(wall, zero, o) == 0 && vnear(o, wall[0], wall[1], wall[2]),
		      "fallback: zero normal keeps the emitter at the origin");
	}
}

int main(void)
{
	test_settings();
	test_gate();
	test_place();
	test_segment();
	test_trigger_defuse();
	test_charge();
	test_assets();
	test_orientation();
	test_real_model();

	printf("tripmine core: %d passed, %d failed\n", s_passed, s_failed);
	return s_failed ? 1 : 0;
}

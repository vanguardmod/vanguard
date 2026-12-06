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
	check(rt == 8 && ot == 5, "assets: 8 required + 5 optional in the contract");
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

int main(void)
{
	test_settings();
	test_gate();
	test_place();
	test_segment();
	test_trigger_defuse();
	test_charge();
	test_assets();

	printf("tripmine core: %d passed, %d failed\n", s_passed, s_failed);
	return s_failed ? 1 : 0;
}

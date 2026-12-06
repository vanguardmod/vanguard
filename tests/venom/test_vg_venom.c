/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * test_vg_venom.c — unit test of the SDK-free rules of the fun-mode
 * Venom (src/game/bg_vg_venom.c).
 *
 * Why it matters: the spin runs in pmove on the server AND in cgame's
 * prediction. A rounding slip would not crash, it would make the gun
 * fire a frame early on one side (visible as a corrected shot), stall
 * the barrels just below full speed (gun never fires), or let a cvar
 * outside its range reach the weapon table (e.g. a 0 ms fire rate). The
 * asset contract and the gate decide whether a server without the
 * owner's assets can hand the gun out at all - the "no crash, no
 * default-shader boxes" promise depends on them.
 *
 * Build and run (tests/venom/run_tests.sh, CI job build-linux):
 *   cc -std=c90 -Wall -Wextra -pedantic -Werror -Isrc/game \
 *      tests/venom/test_vg_venom.c src/game/bg_vg_venom.c
 * Exit code 0 = all passed.
 */

#include <stdio.h>
#include <string.h>

#include "bg_vg_venom.h"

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

/* Run the spin for totalMs in frames of frameMs and return the time in
 * ms until vg_Venom_CanFire, or -1 if it never fires. */
static int time_to_fire(int frameMs, int totalMs, int spinupMs)
{
	int spin = 0, t = 0;

	while (t < totalMs)
	{
		spin = vg_Venom_StepSpin(spin, 1, frameMs, spinupMs, 1000);
		t   += frameMs;
		if (vg_Venom_CanFire(spin))
		{
			return t;
		}
	}
	return -1;
}

static void test_spin(void)
{
	int spin, i;

	/* Spin-up timing at common pmove frame lengths (125 fps = 8 ms,
	 * 333 fps = 3 ms, g_fixedphysics 1 ms) stays within one frame of
	 * the configured time and never later. */
	check(time_to_fire(8, 2000, 600) >= 592 && time_to_fire(8, 2000, 600) <= 600, "spin: 600 ms at 8 ms frames");
	check(time_to_fire(3, 2000, 600) >= 597 && time_to_fire(3, 2000, 600) <= 600, "spin: 600 ms at 3 ms frames");
	check(time_to_fire(1, 2000, 600) == 600, "spin: 600 ms at 1 ms frames exactly");
	check(time_to_fire(1, 10000, 3000) == 3000, "spin: longest spin-up exact");
	check(time_to_fire(1, 10, 1) == 1, "spin: 1 ms spin-up fires next frame");

	/* No stall: very long spin-up with 1 ms frames still arrives. */
	check(time_to_fire(1, 100000, 50000) > 0, "spin: never stalls below full");

	/* Instant spin-up. */
	check(vg_Venom_StepSpin(0, 1, 8, 0, 1000) == VG_VENOM_SPIN_FULL, "spin: spinup 0 = instant");
	check(vg_Venom_CanFire(vg_Venom_StepSpin(0, 1, 1, 0, 1000)), "spin: spinup 0 can fire at once");

	/* Not yet full = no fire. */
	check(!vg_Venom_CanFire(VG_VENOM_SPIN_FULL - 1), "spin: just below full cannot fire");
	check(vg_Venom_CanFire(VG_VENOM_SPIN_FULL), "spin: full fires");

	/* Spin-down: linear, reaches 0, never negative. */
	spin = VG_VENOM_SPIN_FULL;
	for (i = 0; i < 125; i++)
	{
		spin = vg_Venom_StepSpin(spin, 0, 8, 600, 1000);
	}
	check(spin == 0, "spin: 1000 ms spin-down finished after 125 x 8 ms");
	check(vg_Venom_StepSpin(500, 0, 8, 600, 0) == 0, "spin: spindown 0 = instant stop");
	check(vg_Venom_StepSpin(5, 0, 8, 600, 1000) == 0, "spin: spin-down clamps at 0");

	/* Re-press during the spin-down continues from the current speed. */
	spin = VG_VENOM_SPIN_FULL;
	for (i = 0; i < 25; i++)
	{
		spin = vg_Venom_StepSpin(spin, 0, 8, 600, 1000);   /* 200 ms down: 800 left */
	}
	check(spin == VG_VENOM_SPIN_FULL * 8 / 10, "spin: 200 ms of a 1000 ms spin-down leaves 80 %");
	for (i = 0; i < 15; i++)
	{
		spin = vg_Venom_StepSpin(spin, 1, 8, 600, 1000);   /* 120 ms up at 600 ms: +210 */
	}
	check(vg_Venom_CanFire(spin), "spin: short pause refires after ~120 ms, not 600");

	/* Bad input from the network is clamped, no overflow. */
	check(vg_Venom_StepSpin(-50, 0, 8, 600, 1000) == 0, "spin: negative input clamped");
	check(vg_Venom_StepSpin(32767, 1, 8, 600, 1000) == VG_VENOM_SPIN_FULL, "spin: huge input clamped");
	check(vg_Venom_StepSpin(400, 1, 0, 600, 1000) == 400, "spin: 0 ms frame changes nothing");
	check(vg_Venom_StepSpin(400, 1, -5, 600, 1000) == 400, "spin: negative frame changes nothing");
	check(vg_Venom_StepSpin(0, 1, 2000000, 600, 1000) == VG_VENOM_SPIN_FULL, "spin: giant frame no overflow");

	/* Determinism: the same inputs give the same result (server and
	 * client run the identical sequence). */
	check(vg_Venom_StepSpin(123, 1, 7, 777, 999) == vg_Venom_StepSpin(123, 1, 7, 777, 999), "spin: deterministic");
}

#define F VG_VENOM_SPIN_FULL
static void test_sound(void)
{
	int st;

	check(vg_Venom_SoundState(VG_VSND_IDLE, 0, 0, 0) == VG_VSND_IDLE, "snd: still = idle");
	check(vg_Venom_SoundState(VG_VSND_IDLE, 0, 13, 0) == VG_VSND_SPINUP, "snd: rising = spinup");
	check(vg_Venom_SoundState(VG_VSND_SPINUP, F - 13, F, 1) == VG_VSND_FIRE, "snd: full + shots = fire");
	check(vg_Venom_SoundState(VG_VSND_FIRE, F, F, 1) == VG_VSND_FIRE, "snd: keeps firing");
	check(vg_Venom_SoundState(VG_VSND_FIRE, F, F - 8, 0) == VG_VSND_SPINDOWN, "snd: release = spindown");
	check(vg_Venom_SoundState(VG_VSND_SPINDOWN, 8, 0, 0) == VG_VSND_IDLE, "snd: stopped = idle");
	check(vg_Venom_SoundState(VG_VSND_SPINDOWN, 500, 513, 0) == VG_VSND_SPINUP, "snd: re-press = spinup again");

	/* Full speed without shots (overheated or empty): loop stops. */
	check(vg_Venom_SoundState(VG_VSND_FIRE, F, F, 0) == VG_VSND_SPINUP, "snd: overheated at full stops the loop");
	/* Equal spin keeps the one-shot state (no re-trigger every frame). */
	check(vg_Venom_SoundState(VG_VSND_SPINUP, 500, 500, 0) == VG_VSND_SPINUP, "snd: equal keeps spinup");
	check(vg_Venom_SoundState(VG_VSND_SPINDOWN, 500, 500, 0) == VG_VSND_SPINDOWN, "snd: equal keeps spindown");
	/* Garbage state recovers. */
	st = vg_Venom_SoundState(42, 500, 500, 0);
	check(st == VG_VSND_IDLE, "snd: bad state recovers to idle");
	/* "firing" at spin 0 cannot happen in game; never loop silently. */
	check(vg_Venom_SoundState(VG_VSND_IDLE, 0, 0, 1) == VG_VSND_IDLE, "snd: no loop at spin 0");

	check(vg_Venom_BarrelStep(0, 16) == 0.0f, "barrel: still");
	check(vg_Venom_BarrelStep(F, 1000) == VG_VENOM_BARREL_DPS, "barrel: one second at full");
	check(vg_Venom_BarrelStep(F / 2, 1000) == VG_VENOM_BARREL_DPS / 2.0f, "barrel: half speed");
	check(vg_Venom_BarrelStep(F, 60000) == VG_VENOM_BARREL_DPS, "barrel: hitch capped at 1 s");
}

static void test_settings(void)
{
	int  values[VG_VENOM_NUM_SETTINGS];
	char packed[256];
	int  i, ok;

	/* Table sanity: every row has a name, the default lies in range. */
	ok = 1;
	for (i = 0; i < VG_VENOM_NUM_SETTINGS; i++)
	{
		const vg_venom_setting_def_t *s = vg_Venom_Setting(i);
		int                          d;

		if (!s || !s->cvar || strncmp(s->cvar, "vg_fun_venom", 12) != 0 || s->min > s->max)
		{
			ok = 0;
			continue;
		}
		d = 0;
		sscanf(s->def, "%d", &d);
		if (d < s->min || d > s->max)
		{
			ok = 0;
		}
	}
	check(ok, "settings: names, ranges, defaults in range");
	check(vg_Venom_Setting(-1) == NULL && vg_Venom_Setting(VG_VENOM_NUM_SETTINGS) == NULL, "settings: out of range NULL");
	check(strcmp(vg_Venom_Setting(VG_VENOM_MODE)->cvar, "vg_fun_venom") == 0, "settings: mode is vg_fun_venom");

	/* Clamping at the edges that matter for gameplay. */
	check(vg_Venom_Clamp(VG_VENOM_FIRERATE, 0) == 25, "clamp: fire rate floor 25 ms");
	check(vg_Venom_Clamp(VG_VENOM_FIRERATE, 99999) == 200, "clamp: fire rate ceiling");
	check(vg_Venom_Clamp(VG_VENOM_SPINUP, -1) == 0, "clamp: spinup >= 0");
	check(vg_Venom_Clamp(VG_VENOM_SPINDOWN, 0) == 100, "clamp: spindown >= 100");
	check(vg_Venom_Clamp(VG_VENOM_AMMO, 70000) == 999, "clamp: ammo fits the HUD");
	check(vg_Venom_Clamp(VG_VENOM_CLIP, 1) == 10, "clamp: clip >= 10");
	check(vg_Venom_Clamp(VG_VENOM_MODE, 3) == 2 && vg_Venom_Clamp(VG_VENOM_MODE, -1) == 0, "clamp: mode 0..2");
	check(vg_Venom_Clamp(VG_VENOM_HEAT, 5) == 1, "clamp: heat is 0/1");
	check(vg_Venom_Clamp(VG_VENOM_DAMAGE, 14) == 14, "clamp: in-range unchanged");
	check(vg_Venom_Clamp(99, 5) == 0, "clamp: bad index 0");

	/* Pack / unpack round trip incl. clamping on the way. */
	for (i = 0; i < VG_VENOM_NUM_SETTINGS; i++)
	{
		values[i] = vg_Venom_Setting(i)->max + 1000;   /* all out of range */
	}
	vg_Venom_PackSettings(values, packed, sizeof(packed));
	ok = packed[0] != '\0';
	for (i = 0; i < VG_VENOM_NUM_SETTINGS; i++)
	{
		if (vg_Venom_UnpackSetting(packed, i) != vg_Venom_Setting(i)->max)
		{
			ok = 0;
		}
	}
	check(ok, "pack: round trip clamps to max");
	check(strlen(packed) < 80, "pack: compact (< 80 chars)");

	/* Too small buffer: empty, never a shifted list. */
	vg_Venom_PackSettings(values, packed, 10);
	check(packed[0] == '\0', "pack: too small buffer gives empty string");

	/* Missing / short / empty strings fall back to the defaults. */
	check(vg_Venom_UnpackSetting("", VG_VENOM_SPINUP) == 600, "unpack: empty = default");
	check(vg_Venom_UnpackSetting(NULL, VG_VENOM_FIRERATE) == 40, "unpack: NULL = default");
	check(vg_Venom_UnpackSetting("1,700", VG_VENOM_SPINUP) == 700, "unpack: field 1");
	check(vg_Venom_UnpackSetting("1,700", VG_VENOM_FIRERATE) == 40, "unpack: short string = default");
	check(vg_Venom_UnpackSetting("1,,1200", VG_VENOM_SPINDOWN) == 1200, "unpack: field after empty");
	check(vg_Venom_UnpackSetting("1,,1200", VG_VENOM_SPINUP) == 600, "unpack: empty field = default");
	check(vg_Venom_UnpackSetting("1,700,1,2", VG_VENOM_FIRERATE) == 25, "unpack: clamps (2 -> 25)");
}

/* Mock file system for the asset check. */
static const char *s_files[64];
static int        s_nfiles;

static int mock_exists(const char *path)
{
	int i;

	for (i = 0; i < s_nfiles; i++)
	{
		if (strcmp(s_files[i], path) == 0)
		{
			return 1;
		}
	}
	return 0;
}

static void test_assets(void)
{
	const char *missing = "x";
	int        i, nreq = 0;

	check(vg_Venom_AssetCount() > 10, "assets: contract listed");
	check(vg_Venom_Asset(-1) == NULL && vg_Venom_Asset(vg_Venom_AssetCount()) == NULL, "assets: out of range NULL");

	/* Only the shipped .weap: not available, first missing is reported. */
	s_nfiles    = 0;
	s_files[s_nfiles++] = "weapons/venom.weap";
	check(!vg_Venom_AssetsPresent(mock_exists, &missing), "assets: code only = unavailable");
	check(missing && strcmp(missing, "models/weapons2/venom/v_venom.md3") == 0, "assets: first missing reported");

	/* All required present (optional ones absent): available. */
	s_nfiles = 0;
	for (i = 0; i < vg_Venom_AssetCount(); i++)
	{
		if (vg_Venom_Asset(i)->required == VG_VENOM_ASSET_REQUIRED)
		{
			s_files[s_nfiles++] = vg_Venom_Asset(i)->path;
			nreq++;
		}
	}
	check(vg_Venom_AssetsPresent(mock_exists, &missing) && missing == NULL, "assets: required set = available");
	check(nreq == 9, "assets: 9 required files");

	/* Remove one required sound: unavailable again. */
	for (i = 0; i < s_nfiles; i++)
	{
		if (strcmp(s_files[i], "sound/weapons/venom/venom_fire.wav") == 0)
		{
			s_files[i] = "nothing";
		}
	}
	check(!vg_Venom_AssetsPresent(mock_exists, &missing), "assets: missing fire loop = unavailable");
	check(!vg_Venom_AssetsPresent(NULL, NULL), "assets: no callback = unavailable");

	/* Every path is a plain relative game path (no backslash, no ..). */
	for (i = 0; i < vg_Venom_AssetCount(); i++)
	{
		const char *p = vg_Venom_Asset(i)->path;

		if (strchr(p, '\\') || strstr(p, "..") || p[0] == '/')
		{
			check(0, "assets: clean relative paths");
			return;
		}
	}
	check(1, "assets: clean relative paths");
}

static void test_gate(void)
{
	check(vg_Venom_Gate(0, 1) == VG_VENOM_NO_FUN, "gate: cup mode wins even with assets");
	check(vg_Venom_Gate(0, 0) == VG_VENOM_NO_FUN, "gate: cup mode without assets");
	check(vg_Venom_Gate(1, 0) == VG_VENOM_NO_ASSETS, "gate: fun without assets refused");
	check(vg_Venom_Gate(1, 1) == VG_VENOM_OK, "gate: fun with assets ok");

	check(vg_Venom_SpawnRule(0, 1, 1) == 0, "spawn: mode 0 nothing");
	check(vg_Venom_SpawnRule(1, 1, 1) == 1, "spawn: mode 1 soldier MG replaced");
	check(vg_Venom_SpawnRule(1, 1, 0) == 0, "spawn: mode 1 SMG soldier unchanged");
	check(vg_Venom_SpawnRule(1, 0, 0) == 0, "spawn: mode 1 medic unchanged");
	check(vg_Venom_SpawnRule(2, 0, 0) == 2, "spawn: mode 2 medic gets it in addition");
	check(vg_Venom_SpawnRule(2, 1, 0) == 2, "spawn: mode 2 SMG soldier in addition");
	check(vg_Venom_SpawnRule(2, 1, 1) == 1, "spawn: mode 2 MG soldier replaced");
	check(vg_Venom_SpawnRule(7, 1, 1) == 0, "spawn: bad mode nothing");
}

int main(void)
{
	test_spin();
	test_sound();
	test_settings();
	test_assets();
	test_gate();

	printf("venom core: %d passed, %d failed\n", s_passed, s_failed);
	return s_failed ? 1 : 0;
}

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
 * test_vg_hns.c — pins the SDK-free Hide 'n Seek rules
 * (src/game/bg_vg_hns.c). Every check names the promise of
 * docs/VG_FUN_MODE.md ("Hide 'n Seek") it guards.
 */

#include <stdio.h>
#include <string.h>

#include "bg_vg_hns.h"
#include "bg_vg_funwar.h"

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

static int defOf(int i)
{
	int v = 0;

	sscanf(vg_HNS_Setting(i)->def, "%d", &v);
	return v;
}

static void test_settings(void)
{
	int i;

	check(vg_HNS_Setting(-1) == NULL, "settings: index -1 is NULL");
	check(vg_HNS_Setting(VG_HNS_NUM_SETTINGS) == NULL, "settings: index past end is NULL");
	check(vg_HNS_Clamp(-1, 5) == 0, "settings: bad index clamps to 0");
	for (i = 0; i < VG_HNS_NUM_SETTINGS; i++)
	{
		const vg_hns_setting_def_t *d = vg_HNS_Setting(i);

		check(d != NULL && d->cvar != NULL, "settings: every row has a cvar");
		check(strncmp(d->cvar, "vg_fun_hns", 10) == 0, "settings: every cvar is vg_fun_hns*");
		check(strlen(d->cvar) < 32, "settings: cvar names fit the map-setting key limit");
		check(d->min <= d->max, "settings: range is ordered");
		check(vg_HNS_Clamp(i, defOf(i)) == defOf(i), "settings: default lies inside its range");
		check(vg_HNS_Clamp(i, d->min - 1) == d->min, "settings: below min clamps to min");
		check(vg_HNS_Clamp(i, d->max + 1) == d->max, "settings: above max clamps to max");
	}
	check(defOf(VG_HNS_ON) == 0, "settings: Hide 'n Seek is off by default");
	check(defOf(VG_HNS_HIDETIME) == 60, "settings: 60 s hide phase");
	check(defOf(VG_HNS_SEEKTIME) == 300, "settings: 5 min seek phase");
	check(defOf(VG_HNS_SEEKERS) == 2, "settings: two picked seekers");
	check(defOf(VG_HNS_INFECT) == 1, "settings: infection on");
	check(defOf(VG_HNS_BLIND) == 1, "settings: seekers blind");
	check(defOf(VG_HNS_HIDER_TOOLS) == 0, "settings: hiders get no class tools");
	check(defOf(VG_HNS_BOTS) == 1, "settings: bots seek only");
	check(defOf(VG_HNS_MAXROUNDS) == 0, "settings: the map timelimit decides, no own round limit");
	check(vg_HNS_Setting(VG_HNS_SEEKERS)->min == 0, "settings: seekers 0 = team mode is allowed");
	check(vg_HNS_Setting(VG_HNS_MINPLAYERS)->min == 2, "settings: a round needs at least two players");
}

static void test_loadout(void)
{
	int m, k;

	check(vg_HNS_Loadout("knife", VG_WW_KNIFE, &m, &k) == VG_HNS_LO_WAR && m == VG_WW_KNIFE && k, "loadout: knife is the knife war loadout");
	check(vg_HNS_Loadout("SMG", VG_WW_NONE, &m, &k) == VG_HNS_LO_WAR && m == VG_WW_SMG && k, "loadout: war words are case-insensitive");
	check(vg_HNS_Loadout("mp40", VG_WW_NONE, &m, &k) == VG_HNS_LO_WAR && m == VG_WW_SMG, "loadout: war aliases work");
	check(vg_HNS_Loadout("class", VG_WW_KNIFE, &m, &k) == VG_HNS_LO_CLASS && k, "loadout: class = stock loadout");
	check(vg_HNS_Loadout("", VG_WW_KNIFE, &m, &k) == VG_HNS_LO_CLASS && k, "loadout: empty = stock loadout");
	check(vg_HNS_Loadout(NULL, VG_WW_KNIFE, &m, &k) == VG_HNS_LO_CLASS, "loadout: NULL = stock loadout");
	check(vg_HNS_Loadout("bazooka9", VG_WW_KNIFE, &m, &k) == VG_HNS_LO_WAR && m == VG_WW_KNIFE && !k, "loadout: a typo for hiders falls back to the knife");
	check(vg_HNS_Loadout("off", VG_WW_KNIFE, &m, &k) == VG_HNS_LO_WAR && m == VG_WW_KNIFE && !k, "loadout: off is no loadout, falls back");
	check(vg_HNS_Loadout("bazooka9", VG_WW_NONE, &m, &k) == VG_HNS_LO_CLASS && !k, "loadout: a typo for seekers falls back to class");
}

static void baseIn(vg_hns_in_t *in)
{
	memset(in, 0, sizeof(*in));
	in->active       = 1;
	in->canStart     = 1;
	in->hiders       = 3;
	in->seekers      = 2;
	in->hideMs       = 60000;
	in->seekMs       = 300000;
	in->endMs        = 8000;
	in->baseSeekTeam = 1;
	in->swap         = 1;
}

static void test_state_machine(void)
{
	vg_hns_round_t r;
	vg_hns_in_t    in;
	int            ev;

	vg_HNS_Reset(&r);
	check(r.phase == VG_HNS_PH_OFF && r.round == 0, "state: reset = OFF, round 0");

	/* inactive stays off, no events */
	baseIn(&in);
	in.active = 0;
	check(vg_HNS_Step(&r, &in) == 0 && r.phase == VG_HNS_PH_OFF, "state: off stays off silently");

	/* not enough players -> WAIT */
	baseIn(&in);
	in.canStart = 0;
	in.now      = 1000;
	ev          = vg_HNS_Step(&r, &in);
	check(r.phase == VG_HNS_PH_WAIT && (ev & VG_HNS_EV_WAIT) && (ev & VG_HNS_EV_BEGIN), "state: on without players -> WAIT (+BEGIN)");
	ev = vg_HNS_Step(&r, &in);
	check(ev == 0 && r.phase == VG_HNS_PH_WAIT, "state: WAIT repeats nothing");

	/* players arrive -> PREP countdown of endtime */
	in.canStart = 1;
	in.now      = 2000;
	ev          = vg_HNS_Step(&r, &in);
	check(r.phase == VG_HNS_PH_PREP && r.phaseEnd == 10000 && ev == 0, "state: players -> PREP for endtime");
	in.now = 9999;
	check(vg_HNS_Step(&r, &in) == 0 && r.phase == VG_HNS_PH_PREP, "state: PREP waits for its end");

	/* round 1 starts: HIDE, seekers = base team */
	in.now = 10000;
	ev     = vg_HNS_Step(&r, &in);
	check((ev & VG_HNS_EV_ROUND_START) && r.phase == VG_HNS_PH_HIDE && r.round == 1, "state: PREP end -> HIDE, round 1");
	check(r.seekTeam == 1 && r.phaseEnd == 70000, "state: round 1 seekers are the base team, hide 60 s");

	/* HIDE -> SEEK */
	in.now = 70000;
	ev     = vg_HNS_Step(&r, &in);
	check((ev & VG_HNS_EV_SEEK_START) && r.phase == VG_HNS_PH_SEEK && r.phaseEnd == 370000, "state: HIDE end -> SEEK for seektime");

	/* time up: hiders win */
	in.now = 370000;
	ev     = vg_HNS_Step(&r, &in);
	check((ev & VG_HNS_EV_ROUND_END) && r.winner == VG_HNS_WIN_HIDERS && r.reason == VG_HNS_R_TIME, "state: seek time over -> hiders win");
	check(r.phase == VG_HNS_PH_END && r.phaseEnd == 378000, "state: END lasts endtime");

	/* END -> next round, swapped */
	in.now = 378000;
	ev     = vg_HNS_Step(&r, &in);
	check((ev & VG_HNS_EV_ROUND_START) && r.round == 2 && r.seekTeam == 2, "state: next round starts directly, swap gives the other team");

	/* seek, all found: seekers win */
	in.now = 438000;
	vg_HNS_Step(&r, &in);
	in.hiders = 0;
	in.now    = 440000;
	ev        = vg_HNS_Step(&r, &in);
	check((ev & VG_HNS_EV_ROUND_END) && r.winner == VG_HNS_WIN_SEEKERS && r.reason == VG_HNS_R_ALLFOUND, "state: no hider left -> seekers win");

	/* END with not enough players -> WAIT */
	in.hiders   = 3;
	in.canStart = 0;
	in.now      = 448000;
	ev          = vg_HNS_Step(&r, &in);
	check(r.phase == VG_HNS_PH_WAIT && (ev & VG_HNS_EV_WAIT), "state: END without players -> WAIT");

	/* hiders leave during HIDE -> aborted (no winner) */
	vg_HNS_Reset(&r);
	baseIn(&in);
	vg_HNS_Step(&r, &in);
	in.now = 8000;
	vg_HNS_Step(&r, &in);
	check(r.phase == VG_HNS_PH_HIDE, "state: setup HIDE");
	in.hiders = 0;
	in.now    = 9000;
	ev        = vg_HNS_Step(&r, &in);
	check((ev & VG_HNS_EV_ROUND_END) && r.winner == VG_HNS_WIN_NONE && r.reason == VG_HNS_R_ABORT, "state: no hiders in HIDE -> void round");

	/* seekers leave during SEEK -> aborted */
	vg_HNS_Reset(&r);
	baseIn(&in);
	vg_HNS_Step(&r, &in);
	in.now = 8000;
	vg_HNS_Step(&r, &in);
	in.now = 68000;
	vg_HNS_Step(&r, &in);
	check(r.phase == VG_HNS_PH_SEEK, "state: setup SEEK");
	in.seekers = 0;
	in.now     = 69000;
	ev         = vg_HNS_Step(&r, &in);
	check((ev & VG_HNS_EV_ROUND_END) && r.reason == VG_HNS_R_ABORT, "state: no seekers in SEEK -> void round");

	/* mode switched off during SEEK -> ROUND_END(abort) + STOP */
	vg_HNS_Reset(&r);
	baseIn(&in);
	vg_HNS_Step(&r, &in);
	in.now = 8000;
	vg_HNS_Step(&r, &in);
	in.now = 68000;
	vg_HNS_Step(&r, &in);
	in.active = 0;
	ev        = vg_HNS_Step(&r, &in);
	check((ev & VG_HNS_EV_ROUND_END) && (ev & VG_HNS_EV_STOP) && r.reason == VG_HNS_R_ABORT && r.phase == VG_HNS_PH_OFF, "state: off mid-round aborts and stops");
	check(vg_HNS_Step(&r, &in) == 0, "state: STOP only once");

	/* maxrounds */
	vg_HNS_Reset(&r);
	baseIn(&in);
	in.maxRounds = 1;
	vg_HNS_Step(&r, &in);
	in.now = 8000;
	vg_HNS_Step(&r, &in);
	in.now = 68000;
	vg_HNS_Step(&r, &in);
	in.now = 368000;
	vg_HNS_Step(&r, &in);
	in.now = 376000;
	ev     = vg_HNS_Step(&r, &in);
	check((ev & VG_HNS_EV_MAPEND) && !(ev & VG_HNS_EV_ROUND_START), "state: maxrounds reached -> MAPEND, no new round");
	in.now = 376050;
	check(vg_HNS_Step(&r, &in) == 0, "state: MAPEND fires once");

	/* map timelimit during SEEK: hiders win; during HIDE: abort */
	vg_HNS_Reset(&r);
	baseIn(&in);
	vg_HNS_Step(&r, &in);
	in.now = 8000;
	vg_HNS_Step(&r, &in);
	check(vg_HNS_EndNow(&r, 9000) == VG_HNS_EV_ROUND_END && r.reason == VG_HNS_R_ABORT, "state: map end in HIDE aborts the round");
	vg_HNS_Reset(&r);
	vg_HNS_Step(&r, &in);
	in.now = 16000;
	vg_HNS_Step(&r, &in);
	in.now = 76000;
	vg_HNS_Step(&r, &in);
	check(vg_HNS_EndNow(&r, 80000) == VG_HNS_EV_ROUND_END && r.winner == VG_HNS_WIN_HIDERS && r.reason == VG_HNS_R_MAPTIME, "state: map end in SEEK -> hiders survived");
	check(vg_HNS_EndNow(&r, 80001) == 0, "state: EndNow outside a round does nothing");

	/* seek team schedule */
	check(vg_HNS_SeekTeamForRound(1, 0, 2) == 1, "teams: without swap always the base team");
	check(vg_HNS_SeekTeamForRound(1, 1, 1) == 1 && vg_HNS_SeekTeamForRound(1, 1, 2) == 2 && vg_HNS_SeekTeamForRound(1, 1, 3) == 1, "teams: swap alternates");
	check(vg_HNS_SeekTeamForRound(2, 1, 2) == 1, "teams: swap from Allies");
	check(vg_HNS_SeekTeamForRound(7, 0, 1) == 1, "teams: bad base counts as Axis");
}

static void test_assign(void)
{
	vg_hns_cand_t c[6];
	int           out[6];
	int           h, s, ok, i;

	memset(c, 0, sizeof(c));
	/* team mode: 2 Axis, 2 Allies */
	c[0].team = 1;
	c[1].team = 1;
	c[2].team = 2;
	c[3].team = 2;
	ok        = vg_HNS_Assign(c, 4, 0, 1, 2, out, &h, &s);
	check(ok && h == 2 && s == 2 && out[0] == 1 && out[2] == 2, "assign: team mode keeps the teams");
	/* team mode with one team empty is not playable */
	c[2].team = 1;
	c[3].team = 1;
	ok        = vg_HNS_Assign(c, 4, 0, 1, 2, out, &h, &s);
	check(!ok && h == 0, "assign: team mode needs both teams");
	/* team mode, bots mode 1: a bot on the hiding team moves to the seekers */
	c[2].team  = 2;
	c[3].team  = 2;
	c[3].isBot = 1;
	ok         = vg_HNS_Assign(c, 4, 0, 1, 1, out, &h, &s);
	check(ok && out[3] == 1 && h == 1 && s == 3, "assign: team mode moves bots to the seekers (bots 1)");
	c[3].isBot = 0;

	/* pick mode: 5 players, 2 seekers, fewest seeker rounds first */
	memset(c, 0, sizeof(c));
	for (i = 0; i < 5; i++)
	{
		c[i].team     = 1 + (i % 2);
		c[i].tiebreak = 10 - i;
	}
	c[0].timesSeeker = 1;
	c[1].timesSeeker = 1;
	ok               = vg_HNS_Assign(c, 5, 2, 2, 2, out, &h, &s);
	check(ok && s == 2 && h == 3, "assign: pick mode picks N seekers");
	check(out[0] == 1 && out[1] == 1, "assign: who sought before hides now (rotation)");
	check(out[4] == 2 && out[3] == 2 && out[2] == 1, "assign: equal players by tiebreak, seekers on the seeking team");

	/* pick mode never takes the last hider */
	ok = vg_HNS_Assign(c, 2, 5, 1, 2, out, &h, &s);
	check(ok && h == 1 && s == 1, "assign: at least one hider is kept");
	ok = vg_HNS_Assign(c, 1, 2, 1, 2, out, &h, &s);
	check(!ok, "assign: one player is no game");

	/* bots mode 1 in pick mode: bots always seek and count towards N */
	memset(c, 0, sizeof(c));
	c[0].isBot = 1;
	c[1].isBot = 1;
	c[2].isBot = 1;
	c[3].team  = 1;
	c[4].team  = 2;
	ok         = vg_HNS_Assign(c, 5, 2, 1, 1, out, &h, &s);
	check(ok && out[0] == 1 && out[1] == 1 && out[2] == 1 && out[3] == 2 && out[4] == 2 && s == 3, "assign: bots seek, humans hide (bots 1)");
	ok = vg_HNS_Assign(c, 3, 2, 1, 1, out, &h, &s);
	check(!ok && h == 0, "assign: only bots cannot play (bots 1)");
	/* bots mode 2: bots are normal players */
	ok = vg_HNS_Assign(c, 5, 1, 1, 2, out, &h, &s);
	check(ok && s == 1 && h == 4, "assign: bots 2 treats bots like players");
}

static void test_rules(void)
{
	check(vg_HNS_SpawnRule(VG_HNS_PH_OFF, VG_HNS_ROLE_HIDER, 0, 0, 3000) == VG_HNS_SPAWN_STOCK, "spawn: mode off = stock waves");
	check(vg_HNS_SpawnRule(VG_HNS_PH_WAIT, VG_HNS_ROLE_HIDER, 0, 0, 3000) == VG_HNS_SPAWN_NOW, "spawn: between games instant");
	check(vg_HNS_SpawnRule(VG_HNS_PH_HIDE, VG_HNS_ROLE_SEEKER, 0, 0, 3000) == VG_HNS_SPAWN_NOW, "spawn: seekers spawn at once in HIDE (frozen)");
	check(vg_HNS_SpawnRule(VG_HNS_PH_HIDE, VG_HNS_ROLE_HIDER, 0, 0, 3000) == VG_HNS_SPAWN_NOW, "spawn: late hider can still hide");
	check(vg_HNS_SpawnRule(VG_HNS_PH_HIDE, VG_HNS_ROLE_HIDER, 1, 0, 3000) == VG_HNS_SPAWN_BLOCK, "spawn: a found hider stays out");
	check(vg_HNS_SpawnRule(VG_HNS_PH_SEEK, VG_HNS_ROLE_HIDER, 1, 99999, 3000) == VG_HNS_SPAWN_BLOCK, "spawn: spectate variant - found hider waits for the round end");
	check(vg_HNS_SpawnRule(VG_HNS_PH_SEEK, VG_HNS_ROLE_HIDER, 0, 99999, 3000) == VG_HNS_SPAWN_BLOCK, "spawn: no respawn wave for hiders mid-round");
	check(vg_HNS_SpawnRule(VG_HNS_PH_SEEK, VG_HNS_ROLE_SEEKER, 0, 2999, 3000) == VG_HNS_SPAWN_BLOCK, "spawn: dead seeker waits seeker_respawn");
	check(vg_HNS_SpawnRule(VG_HNS_PH_SEEK, VG_HNS_ROLE_SEEKER, 0, 3000, 3000) == VG_HNS_SPAWN_NOW, "spawn: infected / dead seeker comes back after seeker_respawn");
	check(vg_HNS_SpawnRule(VG_HNS_PH_END, VG_HNS_ROLE_SEEKER, 0, 99999, 3000) == VG_HNS_SPAWN_BLOCK, "spawn: nobody respawns after the round (next round does it)");
	check(vg_HNS_SpawnRule(VG_HNS_PH_SEEK, VG_HNS_ROLE_NONE, 0, 0, 3000) == VG_HNS_SPAWN_STOCK, "spawn: spectators untouched");

	check(vg_HNS_DamageRule(VG_HNS_PH_HIDE, 0) == 0, "damage: no fighting while the seekers are frozen");
	check(vg_HNS_DamageRule(VG_HNS_PH_END, 0) == 0, "damage: no fighting after the round");
	check(vg_HNS_DamageRule(VG_HNS_PH_SEEK, 0) == 1, "damage: seekers and hiders fight while seeking");
	check(vg_HNS_DamageRule(VG_HNS_PH_SEEK, 1) == 0, "damage: no friendly fire during a round");
	check(vg_HNS_DamageRule(VG_HNS_PH_WAIT, 1) == -1, "damage: outside rounds the stock rules");

	check(vg_HNS_SeekersFrozen(VG_HNS_PH_HIDE) && !vg_HNS_SeekersFrozen(VG_HNS_PH_SEEK), "freeze: only in HIDE");
	check(vg_HNS_SeekersBlind(VG_HNS_PH_HIDE, 1) && !vg_HNS_SeekersBlind(VG_HNS_PH_HIDE, 0) && !vg_HNS_SeekersBlind(VG_HNS_PH_SEEK, 1), "blind: HIDE and the switch");

	check(vg_HNS_Ticks(1000, 30999, 30000, 30000) == 0, "ticks: none before the first");
	check(vg_HNS_Ticks(1000, 31000, 30000, 30000) == 1, "ticks: first at start+first");
	check(vg_HNS_Ticks(1000, 91000, 30000, 30000) == 3, "ticks: then every interval");
	check(vg_HNS_Ticks(1000, 61000, 60000, 30000) == 1, "ticks: taunt start delays the first taunt");
	check(vg_HNS_Ticks(1000, 99999, 0, 0) == 0, "ticks: bad interval is no tick");

	check(vg_HNS_MapWinner(3, 1) == 0 && vg_HNS_MapWinner(1, 3) == 1, "map winner: more round wins");
	check(vg_HNS_MapWinner(2, 2) == -2, "map winner: a tie leaves the map's winner alone");

	check(vg_HNS_SpeedPercent(VG_HNS_PH_SEEK, VG_HNS_ROLE_HIDER, 110, 100) == 110, "speed: hider bonus while seeking");
	check(vg_HNS_SpeedPercent(VG_HNS_PH_HIDE, VG_HNS_ROLE_SEEKER, 110, 90) == 90, "speed: seeker speed");
	check(vg_HNS_SpeedPercent(VG_HNS_PH_END, VG_HNS_ROLE_HIDER, 150, 100) == 100, "speed: normal outside rounds");
	check(vg_HNS_OtherTeam(1) == 2 && vg_HNS_OtherTeam(2) == 1, "teams: other team");
}

static void test_cs(void)
{
	vg_hns_cs_t a, b;
	char        buf[128];
	int         len;

	memset(&a, 0, sizeof(a));
	a.phase       = VG_HNS_PH_SEEK;
	a.round       = 12;
	a.phaseEnd    = 1234567;
	a.seekTeam    = 2;
	a.hiders      = 5;
	a.hidersTotal = 9;
	a.winner      = VG_HNS_WIN_NONE;
	a.reason      = VG_HNS_R_NONE;
	a.blind       = 1;
	a.infect      = 1;
	len           = vg_HNS_PackCS(buf, sizeof(buf), &a);
	check(len > 0 && strchr(buf, '\\') == NULL && strchr(buf, ';') == NULL && strchr(buf, '"') == NULL, "cs: packed value is info-string safe");
	check(vg_HNS_UnpackCS(buf, &b) == 1 && memcmp(&a, &b, sizeof(a)) == 0, "cs: round trip");
	check(vg_HNS_PackCS(buf, 5, &a) == 0 && buf[0] == '\0', "cs: too small buffer gives empty");
	check(vg_HNS_UnpackCS("", &b) == 0 && b.phase == 0, "cs: empty = OFF");
	check(vg_HNS_UnpackCS("4 1 100 1 3 3 0 0 1", &b) == 0, "cs: missing field rejected");
	check(vg_HNS_UnpackCS("9 1 100 1 3 3 0 0 1 1", &b) == 0 && b.phase == 0, "cs: bad phase rejected");
	check(vg_HNS_UnpackCS("4 1 100 3 3 3 0 0 1 1", &b) == 0, "cs: bad team rejected");
	check(vg_HNS_UnpackCS("4 1 100 1 99 3 0 0 1 1", &b) == 0, "cs: impossible hider count rejected");
	check(vg_HNS_UnpackCS("4 1 1e5 1 3 3 0 0 1 1", &b) == 0, "cs: foreign characters rejected");
}

int main(void)
{
	test_settings();
	test_loadout();
	test_state_machine();
	test_assign();
	test_rules();
	test_cs();
	printf("hns: %d passed, %d failed\n", s_passed, s_failed);
	return s_failed ? 1 : 0;
}

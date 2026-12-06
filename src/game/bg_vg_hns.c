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
 * bg_vg_hns.c — SDK-free rules of fun-mode Hide 'n Seek (v0.16.0).
 * See bg_vg_hns.h for the game and why this file has no game headers.
 * Only libc (stdio for sscanf/snprintf, string, stdlib) and
 * bg_vg_funwar.h (the weapon-war mode words, itself SDK-free).
 */

#include <stdio.h>
#include <string.h>

#include "bg_vg_hns.h"
#include "bg_vg_funwar.h"

/*
 * The settings and why these defaults (all our own numbers):
 *
 *   hidetime 60      a minute is enough to cross half of a stock map
 *                    (oasis spawn to the old city ~35 s running) and
 *                    find a corner; the community wish named 60 s too.
 *   seektime 300     five minutes of hunting: long enough that good
 *                    hiders have to move, short enough that a round
 *                    with one clever hider does not eat the map.
 *   endtime 8        time to read the round banner and the chat
 *                    summary; also the countdown before round 1.
 *   maxrounds 0      no own limit: the map's timelimit decides, so the
 *                    map rotation stays exactly as the operator set it.
 *   minplayers 2     one hider and one seeker are a game.
 *   seekers 2        pick mode with two seekers: the classic feel (few
 *                    seekers, many hiders); infection makes the seekers
 *                    grow during the round. 0 = team mode.
 *   seekerteam 1     Axis seeks first (arbitrary; swap alternates).
 *   swap 1           the seeking team alternates, so both spawn areas
 *                    of the map get used for hiding.
 *   infect 1         found hiders join the hunt: nobody sits idle for
 *                    four minutes, and the last hiders feel the
 *                    pressure grow.
 *   found_delay 2000 the death animation and the obituary play before
 *                    the player switches team; a medic (hider tools on)
 *                    can still revive him within that time.
 *   seeker_respawn 3000  a knifed seeker is back quickly, but a hider who
 *                    stabbed him gets a head start.
 *   blind 1          what the game is about.
 *   hider_speed 110  a small edge for the hunted (with a knife only).
 *   seeker_speed 100 unchanged.
 *   hider_tools 0    knife only means knife only: no med packs, no
 *                    smoke, no dynamite on objectives by hiders.
 *   taunt 1          the hider sound (anti-camping); 2 = radar ping for
 *                    the seekers, 3 = both.
 *   taunt_interval 30, taunt_start 60  the first taunt after one minute of
 *                    seeking, then every 30 s: campers are found, but a
 *                    good hiding spot still pays off for a while.
 *   ping_time 3000   long enough to take a bearing, too short to walk
 *                    there by the marker alone.
 *   xp_find 5, xp_survive 1 per 30 s, xp_round 10, xp_seekwin 2
 *                    a find is worth about a normal kill (ET: 3-5 XP),
 *                    surviving a whole round pays more than one find so
 *                    hiding is worth it; seekers share a small bonus
 *                    when they find everybody.
 *   bots 1           bots seek (Omni-bot attacks visible enemies, which
 *                    is all a seeker does); they cannot hide, see
 *                    docs/VG_FUN_MODE.md "Bots".
 */
static const vg_hns_setting_def_t vg_hns_settings[VG_HNS_NUM_SETTINGS] =
{
	{ "vg_fun_hns",                  "0",    0, 1     },
	{ "vg_fun_hns_hidetime",         "60",   5, 600   },
	{ "vg_fun_hns_seektime",         "300",  30, 3600 },
	{ "vg_fun_hns_endtime",          "8",    3, 60    },
	{ "vg_fun_hns_maxrounds",        "0",    0, 100   },
	{ "vg_fun_hns_minplayers",       "2",    2, 64    },
	{ "vg_fun_hns_seekers",          "2",    0, 32    },
	{ "vg_fun_hns_seekerteam",       "1",    1, 2     },
	{ "vg_fun_hns_swap",             "1",    0, 1     },
	{ "vg_fun_hns_infect",           "1",    0, 1     },
	{ "vg_fun_hns_found_delay",      "2000", 0, 10000 },
	{ "vg_fun_hns_seeker_respawn",   "3000", 0, 30000 },
	{ "vg_fun_hns_blind",            "1",    0, 1     },
	{ "vg_fun_hns_hider_speed",      "110",  50, 200  },
	{ "vg_fun_hns_seeker_speed",     "100",  50, 200  },
	{ "vg_fun_hns_hider_tools",      "0",    0, 1     },
	{ "vg_fun_hns_taunt",            "1",    0, 3     },
	{ "vg_fun_hns_taunt_interval",   "30",   5, 300   },
	{ "vg_fun_hns_taunt_start",      "60",   0, 3600  },
	{ "vg_fun_hns_ping_time",        "3000", 500, 10000 },
	{ "vg_fun_hns_xp_find",          "5",    0, 100   },
	{ "vg_fun_hns_xp_survive",       "1",    0, 100   },
	{ "vg_fun_hns_survive_interval", "30",   5, 600   },
	{ "vg_fun_hns_xp_round",         "10",   0, 100   },
	{ "vg_fun_hns_xp_seekwin",       "2",    0, 100   },
	{ "vg_fun_hns_bots",             "1",    0, 2     }
};

const vg_hns_setting_def_t *vg_HNS_Setting(int i)
{
	return (i >= 0 && i < VG_HNS_NUM_SETTINGS) ? &vg_hns_settings[i] : NULL;
}

int vg_HNS_Clamp(int i, int value)
{
	const vg_hns_setting_def_t *d = vg_HNS_Setting(i);

	if (!d)
	{
		return 0;
	}
	if (value < d->min)
	{
		return d->min;
	}
	if (value > d->max)
	{
		return d->max;
	}
	return value;
}

/* ------------------------------------------------------------------ */
/* Loadouts                                                           */
/* ------------------------------------------------------------------ */

/** ASCII case-insensitive compare (no locale, no SDK). */
static int vg_hns_ieq(const char *a, const char *b)
{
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
			return 0;
		}
		a++;
		b++;
	}
	return *a == *b;
}

int vg_HNS_Loadout(const char *word, int fallbackWar, int *warMode, int *known)
{
	int k = 0, mode;

	if (warMode)
	{
		*warMode = VG_WW_NONE;
	}
	if (known)
	{
		*known = 0;
	}
	if (!word || !word[0] || vg_hns_ieq(word, "class") || vg_hns_ieq(word, "default") || vg_hns_ieq(word, "stock"))
	{
		if (known)
		{
			*known = 1;
		}
		return VG_HNS_LO_CLASS;
	}
	mode = (int)vg_WW_Parse(word, &k);
	if (k && mode != VG_WW_NONE)
	{
		if (warMode)
		{
			*warMode = mode;
		}
		if (known)
		{
			*known = 1;
		}
		return VG_HNS_LO_WAR;
	}
	/* "off" / "none" parse as a known VG_WW_NONE, but "no weapon war"
	 * is no loadout here; it falls back like a typo. */
	if (fallbackWar > VG_WW_NONE && fallbackWar < VG_WW_COUNT)
	{
		if (warMode)
		{
			*warMode = fallbackWar;
		}
		return VG_HNS_LO_WAR;
	}
	return VG_HNS_LO_CLASS;
}

/* ------------------------------------------------------------------ */
/* Round state machine                                                */
/* ------------------------------------------------------------------ */

void vg_HNS_Reset(vg_hns_round_t *r)
{
	memset(r, 0, sizeof(*r));
	r->phase = VG_HNS_PH_OFF;
}

int vg_HNS_OtherTeam(int team)
{
	return team == 2 ? 1 : 2;
}

int vg_HNS_SeekTeamForRound(int baseTeam, int swap, int round)
{
	int base = (baseTeam == 2) ? 2 : 1;

	if (swap && round > 0 && (round % 2) == 0)
	{
		return vg_HNS_OtherTeam(base);
	}
	return base;
}

static void vg_hns_enter(vg_hns_round_t *r, int phase, int now, int len)
{
	r->phase      = phase;
	r->phaseStart = now;
	r->phaseEnd   = len > 0 ? now + len : 0;
}

/* Start round r->round + 1: HIDE phase, new seeking team. */
static int vg_hns_startRound(vg_hns_round_t *r, const vg_hns_in_t *in)
{
	r->round++;
	r->seekTeam = vg_HNS_SeekTeamForRound(in->baseSeekTeam, in->swap, r->round);
	r->winner   = VG_HNS_WIN_NONE;
	r->reason   = VG_HNS_R_NONE;
	vg_hns_enter(r, VG_HNS_PH_HIDE, in->now, in->hideMs);
	return VG_HNS_EV_ROUND_START;
}

static int vg_hns_endRound(vg_hns_round_t *r, int now, int endMs, int winner, int reason)
{
	r->winner = winner;
	r->reason = reason;
	vg_hns_enter(r, VG_HNS_PH_END, now, endMs);
	return VG_HNS_EV_ROUND_END;
}

int vg_HNS_Step(vg_hns_round_t *r, const vg_hns_in_t *in)
{
	int ev = 0;

	/* Leaving the mode (switched off, cup mode, intermission): a running
	 * round ends as aborted first, so the game logs and scores it, then
	 * STOP restores the teams. The round counter survives an off/on
	 * within the map (the log keeps counting), the state does not. */
	if (!in->active)
	{
		if (r->phase == VG_HNS_PH_HIDE || r->phase == VG_HNS_PH_SEEK)
		{
			ev |= vg_hns_endRound(r, in->now, 0, VG_HNS_WIN_NONE, VG_HNS_R_ABORT);
		}
		if (r->phase != VG_HNS_PH_OFF)
		{
			ev |= VG_HNS_EV_STOP;
		}
		vg_hns_enter(r, VG_HNS_PH_OFF, in->now, 0);
		return ev;
	}

	if (r->phase == VG_HNS_PH_OFF)
	{
		/* Bots mode 0 kicks the bots, the teams before the first round
		 * are remembered for the way back (g_vg_fun_hns.c). */
		ev |= VG_HNS_EV_BEGIN;
	}

	switch (r->phase)
	{
	case VG_HNS_PH_OFF:
	case VG_HNS_PH_WAIT:
		if (in->canStart)
		{
			/* A short countdown before the first round: players who just
			 * read "Hide 'n Seek is on" get to know their role first. */
			vg_hns_enter(r, VG_HNS_PH_PREP, in->now, in->endMs);
		}
		else if (r->phase == VG_HNS_PH_OFF)
		{
			vg_hns_enter(r, VG_HNS_PH_WAIT, in->now, 0);
			ev |= VG_HNS_EV_WAIT;
		}
		break;

	case VG_HNS_PH_PREP:
		if (!in->canStart)
		{
			vg_hns_enter(r, VG_HNS_PH_WAIT, in->now, 0);
			ev |= VG_HNS_EV_WAIT;
		}
		else if (in->now >= r->phaseEnd)
		{
			ev |= vg_hns_startRound(r, in);
		}
		break;

	case VG_HNS_PH_HIDE:
		/* Nobody left to hide or to seek before seeking even began: the
		 * round is void, not a win (nobody did anything). */
		if (in->hiders <= 0 || in->seekers <= 0)
		{
			ev |= vg_hns_endRound(r, in->now, in->endMs, VG_HNS_WIN_NONE, VG_HNS_R_ABORT);
		}
		else if (in->now >= r->phaseEnd)
		{
			vg_hns_enter(r, VG_HNS_PH_SEEK, in->now, in->seekMs);
			ev |= VG_HNS_EV_SEEK_START;
		}
		break;

	case VG_HNS_PH_SEEK:
		if (in->hiders <= 0)
		{
			ev |= vg_hns_endRound(r, in->now, in->endMs, VG_HNS_WIN_SEEKERS, VG_HNS_R_ALLFOUND);
		}
		else if (in->seekers <= 0)
		{
			/* Every seeker left the game: nobody can find the rest. */
			ev |= vg_hns_endRound(r, in->now, in->endMs, VG_HNS_WIN_NONE, VG_HNS_R_ABORT);
		}
		else if (in->now >= r->phaseEnd)
		{
			ev |= vg_hns_endRound(r, in->now, in->endMs, VG_HNS_WIN_HIDERS, VG_HNS_R_TIME);
		}
		break;

	case VG_HNS_PH_END:
		if (in->now >= r->phaseEnd)
		{
			if (in->maxRounds > 0 && r->round >= in->maxRounds)
			{
				/* The game ends the map (G_LogExit); stay in END until the
				 * intermission switches the mode off (active = 0). Pushing
				 * the end forward keeps MAPEND from firing every frame. */
				r->phaseEnd = in->now + 3600000;
				ev         |= VG_HNS_EV_MAPEND;
			}
			else if (in->canStart)
			{
				ev |= vg_hns_startRound(r, in);
			}
			else
			{
				vg_hns_enter(r, VG_HNS_PH_WAIT, in->now, 0);
				ev |= VG_HNS_EV_WAIT;
			}
		}
		break;

	default:
		vg_HNS_Reset(r);
		break;
	}
	return ev;
}

int vg_HNS_EndNow(vg_hns_round_t *r, int now)
{
	if (r->phase == VG_HNS_PH_SEEK)
	{
		return vg_hns_endRound(r, now, 0, VG_HNS_WIN_HIDERS, VG_HNS_R_MAPTIME);
	}
	if (r->phase == VG_HNS_PH_HIDE)
	{
		return vg_hns_endRound(r, now, 0, VG_HNS_WIN_NONE, VG_HNS_R_ABORT);
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* Team assignment                                                    */
/* ------------------------------------------------------------------ */

int vg_HNS_Assign(const vg_hns_cand_t *c, int n, int seekers, int seekTeam, int botsMode,
                  int *outTeam, int *outHiders, int *outSeekers)
{
	int st = (seekTeam == 2) ? 2 : 1;
	int ht = vg_HNS_OtherTeam(st);
	int i, hiders = 0, seek = 0;

	if (n < 0)
	{
		n = 0;
	}

	if (seekers <= 0)
	{
		/* Team mode: everybody keeps his team; only bots in bots mode 1
		 * move to the seeking team (they cannot hide). */
		for (i = 0; i < n; i++)
		{
			outTeam[i] = (c[i].team == 2) ? 2 : 1;
			if (botsMode == 1 && c[i].isBot)
			{
				outTeam[i] = st;
			}
		}
	}
	else
	{
		int want = seekers, picked = 0, humans = 0;

		/* Everybody hides first; bots in mode 1 always seek. */
		for (i = 0; i < n; i++)
		{
			outTeam[i] = ht;
			if (botsMode == 1 && c[i].isBot)
			{
				outTeam[i] = st;
				picked++;
			}
			else
			{
				humans++;
			}
		}
		/* Keep at least one hider among the pickable players. */
		if (want > picked + humans - 1)
		{
			want = picked + humans - 1;
		}
		/* Fill up to `want` seekers, fewest rounds as seeker first, the
		 * random tiebreak second (lower wins): over a map everybody gets
		 * his turn, and equal players are not always picked in slot
		 * order. Selection by repeated minimum: n <= 64, no sort needed. */
		while (picked < want)
		{
			int best = -1;

			for (i = 0; i < n; i++)
			{
				if (outTeam[i] == st)
				{
					continue;
				}
				if (best < 0 || c[i].timesSeeker < c[best].timesSeeker
				    || (c[i].timesSeeker == c[best].timesSeeker && c[i].tiebreak < c[best].tiebreak))
				{
					best = i;
				}
			}
			if (best < 0)
			{
				break;
			}
			outTeam[best] = st;
			picked++;
		}
	}

	for (i = 0; i < n; i++)
	{
		if (outTeam[i] == st)
		{
			seek++;
		}
		else
		{
			hiders++;
		}
	}
	if (outHiders)
	{
		*outHiders = hiders;
	}
	if (outSeekers)
	{
		*outSeekers = seek;
	}
	return (hiders >= 1 && seek >= 1) ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* Per-player rules                                                   */
/* ------------------------------------------------------------------ */

int vg_HNS_SpawnRule(int phase, int role, int found, int deadMs, int seekerRespawnMs)
{
	switch (phase)
	{
	case VG_HNS_PH_WAIT:
	case VG_HNS_PH_PREP:
		/* No round runs: nobody should wait for a reinforcement wave
		 * while the next round is about to respawn everybody anyway. */
		return role != VG_HNS_ROLE_NONE ? VG_HNS_SPAWN_NOW : VG_HNS_SPAWN_STOCK;
	case VG_HNS_PH_HIDE:
		if (role == VG_HNS_ROLE_SEEKER)
		{
			return VG_HNS_SPAWN_NOW;   /* spawns frozen and blind */
		}
		if (role == VG_HNS_ROLE_HIDER)
		{
			/* A late joiner can still hide; a found one stays out. */
			return found ? VG_HNS_SPAWN_BLOCK : VG_HNS_SPAWN_NOW;
		}
		return VG_HNS_SPAWN_STOCK;
	case VG_HNS_PH_SEEK:
		if (role == VG_HNS_ROLE_SEEKER)
		{
			return deadMs >= seekerRespawnMs ? VG_HNS_SPAWN_NOW : VG_HNS_SPAWN_BLOCK;
		}
		if (role == VG_HNS_ROLE_HIDER)
		{
			/* A dead hider is found (or about to be); a hider who joins
			 * after the hide phase waits for the next round, otherwise
			 * he would spawn next to the seekers' freshly searched
			 * spawn and could never be fair game. */
			return VG_HNS_SPAWN_BLOCK;
		}
		return VG_HNS_SPAWN_STOCK;
	case VG_HNS_PH_END:
		/* The next round respawns everybody at once. */
		return role != VG_HNS_ROLE_NONE ? VG_HNS_SPAWN_BLOCK : VG_HNS_SPAWN_STOCK;
	default:
		return VG_HNS_SPAWN_STOCK;
	}
}

int vg_HNS_DamageRule(int phase, int sameTeam)
{
	switch (phase)
	{
	case VG_HNS_PH_HIDE:
	case VG_HNS_PH_END:
		return 0;
	case VG_HNS_PH_SEEK:
		return sameTeam ? 0 : 1;
	default:
		return -1;
	}
}

int vg_HNS_SeekersFrozen(int phase)
{
	return phase == VG_HNS_PH_HIDE ? 1 : 0;
}

int vg_HNS_SeekersBlind(int phase, int blindSetting)
{
	return (phase == VG_HNS_PH_HIDE && blindSetting) ? 1 : 0;
}

int vg_HNS_Ticks(int start, int now, int first, int interval)
{
	int t;

	if (interval <= 0 || first < 0)
	{
		return 0;
	}
	t = now - start - first;
	if (t < 0)
	{
		return 0;
	}
	return t / interval + 1;
}

int vg_HNS_MapWinner(int axisWins, int alliesWins)
{
	if (axisWins > alliesWins)
	{
		return 0;
	}
	if (alliesWins > axisWins)
	{
		return 1;
	}
	return -2;
}

int vg_HNS_SpeedPercent(int phase, int role, int hiderSpeed, int seekerSpeed)
{
	if (phase != VG_HNS_PH_HIDE && phase != VG_HNS_PH_SEEK)
	{
		return 100;
	}
	if (role == VG_HNS_ROLE_HIDER)
	{
		return hiderSpeed;
	}
	if (role == VG_HNS_ROLE_SEEKER)
	{
		return seekerSpeed;
	}
	return 100;
}

/* ------------------------------------------------------------------ */
/* Configstring                                                       */
/* ------------------------------------------------------------------ */

int vg_HNS_PackCS(char *out, int size, const vg_hns_cs_t *s)
{
	char buf[160];
	int  len;

	if (!out || size <= 0)
	{
		return 0;
	}
	/* sprintf into a buffer that always fits ten ints, then copy: C90
	 * has no snprintf guarantee for every toolchain we build with. */
	sprintf(buf, "%d %d %d %d %d %d %d %d %d %d", s->phase, s->round, s->phaseEnd, s->seekTeam,
	        s->hiders, s->hidersTotal, s->winner, s->reason, s->blind ? 1 : 0, s->infect ? 1 : 0);
	len = (int)strlen(buf);
	if (len >= size)
	{
		out[0] = '\0';
		return 0;
	}
	memcpy(out, buf, (size_t)len + 1);
	return len;
}

int vg_HNS_UnpackCS(const char *in, vg_hns_cs_t *s)
{
	vg_hns_cs_t t;
	const char  *p;
	int         n;

	memset(s, 0, sizeof(*s));
	if (!in || !in[0])
	{
		return 0;
	}
	/* Only digits, spaces and a minus sign: anything else is not ours. */
	for (p = in; *p; p++)
	{
		if (!((*p >= '0' && *p <= '9') || *p == ' ' || *p == '-'))
		{
			return 0;
		}
	}
	memset(&t, 0, sizeof(t));
	n = sscanf(in, "%d %d %d %d %d %d %d %d %d %d", &t.phase, &t.round, &t.phaseEnd, &t.seekTeam,
	           &t.hiders, &t.hidersTotal, &t.winner, &t.reason, &t.blind, &t.infect);
	if (n != 10)
	{
		return 0;
	}
	if (t.phase < 0 || t.phase >= VG_HNS_PH_COUNT || t.round < 0 || t.round > 100000
	    || t.phaseEnd < 0 || (t.seekTeam != 0 && t.seekTeam != 1 && t.seekTeam != 2)
	    || t.hiders < 0 || t.hiders > 64 || t.hidersTotal < 0 || t.hidersTotal > 64
	    || t.winner < VG_HNS_WIN_NONE || t.winner > VG_HNS_WIN_SEEKERS
	    || t.reason < VG_HNS_R_NONE || t.reason > VG_HNS_R_MAPTIME
	    || (t.blind != 0 && t.blind != 1) || (t.infect != 0 && t.infect != 1))
	{
		return 0;
	}
	*s = t;
	return 1;
}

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
 * cg_vg_hns.c — client half of fun-mode Hide 'n Seek (v0.16.0).
 *
 * What it draws (all from the round state the server packs into
 * CS_VG_FUN, key "vgh", see bg_vg_hns.h):
 *   - the blindfold: a black screen for a seeker during the hide phase
 *     (the server does not send him the hiders anyway, so the black is
 *     the polite half of the rule, not the only one);
 *   - one status line at the top: the countdown of the phase, the
 *     player's role, the hiders left;
 *   - the round banner (who won, how) during the pause between rounds;
 *   - radar pings: short-lived markers at the hiders' positions, sent
 *     to seekers by "vghp" when vg_fun_hns_taunt has bit 2;
 *   - two stock announcer sounds (ETLegacy's osp/prepare and osp/fight)
 *     at the start of the hide and the seek phase, and the stock tick in
 *     the last five seconds of hiding.
 * Spectators see the status line and the banner, never the blindfold.
 * Texts: __() from the mod catalogue (assets/locale/de.po).
 */

#include "cg_local.h"
#include "cg_vg_hns.h"
#include "../game/bg_vg_hns.h"

#define CG_HNS_MAX_PINGS 32

static struct
{
	int    lastPhase;     /* phase seen last frame (sound cues)           */
	int    lastRound;
	int    lastTick;      /* last countdown second a tick was played      */
	int    pingUntil;     /* cg.time the pings disappear                   */
	int    numPings;
	vec3_t ping[CG_HNS_MAX_PINGS];
} s_cgh;

/**
 * @brief The round state, or qfalse when no Hide 'n Seek runs (cup
 *        server, mode off, key missing or malformed).
 */
static qboolean CG_VG_Hns_State(vg_hns_cs_t *st)
{
	const char *cs = CG_ConfigString(CS_VG_FUN);

	if (!cs || !cs[0] || atoi(Info_ValueForKey(cs, "vg_fun")) == 0)
	{
		return qfalse;
	}
	if (!vg_HNS_UnpackCS(Info_ValueForKey(cs, VG_HNS_CS_KEY), st))
	{
		return qfalse;
	}
	return st->phase != VG_HNS_PH_OFF ? qtrue : qfalse;
}

/** 1 Axis, 2 Allies, 0 spectator (the player's own team, not the followed one). */
static int CG_VG_Hns_MyTeam(void)
{
	team_t t = cgs.clientinfo[cg.clientNum].team;

	return t == TEAM_AXIS ? 1 : (t == TEAM_ALLIES ? 2 : 0);
}

static int CG_VG_Hns_SecsLeft(const vg_hns_cs_t *st)
{
	int ms = st->phaseEnd - cg.time;

	return ms > 0 ? (ms + 999) / 1000 : 0;
}

static void CG_VG_Hns_Center(const char *text, float y, float scale, vec4_t color)
{
	float w = CG_Text_Width_Ext(text, scale, 0, &cgs.media.limboFont1);

	CG_Text_Paint_Ext(Ccg_WideX(SCREEN_WIDTH) / 2.f - w / 2.f, y, scale, scale, color, text, 0, 0,
	                  ITEM_TEXTSTYLE_SHADOWED, &cgs.media.limboFont1);
}

void CG_VG_Hns_DrawBlind(void)
{
	static const float black[4] = { 0.f, 0.f, 0.f, 1.f };
	vg_hns_cs_t        st;
	int                me;

	if (cg.demoPlayback || !CG_VG_Hns_State(&st))
	{
		return;
	}
	me = CG_VG_Hns_MyTeam();
	if (!me || me != st.seekTeam || !vg_HNS_SeekersBlind(st.phase, st.blind))
	{
		return;
	}
	CG_FillRect(0, 0, Ccg_WideX(SCREEN_WIDTH), SCREEN_HEIGHT, black);
}

/** Phase change cues: stock ETLegacy announcer sounds. */
static void CG_VG_Hns_Sounds(const vg_hns_cs_t *st)
{
	if (st->phase != s_cgh.lastPhase || st->round != s_cgh.lastRound)
	{
		if (st->phase == VG_HNS_PH_HIDE)
		{
			trap_S_StartLocalSound(trap_S_RegisterSound("sound/osp/prepare.wav", qtrue), CHAN_ANNOUNCER);
		}
		else if (st->phase == VG_HNS_PH_SEEK)
		{
			trap_S_StartLocalSound(trap_S_RegisterSound("sound/osp/fight.wav", qtrue), CHAN_ANNOUNCER);
		}
		s_cgh.lastPhase = st->phase;
		s_cgh.lastRound = st->round;
		s_cgh.lastTick  = 0;
	}
	if (st->phase == VG_HNS_PH_HIDE)
	{
		int left = CG_VG_Hns_SecsLeft(st);

		if (left >= 1 && left <= 5 && left != s_cgh.lastTick)
		{
			s_cgh.lastTick = left;
			trap_S_StartLocalSound(trap_S_RegisterSound("sound/multiplayer/tick.wav", qtrue), CHAN_LOCAL_SOUND);
		}
	}
}

static void CG_VG_Hns_DrawPings(void)
{
	static vec4_t red = { 1.f, .15f, .1f, .9f };
	int                i;
	float              x, y, pulse;

	if (s_cgh.numPings <= 0 || cg.time >= s_cgh.pingUntil)
	{
		s_cgh.numPings = 0;
		return;
	}
	pulse = 4.f + 2.f * (float)sin(cg.time * 0.012);
	for (i = 0; i < s_cgh.numPings; i++)
	{
		if (!CG_WorldCoordToScreenCoordFloat(s_cgh.ping[i], &x, &y))
		{
			continue;
		}
		/* A small pulsing square and the distance in metres (40 units
		 * per metre, the same scale the killer info uses). */
		CG_FillRect(x - pulse, y - pulse, pulse * 2.f, pulse * 2.f, red);
		CG_Text_Paint_Ext(x + 8.f, y + 4.f, .16f, .16f, red,
		                  va("%dm", (int)(Distance(cg.refdef_current->vieworg, s_cgh.ping[i]) / 40.f)),
		                  0, 0, ITEM_TEXTSTYLE_SHADOWED, &cgs.media.limboFont2);
	}
}

void CG_VG_Hns_Draw2D(void)
{
	static vec4_t white  = { 1.f, 1.f, 1.f, 1.f };
	static vec4_t green  = { .35f, 1.f, .35f, 1.f };
	static vec4_t red    = { 1.f, .3f, .25f, 1.f };
	static vec4_t yellow = { 1.f, .85f, .2f, 1.f };
	vg_hns_cs_t        st;
	int                me, left;
	const char         *line;

	if (!CG_VG_Hns_State(&st))
	{
		s_cgh.lastPhase = VG_HNS_PH_OFF;
		return;
	}
	CG_VG_Hns_Sounds(&st);
	me   = CG_VG_Hns_MyTeam();
	left = CG_VG_Hns_SecsLeft(&st);

	switch (st.phase)
	{
	case VG_HNS_PH_WAIT:
		CG_VG_Hns_Center(va("^3%s^7  %s", __("HIDE 'N SEEK"), __("waiting for players")), 56, .2f, white);
		break;
	case VG_HNS_PH_PREP:
		CG_VG_Hns_Center(va("^3%s^7  %s", __("HIDE 'N SEEK"), va(__("round %d starts in %d"), st.round + 1, left)), 56, .2f, white);
		break;
	case VG_HNS_PH_HIDE:
		if (me && me == st.seekTeam)
		{
			/* On the blindfold (or, with vg_fun_hns_blind 0, over the
			 * frozen view): big and in the middle. */
			CG_VG_Hns_Center(__("YOU SEEK"), 200, .45f, red);
			CG_VG_Hns_Center(va(__("You are released in %d:%02d"), left / 60, left % 60), 240, .3f, white);
			CG_VG_Hns_Center(va(__("%d hiders are hiding"), st.hiders), 268, .22f, yellow);
		}
		else if (me)
		{
			CG_VG_Hns_Center(va("^2%s^7  %s", __("HIDE!"), va(__("The seekers come in %d:%02d"), left / 60, left % 60)), 56, .24f, white);
		}
		else
		{
			CG_VG_Hns_Center(va("^3%s^7  %s", __("HIDE 'N SEEK"), va(__("hide phase %d:%02d"), left / 60, left % 60)), 56, .2f, white);
		}
		break;
	case VG_HNS_PH_SEEK:
		if (me && me == st.seekTeam)
		{
			line = va("^1%s^7  %s", __("SEEK!"), va(__("%d:%02d left, %d of %d hiders left"), left / 60, left % 60, st.hiders, st.hidersTotal));
		}
		else if (me)
		{
			line = va("^2%s^7  %s", __("HIDE!"), va(__("%d:%02d left, %d of %d hiders left"), left / 60, left % 60, st.hiders, st.hidersTotal));
		}
		else
		{
			line = va("^3%s^7  %s", __("HIDE 'N SEEK"), va(__("%d:%02d left, %d of %d hiders left"), left / 60, left % 60, st.hiders, st.hidersTotal));
		}
		CG_VG_Hns_Center(line, 56, .2f, white);
		CG_VG_Hns_DrawPings();
		break;
	case VG_HNS_PH_END:
		if (st.winner == VG_HNS_WIN_HIDERS)
		{
			CG_VG_Hns_Center(__("THE HIDERS WIN"), 120, .45f, green);
			CG_VG_Hns_Center(va(__("%d of %d hiders survived"), st.hiders, st.hidersTotal), 152, .25f, white);
		}
		else if (st.winner == VG_HNS_WIN_SEEKERS)
		{
			CG_VG_Hns_Center(__("THE SEEKERS WIN"), 120, .45f, red);
			CG_VG_Hns_Center(va(__("all %d hiders found"), st.hidersTotal), 152, .25f, white);
		}
		else
		{
			CG_VG_Hns_Center(__("ROUND CANCELLED"), 120, .4f, yellow);
		}
		if (left > 0 && left < 3600)
		{
			CG_VG_Hns_Center(va(__("next round in %d"), left), 176, .2f, white);
		}
		break;
	default:
		break;
	}
}

qboolean CG_VG_Hns_ServerCommand(const char *cmd)
{
	int i, n, ms;

	if (Q_stricmp(cmd, "vghp"))
	{
		return qfalse;
	}
	/* vghp <ms> <x y z>... : integers only, at most CG_HNS_MAX_PINGS
	 * points, the time clamped to the server's own range. */
	ms = atoi(CG_Argv(1));
	if (ms < 500)
	{
		ms = 500;
	}
	if (ms > 10000)
	{
		ms = 10000;
	}
	n = (trap_Argc() - 2) / 3;
	if (n > CG_HNS_MAX_PINGS)
	{
		n = CG_HNS_MAX_PINGS;
	}
	for (i = 0; i < n; i++)
	{
		VectorSet(s_cgh.ping[i], (float)atoi(CG_Argv(2 + i * 3)), (float)atoi(CG_Argv(3 + i * 3)), (float)atoi(CG_Argv(4 + i * 3)));
	}
	s_cgh.numPings  = n;
	s_cgh.pingUntil = cg.time + ms;
	if (n > 0)
	{
		trap_S_StartLocalSound(trap_S_RegisterSound("sound/world/beeper.wav", qtrue), CHAN_LOCAL_SOUND);
	}
	return qtrue;
}

void CG_VG_Hns_Reset(void)
{
	Com_Memset(&s_cgh, 0, sizeof(s_cgh));
}

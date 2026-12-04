/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_checks.c — WolfGuard usercmd plausibility checks (DESIGN.md P1.5).
 *
 * Log-only signal collection. Each check looks at the commands a human
 * client sends and, when a value leaves the range a stock ETLegacy client
 * produces in normal play, writes one log line. The checks:
 *
 *   clock_ahead   The command's serverTime is far ahead of the server
 *                 clock. A stock client's clock trails the server (it
 *                 renders interpolated snapshots); being ahead by more
 *                 than WG_CHK_LEAD_MAX for several commands in a row is
 *                 what a speed hack / timescale abuse looks like. (The
 *                 game silently clamps serverTime to level.time+200 in
 *                 ClientThink_real; this check sees the raw value.)
 *   clock_drift   Over a WG_CHK_DRIFT_WINDOW window, the sum of the
 *                 per-command msec exceeds the elapsed server time by
 *                 more than WG_CHK_DRIFT_PERMILLE. One window can be
 *                 high after a lag spike (the backlog arrives at once),
 *                 so two consecutive windows are required.
 *   msec_spikes   Many commands in one window cover more than
 *                 WG_CHK_MSEC_SPIKE ms each — the client sends input in
 *                 large steps (lag switch pattern, or a very broken
 *                 client). A single long frame (loading hitch) is normal
 *                 and never logged on its own.
 *   turn_rate     One command turns the view by at least WG_CHK_TURN_DEG
 *                 at a rate of at least WG_CHK_TURN_RATE degrees per ms.
 *                 Measured on the raw command angles, so server-side view
 *                 changes (respawn, teleport) do not count.
 *   fire_periodic WG_CHK_FIRE_N consecutive presses of the attack button
 *                 with intervals that differ by at most
 *                 WG_CHK_FIRE_JITTER ms — machine-like regularity a
 *                 human finger does not produce (fire macros).
 *
 * What is NOT checked, and why: movement values (forwardmove etc.) —
 * every value -128..127 is reachable by a stock client (joystick and
 * mouse-move add to the keyboard value and are clamped to a signed
 * char), so there is no impossible range. View pitch — the server clamps
 * it in Pmove anyway, and the raw command pitch is unbounded by design.
 *
 * Thresholds are deliberately conservative first guesses (exit criterion
 * of phase 1: zero false positives in normal play). They are compile-time
 * constants on purpose: tuning belongs to the agent/backend, which sees
 * the raw data via telemetry, not to per-server cvars.
 *
 * Log line (one per finding, rate-limited per player and check):
 *   WolfGuard: check=<name> client=<n> guid_hash=<16 hex|-> value=<v> limit=<l> suppressed=<k>
 * The player is identified by slot and by the salted GUID pseudonym
 * that telemetry uses, never by name or raw GUID (owner decision D9:
 * games.log is often published or fed into stats sites). "-" = the
 * client has no cl_guid.
 * suppressed = findings of the same kind for this player that were not
 * logged since the previous line (rate limit WG_CHK_LOG_INTERVAL).
 */

#include "../g_local.h"
#include "wg_telemetry.h"
#include "wg_host.h"              /* WG_Host_CheckFinding (bridge forwarding) */
#include "wg_checks.h"
#include "wg_players.h"     /* v0.9.0: per-session counters for wg_players */

/* clock_ahead: limit in ms and how many commands in a row. */
#define WG_CHK_LEAD_MAX       250
#define WG_CHK_LEAD_STREAK    5

/* clock_drift: window length (ms of server time) and the tolerated
 * excess in per mille (1150 = 15 % more command time than real time). */
#define WG_CHK_DRIFT_WINDOW   10000
#define WG_CHK_DRIFT_PERMILLE 1150

/* msec_spikes: per-command msec that counts as a spike, and how many
 * spikes per drift window are needed to log. */
#define WG_CHK_MSEC_SPIKE     250
#define WG_CHK_MSEC_SPIKES    20

/* turn_rate: minimum turn per command (deg) and rate (deg per ms).
 * A command can only express up to 180 deg per axis, so the rate test
 * mainly bites on clients with short frames: at 125 fps (8 ms) it needs
 * >= 120 deg in one frame, i.e. a 15000 deg/s flick — far beyond human
 * mouse movement at normal sensitivities. Low-fps clients (long msec)
 * are effectively exempt; that is accepted to keep false positives at
 * zero. */
#define WG_CHK_TURN_DEG       90.0f
#define WG_CHK_TURN_RATE      15.0f

/* fire_periodic: presses needed (intervals = presses - 1), allowed
 * spread of the intervals, and the interval range considered (very
 * fast presses are the weapon's own rate limit, very slow ones carry
 * no timing signal). */
#define WG_CHK_FIRE_N         11
#define WG_CHK_FIRE_JITTER    1
#define WG_CHK_FIRE_MIN_MS    40
#define WG_CHK_FIRE_MAX_MS    1000

/* At most one log line per player and check in this interval (ms). */
#define WG_CHK_LOG_INTERVAL   30000

/* Check ids (WG_CHKID_* so they never collide with the WG_CHK_* limits). */
typedef enum
{
	WG_CHKID_CLOCK_AHEAD = 0,
	WG_CHKID_CLOCK_DRIFT,
	WG_CHKID_MSEC_SPIKES,
	WG_CHKID_TURN_RATE,
	WG_CHKID_FIRE_PERIODIC,
	WG_CHKID_NUM
} wg_chk_id_t;

static const char *s_wg_chk_names[WG_CHKID_NUM] =
{
	"clock_ahead",
	"clock_drift",
	"msec_spikes",
	"turn_rate",
	"fire_periodic"
};

typedef struct
{
	int active;                    /* saw a command since connect */

	int leadStreak;                /* consecutive commands over WG_CHK_LEAD_MAX */

	int winStart;                  /* level.time at window start */
	int winMsec;                   /* sum of msec in the window */
	int winSpikes;                 /* msec spikes in the window */
	int driftHigh;                 /* previous window was over the limit */

	int rawYaw, rawPitch;          /* previous raw command angles (16 bit) */

	int attackDown;                /* BUTTON_ATTACK held in the previous cmd */
	int lastPress;                 /* serverTime of the previous press, 0 = none */
	int intervals[WG_CHK_FIRE_N - 1];
	int nIntervals;                /* valid entries (ring) */
	int iNext;                     /* next ring slot */

	int lastLog[WG_CHKID_NUM];       /* level.time of the last log line */
	int suppressed[WG_CHKID_NUM];    /* findings not logged since then */
} wg_chk_client_t;

typedef struct
{
	vmCvar_t        cvar;          /* wg_checks */
	int             on;
	int             nextCvarCheck;
	int             total[WG_CHKID_NUM];  /* findings this map, incl. suppressed */
	wg_chk_client_t cl[MAX_CLIENTS];
} wg_chk_state_t;

static wg_chk_state_t s_wg_chk;

/* ------------------------------------------------------------------ */

static void wg_ChkReport(int clientNum, wg_chk_id_t id, int value, int limit)
{
	wg_chk_client_t *c = &s_wg_chk.cl[clientNum];
	char            gh[24];

	s_wg_chk.total[id]++;

	/* Rate limit: the first finding is logged at once, repeats at most
	 * every WG_CHK_LOG_INTERVAL with the number skipped in between. */
	if (c->lastLog[id] && level.time - c->lastLog[id] < WG_CHK_LOG_INTERVAL)
	{
		c->suppressed[id]++;
		return;
	}

	/* Only computed for lines that are actually written (rate limit
	 * above), so the HMAC costs nothing per command. Plain hex, no
	 * quoting needed. */
	WG_Tel_ClientGuidHash(clientNum, gh, sizeof(gh));

	G_LogPrintf("WolfGuard: check=%s client=%d guid_hash=%s value=%d limit=%d suppressed=%d\n",
	            s_wg_chk_names[id], clientNum, gh[0] ? gh : "-", value, limit, c->suppressed[id]);
	WG_Tel_Flag(clientNum, s_wg_chk_names[id], value, limit);
	/* Same rate-limited finding to the provider (bridge -> agent "check"
	 * event); the agent sees exactly what games.log shows. */
	WG_Host_CheckFinding(clientNum, s_wg_chk_names[id], value, limit);

	/* v0.9.0 (MOD-15): per-session counter of the wg_players view. Added
	 * when a line is written, with the findings that line reports
	 * (itself + suppressed), so the view always equals the sum of
	 * 1 + suppressed over this player's check= lines in games.log.
	 * Findings still waiting for their next line are not counted yet. */
	WG_Pl_NoteCheck(clientNum, (int)id, 1 + c->suppressed[id]);

	c->lastLog[id]    = level.time;
	c->suppressed[id] = 0;
}

/* Signed shortest difference of two 16-bit packed angles, in degrees. */
static float wg_ChkRawDelta(int a, int b)
{
	return SHORT2ANGLE((short)((a - b) & 0xffff));
}

/* ------------------------------------------------------------------ */

static void wg_ChkUpdateCvar(void)
{
	trap_Cvar_Update(&s_wg_chk.cvar);
	s_wg_chk.on = s_wg_chk.cvar.integer ? 1 : 0;
}

void WG_Chk_Init(void)
{
	memset(&s_wg_chk, 0, sizeof(s_wg_chk));
	/* Default on: the checks only log, cost a few integer operations per
	 * command, and the data is what phase 1 exists to collect. */
	trap_Cvar_Register(&s_wg_chk.cvar, "wg_checks", "1", 0);
	wg_ChkUpdateCvar();
	s_wg_chk.nextCvarCheck = level.time + 1000;
}

void WG_Chk_Shutdown(void)
{
	int i, any = 0;

	for (i = 0; i < WG_CHKID_NUM; i++)
	{
		any += s_wg_chk.total[i];
	}
	if (any)
	{
		G_LogPrintf("WolfGuard: checks summary clock_ahead=%d clock_drift=%d msec_spikes=%d "
		            "turn_rate=%d fire_periodic=%d\n",
		            s_wg_chk.total[WG_CHKID_CLOCK_AHEAD], s_wg_chk.total[WG_CHKID_CLOCK_DRIFT],
		            s_wg_chk.total[WG_CHKID_MSEC_SPIKES], s_wg_chk.total[WG_CHKID_TURN_RATE],
		            s_wg_chk.total[WG_CHKID_FIRE_PERIODIC]);
	}
	s_wg_chk.on = 0;
}

void WG_Chk_Frame(int levelTime)
{
	if (levelTime >= s_wg_chk.nextCvarCheck)
	{
		s_wg_chk.nextCvarCheck = levelTime + 1000;
		wg_ChkUpdateCvar();
	}
}

qboolean WG_Chk_Active(void)
{
	return s_wg_chk.on ? qtrue : qfalse;
}

void WG_Chk_ClientDisconnect(int clientNum)
{
	if (clientNum >= 0 && clientNum < MAX_CLIENTS)
	{
		memset(&s_wg_chk.cl[clientNum], 0, sizeof(s_wg_chk.cl[clientNum]));
	}
}

void WG_Chk_Usercmd(const wg_usercmd_t *u)
{
	wg_chk_client_t *c;
	int             lead, pressed;

	if (!s_wg_chk.on || !u || u->isBot || u->clientNum < 0 || u->clientNum >= MAX_CLIENTS)
	{
		return;
	}
	c = &s_wg_chk.cl[u->clientNum];

	/* The first command after connect only seeds the state: msec is 0
	 * and there is no previous angle or button state. */
	if (!c->active)
	{
		c->active     = 1;
		c->winStart   = u->levelTime;
		c->rawYaw     = u->angles[YAW];
		c->rawPitch   = u->angles[PITCH];
		c->attackDown = (u->buttons & BUTTON_ATTACK) ? 1 : 0;
		return;
	}

	/* --- clock_ahead ------------------------------------------------- */
	lead = u->serverTime - u->levelTime;
	if (lead > WG_CHK_LEAD_MAX)
	{
		if (++c->leadStreak == WG_CHK_LEAD_STREAK)
		{
			wg_ChkReport(u->clientNum, WG_CHKID_CLOCK_AHEAD, lead, WG_CHK_LEAD_MAX);
		}
	}
	else
	{
		c->leadStreak = 0;
	}

	/* --- clock_drift / msec_spikes (window based) -------------------- */
	c->winMsec += u->msec;
	if (u->msec > WG_CHK_MSEC_SPIKE)
	{
		c->winSpikes++;
	}
	if (u->levelTime - c->winStart >= WG_CHK_DRIFT_WINDOW)
	{
		int elapsed = u->levelTime - c->winStart;
		int permille = (int)(((float)c->winMsec * 1000.0f) / (float)elapsed);

		if (permille > WG_CHK_DRIFT_PERMILLE)
		{
			if (c->driftHigh)
			{
				wg_ChkReport(u->clientNum, WG_CHKID_CLOCK_DRIFT, permille,
				             WG_CHK_DRIFT_PERMILLE);
			}
			c->driftHigh = 1;
		}
		else
		{
			c->driftHigh = 0;
		}
		if (c->winSpikes >= WG_CHK_MSEC_SPIKES)
		{
			wg_ChkReport(u->clientNum, WG_CHKID_MSEC_SPIKES, c->winSpikes, WG_CHK_MSEC_SPIKES);
		}
		c->winStart  = u->levelTime;
		c->winMsec   = 0;
		c->winSpikes = 0;
	}

	/* --- turn_rate ---------------------------------------------------- */
	{
		float dy   = wg_ChkRawDelta(u->angles[YAW], c->rawYaw);
		float dp   = wg_ChkRawDelta(u->angles[PITCH], c->rawPitch);
		float turn = (dy < 0 ? -dy : dy) + (dp < 0 ? -dp : dp);

		if (u->msec > 0 && turn >= WG_CHK_TURN_DEG && turn / (float)u->msec >= WG_CHK_TURN_RATE)
		{
			wg_ChkReport(u->clientNum, WG_CHKID_TURN_RATE, (int)turn, (int)WG_CHK_TURN_DEG);
		}
		c->rawYaw   = u->angles[YAW];
		c->rawPitch = u->angles[PITCH];
	}

	/* --- fire_periodic ------------------------------------------------ */
	pressed = (u->buttons & BUTTON_ATTACK) ? 1 : 0;
	if (pressed && !c->attackDown)
	{
		if (c->lastPress)
		{
			int iv = u->serverTime - c->lastPress;

			if (iv >= WG_CHK_FIRE_MIN_MS && iv <= WG_CHK_FIRE_MAX_MS)
			{
				c->intervals[c->iNext] = iv;
				c->iNext               = (c->iNext + 1) % (WG_CHK_FIRE_N - 1);
				if (c->nIntervals < WG_CHK_FIRE_N - 1)
				{
					c->nIntervals++;
				}
				if (c->nIntervals == WG_CHK_FIRE_N - 1)
				{
					int i, lo = c->intervals[0], hi = c->intervals[0];

					for (i = 1; i < WG_CHK_FIRE_N - 1; i++)
					{
						if (c->intervals[i] < lo)
						{
							lo = c->intervals[i];
						}
						if (c->intervals[i] > hi)
						{
							hi = c->intervals[i];
						}
					}
					if (hi - lo <= WG_CHK_FIRE_JITTER)
					{
						wg_ChkReport(u->clientNum, WG_CHKID_FIRE_PERIODIC, lo, WG_CHK_FIRE_JITTER);
						/* Start over so one macro burst is one finding. */
						c->nIntervals = 0;
					}
				}
			}
			else
			{
				/* A pause or a burst outside the range breaks the series. */
				c->nIntervals = 0;
			}
		}
		c->lastPress = u->serverTime;
	}
	c->attackDown = pressed;
}

void WG_Chk_PrintStatus(void)
{
	if (!s_wg_chk.on)
	{
		G_Printf("^7  Checks:       ^9off (wg_checks 0)\n");
		return;
	}
	G_Printf("^7  Checks:       ^2on^7 (log only) clock_ahead=%d clock_drift=%d msec_spikes=%d "
	         "turn_rate=%d fire_periodic=%d\n",
	         s_wg_chk.total[WG_CHKID_CLOCK_AHEAD], s_wg_chk.total[WG_CHKID_CLOCK_DRIFT],
	         s_wg_chk.total[WG_CHKID_MSEC_SPIKES], s_wg_chk.total[WG_CHKID_TURN_RATE],
	         s_wg_chk.total[WG_CHKID_FIRE_PERIODIC]);
}

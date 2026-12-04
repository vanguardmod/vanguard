/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_integrity.c — server configuration assertions (DESIGN.md P1.6).
 *
 * See wg_integrity.h for what is checked and what the serverinfo value
 * means. Design notes:
 *
 *  - The key is a CVAR_SERVERINFO | CVAR_ROM cvar: the game sets it
 *    (trap_Cvar_Set from the module is allowed to write ROM cvars),
 *    an admin typing "set wg_integrity ok" on the console cannot.
 *  - The value is kept short on purpose. CS_SERVERINFO has a hard size
 *    limit and VanguardMod already had an overflow there (v0.7.2.3); the
 *    worst case "weak:sv_pure,sv_cheats,g_antiwarp,sv_wh_active" is 47
 *    characters plus the 12-character key.
 *  - Settings can change at any time via rcon, so the check repeats
 *    every WG_INT_INTERVAL ms. Reading four cvars every few seconds
 *    costs nothing measurable. Only changes are logged.
 *  - Warnings are loud (yellow, "[warn]") only when the server claims to
 *    be a cup server (vanguard_netcode_profile cup) or carries an active
 *    WolfGuard provider; on a public fun server a missing sv_wh_active
 *    is a legitimate choice and is logged once as plain info.
 */

#include "../g_local.h"
#include "../g_vanguard.h"        /* vg_Netcode_ProfileName */
#include "wg_host.h"              /* WG_Host_ProviderActive */
#include "wg_integrity.h"

#define WG_INT_INTERVAL 5000

/* One assertion: cvar name and the value it must have. */
typedef struct
{
	const char *cvar;
	int        want;
} wg_int_rule_t;

static const wg_int_rule_t s_wg_int_rules[] =
{
	{ "sv_pure",      1 },  /* clients must use the server's pk3 set      */
	{ "sv_cheats",    0 },  /* no cheat cvars (noclip, timescale, ...)    */
	{ "g_antiwarp",   1 },  /* lag-switch / warp mitigation               */
	{ "sv_wh_active", 1 }   /* engine anti-wallhack entity culling        */
};

#define WG_INT_NUM_RULES ((int)(sizeof(s_wg_int_rules) / sizeof(s_wg_int_rules[0])))

typedef struct
{
	vmCvar_t cvar;                   /* wg_integrity (serverinfo, ROM) */
	char     value[64];              /* last published value */
	int      actual[8];              /* last read values, per rule */
	int      nextCheck;
} wg_int_state_t;

static wg_int_state_t s_wg_int;

/* Evaluate all rules into buf ("ok" / "weak:a,b"). */
static void wg_IntEvaluate(char *buf, int size)
{
	int i, bad = 0;

	Q_strncpyz(buf, "ok", size);
	for (i = 0; i < WG_INT_NUM_RULES; i++)
	{
		s_wg_int.actual[i] = trap_Cvar_VariableIntegerValue(s_wg_int_rules[i].cvar);
		if (s_wg_int.actual[i] != s_wg_int_rules[i].want)
		{
			if (!bad)
			{
				Q_strncpyz(buf, "weak:", size);
			}
			else
			{
				Q_strcat(buf, size, ",");
			}
			Q_strcat(buf, size, s_wg_int_rules[i].cvar);
			bad++;
		}
	}
}

static void wg_IntUpdate(void)
{
	char     now[64];
	qboolean loud;

	wg_IntEvaluate(now, sizeof(now));
	if (!strcmp(now, s_wg_int.value))
	{
		return;
	}
	Q_strncpyz(s_wg_int.value, now, sizeof(s_wg_int.value));
	trap_Cvar_Set("wg_integrity", now);

	loud = (!Q_stricmp(vg_Netcode_ProfileName(), "cup") || WG_Host_ProviderActive()) ? qtrue : qfalse;
	if (now[0] == 'o')
	{
		G_LogPrintf("WolfGuard: integrity ok\n");
	}
	else if (loud)
	{
		G_LogPrintf("WolfGuard: [warn] integrity %s - cup/protected servers should run "
		            "sv_pure 1, sv_cheats 0, g_antiwarp 1, sv_wh_active 1\n", now);
	}
	else
	{
		G_LogPrintf("WolfGuard: integrity %s\n", now);
	}
}

void WG_Int_Init(void)
{
	memset(&s_wg_int, 0, sizeof(s_wg_int));
	/* Register with an empty default so the first update always differs
	 * and publishes + logs the current state once per map. */
	trap_Cvar_Register(&s_wg_int.cvar, "wg_integrity", "", CVAR_SERVERINFO | CVAR_ROM);
	/* First evaluation 1 s into the map, not here and not in the first
	 * frame:
	 * - WG_Host_Init runs before vg_Netcode_Init in G_InitGame, so the
	 *   cup preset (which sets g_antiwarp) and the profile name are not
	 *   in place yet;
	 * - the engine runs GAME_INIT_FRAMES (6 x 100 ms) settle frames
	 *   inside SV_SpawnServer and only afterwards sets sv_cheats to 0
	 *   for a "map" command (sv_ccmds.c, SV_Map_f). Evaluating in a
	 *   settle frame produced a false "weak:sv_cheats" warning on every
	 *   map load of a correctly configured cup server (found on the rig).
	 * 1000 ms is past the 600 ms of settle frames with margin. */
	s_wg_int.nextCheck = level.time + 1000;
}

void WG_Int_Frame(int levelTime)
{
	if (levelTime < s_wg_int.nextCheck)
	{
		return;
	}
	s_wg_int.nextCheck = levelTime + WG_INT_INTERVAL;
	wg_IntUpdate();
}

void WG_Int_PrintStatus(void)
{
	int i;

	G_Printf("^7  Integrity:    %s%s\n", s_wg_int.value[0] == 'o' ? "^2" : "^3", s_wg_int.value);
	for (i = 0; i < WG_INT_NUM_RULES; i++)
	{
		G_Printf("^7    %-13s %d %s\n", s_wg_int_rules[i].cvar, s_wg_int.actual[i],
		         s_wg_int.actual[i] == s_wg_int_rules[i].want ? "^2ok" : va("^3(want %d)",
		                                                              s_wg_int_rules[i].want));
	}
}

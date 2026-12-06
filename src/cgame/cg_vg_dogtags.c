/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 *
 * VanguardMod is built on ETLegacy (https://www.etlegacy.com),
 * which is licensed under GPL-3.0-or-later.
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
 * cg_vg_dogtags.c — dog tags in the ET player stats, client side
 * (v0.15.0).
 *
 * Data path: the server sends "vgdt" next to every scoreboard update
 * (G_SendScore -> vg_FunDT_SendScores) and a " vgdt c d" tail on the
 * weapon-stats commands, both only while vg_fun_dogtags is on. The
 * SDK-free parsers live in bg_vg_dogtags.c (unit-tested, shared with
 * the server's builders).
 *
 * Display gate: CS_VG_FUN (vg_fun + vg_fun_dogtags, mirrored by
 * g_vanguard.c). The data alone is not enough: the counts from the last
 * vgdt stay in cgs after an admin switches the feature off, and the
 * column must disappear at once, not at the next map.
 *
 * Clean-room: our own design on top of the stock scoreboard/stats code.
 */

#include "cg_local.h"
#include "cg_vg_dogtags.h"
#include "../game/bg_vg_dogtags.h"

qboolean CG_VgDT_On(void)
{
	const char *cs = CG_ConfigString(CS_VG_FUN);

	/* An empty CS_VG_FUN = a server older than v0.7.2.5 or not a
	 * VanguardMod server at all: no dog tags. */
	if (!cs || !cs[0])
	{
		return qfalse;
	}
	return (Q_atoi(Info_ValueForKey(cs, "vg_fun")) != 0
	        && Q_atoi(Info_ValueForKey(cs, "vg_fun_dogtags")) != 0) ? qtrue : qfalse;
}

int CG_VgDT_ColumnWidth(void)
{
	return CG_VgDT_On() ? VG_DT_SB_COL_WIDTH : 0;
}

int CG_VgDT_Collected(int clientNum)
{
	if (clientNum < 0 || clientNum >= MAX_CLIENTS)
	{
		return 0;
	}
	return cgs.vgDogTags[clientNum];
}

qboolean CG_VgDT_ServerCommand(const char *cmd)
{
	if (Q_stricmp(cmd, VG_DTS_CMD) != 0)
	{
		return qfalse;
	}
	/* CG_Argv matches vg_dts_argfn (int -> const char *). A malformed
	 * command leaves all counts 0 (parser contract); report it in developer
	 * mode only - it can only come from a broken
	 * or foreign server, never from a player. */
	if (vg_DTS_ParseScoreCmd(CG_Argv, cgs.vgDogTags, cgs.vgDogTagsDenied, MAX_CLIENTS) < 0)
	{
		/* CG_DPrintf prints only with developer 1 */
		CG_DPrintf("^3VG_DogTag: malformed %s command ignored\n", VG_DTS_CMD);
	}
	return qtrue;
}

/**
 * @brief Shared part of both stats hooks: consume the tail at *iArg.
 * @return qtrue when a tail was there AND the feature is on (= show it)
 */
static qboolean CG_VgDT_ReadTail(int *iArg, int *collected, int *denied)
{
	if (!vg_DTS_ParseWsTail(CG_Argv, *iArg, collected, denied))
	{
		return qfalse;     /* stock command (feature off or a stock server) */
	}
	*iArg += 3;
	/* The tail can only come from a server with the feature on, but the
	 * command may have been sent just before an admin switched it off:
	 * the CS gate decides, like for the scoreboard column. */
	return CG_VgDT_On();
}

void CG_VgDT_GameStatsTail(int *iArg, char *out, int size)
{
	int collected, denied;

	out[0] = '\0';
	if (!CG_VgDT_ReadTail(iArg, &collected, &denied))
	{
		return;
	}
	/* Plain text like the panel's stock rows (they carry no colour
	 * codes, the panel colours them itself); its own msgid because the
	 * coloured console variant below is a different string. */
	Q_strncpyz(out, va(__("Dog tags: %3d    Denied: %3d"), collected, denied), size);   /* __() = CG_TranslateString, extractor form */
}

void CG_VgDT_WeaponStatsTail(unsigned int *iArg, void (*txt_dump)(const char *))
{
	int collected, denied;
	int arg = (int)*iArg;

	if (!CG_VgDT_ReadTail(&arg, &collected, &denied))
	{
		*iArg = (unsigned int)arg;
		return;
	}
	*iArg = (unsigned int)arg;
	/* Same layout as the stock "Kills:/Deaths:" block above it (label
	 * ^3, value ^7, three-digit fields). One sentence, translated as a
	 * whole (docs/I18N.md: German needs its own label widths). */
	txt_dump(va(__("^3Dog tags: ^7%3d   ^3Denied: ^7%3d\n"), collected, denied));   /* __() = CG_TranslateString, extractor form */
}

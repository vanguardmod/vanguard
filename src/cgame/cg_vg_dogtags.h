/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * cg_vg_dogtags.h — client half of "dog tags in the ET player stats"
 * (v0.15.0): scoreboard column, weapon-stats line. The end-of-match
 * award needs no code here (it rides on the stock award list, see
 * NUM_ENDGAME_AWARDS in cg_local.h). Wire formats: bg_vg_dogtags.h.
 */

#ifndef VANGUARD_CGAME_CG_VG_DOGTAGS_H
#define VANGUARD_CGAME_CG_VG_DOGTAGS_H

/** Width of the scoreboard column in virtual 640x480 pixels. Taken
 *  from the name column while the column is shown, so the team boards
 *  keep their stock width (two of them fill the screen side by side). */
#define VG_DT_SB_COL_WIDTH 24

/**
 * @brief Is the dog tag stats display on? CS_VG_FUN must say vg_fun != 0
 *        and vg_fun_dogtags != 0: a cup server or a fun server without
 *        the feature shows the stock scoreboard and stats.
 */
qboolean CG_VgDT_On(void);

/**
 * @brief Width the scoreboard column takes right now: VG_DT_SB_COL_WIDTH
 *        while CG_VgDT_On(), else 0 (stock layout).
 */
int CG_VgDT_ColumnWidth(void);

/** @brief Collected tags of a client this map (0 when unknown). */
int CG_VgDT_Collected(int clientNum);

/**
 * @brief Server command hook (CG_ServerCommand, before the hash switch):
 *        handles "vgdt".
 * @return qtrue if the command was ours
 */
qboolean CG_VgDT_ServerCommand(const char *cmd);

/**
 * @brief Weapon-stats hook (CG_parseWeaponStats_cmd, the "ws"/"wws" text
 *        dumps): reads the optional " vgdt <collected> <denied>" tail at
 *        argument *iArg and prints the dog tag line through txt_dump
 *        while the feature is on.
 */
void CG_VgDT_WeaponStatsTail(unsigned int *iArg, void (*txt_dump)(const char *));

/**
 * @brief +stats panel hook (CG_parseWeaponStatsGS_cmd, "gstats" ->
 *        CG_GameStatsDraw): reads the same tail at argument *iArg and
 *        fills out with the panel line, or "" (= no line drawn).
 */
void CG_VgDT_GameStatsTail(int *iArg, char *out, int size);

#endif /* VANGUARD_CGAME_CG_VG_DOGTAGS_H */

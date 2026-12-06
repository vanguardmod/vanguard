/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * cg_vg_hns.h — client half of fun-mode Hide 'n Seek (v0.16.0): the
 * seekers' blindfold, the round countdown / status line, the round
 * banner, the radar ping markers and the phase sounds. Everything is
 * drawn from the server's round state in CS_VG_FUN key "vgh"
 * (bg_vg_hns.c packs and unpacks it) and the "vghp" ping command.
 */

#ifndef VANGUARD_CGAME_CG_VG_HNS_H
#define VANGUARD_CGAME_CG_VG_HNS_H

/**
 * @brief Black screen for a seeker in the hide phase. Called at the
 *        start of CG_Draw2D (before the cg_draw2D 0 shortcut), so the
 *        HUD and the countdown are drawn on top of it.
 */
void CG_VG_Hns_DrawBlind(void);

/** @brief Countdown / status line / round banner / ping markers (CG_Draw2D). */
void CG_VG_Hns_Draw2D(void);

/** @brief Server command "vghp": radar ping points. qtrue = handled. */
qboolean CG_VG_Hns_ServerCommand(const char *cmd);

/** @brief Map start (CG_Init): forget pings and the last phase. */
void CG_VG_Hns_Reset(void);

#endif /* VANGUARD_CGAME_CG_VG_HNS_H */

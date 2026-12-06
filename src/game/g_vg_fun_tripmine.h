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
 * g_vg_fun_tripmine.h — qagame side of the fun-mode trip mine
 * (v0.15.0). Rules: bg_vg_tripmine.h; client: cg_vg_tripmine.c;
 * player docs: docs/VG_FUN_MODE.md "Trip mines".
 *
 * Every entry point is a no-op (or a refusal) in cup mode: the weapon
 * is only ever given by vg_FunTripmine_ClientThink, which asks the gate
 * first, and the same function strips it from anyone who may not hold
 * it (mode change, class change, switch turned off, weapon war).
 */

#ifndef VANGUARD_GAME_G_VG_FUN_TRIPMINE_H
#define VANGUARD_GAME_G_VG_FUN_TRIPMINE_H

struct gentity_s;

/** @brief Register the vg_fun_tripmines* cvars (from vg_Fun_Init). */
void vg_FunTripmine_RegisterCvars(void);

/** @brief Map start: asset summary into vg_fun_tripmines_assets, cache reset. */
void vg_FunTripmine_Init(void);

/**
 * @brief Per living client think (g_active.c, paused with the stock
 *        timers): give the trip mine to whoever may carry it, strip it
 *        from whoever may not. Two bit tests for everyone else.
 */
void vg_FunTripmine_ClientThink(struct gentity_s *ent);

/**
 * @brief weapFireTable fire function of WP_VG_TRIPMINE: place a mine on
 *        the wall in front of the player, or refuse with a translated
 *        reason and refund the charge pmove already took. Returns NULL
 *        always (nothing for Omni-bot's "projectile fired" event: the
 *        bot weapon list has no trip mine).
 */
struct gentity_s *vg_FunTripmine_Fire(struct gentity_s *ent);

/**
 * @brief Pliers on a trip mine (Weapon_Engineer). Owner and enemies
 *        make defuse progress, other teammates get a short notice.
 */
void vg_FunTripmine_Pliers(struct gentity_s *mine, struct gentity_s *ent);

/** @brief Does the engineer's cursor show the disarm hint for this mine? */
int vg_FunTripmine_ShowHint(struct gentity_s *mine, struct gentity_s *viewer);

/** @brief One frame of match pause: shift the mine's timers (g_main.c). */
void vg_FunTripmine_Paused(struct gentity_s *mine);

/**
 * @brief Client command `vg_tripmine`: cgame handles it when the player
 *        holds the mine (weapon select); it reaches the server only
 *        when he does not, so the server explains why.
 */
void vg_FunTripmine_Cmd(struct gentity_s *ent, unsigned int dwCommand, int value);

/** @brief vg_funinfo: append "trip mines (...)" when on. */
void vg_FunTripmine_AddInfo(char *buf, int size);

#endif /* VANGUARD_GAME_G_VG_FUN_TRIPMINE_H */

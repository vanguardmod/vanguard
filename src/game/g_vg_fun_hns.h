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
 * g_vg_fun_hns.h — qagame hooks of fun-mode Hide 'n Seek (v0.16.0).
 * Rules: bg_vg_hns.{c,h}; glue: g_vg_fun_hns.c; docs:
 * docs/VG_FUN_MODE.md "Hide 'n Seek". Every hook is a no-op (one
 * integer test) while the mode is off, so cup servers and fun servers
 * without vg_fun_hns run the stock code paths unchanged.
 */

#ifndef VANGUARD_GAME_G_VG_FUN_HNS_H
#define VANGUARD_GAME_G_VG_FUN_HNS_H

struct gentity_s;
struct gclient_s;
struct usercmd_s;

/** @brief Register the vg_fun_hns* cvars (vg_Fun_Init). */
void vg_FunHns_RegisterCvars(void);

/** @brief Map start: forget every round and player state. */
void vg_FunHns_Init(void);

/** @brief Once per server frame (G_RunFrame): rounds, timers, bots. */
void vg_FunHns_Frame(void);

/**
 * @brief ClientThink_real after the stock pm_type and ps.speed: freeze
 *        seekers in the hide phase, scale the speed by role.
 */
void vg_FunHns_PreMove(struct gentity_s *ent, struct usercmd_s *ucmd);

/**
 * @brief Respawn decision of a player in limbo (g_active.c).
 * @return VG_HNS_SPAWN_STOCK (-1), _BLOCK (0) or _NOW (1)
 */
int vg_FunHns_SpawnRule(struct gentity_s *ent);

/** @brief player_die: a hider's death starts "found", a seeker waits. */
void vg_FunHns_PlayerDie(struct gentity_s *self, struct gentity_s *attacker, int meansOfDeath);

/** @brief Slot freed (ClientDisconnect). */
void vg_FunHns_ClientDisconnect(int clientNum);

/**
 * @brief G_Damage between two players: 0 = block the hit, otherwise
 *        the stock rules continue.
 */
int vg_FunHns_DamageAllowed(struct gentity_s *targ, struct gentity_s *attacker);

/**
 * @brief SetWolfSpawnWeapons after the knife: the hider / seeker
 *        loadout. qtrue = handled, the caller returns.
 */
int vg_FunHns_SpawnWeapons(struct gclient_s *client);

/** @brief May this player pick up a weapon (hiders may not)? */
int vg_FunHns_CanPickupWeapon(struct gentity_s *ent);

/**
 * @brief Cmd_Team_f: a player's own team request. Returns 0 to refuse
 *        (the reason is printed), otherwise *team may have been changed
 *        (pick mode puts joiners where the round needs them).
 */
int vg_FunHns_TeamCommand(struct gentity_s *ent, int *team);

/**
 * @brief Snapshot filter: 0 = do not send entity entityNum to client
 *        clientNum (a hider to a blind seeker during the hide phase).
 */
int vg_FunHns_SnapshotVisible(int entityNum, int clientNum);

/**
 * @brief Map scripts' wm_endround / wm_setwinner: qtrue while a Hide 'n
 *        Seek game runs, so objectives cannot end the map early.
 */
int vg_FunHns_BlocksObjectiveEnd(void);

/** @brief The map timelimit was hit (CheckExitRules): close the round. */
void vg_FunHns_Timelimit(void);

/** @brief Append key "vgh" (packed round state) to CS_VG_FUN. */
void vg_FunHns_AppendConfigstring(char *info, int size);

/** @brief vg_funinfo: append "Hide 'n Seek (...)" when on. */
void vg_FunHns_AddInfo(char *buf, int size);

/** @brief !hns status lines (admin), one call per line index; NULL ends. */
const char *vg_FunHns_StatusLine(int i);

/** @brief !hns restart: abort the running round, a new one follows. */
int vg_FunHns_RestartRound(void);

#endif /* VANGUARD_GAME_G_VG_FUN_HNS_H */

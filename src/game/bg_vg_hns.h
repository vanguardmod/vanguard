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
 * bg_vg_hns.h — the SDK-free rules of the fun-mode "Hide 'n Seek"
 * (German "Verstecken", v0.16.0).
 *
 * The game in one paragraph
 * -------------------------
 * One team hides, the other seeks. A round starts with the HIDE phase:
 * the seekers are frozen and blind (black screen, and the server does
 * not even send them the hiders), the hiders run off with a knife. Then
 * the SEEK phase: the seekers hunt. A hider who dies is "found": with
 * infection on he joins the seekers, otherwise he watches until the
 * round ends. The round ends when every hider is found (seekers win) or
 * when the seek time runs out (the surviving hiders win). After a short
 * END pause the next round starts on the same map, until the map's
 * timelimit (or vg_fun_hns_maxrounds) ends the map as usual.
 *
 * Why an SDK-free core
 * --------------------
 * Every decision of the mode is arithmetic on a few integers: which
 * phase follows, who seeks next round, may this player respawn now, is
 * this hit allowed, how many survive-XP ticks are due, who wins the map.
 * Keeping them here lets tests/hns/test_vg_hns.c pin every rule with a
 * plain C90 compiler, and cgame decodes the round state with the very
 * same packer the server uses (bg_ files are compiled into both).
 *
 * Clean-room note: Hide 'n Seek existed as a variant of other ET mods.
 * Nothing of them was looked at (no code, configs, scripts or texts);
 * the rules below come from the general playground game and the
 * community's one-line wish ("Can you incorporate Hide 'n Seek as an
 * option too?"). Numbers are our own and documented with the table in
 * bg_vg_hns.c.
 */

#ifndef VANGUARD_GAME_BG_VG_HNS_H
#define VANGUARD_GAME_BG_VG_HNS_H

/* ------------------------------------------------------------------ */
/* Settings                                                           */
/* ------------------------------------------------------------------ */

/**
 * The numeric tunables, in the order of the settings table
 * (bg_vg_hns.c). Only append: the order is the order of the docs table
 * and of vg_status. The three text settings (the two loadout words and
 * the taunt sound) are separate, see VG_HNS_CVAR_* below.
 */
typedef enum
{
	VG_HNS_ON = 0,          /* vg_fun_hns: 0 off, 1 on                             */
	VG_HNS_HIDETIME,        /* vg_fun_hns_hidetime: seconds of the hide phase       */
	VG_HNS_SEEKTIME,        /* vg_fun_hns_seektime: seconds of the seek phase       */
	VG_HNS_ENDTIME,         /* vg_fun_hns_endtime: seconds between two rounds       */
	VG_HNS_MAXROUNDS,       /* vg_fun_hns_maxrounds: end the map after N rounds     */
	VG_HNS_MINPLAYERS,      /* vg_fun_hns_minplayers: players needed for a round    */
	VG_HNS_SEEKERS,         /* vg_fun_hns_seekers: 0 team mode, N picked seekers    */
	VG_HNS_SEEKERTEAM,      /* vg_fun_hns_seekerteam: 1 Axis, 2 Allies seek         */
	VG_HNS_SWAP,            /* vg_fun_hns_swap: the seeking team alternates         */
	VG_HNS_INFECT,          /* vg_fun_hns_infect: found hiders become seekers       */
	VG_HNS_FOUND_DELAY,     /* vg_fun_hns_found_delay: ms from death to "found"     */
	VG_HNS_SEEKER_RESPAWN,  /* vg_fun_hns_seeker_respawn: ms a dead seeker waits    */
	VG_HNS_BLIND,           /* vg_fun_hns_blind: seekers see nothing while hiding   */
	VG_HNS_HIDER_SPEED,     /* vg_fun_hns_hider_speed: percent of the normal speed  */
	VG_HNS_SEEKER_SPEED,    /* vg_fun_hns_seeker_speed: percent of the normal speed */
	VG_HNS_HIDER_TOOLS,     /* vg_fun_hns_hider_tools: hiders keep class tools      */
	VG_HNS_TAUNT,           /* vg_fun_hns_taunt: bitmask 1 sound, 2 radar ping      */
	VG_HNS_TAUNT_INTERVAL,  /* vg_fun_hns_taunt_interval: seconds between taunts    */
	VG_HNS_TAUNT_START,     /* vg_fun_hns_taunt_start: seconds of seeking before    */
	VG_HNS_PING_TIME,       /* vg_fun_hns_ping_time: ms a radar ping stays visible  */
	VG_HNS_XP_FIND,         /* vg_fun_hns_xp_find: XP per found hider               */
	VG_HNS_XP_SURVIVE,      /* vg_fun_hns_xp_survive: XP per survived interval      */
	VG_HNS_SURVIVE_INTERVAL,/* vg_fun_hns_survive_interval: seconds per interval    */
	VG_HNS_XP_ROUND,        /* vg_fun_hns_xp_round: XP for surviving the round      */
	VG_HNS_XP_SEEKWIN,      /* vg_fun_hns_xp_seekwin: XP per seeker when all found  */
	VG_HNS_BOTS,            /* vg_fun_hns_bots: 0 kick, 1 seekers only, 2 both      */
	VG_HNS_NUM_SETTINGS
} vg_hns_setting_t;

/** The text settings (registered by the game next to the table). */
#define VG_HNS_CVAR_HIDER_WEAPON   "vg_fun_hns_hider_weapon"
#define VG_HNS_CVAR_SEEKER_WEAPON  "vg_fun_hns_seeker_weapon"
#define VG_HNS_CVAR_TAUNT_SOUND    "vg_fun_hns_taunt_sound"
#define VG_HNS_DEF_HIDER_WEAPON    "knife"
#define VG_HNS_DEF_SEEKER_WEAPON   "class"
/* A stock W:ET sound (pak0.pk3) every client has: a rooster is loud,
 * unmistakably "here I am" and funny, which is what a taunt is for. */
#define VG_HNS_DEF_TAUNT_SOUND     "sound/world/rooster.wav"

/**
 * @brief One numeric tunable: cvar, default string and allowed range.
 */
typedef struct
{
	const char *cvar;
	const char *def;
	int min;
	int max;
} vg_hns_setting_def_t;

/** @brief Row i of the settings table, NULL out of range. */
const vg_hns_setting_def_t *vg_HNS_Setting(int i);

/** @brief Clamp a raw value of setting i into its range (0 for a bad i). */
int vg_HNS_Clamp(int i, int value);

/* ------------------------------------------------------------------ */
/* Loadouts                                                           */
/* ------------------------------------------------------------------ */

#define VG_HNS_LO_CLASS  0   /* the normal loadout of the class (a running weapon war included) */
#define VG_HNS_LO_WAR    1   /* the loadout of a weapon-war mode (*warMode)                       */

/**
 * @brief Parse a loadout word: "class" (also "" / "default" / "stock")
 *        or any weapon-war mode word of bg_vg_funwar.c ("knife",
 *        "smg", ...). An unknown word or "off" yields fallbackWar
 *        (VG_HNS_LO_WAR) when fallbackWar > 0, else VG_HNS_LO_CLASS, so a
 *        typo never hands a hider a machine gun.
 * @param known  set to 1 when the word was recognised (may be NULL)
 */
int vg_HNS_Loadout(const char *word, int fallbackWar, int *warMode, int *known);

/* ------------------------------------------------------------------ */
/* Round state machine                                                */
/* ------------------------------------------------------------------ */

typedef enum
{
	VG_HNS_PH_OFF = 0,  /* mode off, warmup, intermission or LMS        */
	VG_HNS_PH_WAIT,     /* on, but not enough players for a round      */
	VG_HNS_PH_PREP,     /* countdown before the first round            */
	VG_HNS_PH_HIDE,     /* hiders hide, seekers frozen and blind       */
	VG_HNS_PH_SEEK,     /* seekers hunt                                */
	VG_HNS_PH_END,      /* round over, banner, next round soon         */
	VG_HNS_PH_COUNT
} vg_hns_phase_t;

/* Winner of a round. */
#define VG_HNS_WIN_NONE     0
#define VG_HNS_WIN_HIDERS   1
#define VG_HNS_WIN_SEEKERS  2

/* Why a round ended. */
#define VG_HNS_R_NONE      0
#define VG_HNS_R_TIME      1   /* seek time over, hiders survived         */
#define VG_HNS_R_ALLFOUND  2   /* every hider found                       */
#define VG_HNS_R_ABORT     3   /* players left / mode switched off        */
#define VG_HNS_R_MAPTIME   4   /* the map's timelimit hit during seeking  */

/* Events returned by vg_HNS_Step (bitmask): what the game has to do. */
#define VG_HNS_EV_ROUND_START  1   /* assign teams, respawn everybody            */
#define VG_HNS_EV_SEEK_START   2   /* release the seekers                        */
#define VG_HNS_EV_ROUND_END    4   /* winner/reason are set: score, announce     */
#define VG_HNS_EV_STOP         8   /* left the mode: restore teams, respawn      */
#define VG_HNS_EV_MAPEND      16   /* vg_fun_hns_maxrounds reached: end the map  */
#define VG_HNS_EV_WAIT        32   /* entered WAIT (announce "waiting")          */
#define VG_HNS_EV_BEGIN       64   /* left OFF: the mode just became active      */

/**
 * @brief The round state (one per server, file-static in the game).
 */
typedef struct
{
	int phase;        /* vg_hns_phase_t                                   */
	int phaseStart;   /* level time the phase began                       */
	int phaseEnd;     /* level time the phase ends (0 = open-ended)       */
	int round;        /* rounds started on this map (1 = the first)        */
	int seekTeam;     /* 1 Axis, 2 Allies: the seeking team this round    */
	int winner;       /* VG_HNS_WIN_* of the last finished round          */
	int reason;       /* VG_HNS_R_* of the last finished round            */
} vg_hns_round_t;

/**
 * @brief What the game tells the state machine every frame.
 */
typedef struct
{
	int now;          /* level time (ms)                                  */
	int active;       /* fun mode && vg_fun_hns && GS_PLAYING && not LMS  */
	int canStart;     /* a round could start now: enough players and at
	                   * least one hider and one seeker after assignment  */
	int hiders;       /* hiders still in the round (alive or not yet
	                   * "found"); only read in HIDE / SEEK               */
	int seekers;      /* players on the seeking team; HIDE / SEEK only    */
	int hideMs;       /* vg_fun_hns_hidetime * 1000                      */
	int seekMs;       /* vg_fun_hns_seektime * 1000                      */
	int endMs;        /* vg_fun_hns_endtime * 1000                       */
	int maxRounds;    /* vg_fun_hns_maxrounds (0 = no limit)             */
	int baseSeekTeam; /* vg_fun_hns_seekerteam                           */
	int swap;         /* vg_fun_hns_swap                                 */
} vg_hns_in_t;

/** @brief A fresh state (phase OFF, round 0). */
void vg_HNS_Reset(vg_hns_round_t *r);

/**
 * @brief Advance the state by one frame. Returns the VG_HNS_EV_* bits of
 *        what happened; the caller performs them in the order
 *        BEGIN, ROUND_END, STOP, MAPEND, WAIT, ROUND_START, SEEK_START
 *        (a round that ends because the mode stops is scored before
 *        the teams are restored).
 */
int vg_HNS_Step(vg_hns_round_t *r, const vg_hns_in_t *in);

/**
 * @brief End the running round from outside (map timelimit hit). In
 *        SEEK the hiders win (VG_HNS_R_MAPTIME), in HIDE the round is
 *        aborted. Returns VG_HNS_EV_ROUND_END or 0 when no round runs.
 */
int vg_HNS_EndNow(vg_hns_round_t *r, int now);

/**
 * @brief The seeking team of round `round` (1-based): the base team, or
 *        with swap the base team in odd and the other team in even
 *        rounds. Teams are 1 Axis / 2 Allies; a bad base counts as 1.
 */
int vg_HNS_SeekTeamForRound(int baseTeam, int swap, int round);

/* ------------------------------------------------------------------ */
/* Team assignment                                                    */
/* ------------------------------------------------------------------ */

/**
 * @brief A player that takes part in the next round.
 */
typedef struct
{
	int isBot;        /* Omni-bot                                         */
	int team;         /* current team, 1 Axis / 2 Allies                   */
	int timesSeeker;  /* rounds this player already sought on this map    */
	int tiebreak;     /* random number: breaks ties fairly                */
} vg_hns_cand_t;

/**
 * @brief Decide the teams of the next round.
 * @param c        the players (bots already kicked in bots mode 0)
 * @param n        how many
 * @param seekers  vg_fun_hns_seekers: 0 = team mode (everybody keeps his
 *                 team, the seeking team seeks), N = pick mode (N players
 *                 seek, chosen by fewest rounds as seeker so far, the
 *                 rest hides; at least one hider is always kept)
 * @param seekTeam 1 / 2: the seeking team of this round
 * @param botsMode vg_fun_hns_bots: 1 = bots always seek (and count
 *                 towards N), 0 / 2 = bots are players like everybody
 * @param outTeam  per player: the team for the round (1 / 2)
 * @param outHiders / outSeekers  counts (may be NULL)
 * @return 1 when the round can be played (>= 1 hider and >= 1 seeker)
 */
int vg_HNS_Assign(const vg_hns_cand_t *c, int n, int seekers, int seekTeam, int botsMode,
                  int *outTeam, int *outHiders, int *outSeekers);

/** @brief The other team (1 <-> 2). */
int vg_HNS_OtherTeam(int team);

/* ------------------------------------------------------------------ */
/* Per-player rules                                                   */
/* ------------------------------------------------------------------ */

#define VG_HNS_ROLE_NONE    0   /* spectator / not in the round */
#define VG_HNS_ROLE_HIDER   1
#define VG_HNS_ROLE_SEEKER  2

#define VG_HNS_SPAWN_STOCK  (-1)  /* no opinion: the stock reinforcement rule */
#define VG_HNS_SPAWN_BLOCK  0     /* stay in limbo                            */
#define VG_HNS_SPAWN_NOW    1     /* respawn at once                          */

/**
 * @brief May a player in limbo respawn?
 * @param found    a hider who was found this round (spectate variant)
 * @param deadMs   ms since the player died / entered limbo
 */
int vg_HNS_SpawnRule(int phase, int role, int found, int deadMs, int seekerRespawnMs);

/**
 * @brief Is a hit of one player on another allowed?
 * @return 1 allowed, 0 blocked, -1 no opinion (stock rules, e.g. warmup)
 *         Blocked: every hit between players while the seekers are
 *         frozen (HIDE) and after the round (END); hits on teammates
 *         while seeking (friendly fire is off during a round, whatever
 *         g_friendlyFire says, without touching the cvar).
 */
int vg_HNS_DamageRule(int phase, int sameTeam);

/** @brief Are the seekers frozen right now? */
int vg_HNS_SeekersFrozen(int phase);

/** @brief Are the seekers blind right now (frozen phase and the switch)? */
int vg_HNS_SeekersBlind(int phase, int blindSetting);

/**
 * @brief How many interval ticks have passed: the first at
 *        start + first, then every interval. 0 before the first tick
 *        or with a bad interval. Used for the survive XP (first =
 *        interval) and the taunts (first = vg_fun_hns_taunt_start).
 */
int vg_HNS_Ticks(int start, int now, int first, int interval);

/**
 * @brief Map winner from the round wins of each team (for
 *        CS_MULTI_MAPWINNER "w"): 0 Axis, 1 Allies, -2 = tied (the game
 *        then leaves the map's own winner alone: "w" -1 would mean a
 *        tie to ETLegacy, which blocks the timelimit exit).
 */
int vg_HNS_MapWinner(int axisWins, int alliesWins);

/**
 * @brief Speed in percent for a role (100 = unchanged; spectators and
 *        everybody outside a round get 100).
 */
int vg_HNS_SpeedPercent(int phase, int role, int hiderSpeed, int seekerSpeed);

/* ------------------------------------------------------------------ */
/* Round state for cgame (configstring CS_VG_FUN, key "vgh")           */
/* ------------------------------------------------------------------ */

/** The configstring key of the packed round state. */
#define VG_HNS_CS_KEY "vgh"

/**
 * @brief Everything cgame needs to draw the countdown, the blindfold and
 *        the round banner. Times are level times (cg.time runs on the
 *        same clock).
 */
typedef struct
{
	int phase;        /* vg_hns_phase_t                                  */
	int round;
	int phaseEnd;     /* level time the phase ends                       */
	int seekTeam;     /* 1 Axis / 2 Allies                               */
	int hiders;       /* hiders still in the round                       */
	int hidersTotal;  /* hiders at the start of the round                */
	int winner;       /* VG_HNS_WIN_* (END phase)                        */
	int reason;       /* VG_HNS_R_*   (END phase)                        */
	int blind;        /* seekers are blindfolded in HIDE                  */
	int infect;       /* found hiders become seekers                     */
} vg_hns_cs_t;

/**
 * @brief Pack the state into out (an info-string value: digits and
 *        spaces only). Returns strlen(out), or 0 when it did not fit.
 */
int vg_HNS_PackCS(char *out, int size, const vg_hns_cs_t *s);

/**
 * @brief Unpack a value made by vg_HNS_PackCS. Every field is range-
 *        checked; a malformed or out-of-range value gives an all-zero
 *        state (phase OFF) and returns 0, a good one returns 1. cgame
 *        thus never draws a countdown from garbage.
 */
int vg_HNS_UnpackCS(const char *in, vg_hns_cs_t *s);

#endif /* VANGUARD_GAME_BG_VG_HNS_H */

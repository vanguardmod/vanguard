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
 * g_vg_banner_core.h — the SDK-free core of the server banners
 * (v0.16.0, rotating server messages; design: docs/ADMIN.md "Server
 * banners").
 *
 * What a banner is: one admin-written line (ET colour codes allowed,
 * an optional German variant next to the English text) that the server
 * shows every vg_banners_interval seconds in one of five places of the
 * player's screen, optionally only while some conditions hold (player
 * count, game phase, cup/fun mode, team).
 *
 * Why a separate core, like g_vg_admin_core.c: everything that DECIDES
 * something — the file format, the placeholder expansion, the
 * conditions, which banner comes next, how an edit changes the list —
 * lives here without any game header, so tests/banners/test_vg_banner.c
 * compiles it alone (C90, -pedantic -Werror) and pins it. The game glue
 * (g_vg_banner.c) only reads cvars, does file I/O, prints and runs the
 * !banner command.
 *
 * Own design, written from scratch for VanguardMod on stock ETLegacy
 * print targets (cgame cg_servercmds.c): no code, configuration or
 * text of another mod's banner feature was looked at or used.
 *
 * Only <string.h> is used (no snprintf, no <ctype.h>, no malloc), like
 * the admin core. Every buffer size is a parameter; every function
 * NUL-terminates what it writes.
 */

#ifndef VANGUARD_GAME_G_VG_BANNER_CORE_H
#define VANGUARD_GAME_G_VG_BANNER_CORE_H

/* ------------------------------------------------------------------ */
/* Limits                                                              */
/* ------------------------------------------------------------------ */

/* At most this many banners. A rotation of 32 lines at the minimum
 * interval already repeats only every 5 minutes; more would only make
 * the admin GUI list long. The whole list is a fixed static block
 * (~13 KB, the game module has no heap). */
#define VG_BANNER_MAX          32

/* One banner text, colour codes included, plus the NUL. 200 because
 * the admin GUI sends both texts of a banner in ONE "!banner set"
 * command, and the admin command line is at most 511 bytes
 * (VG_ADMIN_LINE_MAX): 2 x 200 + quotes + the numeric fields fits.
 * It is also about the most a top banner or a centre print can show. */
#define VG_BANNER_TEXT_MAX     201

/* Rotation interval bounds in seconds (vg_banners_interval is clamped
 * to them): below 10 s banners turn into spam, above an hour nobody
 * would ever see the rotation. */
#define VG_BANNER_INTERVAL_MIN 10
#define VG_BANNER_INTERVAL_MAX 3600

/* Highest player count a condition may name (= MAX_CLIENTS). */
#define VG_BANNER_PLAYERS_MAX  64

/* ------------------------------------------------------------------ */
/* Positions and conditions                                            */
/* ------------------------------------------------------------------ */

/* Where a banner is shown. The values are the protocol numbers of the
 * admin GUI and the order of its selector; the file stores the names.
 * Each maps to a stock ETLegacy 2.83 print target (cgame
 * cg_servercmds.c) — see vg_Banner_PosCommand. */
typedef enum
{
	VG_BPOS_CHAT = 0,   /* "chat": the chat area, like an announcement   */
	VG_BPOS_CENTER,     /* "cp": centre print in the middle of the screen */
	VG_BPOS_TOP,        /* "bp": ETL's banner print at the top           */
	VG_BPOS_POPUP,      /* "cpm": the popup/notify messages, left side   */
	VG_BPOS_CONSOLE,    /* "vgcon": console only (VanguardMod cgame)     */
	VG_BPOS_COUNT
} vg_banner_pos_t;

/* Game phase condition. */
typedef enum
{
	VG_BPHASE_ANY = 0,
	VG_BPHASE_WARMUP,        /* waiting for players, warmup, countdown  */
	VG_BPHASE_MATCH,         /* the round is running                    */
	VG_BPHASE_INTERMISSION,  /* the score screen after a map            */
	VG_BPHASE_COUNT
} vg_banner_phase_t;

/* Server mode condition: cup (vg_fun 0) or fun (vg_fun 1). */
typedef enum
{
	VG_BMODE_ANY = 0,
	VG_BMODE_CUP,
	VG_BMODE_FUN,
	VG_BMODE_COUNT
} vg_banner_mode_t;

/* Team condition. Unlike the others it is checked per player: a team
 * banner is only sent to the members of that team. */
typedef enum
{
	VG_BTEAM_ANY = 0,
	VG_BTEAM_AXIS,
	VG_BTEAM_ALLIES,
	VG_BTEAM_SPECTATORS,
	VG_BTEAM_COUNT
} vg_banner_team_t;

/* One banner. minPlayers/maxPlayers 0 = no limit (the human and bot
 * players on Axis or Allies are counted, spectators are not). */
typedef struct
{
	int  enabled;
	int  pos;                            /* vg_banner_pos_t            */
	int  phase;                          /* vg_banner_phase_t          */
	int  mode;                           /* vg_banner_mode_t           */
	int  team;                           /* vg_banner_team_t           */
	int  minPlayers;
	int  maxPlayers;
	char text[VG_BANNER_TEXT_MAX];       /* English (always shown if no
	                                      * German text, or for clients
	                                      * that are not German)       */
	char textDe[VG_BANNER_TEXT_MAX];     /* optional German variant    */
} vg_banner_t;

typedef struct
{
	vg_banner_t b[VG_BANNER_MAX];
	int         num;
} vg_banner_list_t;

/** @brief File/command name of a position ("chat", "center", "top",
 *         "popup", "console"), or "?" for an invalid value. */
const char *vg_Banner_PosName(int pos);

/**
 * @brief Position for a word, case-insensitive: the names above plus
 *        the ETL command names as aliases ("cp", "bp", "cpm", "print")
 *        and "centre"/"banner"/"notify". -1 if unknown.
 */
int vg_Banner_PosByName(const char *name);

/** @brief The stock server command a position uses ("chat", "cp",
 *         "bp", "cpm", "vgcon"), or NULL. */
const char *vg_Banner_PosCommand(int pos);

/** @brief Names of phase/mode/team values ("any", ...), "?" if bad. */
const char *vg_Banner_PhaseName(int phase);
const char *vg_Banner_ModeName(int mode);
const char *vg_Banner_TeamName(int team);

/** @brief Value for a word (case-insensitive), -1 if unknown. Phase
 *         also accepts "playing"; team "red"/"blue"/"spec"/"r"/"b"/"s". */
int vg_Banner_PhaseByName(const char *name);
int vg_Banner_ModeByName(const char *name);
int vg_Banner_TeamByName(const char *name);

/* ------------------------------------------------------------------ */
/* Text                                                                */
/* ------------------------------------------------------------------ */

/**
 * @brief Make an admin-written banner text safe for every place it can
 *        go: a "key = value" line of the file, a quoted server command
 *        and the admin log. '"' becomes '\'', '\\' becomes '/', every
 *        control byte (also the vg_Tr framing bytes 0x1d-0x1f, so a
 *        text can never fake a translation segment) becomes a blank;
 *        leading and trailing blanks go. Colour codes stay. The result
 *        is cut to size-1 bytes but never between '^' and its colour
 *        character.
 * @return length of out
 */
int vg_Banner_CleanText(const char *in, char *out, int size);

/* The values the placeholders stand for, filled by the glue before
 * every banner. NULL strings count as "". */
typedef struct
{
	const char *hostname;    /* {hostname}   sv_hostname                */
	const char *map;         /* {map}        the running map            */
	const char *nextmap;     /* {nextmap}    see vg_Banner_NextMap      */
	const char *version;     /* {version}    the mod version            */
	const char *time;        /* {time}       server time "HH:MM" (UTC)  */
	int        players;      /* {players}    players on Axis/Allies     */
	int        maxplayers;   /* {maxplayers} sv_maxclients minus private */
} vg_banner_vars_t;

/**
 * @brief Expand the placeholders of a banner text. Known names
 *        (case-insensitive): {hostname} {map} {nextmap} {players}
 *        {maxplayers} {version} {time}. "{{" writes a literal '{'.
 *        Anything else in braces is copied unchanged, so a typo stays
 *        visible to the admin instead of silently vanishing. The
 *        result is cleaned again (vg_Banner_CleanText): hostname and
 *        map come from cvars and must not inject a quote.
 * @return length of out
 */
int vg_Banner_Expand(const char *in, const vg_banner_vars_t *v, char *out, int size);

/**
 * @brief The map name a "nextmap" rotation cvar leads to.
 *
 * ET map rotations are chains of cvars: nextmap = "vstr m2",
 * m2 = "map battery; set nextmap vstr m3". This follows up to 8
 * "vstr <cvar>" hops through lookup() and returns the word after the
 * first "map" or "devmap" command. Campaign servers and anything else
 * give "" (the glue then shows "-").
 *
 * @param lookup returns a cvar's value ("" if unset); never NULL
 * @param ctx    passed to lookup
 */
typedef const char *(*vg_banner_lookup_fn)(void *ctx, const char *cvarName);
void vg_Banner_NextMap(const char *nextmapValue, vg_banner_lookup_fn lookup, void *ctx, char *out, int size);

/* ------------------------------------------------------------------ */
/* Conditions and rotation                                             */
/* ------------------------------------------------------------------ */

/* The server state the conditions are checked against. */
typedef struct
{
	int players;   /* players on Axis/Allies (bots included)           */
	int phase;     /* VG_BPHASE_WARMUP, _MATCH or _INTERMISSION         */
	int fun;       /* 1 = vg_fun 1 (fun mode), 0 = cup                  */
} vg_banner_state_t;

/**
 * @brief Whether a banner may be shown now (enabled, player limits,
 *        phase, mode). The team condition is NOT part of this: it is
 *        per player (vg_Banner_TeamMatches).
 */
int vg_Banner_Matches(const vg_banner_t *b, const vg_banner_state_t *s);

/**
 * @brief Whether a player of a team (VG_BTEAM_AXIS / _ALLIES /
 *        _SPECTATORS) gets a banner with b->team.
 */
int vg_Banner_TeamMatches(const vg_banner_t *b, int playerTeam);

/**
 * @brief Pick the next banner to show.
 *
 * Sequential (random = 0): the first matching banner after `last`
 * (wrapping around; last = -1 starts at the top). Random: one of the
 * matching banners, chosen with the small LCG in *seed, and never the
 * same as `last` when another one matches — "random" that repeats a
 * line twice in a row reads like a bug to players.
 *
 * @param seed state of the generator (any value; updated)
 * @return the index, or -1 if no banner matches
 */
int vg_Banner_Next(const vg_banner_list_t *l, const vg_banner_state_t *s, int last, int random, unsigned int *seed);

/* ------------------------------------------------------------------ */
/* Editing                                                             */
/* ------------------------------------------------------------------ */

/** @brief A banner with the defaults (enabled, chat, no conditions). */
void vg_Banner_Default(vg_banner_t *b);

/**
 * @brief Check and normalise one banner: enums in range, player limits
 *        0..VG_BANNER_PLAYERS_MAX (max 0 or >= min), texts cleaned.
 * @return 1 if usable (non-empty English text), 0 if not
 */
int vg_Banner_Validate(vg_banner_t *b);

/** @brief Append a banner (validated). @return its index or -1 (full
 *         or invalid). */
int vg_Banner_Add(vg_banner_list_t *l, const vg_banner_t *b);

/** @brief Replace banner i (validated). @return 0 or -1. */
int vg_Banner_Replace(vg_banner_list_t *l, int i, const vg_banner_t *b);

/** @brief Remove banner i (the order of the rest is kept). @return 0/-1. */
int vg_Banner_Delete(vg_banner_list_t *l, int i);

/**
 * @brief Move banner `from` to position `to` (both 0-based; the ones
 *        in between shift by one). @return 0 or -1 (out of range).
 */
int vg_Banner_Move(vg_banner_list_t *l, int from, int to);

/* ------------------------------------------------------------------ */
/* File format ("# vg_banners 1")                                      */
/* ------------------------------------------------------------------ */

/*
 * The same INI-like text format as the admin files, so server owners
 * and the config builder can write it by hand:
 *
 *     # vg_banners 1
 *     [banner]
 *     enabled = 1
 *     position = top
 *     text = ^7Welcome to {hostname}^7!
 *     text_de = ^7Willkommen auf {hostname}^7!
 *     phase = any
 *     mode = any
 *     team = any
 *     minplayers = 0
 *     maxplayers = 0
 *
 * Only "text" is required. Unknown sections and keys are skipped
 * (forward compatible), an invalid record is dropped and counted, the
 * rest still loads — exactly the admin parser's rules.
 */

typedef struct
{
	int         open;          /* a [banner] record is being collected */
	int         inBanner;      /* current section is [banner]          */
	vg_banner_t cur;
	int         lineNo;
	int         errors;
	char        firstError[128];
} vg_banner_parser_t;

void vg_Banner_ParseBegin(vg_banner_list_t *l, vg_banner_parser_t *p);
void vg_Banner_ParseLine(vg_banner_list_t *l, vg_banner_parser_t *p, const char *line);
void vg_Banner_ParseEnd(vg_banner_list_t *l, vg_banner_parser_t *p);

/** @brief Parse a whole text (lines split at '\n'). @return errors. */
int vg_Banner_ParseText(vg_banner_list_t *l, const char *text, vg_banner_parser_t *p);

/* Writer callback: one complete line including '\n' per call. */
typedef void (*vg_banner_writefn_t)(void *ctx, const char *line);

/** @brief Write the list in the format above. */
void vg_Banner_Write(const vg_banner_list_t *l, vg_banner_writefn_t fn, void *ctx);

#endif /* VANGUARD_GAME_G_VG_BANNER_CORE_H */

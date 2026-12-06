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
 * g_vg_admin_core.h — the SDK-free core of the VanguardMod admin system
 * (design: docs/ADMIN.md).
 *
 * Why a separate core: everything that decides something — who may run
 * which command, who may target whom, how a duration or a flag string
 * is read, which player a name refers to, how user text is made safe,
 * and how the two text files are parsed and written — lives here,
 * without any game header. tests/admin/test_vg_admin.c compiles this
 * file alone (C90, -pedantic -Werror) and pins all of it, the same way
 * tests/vg_link pins the /vg_link core. g_vg_admin.c and
 * g_vg_admin_cmds.c are only the game glue (cvars, file I/O, clients,
 * the commands themselves).
 *
 * Only <string.h> is used: no snprintf (not C90), no locale-dependent
 * <ctype.h> (the formats are defined on ASCII), no malloc (the game
 * module has none). Every buffer size is a parameter; every function
 * NUL-terminates what it writes.
 */

#ifndef VANGUARD_GAME_G_VG_ADMIN_CORE_H
#define VANGUARD_GAME_G_VG_ADMIN_CORE_H

/* ------------------------------------------------------------------ */
/* Sizes and limits                                                    */
/* ------------------------------------------------------------------ */

#define VG_ADMIN_ID_LEN          64   /* guid_sha256: lower-case hex      */
#define VG_ADMIN_SHORTID_LEN     8    /* short id shown in game / logs    */
#define VG_ADMIN_NAME_MAX        36   /* player names: 35 chars + NUL,
	                               * = MAX_NAME_LENGTH of the game     */
#define VG_ADMIN_REASON_MAX      128  /* reasons: 127 chars + NUL         */
#define VG_ADMIN_LEVELNAME_MAX   40
#define VG_ADMIN_GREETING_MAX    128
#define VG_ADMIN_FLAGS_MAX       256  /* raw "flags =" text of a level    */

/* Record limits per file. Chosen so the whole database is a fixed
 * static block of well under 1 MiB (the game module has no heap) while
 * being far above what a community server accumulates; when a table
 * is full the add fails with a message instead of overwriting. */
#define VG_ADMIN_MAX_LEVELS      32
#define VG_ADMIN_MAX_ADMINS      1024
#define VG_ADMIN_MAX_BANS        1024
#define VG_ADMIN_MAX_MUTES       256
#define VG_ADMIN_MAX_WARNS       1024

/* Name history (phase 2): one record per identity that was ever seen
 * on this server, with its most recent names. 2048 records of 6
 * aliases are about 0.6 MiB — enough for months of a busy public
 * server once vg_admin_historyexpire drops visitors who did not come
 * back. When the table is full the record seen longest ago is
 * replaced (history is advisory; a new visitor matters more than the
 * oldest one). VG_ADMIN_MAX_ALIASES names per identity: the newest
 * first, the oldest falls off. */
#define VG_ADMIN_MAX_PLAYERS     2048
#define VG_ADMIN_MAX_ALIASES     6

/* Minimum number of hex characters for a "#id" target that is not
 * connected (offline !ban, !finger, !seen). Online targets accept 4
 * (the connected set is small); for the whole history a prefix must
 * be as long as the short id shown everywhere, so a typo cannot hit
 * some other stored player by accident. */
#define VG_ADMIN_OFFLINE_ID_MIN  VG_ADMIN_SHORTID_LEN

/* The console/rcon acts above every level. INT_MAX is not used so
 * that "level + 1" style arithmetic in callers can never overflow. */
#define VG_ADMIN_CONSOLE_LEVEL   1000000000
/* Highest level number a levels file may define. */
#define VG_ADMIN_LEVEL_MAX       999999

/* Longest accepted duration: 10 years. Anything longer is meant as
 * "permanent" and should say so ("perm"). Times are Unix seconds in an
 * int, like the engine's trap_RealTime; created + duration is clamped
 * by the caller so it cannot overflow (see vg_Admin_ExpiryFrom in the
 * glue). */
#define VG_ADMIN_DURATION_MAX    (10 * 365 * 24 * 3600)

/* Command line tokenizer limits. */
#define VG_ADMIN_MAX_ARGS        16
#define VG_ADMIN_ARG_MAX         256
#define VG_ADMIN_LINE_MAX        512

/* Rate limit: VG_ADMIN_RATE_COUNT commands per VG_ADMIN_RATE_WINDOW_MS
 * per player. Generous for real admin work (a burst of kicks), tight
 * enough that a script cannot flood the log, the database writes or
 * the other players' consoles. */
#define VG_ADMIN_RATE_COUNT      5
#define VG_ADMIN_RATE_WINDOW_MS  10000

/* ------------------------------------------------------------------ */
/* Permissions                                                         */
/* ------------------------------------------------------------------ */

/* One permission per command (a few commands share one, e.g. mute and
 * unmute), plus PERMBAN and IMMUNE, which are not commands. The order
 * is the order of !levinfo output and of the table in docs/ADMIN.md;
 * append new permissions at the end of the command block — the files
 * store names, not numbers, so the order is not a file format. */
typedef enum
{
	VG_PERM_HELP = 0,
	VG_PERM_ADMINTEST,
	VG_PERM_TIME,
	VG_PERM_LISTPLAYERS,
	VG_PERM_KICK,
	VG_PERM_BAN,
	VG_PERM_PERMBAN,
	VG_PERM_UNBAN,
	VG_PERM_SHOWBANS,
	VG_PERM_MUTE,
	VG_PERM_WARN,
	VG_PERM_PUT,
	VG_PERM_SPEC999,
	VG_PERM_SETLEVEL,
	VG_PERM_LEVLIST,
	VG_PERM_READCONFIG,
	VG_PERM_LOCK,
	VG_PERM_SHUFFLE,
	VG_PERM_SWAP,
	VG_PERM_RESTART,
	VG_PERM_MAP,
	VG_PERM_NEXTMAP,
	VG_PERM_CANCELVOTE,
	VG_PERM_PASSVOTE,
	VG_PERM_RENAME,
	/* phase 2 (appended before IMMUNE: the files store names, so the
	 * enum order is not a file format; IMMUNE stays last because it
	 * is not a command) */
	VG_PERM_FINGER,      /* !finger                                  */
	VG_PERM_SEEN,        /* !seen                                    */
	VG_PERM_ADMINCHAT,   /* !ac / /ac, and receiving admin chat and
	                      * player reports                           */
	VG_PERM_REPORT,      /* !report (meant for everybody, level 0)   */
	/* v0.13.0, fun mode "tyranny" (g_vg_fun_admin.c): one permission
	 * per command, so an operator can allow the harmless ones (pip,
	 * pop) and keep the painful ones (burn, lol) for higher levels.
	 * None is in the default levels below "*"; the commands also need
	 * vg_fun 1 and vg_fun_tyranny 1. */
	VG_PERM_SLAP,        /* !slap                                    */
	VG_PERM_FLING,       /* !fling                                   */
	VG_PERM_LAUNCH,      /* !launch                                  */
	VG_PERM_THROW,       /* !throw                                   */
	VG_PERM_PIP,         /* !pip                                     */
	VG_PERM_POP,         /* !pop                                     */
	VG_PERM_BURN,        /* !burn                                    */
	VG_PERM_LOL,         /* !lol                                     */
	/* v0.14.0 fun-mode server settings (g_vg_fun_warcmds.c): one each,
	 * so an operator can allow weapon wars without the insanity
	 * switches. Not in the default levels below "*"; both refuse on cup
	 * servers (vg_fun 0). */
	VG_PERM_WAR,         /* !war                                     */
	VG_PERM_INSANITY,    /* !insanity                                */
	/* v0.14.0: Omni-bot control (!bot, g_vg_admin_bot.c, and the BOTS
	 * panel of the admin menu). One permission for every subcommand:
	 * a level that may change the bot count may also see it, and
	 * splitting add/kick/minbots/... would only make the levels file
	 * harder to read. Not in the default levels below "*" (Senior
	 * Admin and Server Owner get it through "*"): the bot population
	 * changes the game for everybody, like !map, but unlike !map it
	 * persists across map changes (Omni-bot saves it to omni-bot.cfg). */
	VG_PERM_BOT,         /* !bot                                     */
	/* v0.16.0: server banners (!banner, g_vg_banner.c, and the BANNERS
	 * page of the admin menu): list, add, edit, delete, reorder and
	 * test the rotating server messages, switch the rotation on/off.
	 * Part of "*" (Senior Admin and Server Owner get it by default):
	 * banners are server presentation, comparable to !map. */
	VG_PERM_BANNER,      /* !banner                                  */
	/* v0.16.0: editing the admin levels themselves (!level and the
	 * LEVELS page): create, delete and rename levels and change their
	 * permissions. NOT part of "*", like IMMUNE: whoever may rewrite
	 * the permission table can, within the rules of
	 * vg_AdminLvl_* below, reshape the whole admin hierarchy, so a
	 * broad grant must never hand it out by accident. The shipped
	 * defaults give it to the top level only ("* immune leveledit");
	 * existing levels files must add it by hand (docs/ADMIN.md). */
	VG_PERM_LEVELEDIT,   /* !level                                   */
	VG_PERM_IMMUNE,
	VG_PERM_COUNT
} vg_admin_perm_t;

/**
 * @brief Name of a permission ("kick"), or NULL for an invalid index.
 */
const char *vg_Admin_PermName(int perm);

/**
 * @brief Single-letter alias of a permission ('k'), or 0.
 */
char vg_Admin_PermLetter(int perm);

/**
 * @brief Permission index for a name (case-insensitive), or -1.
 */
int vg_Admin_PermByName(const char *name);

/**
 * @brief Permission index for a letter (case-SENSITIVE: 'b' = ban,
 *        'B' = showbans), or -1.
 */
int vg_Admin_PermByLetter(char letter);

/**
 * @brief Parse the permissions of a level into a permission set.
 *
 * letters (applied first): one character per permission ('k' = kick).
 *   '*' grants everything except IMMUNE; after a '-', the following
 *   letters remove instead of grant ("*-sG"). Blanks are ignored.
 * flags (applied second, left to right, blank or comma separated):
 *   name   grant that permission ("kick", case-insensitive)
 *   *      grant everything except IMMUNE
 *   -name  remove it ("-setlevel"), also when granted by a letter
 *
 * Letters live in their own key on purpose: mixed into flags, a
 * misspelt name made only of valid letters ("kik") would silently
 * grant the wrong permissions. IMMUNE is never part of '*' so a broad
 * grant cannot make a level untouchable by accident.
 *
 * @param letters the "letters =" text; NULL counts as empty
 * @param flags   the "flags =" text; NULL counts as empty
 * @param perms   receives 1/0 per permission (always fully written)
 * @param bad     receives the first unknown token/letter (may be NULL)
 * @param badSize size of bad
 * @return number of unknown tokens and letters (0 = all understood)
 */
int vg_Admin_ParseFlags(const char *letters, const char *flags, unsigned char perms[VG_PERM_COUNT], char *bad, int badSize);

/**
 * @brief Write the granted permission names, blank-separated, in table
 *        order ("help admintest time"). Truncates at size.
 */
void vg_Admin_FormatPerms(const unsigned char perms[VG_PERM_COUNT], char *out, int size);

/**
 * @brief Whether '*' grants a permission: every one except IMMUNE and
 *        (v0.16.0) LEVELEDIT.
 */
int vg_Admin_PermInStar(int perm);

/**
 * @brief The "flags =" text that stores a permission set, as the level
 *        editor (!level, LEVELS page) writes it (v0.16.0): "*" when the
 *        set holds every '*' permission, followed by "immune" and/or
 *        "leveledit" if set; otherwise the granted names in table
 *        order. "*" is kept where it applies so a level that had
 *        everything keeps getting the permissions of future versions.
 *        "" for an empty set.
 */
void vg_Admin_FlagsFromPerms(const unsigned char perms[VG_PERM_COUNT], char *out, int size);

/**
 * @brief The letters of a permission set in table order ("hat"), "-"
 *        for an empty set. Every permission has a unique letter, so
 *        this is a complete, compact form of the set: the admin GUI
 *        protocol (vgadm_lvl) and "!level perms" use it.
 */
void vg_Admin_PermLetters(const unsigned char perms[VG_PERM_COUNT], char *out, int size);

/* ------------------------------------------------------------------ */
/* Text helpers                                                        */
/* ------------------------------------------------------------------ */

/**
 * @brief Make user text safe for every place it can end up: a quoted
 *        server command ("print \"...\""), a chat line, a log line and
 *        a key = value line of the database.
 *
 * '"' becomes '\'', ';' becomes ',', '\\' becomes '/', every control
 * character (< 0x20, 0x7f) becomes a blank; leading/trailing blanks
 * are removed. Color codes (^1) are kept: they are harmless and admins
 * want to see names as players see them.
 */
void vg_Admin_Sanitize(const char *in, char *out, int size);

/**
 * @brief Matching form of a name: color codes removed ("^1", and the
 *        "^^" escape), lower-case ASCII, sanitised. Used for targeting
 *        and for comparing names, never for display.
 */
void vg_Admin_CleanName(const char *in, char *out, int size);

/**
 * @brief Strict decimal parser: optional '-', digits only, no overflow
 *        (atoi would accept "12abc" as 12 and wrap huge values).
 * @return 0 on success (*out set), -1 otherwise
 */
int vg_Admin_ParseInt(const char *s, int *out);

/**
 * @brief 1 if id is a guid_sha256 as stored: exactly 64 lower-case hex.
 */
int vg_Admin_IdValid(const char *id);

/**
 * @brief First VG_ADMIN_SHORTID_LEN characters of an id, or "-" for an
 *        empty/invalid id (bots, clients without cl_guid).
 */
void vg_Admin_ShortId(const char *id, char out[VG_ADMIN_SHORTID_LEN + 1]);

/**
 * @brief Duration parser.
 *
 * Accepts number+unit groups, optionally repeated: "30s", "10m", "2h",
 * "7d", "1w", "1h30m" (units case-insensitive). "perm", "permanent"
 * and "0" mean permanent. A plain number without a unit is INVALID on
 * purpose: "!ban foo 7" is ambiguous (minutes? days?), and a wrong
 * guess turns a short ban into a long one.
 *
 * @param s    the text
 * @param secs receives the duration in seconds (0 for permanent)
 * @return 0 = timed duration, 1 = permanent, -1 = not a duration (also
 *         for zero, overflow or more than VG_ADMIN_DURATION_MAX)
 */
int vg_Admin_ParseDuration(const char *s, int *secs);

/**
 * @brief Human-readable duration: "45s", "10m", "2h 30m", "7d",
 *        "1w 2d". At most two units (more is noise in a chat line);
 *        "permanent" for secs <= 0.
 */
void vg_Admin_FormatDuration(int secs, char *out, int size);

/**
 * @brief Fill a greeting template: "[n]" becomes the player's name,
 *        "[l]" the level name. Everything else is copied. The result
 *        is sanitised (the template comes from a file, the name from
 *        the player).
 */
void vg_Admin_FormatGreeting(const char *tmpl, const char *name, const char *levelName, char *out, int size);

/**
 * @brief Whether a file name from a cvar may be used for the admin
 *        files: relative, only [A-Za-z0-9_./-], no "..", no leading
 *        '/' or '.', no extension the engine refuses to write (and
 *        aborts the server for): .pk3 .so .dll .dylib .exe; length 1..63.
 */
int vg_Admin_SafeFileName(const char *name);

/**
 * @brief Whether a map name may be passed to the "map" console
 *        command: 1..63 characters of [A-Za-z0-9_-]. This is the only
 *        user value the admin system ever puts into a console command,
 *        so the rule is deliberately strict (no blanks, quotes, ';',
 *        dots or slashes).
 */
int vg_Admin_ValidMapName(const char *name);

/* ------------------------------------------------------------------ */
/* Command line                                                        */
/* ------------------------------------------------------------------ */

/* A tokenised command line. argv[0] is the command without '!'.
 * start[i] is where argument i begins in line, so "the rest of the
 * line from argument i" (a reason with blanks) can be taken verbatim. */
typedef struct
{
	int  argc;
	char argv[VG_ADMIN_MAX_ARGS][VG_ADMIN_ARG_MAX];
	int  start[VG_ADMIN_MAX_ARGS];
	char line[VG_ADMIN_LINE_MAX];
} vg_admin_args_t;

/**
 * @brief Split a command line at blanks; "double quotes" group words.
 *        A leading '!' on the first word is removed; the command name
 *        is lower-cased. Arguments beyond VG_ADMIN_MAX_ARGS stay in
 *        the line (reachable through vg_Admin_ArgsRest).
 * @return argc
 */
int vg_Admin_Tokenize(const char *text, vg_admin_args_t *a);

/**
 * @brief The raw rest of the line from argument i on (quotes kept as
 *        typed, so the caller sanitises it), or "" if there is none.
 */
const char *vg_Admin_ArgsRest(const vg_admin_args_t *a, int i);

/* ------------------------------------------------------------------ */
/* Targets, protection, rate limit                                     */
/* ------------------------------------------------------------------ */

/* A connected player as the matcher sees it. */
typedef struct
{
	int        slot;
	const char *name;   /* display name (color codes allowed)            */
	const char *id;     /* guid_sha256 or "" (bots, no cl_guid)          */
} vg_admin_cand_t;

/**
 * @brief Resolve a target argument against the connected players.
 *
 *  1. all digits      -> the player in that slot (0 or 1 match)
 *  2. '#' + >= 4 hex  -> players whose id starts with it
 *  3. otherwise a name: color codes and case ignored; exact matches
 *     win; if there is none, substring matches.
 *
 * @param matches receives the slots of up to maxMatches matches
 * @return the number of matches (may exceed maxMatches); the caller
 *         acts only on exactly 1 and lists the candidates otherwise.
 *         An empty argument matches nobody.
 */
int vg_Admin_MatchTarget(const char *arg, const vg_admin_cand_t *cands, int n, int *matches, int maxMatches);

/**
 * @brief The protection rule: an actor may act on a target only with a
 *        strictly higher level and only if the target is not immune.
 *        The console (actorIsConsole) may act on everybody.
 */
int vg_Admin_CanTarget(int actorLevel, int actorIsConsole, int targetLevel, int targetImmune);

/**
 * @brief !setlevel rule: besides vg_Admin_CanTarget on the current
 *        level, a non-console actor may only hand out levels below
 *        its own (no one can create a peer or a superior).
 */
int vg_Admin_SetLevelAllowed(int actorLevel, int actorIsConsole, int targetLevel, int targetImmune, int newLevel);

/**
 * @brief !put rule: may this target be moved to the team letter
 *        ('r', 'b' or 's', as vg_admin_teamArg returns it)?
 *
 *        Bots may not be moved to the spectators. Why: the stock
 *        Omni-bot scripts only keep per-team tables for Axis and
 *        Allies (goal_selectweapons.gm UsingWeapons, et_classmanager.gm
 *        Server.ClassCount). The game reports a spectator bot as
 *        OB_TEAM_SPECTATOR (-1), so the next weapon / class pick
 *        indexes a null table ("operator getind undefined for type
 *        null and Bot", "setind failed"), and the CHANGETEAM
 *        workaround in goal_selectweapons.gm kicks the bot 0.2 s
 *        later; the Omni-bot manager then adds a different bot to
 *        keep minbots/maxbots. Moving a bot to the spectators can
 *        therefore never work; refusing it is the clean answer
 *        (!spec999 skips bots for the same reason). Axis/Allies moves
 *        of bots are fine: the scripts handle those.
 * @return 1 if allowed, 0 if refused.
 */
int vg_Admin_PutAllowed(int targetIsBot, char team);

/* Sliding-window rate limiter state of one player. */
typedef struct
{
	int stamp[VG_ADMIN_RATE_COUNT];
	int n;
} vg_admin_rate_t;

/**
 * @brief Record a command at nowMs if the window allows it.
 * @return 1 = allowed (and recorded), 0 = over the limit
 */
int vg_Admin_RateCheck(vg_admin_rate_t *r, int nowMs);

/* ------------------------------------------------------------------ */
/* Database model                                                      */
/* ------------------------------------------------------------------ */

typedef struct
{
	int           level;
	char          name[VG_ADMIN_LEVELNAME_MAX];
	char          greeting[VG_ADMIN_GREETING_MAX];
	char          letters[VG_ADMIN_FLAGS_MAX];   /* as written in the file */
	char          flags[VG_ADMIN_FLAGS_MAX];     /* as written in the file */
	unsigned char perms[VG_PERM_COUNT];          /* parsed from both       */
} vg_admin_level_t;

typedef struct
{
	char id[VG_ADMIN_ID_LEN + 1];
	char name[VG_ADMIN_NAME_MAX];    /* last known name                 */
	int  level;
	char by[VG_ADMIN_NAME_MAX];      /* who set the level               */
	int  created;                    /* Unix time of the last change    */
} vg_admin_user_t;

/* Shared shape of bans, mutes and warnings. num is used by bans only
 * (stable ban number for !unban); expires = 0 means permanent and is
 * not used by warnings (they expire by vg_admin_warnexpire). */
typedef struct
{
	int  num;
	char id[VG_ADMIN_ID_LEN + 1];
	char name[VG_ADMIN_NAME_MAX];
	char reason[VG_ADMIN_REASON_MAX];
	char by[VG_ADMIN_NAME_MAX];
	int  created;
	int  expires;
} vg_admin_rec_t;

/* Name history of one identity (phase 2, docs/ADMIN.md "Name
 * history"). Only the guid_sha256 and the names the player chose are
 * kept — no IP, no raw GUID — plus when he was first and last seen,
 * so !seen, !finger and an offline !ban #id work after he left. */
typedef struct
{
	char id[VG_ADMIN_ID_LEN + 1];
	char aliases[VG_ADMIN_MAX_ALIASES][VG_ADMIN_NAME_MAX]; /* newest first */
	int  numAliases;
	int  first;                      /* Unix time of the first visit    */
	int  last;                       /* Unix time of the latest visit   */
} vg_admin_player_t;

typedef struct
{
	vg_admin_level_t levels[VG_ADMIN_MAX_LEVELS];
	int              numLevels;
	vg_admin_user_t  admins[VG_ADMIN_MAX_ADMINS];
	int              numAdmins;
	vg_admin_rec_t   bans[VG_ADMIN_MAX_BANS];
	int              numBans;
	vg_admin_rec_t   mutes[VG_ADMIN_MAX_MUTES];
	int              numMutes;
	vg_admin_rec_t   warns[VG_ADMIN_MAX_WARNS];
	int              numWarns;
	int              nextBanNum;     /* next free ban number            */
	/* phase 2: name history ([player] records) */
	vg_admin_player_t players[VG_ADMIN_MAX_PLAYERS];
	int              numPlayers;
} vg_admin_db_t;

/* Sections of the text format. */
enum
{
	VG_ADMIN_SEC_NONE = 0,
	VG_ADMIN_SEC_LEVEL,
	VG_ADMIN_SEC_ADMIN,
	VG_ADMIN_SEC_BAN,
	VG_ADMIN_SEC_MUTE,
	VG_ADMIN_SEC_WARN,
	VG_ADMIN_SEC_PLAYER,
	VG_ADMIN_SEC_UNKNOWN
};

/* Line-by-line parser state, so the game can feed a file of any size
 * through a small read buffer. */
typedef struct
{
	int              section;
	int              open;            /* a record is being collected   */
	vg_admin_level_t lvl;
	vg_admin_user_t  usr;
	vg_admin_rec_t   rec;
	vg_admin_player_t pl;
	int              haveLevel;       /* "level =" seen (0 is valid)    */
	int              lineNo;
	int              errors;
	char             firstError[128];
} vg_admin_parser_t;

/** @brief Empty every table (levels included); nextBanNum = 1. */
void vg_AdminDB_Clear(vg_admin_db_t *db);

/** @brief Empty only admins, bans, mutes, warnings and the name
 *         history (keep levels). */
void vg_AdminDB_ClearData(vg_admin_db_t *db);

/** @brief Empty only the levels. */
void vg_AdminDB_ClearLevels(vg_admin_db_t *db);

/** @brief Replace the levels by the built-in defaults (docs/ADMIN.md). */
void vg_AdminDB_DefaultLevels(vg_admin_db_t *db);

/**
 * @brief Text format parser. Begin, feed every line (without the line
 *        break; a trailing '\r' is ignored), End. Robust by design:
 *        unknown sections and keys are skipped (forward compatible),
 *        an invalid record is dropped and counted in p->errors with
 *        the first message in p->firstError, the rest still loads.
 */
void vg_AdminDB_ParseBegin(vg_admin_parser_t *p);
void vg_AdminDB_ParseLine(vg_admin_db_t *db, vg_admin_parser_t *p, const char *line);
void vg_AdminDB_ParseEnd(vg_admin_db_t *db, vg_admin_parser_t *p);

/**
 * @brief Convenience for tests and small inputs: parse a whole text
 *        (lines separated by '\n'). Returns the error count.
 */
int vg_AdminDB_ParseText(vg_admin_db_t *db, const char *text, vg_admin_parser_t *p);

/* Output callback of the writers: receives one complete line
 * including '\n' per call. */
typedef void (*vg_admin_writefn_t)(void *ctx, const char *line);

/** @brief Write admins, bans, mutes, warnings and the name history
 *         ("# vg_admindb 1"). */
void vg_AdminDB_WriteData(const vg_admin_db_t *db, vg_admin_writefn_t fn, void *ctx);

/** @brief Write the levels ("# vg_adminlevels 1"). */
void vg_AdminDB_WriteLevels(const vg_admin_db_t *db, vg_admin_writefn_t fn, void *ctx);

/** @brief Index of a level number in db->levels, or -1. */
int vg_AdminDB_FindLevel(const vg_admin_db_t *db, int level);

/** @brief Whether a level holds a permission (undefined level: none). */
int vg_AdminDB_LevelHasPerm(const vg_admin_db_t *db, int level, int perm);

/** @brief Index of an admin record, or -1. */
int vg_AdminDB_FindAdmin(const vg_admin_db_t *db, const char *id);

/** @brief Level of an id (0 for unknown ids and invalid ids). */
int vg_AdminDB_LevelOf(const vg_admin_db_t *db, const char *id);

/**
 * @brief Set the level of an id. Level 0 removes the record (level 0
 *        is everybody's default, there is nothing to store).
 * @return 0 = done, -1 = invalid id/level or table full
 */
int vg_AdminDB_SetLevel(vg_admin_db_t *db, const char *id, const char *name, int level, const char *by, int now);

/**
 * @brief Update the stored name of an admin (no-op if not an admin).
 * @return 1 if the name changed (caller saves), 0 otherwise
 */
int vg_AdminDB_TouchName(vg_admin_db_t *db, const char *id, const char *name);

/**
 * @brief Add a local ban (expires = 0: permanent). A second ban of the
 *        same id replaces the first and keeps its number.
 * @return the ban number, or -1 (invalid id, table full)
 */
int vg_AdminDB_AddBan(vg_admin_db_t *db, const char *id, const char *name, const char *reason, const char *by, int now, int expires);

/** @brief Index of the active ban of an id at time now, or -1. */
int vg_AdminDB_FindBan(const vg_admin_db_t *db, const char *id, int now);

/** @brief Index of the ban with that number, or -1. */
int vg_AdminDB_FindBanNum(const vg_admin_db_t *db, int num);

/** @brief Remove the ban at index i (order of the rest is kept). */
void vg_AdminDB_RemoveBan(vg_admin_db_t *db, int i);

/**
 * @brief Set (or replace) the mute of an id; expires = 0: until !unmute.
 * @return 0, or -1 (invalid id, table full)
 */
int vg_AdminDB_SetMute(vg_admin_db_t *db, const char *id, const char *name, const char *reason, const char *by, int now, int expires);

/** @brief Index of the active mute of an id at time now, or -1. */
int vg_AdminDB_FindMute(const vg_admin_db_t *db, const char *id, int now);

/** @brief Remove the mute of an id. @return 1 if there was one. */
int vg_AdminDB_RemoveMute(vg_admin_db_t *db, const char *id);

/**
 * @brief Add a warning. When the table is full the oldest warning is
 *        dropped (warnings are advisory; losing the oldest is better
 *        than refusing a new one).
 * @return 0, or -1 (invalid id)
 */
int vg_AdminDB_AddWarn(vg_admin_db_t *db, const char *id, const char *name, const char *reason, const char *by, int now);

/**
 * @brief Warnings of an id that are younger than expireSecs
 *        (expireSecs <= 0: all of them count).
 */
int vg_AdminDB_CountWarns(const vg_admin_db_t *db, const char *id, int now, int expireSecs);

/** @brief Remove every warning of an id. @return number removed. */
int vg_AdminDB_ClearWarns(vg_admin_db_t *db, const char *id);

/**
 * @brief Drop expired bans and mutes and warnings older than
 *        expireSecs (expireSecs <= 0 keeps warnings).
 * @return number of records removed (caller saves if > 0)
 */
int vg_AdminDB_Prune(vg_admin_db_t *db, int now, int expireSecs);

/* ------------------------------------------------------------------ */
/* Name history (phase 2)                                              */
/* ------------------------------------------------------------------ */

/** @brief Index of the history record of an id, or -1. */
int vg_AdminDB_FindPlayer(const vg_admin_db_t *db, const char *id);

/**
 * @brief Note that id is (still) here under name at time now: creates
 *        the record on the first visit (first = last = now), moves the
 *        name to the front of the alias list (case and color codes
 *        count as a different name only if the clean form differs —
 *        "^1Foo" after "Foo" just updates the spelling), and sets
 *        last = now. When the table is full the record with the
 *        oldest "last" is replaced.
 *
 * @return 2 = new record or new alias (worth saving soon),
 *         1 = only the time/spelling changed, 0 = nothing (invalid id)
 */
int vg_AdminDB_TouchPlayer(vg_admin_db_t *db, const char *id, const char *name, int now);

/**
 * @brief Drop history records whose last visit is expireSecs or more
 *        ago (expireSecs <= 0: keep forever).
 * @return number removed
 */
int vg_AdminDB_PruneHistory(vg_admin_db_t *db, int now, int expireSecs);

/**
 * @brief Find stored identities whose id starts with a hex prefix,
 *        looking at every table (history, admins, bans, mutes,
 *        warnings), each identity counted once. Used for "#id"
 *        targets of players who are not connected.
 *
 * @param prefix hex digits (an optional leading '#' is skipped); fewer
 *               than VG_ADMIN_OFFLINE_ID_MIN digits match nothing
 * @param idOut  receives the first matching full id ("" if none)
 * @return number of distinct identities that match (act only on 1)
 */
int vg_AdminDB_FindIdPrefix(const vg_admin_db_t *db, const char *prefix, char idOut[VG_ADMIN_ID_LEN + 1]);

/**
 * @brief History records with an alias whose clean form (see
 *        vg_Admin_CleanName) contains the clean form of name. Newest
 *        visit first.
 * @param matches receives up to maxMatches record indices
 * @return the number of matching records (may exceed maxMatches)
 */
int vg_AdminDB_SearchName(const vg_admin_db_t *db, const char *name, int *matches, int maxMatches);

/**
 * @brief Best known name of an id: newest alias from the history, else
 *        the admin record's name, else the newest ban/mute/warn name,
 *        else "". Used where a player is not connected.
 */
const char *vg_AdminDB_KnownName(const vg_admin_db_t *db, const char *id);

/* ------------------------------------------------------------------ */
/* Level editor (v0.16.0, !level and the LEVELS page)                  */
/* ------------------------------------------------------------------ */

/*
 * The safety rules of the level editor, all decided here (pinned by
 * tests/admin/test_vg_admin.c) and enforced on the server for every
 * request, typed or from the GUI:
 *
 *   1. RANK: a player may only add, edit or delete levels BELOW his own
 *      level (the console/rcon may touch every level).
 *   2. GRANT: nobody can give a level a permission he does not hold
 *      himself (the console holds all). Removing is allowed.
 *   3. TOP: the highest defined level (the server owner's) can be
 *      neither deleted nor lose a permission through the editor while
 *      an admin holds it - not even from the console: a typo must not
 *      lock the owner out. Hand edits of the file stay possible (and
 *      !readconfig). An EMPTY top level (nobody holds it, e.g. a level
 *      added above the owner's by mistake) is not protected, so it can
 *      be removed again. Players never reach it anyway (rule 1).
 *   4. ZERO: level 0 (everybody's default) cannot be deleted.
 *   5. IN USE: a level that stored admins still hold cannot be deleted
 *      (they would keep the number with no permissions); move them
 *      first (!setlevel).
 * Every change is logged by the glue (g_vg_admin_levels.c).
 */

/* Results of the level editor (the glue turns them into replies). */
typedef enum
{
	VG_LVLERR_OK = 0,
	VG_LVLERR_NOTFOUND,   /* no such level                            */
	VG_LVLERR_RANK,       /* rule 1: not below the actor's level      */
	VG_LVLERR_GRANT,      /* rule 2: grants a permission actor lacks  */
	VG_LVLERR_TOP,        /* rule 3: delete or downgrade of the top   */
	VG_LVLERR_ZERO,       /* rule 4: delete level 0                   */
	VG_LVLERR_INUSE,      /* rule 5: admins still hold it             */
	VG_LVLERR_EXISTS,     /* add: the number is taken                 */
	VG_LVLERR_RANGE,      /* add: number < 0 or > VG_ADMIN_LEVEL_MAX  */
	VG_LVLERR_FULL,       /* add: VG_ADMIN_MAX_LEVELS reached         */
	VG_LVLERR_NAME        /* empty name                               */
} vg_admin_lvlerr_t;

/* Who is editing: his level and permission set (console: isConsole 1,
 * perms ignored). */
typedef struct
{
	int                 level;
	int                 isConsole;
	const unsigned char *perms;      /* VG_PERM_COUNT entries          */
} vg_admin_actor_t;

/** @brief The highest defined level number, or -1 without levels. */
int vg_AdminLvl_Top(const vg_admin_db_t *db);

/** @brief Number of stored admins holding a level. */
int vg_AdminLvl_CountAdmins(const vg_admin_db_t *db, int level);

/** @brief Rule 1 alone: may the actor edit that level number? */
int vg_AdminLvl_CanEdit(const vg_admin_actor_t *a, int level);

/**
 * @brief Rule 2 alone: does going from oldp to newp grant anything the
 *        actor lacks? 1 = fine. *badPerm receives the first such
 *        permission (or -1).
 */
int vg_AdminLvl_GrantOk(const vg_admin_actor_t *a, const unsigned char oldp[VG_PERM_COUNT], const unsigned char newp[VG_PERM_COUNT], int *badPerm);

/**
 * @brief Add a level with no permissions and no greeting.
 * @return VG_LVLERR_*
 */
int vg_AdminLvl_Add(vg_admin_db_t *db, const vg_admin_actor_t *a, int level, const char *name);

/** @brief Delete a level (rules 1, 3, 4, 5). @return VG_LVLERR_* */
int vg_AdminLvl_Delete(vg_admin_db_t *db, const vg_admin_actor_t *a, int level);

/** @brief Rename a level (rule 1; name sanitised). @return VG_LVLERR_* */
int vg_AdminLvl_Rename(vg_admin_db_t *db, const vg_admin_actor_t *a, int level, const char *name);

/** @brief Set the greeting ("" = none; rule 1). @return VG_LVLERR_* */
int vg_AdminLvl_SetGreeting(vg_admin_db_t *db, const vg_admin_actor_t *a, int level, const char *greeting);

/**
 * @brief Replace the permission set of a level (rules 1, 2, 3). The
 *        level is then stored as letters "" and flags
 *        vg_Admin_FlagsFromPerms(newp).
 * @param badPerm receives the offending permission for GRANT/TOP, or -1
 * @return VG_LVLERR_*
 */
int vg_AdminLvl_SetPerms(vg_admin_db_t *db, const vg_admin_actor_t *a, int level, const unsigned char newp[VG_PERM_COUNT], int *badPerm);

/* ------------------------------------------------------------------ */
/* !bot: Omni-bot control (v0.14.0)                                    */
/* ------------------------------------------------------------------ */

/* Why this lives in the SDK-free core: !bot is the second place (after
 * !map) where the admin system builds a server CONSOLE command, and the
 * only one with several user values in it. Everything that decides
 * what reaches the console - the subcommand whitelist, the parsing and
 * clamping of every number, the team and class words - is here, so
 * tests/admin/test_vg_admin.c can prove that no typed text is ever
 * copied into the command: the console line is assembled only from
 * fixed words and integers formatted by vg_Admin_BotConsole itself. */

/* The whitelisted subcommands. Anything else is VG_BOT_INVALID. */
typedef enum
{
	VG_BOT_INVALID = -1,
	VG_BOT_STATUS  = 0,  /* show bot count, min/max, difficulty, modes  */
	VG_BOT_ADD,          /* add one bot: team (auto/axis/allies), class */
	VG_BOT_KICK,         /* kick one bot (glue resolves the target)     */
	VG_BOT_KICKALL,      /* minbots -1, maxbots -1, kick every bot      */
	VG_BOT_MINBOTS,      /* bot minbots N                               */
	VG_BOT_MAXBOTS,      /* bot maxbots N                               */
	VG_BOT_DIFFICULTY,   /* bot difficulty N (-1 = random)              */
	VG_BOT_MOVESKILL,    /* bot moveskill N (4 = random)                */
	VG_BOT_BALANCE,      /* bot balanceteams 0|1                        */
	VG_BOT_VERSUS        /* bot botwar: humans vs bots, or off          */
} vg_admin_botsub_t;

/* Parse errors (the glue turns them into translated replies). */
typedef enum
{
	VG_BOTERR_OK = 0,
	VG_BOTERR_SUB,       /* unknown subcommand                          */
	VG_BOTERR_MISSING,   /* a required argument is missing              */
	VG_BOTERR_NUMBER,    /* not a number (strict decimal)               */
	VG_BOTERR_TEAM,      /* not a team word                             */
	VG_BOTERR_CLASS,     /* not a class word                            */
	VG_BOTERR_ONOFF,     /* not on/off                                  */
	VG_BOTERR_EXTRA      /* more arguments than the subcommand takes    */
} vg_admin_boterr_t;

/* Ranges. Difficulty and moveskill are the ranges the stock Omni-bot
 * scripts accept (et_commands.gm "difficulty" clamps to -1..6,
 * commands.gm "moveskill" refuses anything outside 0..4); the bot
 * count is clamped against sv_maxclients by the caller's maxClients. */
#define VG_BOT_DIFF_MIN       -1   /* -1 = random per bot                 */
#define VG_BOT_DIFF_MAX        6
#define VG_BOT_MOVE_MIN        0
#define VG_BOT_MOVE_MAX        4   /* 4 = random per bot                  */
#define VG_BOT_RATIO_MIN       1   /* versus: bots per human              */
#define VG_BOT_RATIO_MAX       10
#define VG_BOT_RATIO_DEFAULT   3   /* Omni-bot's own default BotsPerHuman */

/* Omni-bot's team and class numbers (vendor/Omnibot/ET/ET_Config.h:
 * ET_TEAM_AXIS 1, ET_TEAM_ALLIES 2, ET_CLASS_SOLDIER 1 ... COVERTOPS 5).
 * 0 = "let Omni-bot choose" for both. */
#define VG_BOT_TEAM_AUTO       0
#define VG_BOT_TEAM_AXIS       1
#define VG_BOT_TEAM_ALLIES     2
#define VG_BOT_CLASS_ANY       0
#define VG_BOT_CLASS_MAX       5

/* A parsed !bot request. Only integers: nothing of the typed text
 * survives the parser except the kick target, which the glue resolves
 * to a slot (and which never reaches the console as text). */
typedef struct
{
	int  sub;            /* vg_admin_botsub_t                           */
	int  team;           /* ADD: VG_BOT_TEAM_*; VERSUS: bot team, 0=off */
	int  cls;            /* ADD: VG_BOT_CLASS_ANY or 1..5               */
	int  value;          /* MIN/MAX/DIFF/MOVE: the (clamped) number;
	                      * BALANCE: 0/1; VERSUS: bots per human;
	                      * KICK: the slot, set by the glue             */
	int  requested;      /* the number as typed (before clamping)       */
	int  clamped;        /* 1 if value != requested                     */
	int  targetArg;      /* KICK: index of the target argument          */
} vg_admin_botreq_t;

/**
 * @brief Parse the arguments of "!bot <sub> [args]".
 *
 * Subcommands and words (case-insensitive):
 *   (none) | status
 *   add [auto|axis|allies] [any|soldier|medic|engineer|fieldops|covertops]
 *       (also r/red/b/blue, s/m/e/f/c, and the numbers 0..2 / 0..5)
 *   kick <slot|name>       (the glue resolves it and refuses humans)
 *   kickall
 *   minbots <n> | maxbots <n>      n = -1 (off) .. maxClients - 1
 *   difficulty <n>                 n = -1 (random) .. 6
 *   moveskill <n>                  n = 0 .. 4 (4 = random)
 *   balance <on|off>
 *   versus <axis|allies> [ratio]   bots on that team, ratio 1..10 (3)
 *   versus off
 *
 * Numbers are strict decimals (vg_Admin_ParseInt); a number outside the
 * range is CLAMPED (r->clamped = 1, r->requested keeps the typed value)
 * rather than refused, so "!bot maxbots 99" on a 20-slot server does
 * the sensible thing and says so.
 *
 * @param a          the tokenised command line (argv[0] = "bot")
 * @param first      index of the subcommand word (1 for "!bot ...")
 * @param maxClients sv_maxclients; the bot count is clamped to
 *                   maxClients - 1 (Omni-bot keeps one slot free for a
 *                   human anyway, server_manager.gm MinAndMaxBots)
 * @param r          receives the request (always fully written)
 * @return VG_BOTERR_OK or a vg_admin_boterr_t
 */
int vg_Admin_BotParse(const vg_admin_args_t *a, int first, int maxClients, vg_admin_botreq_t *r);

/**
 * @brief Build the server console text for a parsed request: one or
 *        more "bot ..." lines, each ending in '\n', assembled ONLY from
 *        fixed words and integers formatted here.
 *
 *   ADD        "bot addbot"  or  "bot addbot <team> <class>"
 *   KICK       "bot kickbot <slot>"          (r->value = slot)
 *   KICKALL    "bot minbots -1\nbot maxbots -1\nbot kickall\n"
 *   MINBOTS    "bot minbots <n>"         MAXBOTS "bot maxbots <n>"
 *   DIFFICULTY "bot difficulty <n>"      MOVESKILL "bot moveskill <n>"
 *   BALANCE    "bot balanceteams <0|1>"
 *   VERSUS     "bot botwar <botteam> <humanteam> <ratio>" or
 *              "bot botwar -1" (off). botwar and not humanteam: the
 *              stock "humanteam" command sets the BOT team
 *              (server_manager.gm calls SetBotTeam), botwar sets all
 *              three values correctly.
 *
 * Every value is range-checked again (a request that did not come from
 * vg_Admin_BotParse cannot smuggle anything through).
 *
 * @return 0 and out set, or -1 (STATUS, INVALID, a value out of range,
 *         or out too small) with out = ""
 */
int vg_Admin_BotConsole(const vg_admin_botreq_t *r, char *out, int size);

/**
 * @brief !bot kick rule: only a connected bot may be kicked with !bot
 *        (a human goes through !kick, with its protection rule, reason
 *        and log line).
 * @return 1 if allowed
 */
int vg_Admin_BotKickAllowed(int targetConnected, int targetIsBot);

/**
 * @brief Parse Omni-bot's answer to the state query of the glue
 *        (g_etbot_interface.cpp, Bot_Vg_QueryState): the text after
 *        the tag, VG_BOT_STATE_FIELDS blank-separated integers
 *        (minbots maxbots balance difficulty moveskill botteam
 *        humanteam botsperhuman). Omni-bot's print joins values with
 *        blanks and may add a trailing blank; anything else (a word, a
 *        float, a missing field, an extra field) is refused, so a
 *        garbled line can never be shown as state.
 * @return 0 and vals filled, or -1
 */
#define VG_BOT_STATE_FIELDS 8
int vg_Admin_BotParseState(const char *text, int vals[VG_BOT_STATE_FIELDS]);

/**
 * @brief The minbots/maxbots value Omni-bot will really use.
 *
 * Omni-bot's own commands tie the two together (server_manager.gm):
 * "minbots N" lowers N to the current MaxBots (so with maxbots off,
 * -1, minbots becomes -1 as well), "maxbots N" raises N to the current
 * MinBots. The admin system applies the same rule BEFORE sending, so
 * the console line, the announcement and the log all name the value
 * that takes effect, and the reply can explain the change.
 *
 * @param sub     VG_BOT_MINBOTS or VG_BOT_MAXBOTS (others: value back)
 * @param value   the requested (already range-clamped) value
 * @param curMin  Omni-bot's current MinBots
 * @param curMax  Omni-bot's current MaxBots
 * @return the effective value
 */
int vg_Admin_BotEffectiveCount(int sub, int value, int curMin, int curMax);

#endif /* VANGUARD_GAME_G_VG_ADMIN_CORE_H */

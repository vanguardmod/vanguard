/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_interface.h — the one and only WolfGuard hook surface (API v2).
 *
 * This header is the binary contract between the open qagame ("host")
 * and a WolfGuard provider. It consists of two function tables:
 *
 *   wg_interface_t  provider -> host direction of *calls*: the host
 *                   calls these hooks at fixed sites in qagame
 *                   (G_InitGame, ClientConnect, ClientThink, ...).
 *   wg_host_t       host services: the narrow set of things a provider
 *                   may ask the mod to do (log, act, read cvars, ...).
 *                   The provider never touches game state directly;
 *                   this keeps the trust boundary of docs/WOLFGUARD.md.
 *
 * History: v0.6.0 introduced a single function-pointer table without a
 * version field, next to an older unused scaffold (wolfguard/wolfguard.h,
 * "WG_API_VERSION 1"). Both were consolidated into this header; the
 * scaffold was removed and the version continues at 2 so that no
 * provider built against the old scaffold can be mistaken for a v2 one.
 *
 * Link-time contract: exactly one translation unit in qagame defines
 * WG_GetProvider(). Since v0.9.0 that is the open bridge provider
 * wg_bridge.c, which speaks the public protocol of docs/WG_BRIDGE.md to
 * the separate WolfGuard agent process and is inert while the cvar
 * wg_bridge is empty (the default). It replaced the null provider
 * wg_stub.c; the private-provider build switch was removed in v0.8.0
 * (decision D1: closed logic only in the separate agent process). Two
 * definitions or none is a link error, which is intended: a build can
 * never silently end up with "no provider" or "two providers".
 *
 * ABI rules (the reason this header avoids q_shared.h types):
 *   - Only plain C types (int, float, char, const char *) cross the
 *     boundary, so a provider can be compiled without the SDK headers
 *     and a change to an SDK struct can never shift this layout.
 *   - Both tables start with api_version + struct_size. New members are
 *     only ever APPENDED; the host reads a member only if struct_size
 *     says the provider's table is long enough (see wg_host.c). A
 *     removed or reordered member requires a WG_API_VERSION bump.
 *   - Optional hooks may be NULL (documented per member). The host
 *     checks before calling. Mandatory hooks must be non-NULL.
 *
 * Threading: every hook runs on the main game thread, never twice at the
 * same time. Hooks must not block (no network I/O, no sleeping): the
 * provider is on the server's frame budget. Long work belongs into the
 * separate WolfGuard agent process (wolfguard repo, DESIGN.md §6.1).
 *
 * Return convention: int-returning hooks return 0 for "no action" and
 * non-zero when the host should react, unless documented otherwise.
 *
 * C89: this header is included by qagame, which is compiled as C90 (see
 * cmake/ETLBuildMod.cmake) — no // comments, no designated initialisers.
 */

#ifndef VANGUARD_GAME_WOLFGUARD_WG_INTERFACE_H
#define VANGUARD_GAME_WOLFGUARD_WG_INTERFACE_H

/* Version of both tables below. Bump on any incompatible change
 * (removing/reordering members, changing a signature or a meaning).
 * Appending members does NOT require a bump — struct_size covers it. */
#define WG_API_VERSION 2

/* ------------------------------------------------------------------ */
/* Ban tiers                                                          */
/* ------------------------------------------------------------------ */

/*
 * Canonical five-tier model (owner decision D3, 2026-12-04). The same
 * five tiers, in the same order, are used by the website
 * (App\Enums\BanTier, stored as the upper-case names), the manual
 * (ch. 08) and docs/WOLFGUARD.md. Keep all four in sync.
 * Values are ordered by severity so "tier >= WG_TIER_KICK" means
 * "enforcing". OBSERVED and FLAGGED never affect the player.
 * This enum moved here from the retired wolfguard/wolfguard.h (where
 * PR #21 had introduced the five-tier layout); names and values are
 * unchanged.
 */
typedef enum
{
	WG_TIER_OBSERVED   = 0, /* logged only, no consequence (OBSERVED)         */
	WG_TIER_FLAGGED    = 1, /* queued for human review, no action (FLAGGED)   */
	WG_TIER_KICK       = 2, /* kicked from the current match, may rejoin      */
	WG_TIER_TEMP_BAN   = 3, /* time-limited ban on this server only           */
	WG_TIER_GLOBAL_BAN = 4  /* ban on every VanguardMod server via the
	                         * vanguardmod.com backend, publicly listed       */
} wg_ban_tier_t;

/* ------------------------------------------------------------------ */
/* Payload structs (host -> provider)                                 */
/* ------------------------------------------------------------------ */

/* Severity for wg_host_t.log. Mapped onto the game log by the host;
 * WG_LOG_DEBUG lines are only printed when the developer cvar is set. */
typedef enum
{
	WG_LOG_DEBUG = 0,
	WG_LOG_INFO  = 1,
	WG_LOG_WARN  = 2,
	WG_LOG_ALERT = 3
} wg_log_level_t;

/* Passed once to init(). Strings are owned by the host and only valid
 * during the init() call — copy what you need. */
typedef struct
{
	int        levelTime;      /* level.time at G_InitGame                    */
	int        restart;        /* non-zero on map_restart (same map)          */
	const char *mapname;       /* current map, e.g. "oasis"                   */
	const char *modVersion;    /* VanguardMod build version, e.g. "v0.7.4"    */
	const char *mode;          /* "cup-orthodox" or "fun-public" (vg_fun)     */
	const char *netcode;       /* vanguard_netcode_profile: public/cup/custom */
} wg_init_info_t;

/* One received usercmd, copied before the game acts on it. Hot path:
 * delivered once per command per client (up to ~125/s per player). */
typedef struct
{
	int   clientNum;
	int   levelTime;           /* level.time when the command arrived         */
	int   serverTime;          /* client-claimed command time, unclamped      */
	int   msec;                /* serverTime minus the previous command's
	                            * serverTime; 0 for the first command        */
	int   angles[3];           /* raw 16-bit packed angles as sent            */
	float viewangles[3];       /* angles + delta_angles in degrees (PITCH,
	                            * YAW, ROLL), -180..180 = where the player
	                            * looks                                       */
	int   buttons;             /* BUTTON_* bits                               */
	int   wbuttons;            /* WBUTTON_* bits                              */
	int   weapon;              /* selected weapon number                      */
	int   forwardmove;         /* -128..127                                   */
	int   rightmove;           /* -128..127                                   */
	int   upmove;              /* -128..127                                   */
	int   isBot;               /* non-zero for Omni-bot clients               */
} wg_usercmd_t;

/* A weapon actually fired (after the dead/mounted/binocular early-outs
 * in FireWeapon, right before the weapon's fire function). */
typedef struct
{
	int   clientNum;
	int   levelTime;
	int   weapon;              /* weapon_t number                             */
	float muzzle[3];           /* trace start (world coordinates)            */
	float viewangles[3];       /* view angles at fire time, degrees,
	                            * -180..180                                  */
} wg_fire_t;

/* A damage event that reached the hit-region classification in
 * G_DamageExt. target/attacker are entity numbers; attacker is -1 when
 * there is none (world damage). */
typedef struct
{
	int   target;
	int   attacker;
	int   levelTime;
	int   mod;                 /* meansOfDeath_t                              */
	int   damage;              /* damage after region multipliers             */
	int   hitRegion;           /* hitRegion_t: 0 head, 1 arms, 2 body,
	                            * 3 legs, 4 = none/unclassified              */
	float distance;            /* attacker origin -> target origin, units;
	                            * -1 when attacker is not a client           */
} wg_damage_t;

/* Filled by wg_host_t.client_info. The IP is included because a
 * provider may bridge to a ban system (ban checks are per GUID + IP);
 * it is never written to telemetry (privacy decision D9). The in-tree
 * bridge provider forwards neither the IP nor the name nor the raw GUID
 * to the agent: lifecycle events carry SHA-256(cl_guid) only
 * (docs/WG_BRIDGE.md). */
typedef struct
{
	int  connected;            /* 0 free, 1 connecting, 2 connected           */
	int  isBot;
	int  team;                 /* team_t                                      */
	int  ping;
	char name[36];             /* netname, colour codes kept                  */
	char guid[33];             /* cl_guid, 32 hex chars                       */
	char ip[16];               /* dotted IPv4 without port, "" if unknown     */
} wg_client_info_t;

/* ------------------------------------------------------------------ */
/* Host services (host -> provider, passed to init)                   */
/* ------------------------------------------------------------------ */

typedef struct
{
	int api_version;           /* WG_API_VERSION of the host                  */
	int struct_size;           /* sizeof(wg_host_t) of the host               */

	/* Write one line to the server console and games.log, prefixed
	 * "WolfGuard:". text must not contain a newline; it is cut at
	 * ~900 bytes. */
	void (*log)(wg_log_level_t level, const char *text);

	/* The ONLY way for a provider to act on a player. The host formats
	 * and executes the action, so the kick message format lives in one
	 * place (manual ch. 08, decision D4). banId and publicReason may be
	 * NULL. Returns 0 when the action was carried out, non-zero when the
	 * host refused it. Phase-1 hosts carry out OBSERVED/FLAGGED (logged)
	 * and refuse KICK and above until the enforcement path (DESIGN.md
	 * P1.9) exists. */
	int (*act)(int clientNum, wg_ban_tier_t tier, const char *banId,
	           const char *publicReason);

	/* Copy the string value of a server cvar into buf (always
	 * terminated). Returns the string length, 0 if unset/empty. */
	int (*cvar_get)(const char *name, char *buf, int bufSize);

	/* Fill *out for clientNum. Returns 0 on success, non-zero for an
	 * invalid client number (out is then zeroed). */
	int (*client_info)(int clientNum, wg_client_info_t *out);

	/* Line of sight from the eyes of viewer to the eyes or origin of
	 * target, world geometry only (players do not block). Returns 1
	 * visible, 0 blocked, -1 invalid/dead clients. Costs one or two
	 * traces — do not call per usercmd. */
	int (*trace_visible)(int viewer, int target);

	/* level.time (game clock, ms, pauses with the match). */
	int (*level_time)(void);

	/* Engine millisecond clock (wall clock since process start). */
	int (*real_time)(void);

	/* ---- appended in v0.9.0 (bridge provider); no API bump: a
	 * provider must test struct_size before using these. ---- */

	/* Print one line to the server console only (NOT games.log), e.g.
	 * for wg_status output or an agent's console reply. Cut at the first
	 * newline like log(); colour codes are passed through. */
	void (*console_print)(const char *text);

	/* Full text of the console/rcon command being dispatched right now
	 * (argv[0] and all arguments, space separated), for forwarding from
	 * console_command(). Returns the length; "" outside a command. */
	int (*cmd_args)(char *buf, int bufSize);

	/* Session id of the client in clientNum: a short token (hex) that is
	 * new for every real connection of a slot and stays the same across
	 * map changes (the automatic reconnect with firstTime 0). Lets an
	 * out-of-process consumer tell "same player, next map" from "slot
	 * reused by someone else". Returns the length, 0 for a free slot. */
	int (*session_id)(int clientNum, char *buf, int bufSize);
} wg_host_t;

/* ------------------------------------------------------------------ */
/* Provider table (host calls these)                                  */
/* ------------------------------------------------------------------ */

/* wg_interface_t.flags */
#define WG_PROVIDER_ACTIVE 0x1 /* an enforcing provider: banner shows "Provider:
                                * active" / "Build mode: protected". The bridge
                                * provider leaves this clear while enforcement of
                                * KICK and above is not implemented (it is
                                * refused by wg_host.c), so the banner never
                                * claims protection that does not exist. */

typedef struct
{
	int        api_version;    /* must be WG_API_VERSION, else rejected       */
	int        struct_size;    /* sizeof(wg_interface_t) the provider used    */
	const char *name;          /* "null", "wolfguard", ... (for logs)         */
	const char *version;       /* provider version, shown as v<version>       */
	int        flags;          /* WG_PROVIDER_*                               */

	/* G_InitGame, after the startup banner. host stays valid until
	 * shutdown() returns. Non-zero return = provider failed to start;
	 * the host then logs it and stops calling the provider for this
	 * map (fail-open for gameplay, DESIGN.md D10). */
	int (*init)(const wg_host_t *host, const wg_init_info_t *info);

	/* G_ShutdownGame. restart is non-zero for map_restart. Called on
	 * every map change, so per-map state must be released here. */
	void (*shutdown)(int restart);

	/* End of ClientConnect (accepted by all other checks). firstTime is
	 * zero when the connect is the automatic reconnect of a map change.
	 * Non-zero return rejects the client with a generic message. */
	int (*client_connect)(int clientNum, const char *userinfo, int firstTime,
	                      int isBot);

	/* End of ClientBegin: player entered the game. Also runs after every
	 * team change and map change (ClientBegin is re-entered there). */
	void (*client_begin)(int clientNum);

	/* ClientUserinfoChanged, after the mod validated the userinfo and
	 * before it is applied to the configstring. */
	void (*client_userinfo_changed)(int clientNum, const char *userinfo);

	/* Start of ClientDisconnect. */
	void (*client_disconnect)(int clientNum);

	/* Every client command, argv[0] only (e.g. "say", "team"), before
	 * the mod dispatches it. Observational: cannot block the command. */
	void (*client_command)(int clientNum, const char *cmd);

	/* Every received usercmd (ClientThink, before antiwarp and Pmove).
	 * Hot path; may be NULL if the provider does not need it. */
	void (*usercmd)(const wg_usercmd_t *cmd);

	/* FireWeapon, right before the weapon's fire function. May be NULL. */
	void (*weapon_fire)(const wg_fire_t *fire);

	/* G_DamageExt, after hit-region classification. May be NULL. */
	void (*damage)(const wg_damage_t *dmg);

	/* Server console / rcon command the mod does not know (checked
	 * AFTER the mod's own table, so a provider can never shadow a mod
	 * command). argv[0] in cmd; further args via the engine's argv as
	 * usual. Return non-zero if handled. May be NULL. */
	int (*console_command)(const char *cmd);

	/* G_RunFrame, once per server frame, after level.time advanced. */
	void (*frame)(int levelTime);

	/* Reserved for phase 3 (DESIGN.md §5.2 snapshot_filter): asked from
	 * G_SnapshotCallbackExt whether entityNum may be sent to clientNum.
	 * The engine only consults qagame for entities that requested a
	 * snapshot callback, so this is not a general visibility filter
	 * yet. Return 0 to hide the entity. Very hot path; NULL (the
	 * normal case) costs one pointer test. */
	int (*snapshot_filter)(int entityNum, int clientNum);

	/* ---- appended in v0.9.0 (bridge provider). Optional; the host
	 * reads them only when struct_size covers them, so a provider built
	 * against the v0.8 table keeps loading. ---- */

	/* A usercmd plausibility finding (wg_checks.c), delivered exactly
	 * when the host writes its rate-limited "WolfGuard: check=..." log
	 * line. check is a fixed identifier such as "clock_ahead". May be
	 * NULL. */
	void (*check)(int clientNum, const char *check, int value, int limit);

	/* wg_status: print the provider's own status lines through
	 * wg_host_t.console_print. May be NULL. */
	void (*print_status)(void);

	/* Short state text for the startup banner's Provider line, at most
	 * 40 characters, e.g. "bridge off" or "agent connected". Static
	 * storage; may be called before init (then it describes the
	 * configuration). May be NULL. */
	const char *(*state_text)(void);
} wg_interface_t;

/*
 * Defined by exactly one translation unit: wg_bridge.c (the open bridge
 * provider, since v0.9.0; it replaced the null provider wg_stub.c).
 * Must return a pointer to a static table that stays valid for the
 * lifetime of the module. Called once per map from WG_Host_Init and by
 * the banner. The table may change its optional hot-path members at run
 * time (the bridge sets usercmd/weapon_fire/damage only while the agent
 * subscribed to them); the host reads every member at each call.
 */
const wg_interface_t *WG_GetProvider(void);

#endif /* VANGUARD_GAME_WOLFGUARD_WG_INTERFACE_H */

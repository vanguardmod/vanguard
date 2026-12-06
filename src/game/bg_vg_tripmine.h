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
 * bg_vg_tripmine.h — the SDK-free rules of the fun-mode trip mine
 * (German "Stolperdraht-Mine", v0.15.0).
 *
 * What the trip mine is
 * ---------------------
 * An engineer (only the engineer, see "Engineer only" below) holds the
 * trip mine as an extra item in weapon bank 7, together with the
 * landmine (the landmine key cycles landmine <-> trip mine), and places
 * it with fire on the wall he is looking at (short reach). After
 * vg_fun_tripmines_arm ms of beeping it arms and a thin wire spans along
 * the wall normal to the opposite wall (traced, at most
 * vg_fun_tripmines_wire units). An enemy whose body touches the wire
 * makes it click; vg_fun_tripmines_delay ms later it explodes like a
 * landmine. Teammates never trigger it. The owner and enemy engineers
 * defuse it with the pliers. Limits per player and per team.
 *
 * Why a weapon (and not a landmine mode or only a command)
 * --------------------------------------------------------
 * - ET's engineer places every explosive by holding it and pressing
 *   fire (dynamite, landmine, satchel); a trip mine that works the same
 *   way needs no explanation and uses the stock charge bar, hands and
 *   animations.
 * - The owner's asset contract has a weapon-selection icon and an
 *   optional first-person model: both only make sense for an item you
 *   hold.
 * - A landmine "alt mode" would change the stock landmine's weapalt key
 *   and its HUD, and the landmine is not a fun feature (cup mode must
 *   stay byte-identical).
 * - It stays bindable: weapon bank 6 like the landmine, and the client
 *   command `vg_tripmine` selects it (cgame) or explains why not (the
 *   server).
 *
 * Why an SDK-free core
 * --------------------
 * The decisions (is that surface a wall, does the wire touch that body,
 * may this player trigger / defuse it, is a limit reached, how much
 * charge a placement costs, are the owner's assets installed) are pure
 * arithmetic. Keeping them here lets tests/tripmine/test_vg_tripmine.c
 * pin every boundary with a plain C90 compiler, and pmove (charge) and
 * cgame (assets) use the very same functions as qagame.
 *
 * Clean-room note: trip mines exist in several other ET mods. Only the
 * general idea (mine on a wall, wire, enemy touches wire, boom) from
 * the owner's design (vanguardmod-asset-wishlist.md, section 3.5) was
 * used; no code, numbers or assets of another mod were looked at. The
 * numbers are our own or ETLegacy's landmine values (bg_misc.c).
 */

#ifndef VANGUARD_GAME_BG_VG_TRIPMINE_H
#define VANGUARD_GAME_BG_VG_TRIPMINE_H

/* ------------------------------------------------------------------ */
/* Fixed geometry (not cvars: they describe the model, not the game)  */
/* ------------------------------------------------------------------ */

/* How far in front of the eye the wall may be (units). "Short reach"
 * of the design: a little more than the pliers' CH_BREAKABLE_DIST (64)
 * so a player standing at a wall can look slightly down at it. */
#define VG_TM_REACH          72

/* The blast point: this far in front of the wall along the normal
 * (units). From the wall point itself the radius damage's visibility
 * traces could start inside the brush, see vg_TM_Explode. (Until
 * v0.16.0 the wire started here too; it now leaves from the emitter
 * below, the point where the drawn model holds it.) */
#define VG_TM_WIRE_OFS       4

/* ------------------------------------------------------------------ */
/* Model frame (shared by qagame and cgame, see vg_TM_AxisFromNormal) */
/* ------------------------------------------------------------------ */

/*
 * Why the model frame lives here
 * ------------------------------
 * The owner reported (2026-12-06, "die stolper miene sind nicht richtig
 * ausgerichtet") that placed mines sat sideways on the wall. Cause: the
 * stand-in model, the stock landmine.md3, has its cylinder axis on
 * local +X (base disc at x = 0, the fuse with its three prongs at
 * x = 12..15.3, centred at y = 0, z = 1.5; measured from the md3's
 * vertices), but cgame turned local +Z out of the wall. The landmine
 * therefore lay on its side, half inside the wall, at a random roll
 * (PerpendicularVector), and the wire left from a point 4 units in
 * front of the wall that was hidden inside the cylinder instead of at
 * the fuse. The owner's own model contract was already "+X out of the
 * wall", so ONE convention now serves both models:
 *
 *   local +X  = the wall normal (out of the surface); the model's
 *               base (the face that touches the wall) lies on the
 *               surface: the landmine's base is its origin, the
 *               delivered model's lies 1.17 units behind its origin
 *               (VG_TM_OWN_BASE_X, since v0.16.0)
 *   local +Z  = "up" along the surface (world up projected into the
 *               wall plane; on floors/ceilings world +X, see below)
 *   local +Y  = Z x X, so the frame is right-handed like AnglesToAxis
 *
 * qagame needs the same frame because it computes the wire's start
 * (the emitter) and the mine's box, and cgame draws the wire from the
 * same point: the trace that decides "touched" and the wire you see are
 * one line.
 */

/*
 * The real model (v0.16.0)
 * ------------------------
 * The owner delivered the trip mine model on 2026-12-06
 * (models/vanguard/tripmine/tripmine.md3, one frame, one surface
 * "s-mine", no tags). Measured from its vertices (a small md3 reader,
 * see docs/VG_FUN_MODE.md "Model frame"): it was built for the same
 * frame as the stock landmine, cylinder axis on local +X, centred on
 * y = z = 0:
 *
 *   x -1.17 .. 2.69  a square mounting block, y/z +-4.4 (its back face
 *                    at x = -1.17 is the face that touches the wall)
 *   x  2.69 .. 8.56  the mine's body, a cylinder of radius ~3.5
 *   x  8.6 .. 14     the fuse neck with two flat side levers in the
 *                    model's x/z plane (z +-3.9): "up" on the wall
 *   x 14 .. 16.97    the igniter: a rod whose tip at x ~16 carries
 *                    three thin trip prongs (to x = 16.97)
 *
 * So the frame of vg_TM_AxisFromNormal needs no change: +X out of the
 * wall puts the igniter in front, +Z up along the wall stands the
 * levers upright, and the model's back face only has to be moved onto
 * the wall: it lies 1.17 units BEHIND the model origin, so cgame draws
 * the model VG_TM_OWN_BASE_X units further out (vg_TM_ModelOrigin).
 *
 * The constants below are wall-relative ("mine coordinates"): x is
 * measured from the wall point (s.pos.trBase) along the normal, y and
 * z along axis[1] / axis[2]. qagame traces the wire from the emitter,
 * cgame draws it from the same point, and the box covers the drawn
 * model; all three use these numbers, so a client can never draw a
 * wire that is not the wire that triggers.
 */

/* How far the own model's origin sits in front of the wall: minus its
 * back face (md3 x = -1.17). Without it the mounting block would sink
 * 1.17 units into the wall. */
#define VG_TM_OWN_BASE_X     1.17f

/* The emitter: where the wire leaves the drawn model, in mine
 * coordinates. The own model's igniter tip (md3 x = 16.0, y = z = 0,
 * where the three trip prongs fan out) plus VG_TM_OWN_BASE_X. The
 * server traces the wire from here; it is the line the player sees. */
#define VG_TM_EMIT_X         17.17f
#define VG_TM_EMIT_Y         0.0f
#define VG_TM_EMIT_Z         0.0f

/* The stand-in's emitter, used only by cgame when the own model failed
 * to load (vg_CG_TripmineRegister falls back to the stock landmine.md3,
 * drawn with its base on the wall: x 0..15.31, fuse axis y = 0,
 * z = 1.5, prongs from x ~14). The wire then starts at the landmine's
 * fuse and runs parallel to the server's line (vg_TM_WireEnd), 1.5
 * units above it: the server never knows which model a client drew. */
#define VG_TM_STANDIN_EMIT_X 14.0f
#define VG_TM_STANDIN_EMIT_Y 0.0f
#define VG_TM_STANDIN_EMIT_Z 1.5f

/* The drawn model's extent in mine coordinates: x 0..VG_TM_MODEL_DEPTH
 * out of the wall, y/z within +-VG_TM_MODEL_RADIUS. The own model spans
 * x 0..18.14 (16.97 + 1.17) and y -4.23..4.39, z -4.28..4.34 (the
 * mounting block), the stand-in landmine x 0..15.31, y/z +-4.6; both
 * rounded up. The entity box (vg_TM_Bounds) is built from them so the
 * pliers find the mine where it is drawn. */
#define VG_TM_MODEL_DEPTH    18.5f
#define VG_TM_MODEL_RADIUS   5.0f

/* Shortest wire that is worth placing (units): below that the "wire"
 * would sit inside the corner and nobody could ever touch it. */
#define VG_TM_WIRE_MIN       16

/* A surface counts as a wall while |normal.z| <= this (cos of ~45 deg
 * from vertical). Floors and ceilings are refused: the design says
 * "an der Wand", and a wire from the floor straight up would be a pole. */
#define VG_TM_WALL_MAX_NZ    0.7f

/* Interval of the arming beep in cgame (ms). */
#define VG_TM_BEEP_MS        500

/* Defuse progress, the same numbers as the stock landmine
 * (LANDMINE_DISARM_RATE 3 per pliers hit, LANDMINE_TASK_COMPLETED 255,
 * engineers with explosives level 3 work twice as fast), so defusing a
 * trip mine feels exactly like defusing a landmine. Repeated here so
 * the unit test does not need g_local.h. */
#define VG_TM_DISARM_RATE    3
#define VG_TM_DISARM_DONE    255

/* ------------------------------------------------------------------ */
/* Settings                                                           */
/* ------------------------------------------------------------------ */

/**
 * The tunables, in the order of the settings table (bg_vg_tripmine.c).
 * Only append (the order is the order of vg_funinfo / the docs table).
 */
typedef enum
{
	VG_TM_ON = 0,       /* vg_fun_tripmines: 0 off, 1 on                          */
	VG_TM_CLASSES,      /* vg_fun_tripmines_classes: DEPRECATED, ignored (engineer only) */
	VG_TM_ARM,          /* vg_fun_tripmines_arm: ms until armed                    */
	VG_TM_WIRE,         /* vg_fun_tripmines_wire: max wire length, units           */
	VG_TM_DAMAGE,       /* vg_fun_tripmines_damage: explosion damage               */
	VG_TM_RADIUS,       /* vg_fun_tripmines_radius: explosion radius, units        */
	VG_TM_DELAY,        /* vg_fun_tripmines_delay: ms from the click to the blast  */
	VG_TM_PER_PLAYER,   /* vg_fun_tripmines_per_player: live mines per player      */
	VG_TM_PER_TEAM,     /* vg_fun_tripmines_per_team: live mines per team          */
	VG_TM_WIRE_VISIBLE, /* vg_fun_tripmines_wire_visible: 1 enemies see the wire   */
	VG_TM_CHARGE,       /* vg_fun_tripmines_charge: % of the charge bar per mine   */
	VG_TM_NUM_SETTINGS
} vg_tm_setting_t;

/**
 * @brief One tunable: its cvar, default string and allowed range.
 */
typedef struct
{
	const char *cvar;     /* vg_fun_tripmines*                      */
	const char *def;      /* default as registered (string)         */
	int min;              /* clamp range, inclusive                 */
	int max;
} vg_tm_setting_def_t;

/** @brief Row i of the settings table, NULL out of range. */
const vg_tm_setting_def_t *vg_TM_Setting(int i);

/**
 * @brief Clamp a raw value of setting i into its range. An out-of-range
 *        index returns 0.
 */
int vg_TM_Clamp(int i, int value);

/* ------------------------------------------------------------------ */
/* Gate                                                               */
/* ------------------------------------------------------------------ */

/* The one class that carries trip mines: PC_ENGINEER (bg_public.h;
 * repeated here so the SDK-free unit test needs no game header). */
#define VG_TM_CLASS          2

/* The class bit an operator may still have in the deprecated
 * vg_fun_tripmines_classes without getting the deprecation warning
 * (1 << VG_TM_CLASS = 4, the old default). */
#define VG_TM_CLASS_BIT      (1 << VG_TM_CLASS)

/** Why a player may (not) carry a trip mine right now. */
typedef enum
{
	VG_TM_OK = 0,
	VG_TM_NO_FUN,       /* vg_fun 0: cup mode never has trip mines         */
	VG_TM_OFF,          /* vg_fun_tripmines 0                              */
	VG_TM_NO_CLASS,     /* not an engineer (VG_TM_CLASS)                   */
	VG_TM_WAR           /* a weapon war runs: wars hand out one weapon only */
} vg_tm_gate_t;

/**
 * @brief May a player of class `cls` (PC_SOLDIER 0 .. PC_COVERTOPS 4)
 *        carry a trip mine? Only VG_TM_CLASS (the engineer) ever may.
 *        Shared by qagame (give / strip / fire / vg_tripmine answer)
 *        and cgame (limbo panel loadout), so the panel shows the mine
 *        exactly when the server will hand it out.
 * @param funOn   vg_fun is 1
 * @param on      vg_fun_tripmines (clamped)
 * @param cls     the player's (or the limbo panel's selected) class
 * @param war     a weapon war is running
 */
int vg_TM_Gate(int funOn, int on, int cls, int war);

/**
 * @brief Does the deprecated vg_fun_tripmines_classes value deserve the
 *        "ignored" warning? 1 for every value except the old default
 *        (VG_TM_CLASS_BIT, engineer only), i.e. whenever the operator
 *        asked for something the mod no longer does.
 */
int vg_TM_ClassesDeprecatedWarn(int classes);

/**
 * @brief Should the limbo panel list the trip mine in the loadout of
 *        the class it shows? Only for a playing team (1 axis, 2 allies)
 *        and only when vg_TM_Gate says the server will give it.
 *        Spectators see no loadout at all.
 */
int vg_TM_LimboShows(int funOn, int on, int team, int cls, int war);

/* ------------------------------------------------------------------ */
/* Placement                                                          */
/* ------------------------------------------------------------------ */

/** Placement verdicts (qagame turns each into a translated message). */
typedef enum
{
	VG_TM_PLACE_OK = 0,
	VG_TM_PLACE_NO_WALL,     /* nothing solid in reach                     */
	VG_TM_PLACE_NOT_WALL,    /* floor / ceiling / steep slope              */
	VG_TM_PLACE_BAD_SURFACE, /* sky, no-impact surface or a mover / entity */
	VG_TM_PLACE_NO_OPPOSITE, /* no wall within the wire length             */
	VG_TM_PLACE_TOO_SHORT,   /* opposite wall closer than VG_TM_WIRE_MIN   */
	VG_TM_PLACE_PLAYER_LIMIT,
	VG_TM_PLACE_TEAM_LIMIT
} vg_tm_place_t;

/**
 * @brief Judge the wall trace (eye -> VG_TM_REACH along the view).
 * @param fraction  trace fraction (1 = nothing hit)
 * @param normalZ   z of the hit plane's normal
 * @param world     1 when the hit is the world (not a mover / entity)
 * @param badSurf   1 for sky / no-impact surfaces
 */
int vg_TM_JudgeWall(float fraction, float normalZ, int world, int badSurf);

/**
 * @brief Judge the wire trace (wire start -> wire length along the
 *        normal). `length` is the traced distance in units.
 * @param hit 1 when the trace hit something (fraction < 1)
 */
int vg_TM_JudgeWire(int hit, float length, int startSolid);

/**
 * @brief Limit check before a placement. Counts are the live mines
 *        (armed or arming) of the player / his team. The player limit
 *        is reported first (it is the one the player can fix himself).
 */
int vg_TM_JudgeLimits(int playerCount, int teamCount, int perPlayer, int perTeam);

/**
 * @brief How many more mines this player may place right now: the
 *        smaller of the player's and the team's free slots, never
 *        below 0. qagame writes it into ps.ammo[WP_VG_TRIPMINE] so the
 *        HUD shows a count next to the trip mine icon, like the
 *        landmine's count (cg_draw_hud.c). Same limits as
 *        vg_TM_JudgeLimits: 0 here means the next placement is refused.
 */
int vg_TM_Remaining(int playerCount, int teamCount, int perPlayer, int perTeam);

/* ------------------------------------------------------------------ */
/* Orientation (model frame, emitter, box, drawn wire)                */
/* ------------------------------------------------------------------ */

/**
 * @brief The mine's model axes from the surface normal, see "Why the
 *        model frame lives here": axis[0] = the normal (out of the
 *        surface), axis[2] = world up projected into the surface plane,
 *        axis[1] = axis[2] x axis[0]. On a floor or a ceiling (the
 *        normal within ~0.6 deg of vertical) world up has no direction
 *        in the plane, so world +X is projected instead: deterministic,
 *        so every client draws the same mine. The result is orthonormal
 *        and right-handed (axis[0] x axis[1] = axis[2]), the layout of a
 *        refEntity_t axis. Usable as refEntity_t.axis directly.
 * @return 1, or 0 for a zero normal (axis untouched then).
 */
int vg_TM_AxisFromNormal(const float normal[3], float axis[3][3]);

/**
 * @brief out = origin + local[0]*axis[0] + local[1]*axis[1] + local[2]*axis[2]
 *        (a point in model coordinates to world coordinates).
 */
void vg_TM_LocalToWorld(const float origin[3], float axis[3][3], const float local[3], float out[3]);

/**
 * @brief World point of a point given in mine coordinates (x out of the
 *        wall from the wall point `origin`, y / z along axis[1] /
 *        axis[2] of vg_TM_AxisFromNormal). The one conversion behind
 *        the emitter, the stand-in's emitter and the model origin.
 * @return 1, or 0 for a zero normal (out = origin then).
 */
int vg_TM_MinePoint(const float origin[3], const float normal[3], float x, float y, float z, float out[3]);

/**
 * @brief World point of the emitter (VG_TM_EMIT_*: the own model's
 *        igniter tip) for a mine at `origin` on a surface with
 *        `normal`. qagame traces the wire from here and cgame draws it
 *        from here, so both use the same line.
 * @return 1, or 0 for a zero normal (out = origin then).
 */
int vg_TM_Emitter(const float origin[3], const float normal[3], float out[3]);

/**
 * @brief World point of the stand-in landmine's fuse
 *        (VG_TM_STANDIN_EMIT_*), where cgame starts the drawn wire when
 *        the own model could not be loaded.
 * @return 1, or 0 for a zero normal (out = origin then).
 */
int vg_TM_StandinEmitter(const float origin[3], const float normal[3], float out[3]);

/**
 * @brief Where cgame puts the refEntity origin of the model it draws:
 *        `ownModel` 1 = the delivered model, moved VG_TM_OWN_BASE_X out
 *        of the wall so its back face touches the wall; 0 = the stand-in
 *        landmine, whose base is its origin (out = origin).
 * @return 1, or 0 for a zero normal (out = origin then).
 */
int vg_TM_ModelOrigin(const float origin[3], const float normal[3], int ownModel, float out[3]);

/**
 * @brief Axis-aligned box (relative to the mine's origin) around the
 *        turned model box x 0..VG_TM_MODEL_DEPTH, y/z +-RADIUS: the
 *        entity's r.mins / r.maxs, so the box matches what is drawn.
 *        A zero normal falls back to a cube of +-RADIUS.
 */
void vg_TM_Bounds(const float normal[3], float mins[3], float maxs[3]);

/**
 * @brief The drawn wire's far end: from `start` straight along `normal`
 *        up to the plane through the server's wire end `serverEnd`
 *        (perpendicular to the normal). For the delivered model start
 *        is the server's own emitter, so the result IS serverEnd; for
 *        the stand-in landmine (fuse 1.5 units higher) or a later model
 *        whose tag_wire sits a little off the server's line the wire
 *        stays parallel to the normal instead of slanting towards the
 *        server's end point.
 */
void vg_TM_WireEnd(const float start[3], const float normal[3], const float serverEnd[3], float out[3]);

/* ------------------------------------------------------------------ */
/* Trigger                                                            */
/* ------------------------------------------------------------------ */

/**
 * @brief Does the segment a->b touch the axis-aligned box [mins,maxs]?
 *        Slab test, inclusive borders (a wire grazing a box edge counts:
 *        a body that brushes the wire triggers it). Degenerate segments
 *        (a == b) test the point.
 */
int vg_TM_SegmentHitsBox(const float a[3], const float b[3], const float mins[3], const float maxs[3]);

/**
 * @brief Does this player trigger a mine of team `mineTeam`?
 *        Only living enemies in a playing team; teammates (also the
 *        owner) and spectators never do. Team numbers as TEAM_AXIS 1 /
 *        TEAM_ALLIES 2; anything else is no playing team.
 */
int vg_TM_Triggers(int mineTeam, int playerTeam, int playerAlive);

/**
 * @brief May this player defuse the mine? The owner (to take it back)
 *        and enemies; other teammates must not remove a mate's trap.
 */
int vg_TM_CanDefuse(int mineTeam, int mineOwner, int playerTeam, int playerNum);

/**
 * @brief Defuse progress after one pliers hit: 0..VG_TM_DISARM_DONE,
 *        double speed with the engineer's level-3 skill (like the
 *        stock landmine).
 */
int vg_TM_DefuseStep(int progress, int fastHands);

/* ------------------------------------------------------------------ */
/* Charge                                                             */
/* ------------------------------------------------------------------ */

/**
 * @brief Fraction of the charge bar one placement costs.
 * @param percent  vg_fun_tripmines_charge (clamped 0..100)
 * @param upgraded the engineer's charge skill (SK_ENGINEER_STAMINA)
 *        is available: the stock landmine pays 0.33 instead of 0.5
 *        then, so the trip mine gets the same 1/3 discount.
 * Used by pmove (server and prediction) and the server's refund, so
 * both compute the identical float.
 */
float vg_TM_ChargeCoeff(int percent, int upgraded);

/* ------------------------------------------------------------------ */
/* Assets                                                             */
/* ------------------------------------------------------------------ */

#define VG_TM_ASSET_REQUIRED 1
#define VG_TM_ASSET_OPTIONAL 0

/*
 * How the assets are used (coordinator decision 2026-12-06, after the
 * owner delivered a PARTIAL set): every piece falls back on its own.
 * A delivered icon is used even while the model is still missing, and
 * a missing model keeps the stock landmine model. An all-or-nothing
 * switch (the first plan in the wishlist) would have left the
 * delivered files unused until the very last one arrives.
 *
 *   piece            own file(s), first match wins          stand-in
 *   world model      VG_TM_MODEL (shipped since v0.16.0)    landmine.md3 (stock)
 *   view model       VG_TM_MODEL_VIEW (shipped, + team      v_landmine.md3 (stock)
 *                    skins VG_TM_SKIN_VIEW_*)
 *   wire             VG_TM_WIRE_TEX, else the team pair     stock thin beam
 *                    VG_TM_WIRE_TEX_AXIS/_ALLIES
 *   place sound      VG_TM_SND_PLACE                        VG_TM_STOCK_PLACE
 *   arm beep         VG_TM_SND_ARM                          VG_TM_STOCK_ARM
 *   trigger click    VG_TM_SND_TRIGGER                      VG_TM_STOCK_TRIGGER
 *   defuse sound     VG_TM_SND_DEFUSE                       VG_TM_STOCK_DEFUSE
 *   kill feed icon   VG_TM_ICON, else VG_TM_ICON_SELECT     landmine icon (stock)
 *   selection icon   VG_TM_ICON_SELECT                      landmine icon (stock)
 *
 * "Required" below therefore only means "part of the complete set the
 * wishlist asks for": vg_TM_AssetsSummary counts them for the operator
 * (vg_fun_tripmines_assets) and the log; nothing is switched off when
 * one is missing.
 */

/** @brief One file of the owner's asset contract (wishlist 3.5). */
typedef struct
{
	const char *path;
	int required;         /* VG_TM_ASSET_REQUIRED / _OPTIONAL */
} vg_tm_asset_t;

/* The paths (fixed by the wishlist; cgame registers them by name). */
#define VG_TM_MODEL          "models/vanguard/tripmine/tripmine.md3"
/* The models' texture as delivered (2026-12-06). The md3 files name it
 * "models/weapons2/tripmine/s-mine.jpg"; the shader of that name in
 * etmain/scripts/vanguard_tripmine.shader maps it to this file (why:
 * see there). Until v0.16.0 the wishlist's planned names were listed
 * here (tripmine.tga and an optional tripmine_led.tga); the delivered
 * model has one texture and no LED surface, so the contract now names
 * the file that really exists. */
#define VG_TM_MODEL_TEX      "models/vanguard/tripmine/s-mine.jpg"
#define VG_TM_MODEL_VIEW     "models/vanguard/tripmine/v_tripmine.md3"
/* The first-person model's team skins (v0.16.0, VanguardMod's own text
 * files): the delivered v_tripmine.md3 names the Axis sleeve for its
 * hand, stock ET dresses each team's first-person arms by skin (see the
 * skin files). Registered only together with VG_TM_MODEL_VIEW. */
#define VG_TM_SKIN_VIEW_AXIS   "models/vanguard/tripmine/tripmine_axis.skin"
#define VG_TM_SKIN_VIEW_ALLIES "models/vanguard/tripmine/tripmine_allied.skin"
#define VG_TM_WIRE_TEX       "gfx/vanguard/tripwire.tga"
/* Team-coloured wire (delivered 2026-12-06 as wire_red / wire_blue,
 * 64x64, a rope band across the middle that tiles along x): red for
 * Axis, blue for Allies, used when the single VG_TM_WIRE_TEX is absent
 * and BOTH team files exist (one colour alone would tell the teams
 * apart wrongly). */
#define VG_TM_WIRE_TEX_AXIS   "gfx/vanguard/tripwire_axis.tga"
#define VG_TM_WIRE_TEX_ALLIES "gfx/vanguard/tripwire_allies.tga"
#define VG_TM_SND_PLACE      "sound/vanguard/tripmine/tripmine_place.wav"
#define VG_TM_SND_ARM        "sound/vanguard/tripmine/tripmine_arm.wav"
#define VG_TM_SND_TRIGGER    "sound/vanguard/tripmine/tripmine_trigger.wav"
#define VG_TM_SND_DEFUSE     "sound/vanguard/tripmine/tripmine_defuse.wav"
#define VG_TM_ICON           "icons/iconw_tripmine.tga"
#define VG_TM_ICON_SELECT    "icons/iconw_tripmine_1_select.tga"

/*
 * Stock W:ET pak0 sounds used while the own ones are missing (every
 * client has pak0, nothing is shipped for them):
 *   place    the short metallic "locked" clack of a door. The owner's
 *            delivery of 2026-12-06 named "tripmine_set.wav" is this
 *            very file (byte-identical), so it is referenced from pak0
 *            instead of copying a stock file into our pk3.
 *   arm      the grenade fuse tick, short and quiet enough to repeat
 *            every VG_TM_BEEP_MS.
 *   trigger  the stock dry-fire click: "klick" before the blast.
 *   defuse   the ammo pick-up sound: the mine is taken off the wall.
 */
#define VG_TM_STOCK_PLACE    "sound/movers/doors/default_door_locked.wav"
#define VG_TM_STOCK_ARM      "sound/weapons/grenade/gren_timer1.wav"
#define VG_TM_STOCK_TRIGGER  "sound/weapons/misc/fire_dry.wav"
#define VG_TM_STOCK_DEFUSE   "sound/misc/am_pkup.wav"

/** @brief Number of files in the contract. */
int vg_TM_AssetCount(void);

/** @brief File i of the contract, NULL out of range. */
const vg_tm_asset_t *vg_TM_Asset(int i);

/**
 * @brief Are ALL required files there (the complete set of the
 *        wishlist)? `exists(path)` returns non-zero for a usable file;
 *        `missing` (may be NULL) gets the first missing required path.
 *        Informational only, see above.
 */
int vg_TM_AssetsPresent(int (*exists)(const char *path), const char **missing);

/**
 * @brief Count the installed files of the contract.
 * @param[out] reqHave / reqTotal  required files present / in the list
 * @param[out] optHave / optTotal  optional files present / in the list
 *        Any pointer may be NULL.
 */
void vg_TM_AssetsSummary(int (*exists)(const char *path), int *reqHave, int *reqTotal, int *optHave, int *optTotal);

/**
 * @brief Which wire texture to use: 0 = stock beam, 1 = the single
 *        VG_TM_WIRE_TEX, 2 = the team pair (both files needed).
 */
int vg_TM_WireChoice(int haveSingle, int haveAxis, int haveAllies);

#endif /* VANGUARD_GAME_BG_VG_TRIPMINE_H */

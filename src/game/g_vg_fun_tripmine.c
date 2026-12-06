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
 * g_vg_fun_tripmine.c — qagame side of the fun-mode trip mine (v0.15.0).
 *
 * The mine entity
 * ---------------
 * A placed mine is an ET_MISSILE with s.weapon WP_VG_TRIPMINE and
 * methodOfDeath MOD_VG_TRIPMINE, like the stock landmine is an
 * ET_MISSILE with WP_LANDMINE. Reusing the missile type gives us, for
 * free and without touching the network protocol: the engineer's disarm
 * cursor hint (g_main.c), the pliers trace (CONTENTS_CORPSE is in
 * MASK_SHOT, exactly like dynamite and landmines), the pause handling
 * of missiles and G_ExplodeMissile for the blast. Omni-bot ignores
 * missiles with a weapon it does not know (InvalidEntity in
 * g_etbot_interface.cpp), so bots neither crash on it nor "see" it:
 * they walk into wires, which is what a trap is for.
 *
 * It never moves: TR_STATIONARY and clipmask 0, so G_RunMissile's
 * per-frame trace hits nothing and only runs our think.
 *
 * Networked fields (read by cg_vg_tripmine.c):
 *   s.pos.trBase   the point on the wall (model origin = mounting surface)
 *   s.angles2      the wall normal (unit vector, the wire direction)
 *   s.origin2      the wire's end on the opposite wall; the wire runs
 *                  from the emitter (vg_TM_Emitter: the model's igniter,
 *                  derived from trBase + angles2 on both sides, so it is
 *                  not sent) along the normal to here
 *   s.teamNum      the owner's team; s.clientNum the owner
 *   s.time         placement time (cgame plays the place sound once)
 *   s.effect1Time  the moment it is armed (cgame beeps until then)
 *   s.effect2Time  the moment the wire was touched (click), 0 = not yet
 *   s.effect3Time  the moment it was defused (defuse sound, stop
 *                  drawing; freed VG_TM_LINGER ms later), 0 = not
 *   s.modelindex2  1 = enemies see the wire (vg_fun_tripmines_wire_visible)
 * Server-only:
 *   timestamp      when the triggered mine explodes, 0 = not triggered
 *   count          the owner's pers.enterTime: a mine whose owner left
 *                  (and whose slot a new player took) is removed
 *   health         defuse progress 0..VG_TM_DISARM_DONE (also sent to
 *                  the client as the stock disarm hint's progress)
 *
 * Old clients: a client always runs the mod's own cgame (sv_pure), so
 * there is no "old cgame" that could see an unknown weapon number. The
 * engine is untouched (weapon 57 < MAX_WEAPONS 64 fits the networked
 * weapon bits and ammo arrays, like the Venom's 56).
 *
 * Clean-room: own code, built on the stock landmine / dynamite code of
 * ETLegacy (g_weapon.c, g_missile.c); no other mod's trip mine was
 * looked at (see bg_vg_tripmine.h).
 */

#include "g_local.h"
#include "g_vanguard.h"
#include "g_vg_fun_tripmine.h"
#include "bg_vg_tripmine.h"
#include "bg_vg_funwar.h"         /* VG_WW_NONE: no trip mines during a weapon war */
#include "bg_vg_i18n.h"           /* vg_Tr: translatable player texts (docs/I18N.md) */

/* g_client.c, not exported through g_local.h (the Venom and Lua
 * declare it locally the same way). */
void AddWeaponToPlayer(gclient_t *client, weapon_t weapon, int ammo, int ammoclip, qboolean setcurrent);

/* How long a defused mine stays (invisible, inert) so every client gets
 * at least one snapshot with s.effect3Time set and plays the defuse
 * sound (ms; > 2 snapshots at sv_fps 20). */
#define VG_TM_LINGER 300

/* How often an armed mine re-traces its wire against the world (ms).
 * A door that closes across the corridor cuts the wire there; when it
 * opens again the wire reaches the far wall again. Not per frame: one
 * trace per mine per 1/4 s is plenty for a door. */
#define VG_TM_RETRACE_MS 250

/*
 * Cached settings. File-static like the other fun groups' caches: per
 * server process, refreshed at most every 250 ms of level time, because
 * vg_Fun_GetInt is a registry walk plus a cvar update and ClientThink
 * asks for every client every frame.
 */
static struct
{
	int lastRead;
	int value[VG_TM_NUM_SETTINGS];
} s_vg_tm;

/* Read-only answer of the map-start asset check ("required/total"). */
static vmCvar_t vg_fun_tripmines_assets;

/**
 * @brief The clamped, effective (map settings first) value of a setting.
 */
static int vg_TM_Get(int i)
{
	if (!s_vg_tm.lastRead || level.time - s_vg_tm.lastRead >= 250 || level.time < s_vg_tm.lastRead)
	{
		int k;

		for (k = 0; k < VG_TM_NUM_SETTINGS; k++)
		{
			const vg_tm_setting_def_t *d = vg_TM_Setting(k);

			s_vg_tm.value[k] = vg_TM_Clamp(k, vg_Fun_GetInt(d->cvar, atoi(d->def)));
		}
		/* 0 means "never read": keep the marker non-zero at level.time 0. */
		s_vg_tm.lastRead = level.time ? level.time : 1;
	}
	return s_vg_tm.value[i];
}

void vg_FunTripmine_RegisterCvars(void)
{
	int i;

	/* All tunables from the one settings table, so names, defaults and
	 * the clamping in bg_vg_tripmine.c cannot drift apart. Archived like
	 * every fun cvar. */
	for (i = 0; i < VG_TM_NUM_SETTINGS; i++)
	{
		const vg_tm_setting_def_t *d = vg_TM_Setting(i);

		vg_Fun_RegisterCvar(d->cvar, d->def, CVAR_ARCHIVE);
	}

	/* Not a setting: which of the owner's files are installed, like
	 * vg_fun_venom_available. CVAR_ROM, outside the fun registry (it is
	 * no switch and no map setting). */
	trap_Cvar_Register(&vg_fun_tripmines_assets, "vg_fun_tripmines_assets", "0/0", CVAR_ROM);
}

/**
 * @brief trap_FS_FOpenFile as the existence callback of the asset
 *        summary. An empty file is as useless as a missing one.
 */
static int vg_TM_FileExists(const char *path)
{
	fileHandle_t f;
	int          len = trap_FS_FOpenFile(path, &f, FS_READ);

	if (len < 0)
	{
		return 0;
	}
	trap_FS_FCloseFile(f);
	return len > 0 ? 1 : 0;
}

void vg_FunTripmine_Init(void)
{
	int rh, rt, oh, ot;

	s_vg_tm.lastRead = 0;

	/* weapFireTable (g_weapon.c) is indexed by weapon number without a
	 * compile-time check; a row in the wrong place would silently make
	 * fire do nothing (or fire another weapon's function). Cheap guard,
	 * once per map, loud in the server log. */
	if (GetWeaponFireTableData(WP_VG_TRIPMINE)->weapon != WP_VG_TRIPMINE || GetWeaponFireTableData(WP_VENOM)->weapon != WP_VENOM)
	{
		G_Printf("^1VG_Tripmine: weapFireTable rows out of order - trip mine / Venom fire disabled\n");
	}

	/* The server only reports: every piece falls back on its own in
	 * cgame (bg_vg_tripmine.h), so nothing here switches the feature
	 * off. Every client downloads the same mod pk3, so "the server has
	 * the file" equals "every client has it". Once per map: pk3s do not
	 * change while a map runs. */
	vg_TM_AssetsSummary(vg_TM_FileExists, &rh, &rt, &oh, &ot);
	trap_Cvar_Set("vg_fun_tripmines_assets", va("%d/%d", rh, rt));
	trap_Cvar_Update(&vg_fun_tripmines_assets);

	/* vg_fun_tripmines_classes is deprecated and ignored (engineer
	 * only). Read through the fun helper like every other setting, so a
	 * .vgfun map file that still sets it is noticed as well. Printed
	 * with G_Printf (not developer-only) once per map, and only while
	 * the feature is on: an operator who asked for "all classes" must
	 * be able to find out why soldiers no longer get the mine, and the
	 * old default 4 stays silent. */
	if (vg_Fun_IsActive() && vg_TM_Get(VG_TM_ON) && vg_TM_ClassesDeprecatedWarn(vg_TM_Get(VG_TM_CLASSES)))
	{
		G_Printf("VG_Tripmine: vg_fun_tripmines_classes %d is deprecated and ignored - trip mines are engineer-only\n",
		         vg_TM_Get(VG_TM_CLASSES));
	}

	if (vg_Fun_IsActive())
	{
		G_DPrintf("VG_Tripmine: own assets %d/%d required, %d/%d optional (missing pieces use stock ET stand-ins)\n", rh, rt, oh, ot);
	}
}

/**
 * @brief The carry gate for one client (bg rules + live state).
 */
static int vg_TM_GateFor(gentity_t *ent)
{
	/* No class mask any more: vg_TM_Gate only lets the engineer through
	 * (deprecated vg_fun_tripmines_classes, see bg_vg_tripmine.h). */
	return vg_TM_Gate(vg_Fun_IsActive() ? 1 : 0, vg_TM_Get(VG_TM_ON),
	                  ent->client->sess.playerType, vg_FunWeaponWar_Mode() != VG_WW_NONE ? 1 : 0);
}

/**
 * @brief Remove the trip mine from a client (bit, ammo, current
 *        weapon), the same steps as the Venom's strip: if it was in
 *        hand, EV_WEAPONSWITCHED with weapon 0 makes cgame pick the next
 *        best weapon. No Omni-bot event: bots never get it.
 */
static void vg_TM_Strip(gentity_t *ent)
{
	gclient_t *client = ent->client;

	COM_BitClear(client->ps.weapons, WP_VG_TRIPMINE);
	client->ps.ammo[WP_VG_TRIPMINE]     = 0;
	client->ps.ammoclip[WP_VG_TRIPMINE] = 0;

	if (client->ps.weapon == WP_VG_TRIPMINE)
	{
		client->ps.weapon = 0;
		G_AddEvent(ent, EV_WEAPONSWITCHED, 0);
	}
}

/* Defined in the placement section below. */
static void vg_TM_Count(int clientNum, int team, int *mine, int *teamCount);

/*
 * Live mine counts for the HUD count, computed once per server frame for
 * all clients and both teams (one pass over the entities) instead of one
 * entity walk per holder per frame. `frame` is level.framenum of the
 * pass; -1 = never.
 */
static struct
{
	int frame;
	int own[MAX_CLIENTS];
	int team[TEAM_NUM_TEAMS];
} s_vg_tm_live = { -1, { 0 }, { 0 } };

/**
 * @brief Refresh s_vg_tm_live when the frame changed.
 */
static void vg_TM_LiveCounts(void)
{
	gentity_t *e;
	int       i;

	if (s_vg_tm_live.frame == level.framenum)
	{
		return;
	}
	s_vg_tm_live.frame = level.framenum;
	Com_Memset(s_vg_tm_live.own, 0, sizeof(s_vg_tm_live.own));
	Com_Memset(s_vg_tm_live.team, 0, sizeof(s_vg_tm_live.team));
	/* Same filter as vg_TM_Count (live = arming or armed, not defused),
	 * so the HUD count and the placement check never disagree. */
	for (i = MAX_CLIENTS, e = &g_entities[MAX_CLIENTS]; i < level.num_entities; i++, e++)
	{
		if (!e->inuse || e->s.eType != ET_MISSILE || e->methodOfDeath != MOD_VG_TRIPMINE || e->s.effect3Time)
		{
			continue;
		}
		if (e->s.clientNum >= 0 && e->s.clientNum < MAX_CLIENTS)
		{
			s_vg_tm_live.own[e->s.clientNum]++;
		}
		if (e->s.teamNum >= 0 && e->s.teamNum < TEAM_NUM_TEAMS)
		{
			s_vg_tm_live.team[e->s.teamNum]++;
		}
	}
}

void vg_FunTripmine_ClientThink(gentity_t *ent)
{
	gclient_t *client = ent->client;
	qboolean  has;

	if (!client)
	{
		return;
	}
	has = COM_BitCheck(client->ps.weapons, WP_VG_TRIPMINE) ? qtrue : qfalse;

	/* Cup mode: only the safety net (a holder after a mode change loses
	 * it); nothing else runs, not even the cached settings read. */
	if (!vg_Fun_IsActive())
	{
		if (has)
		{
			vg_TM_Strip(ent);
		}
		return;
	}

	/* Only living players in a team are given anything; a dead or
	 * limbo player keeps what he has until he is alive again (the
	 * respawn clears the weapon bits anyway). */
	if (client->ps.stats[STAT_HEALTH] <= 0 || (client->ps.pm_flags & PMF_LIMBO)
	    || (client->sess.sessionTeam != TEAM_AXIS && client->sess.sessionTeam != TEAM_ALLIES))
	{
		return;
	}

	/* Bots do not place trip mines (Omni-bot has no trip mine in its
	 * weapon list and would only carry dead weight); they trigger and
	 * suffer them like everyone else. */
	if (vg_TM_GateFor(ent) == VG_TM_OK && !(ent->r.svFlags & SVF_BOT))
	{
		if (!has)
		{
			/* Given here instead of only at spawn: switching the feature
			 * on (rcon, !insanity tripmines 1) equips the engineers at
			 * once, and a class switch by the fun class stealing is
			 * followed the same frame. Ammo / clip 1 although the mine
			 * uses none: an empty clip would play the "last shot" hand
			 * animation and let cgame treat the item as empty. */
			AddWeaponToPlayer(client, WP_VG_TRIPMINE, 1, 1, qfalse);
		}
		/* HUD count like the landmine's: ps.ammo holds how many more
		 * mines he may place (vg_TM_Remaining), ps.ammoclip stays 1
		 * (see above). The weapon has useAmmo qfalse, so pmove never
		 * spends or checks ps.ammo for it, cgame's CG_WeaponHasAmmo
		 * still sees the clip, and the stock ammo code (packs, fun
		 * infinite ammo, class steal, drops) skips it. Rewritten every
		 * frame, so nothing else can leave a wrong number behind. */
		vg_TM_LiveCounts();
		client->ps.ammo[WP_VG_TRIPMINE] = vg_TM_Remaining(s_vg_tm_live.own[ent->s.number],
		                                                  s_vg_tm_live.team[client->sess.sessionTeam],
		                                                  vg_TM_Get(VG_TM_PER_PLAYER), vg_TM_Get(VG_TM_PER_TEAM));
	}
	else if (has)
	{
		vg_TM_Strip(ent);
	}
}

/* ------------------------------------------------------------------ */
/* Placement                                                          */
/* ------------------------------------------------------------------ */

/**
 * @brief Count the live mines (arming or armed, not defused) of a
 *        player and of a team.
 */
static void vg_TM_Count(int clientNum, int team, int *mine, int *teamCount)
{
	gentity_t *e = &g_entities[MAX_CLIENTS];
	int       i;

	*mine      = 0;
	*teamCount = 0;
	for (i = MAX_CLIENTS; i < level.num_entities; i++, e++)
	{
		if (!e->inuse || e->s.eType != ET_MISSILE || e->methodOfDeath != MOD_VG_TRIPMINE || e->s.effect3Time)
		{
			continue;
		}
		if (e->s.teamNum == team)
		{
			(*teamCount)++;
		}
		if (e->s.clientNum == clientNum)
		{
			(*mine)++;
		}
	}
}

/**
 * @brief Give back the charge pmove took for a placement the server
 *        refused. pmove: weaponChargeTime += coeff * chargeTime (coeff
 *        1: = serverTime), so the inverse restores the bar.
 */
static void vg_TM_Refund(gentity_t *ent)
{
	gclient_t *client = ent->client;
	int       team    = client->sess.sessionTeam;
	int       chargeTime;
	float     coeff;

	if (team != TEAM_AXIS && team != TEAM_ALLIES)
	{
		return;
	}
	chargeTime = level.engineerChargeTime[team - 1];
	coeff      = vg_TM_ChargeCoeff(vg_TM_Get(VG_TM_CHARGE),
	                               BG_IsSkillAvailable(client->sess.skill, SK_EXPLOSIVES_AND_CONSTRUCTION, SK_ENGINEER_STAMINA) ? 1 : 0);
	if (coeff == 1.f)
	{
		client->ps.classWeaponTime = level.time - chargeTime;
	}
	else
	{
		client->ps.classWeaponTime -= (int)(coeff * chargeTime);
	}
}

/**
 * @brief Tell the player why nothing was placed (centre print, a vg_Tr
 *        sentence the player's cgame translates).
 */
static void vg_TM_Refuse(gentity_t *ent, int why)
{
	const char *msg;

	switch (why)
	{
	case VG_TM_PLACE_NO_WALL:
		msg = vg_Tr("Aim at a wall within reach to place the trip mine.");
		break;
	case VG_TM_PLACE_NOT_WALL:
		msg = vg_Tr("Trip mines only go on walls, not on floors or ceilings.");
		break;
	case VG_TM_PLACE_BAD_SURFACE:
		msg = vg_Tr("The trip mine cannot be placed here.");
		break;
	case VG_TM_PLACE_NO_OPPOSITE:
		msg = vg_Tr("No opposite wall within %d units for the wire.", vg_TM_Get(VG_TM_WIRE));
		break;
	case VG_TM_PLACE_TOO_SHORT:
		msg = vg_Tr("Not enough room for the wire here.");
		break;
	case VG_TM_PLACE_PLAYER_LIMIT:
		msg = vg_Tr("You already have %d trip mines (the limit).", vg_TM_Get(VG_TM_PER_PLAYER));
		break;
	case VG_TM_PLACE_TEAM_LIMIT:
		msg = vg_Tr("Your team already has %d trip mines (the limit).", vg_TM_Get(VG_TM_PER_TEAM));
		break;
	default:
		return;
	}
	/* Developer line with the verdict number, for rig tests and server
	 * operators chasing "nothing happens" reports. */
	G_DPrintf("VG_Tripmine: refuse client=%d reason=%d\n", ent->s.number, why);
	trap_SendServerCommand(ent - g_entities, va("cp \"%s\" 1", msg));
}

/* Forward declaration: the mine's think. */
static void vg_TM_Think(gentity_t *mine);

gentity_t *vg_FunTripmine_Fire(gentity_t *ent)
{
	gclient_t *client = ent->client;
	vec3_t    eye, fwd, end, normal, wireStart, wireEnd;
	trace_t   tr;
	gentity_t *mine;
	int       verdict, mineCount, teamCount, wireLen;
	float     len;

	/* Safety: the item can only be fired when held, and only held when
	 * allowed; a mode change between the two strips it here too. */
	if (vg_TM_GateFor(ent) != VG_TM_OK || (ent->r.svFlags & SVF_BOT))
	{
		vg_TM_Refund(ent);
		vg_TM_Strip(ent);
		return NULL;
	}

	/* The wall in front of the eye. ps.viewangles / viewheight like the
	 * pliers (Weapon_Engineer): the mine goes where the player looks,
	 * not where the muzzle offset of a gun would be. MASK_SOLID so
	 * movers are hit too (and refused) instead of looked through. */
	AngleVectors(client->ps.viewangles, fwd, NULL, NULL);
	VectorCopy(client->ps.origin, eye);
	eye[2] += client->ps.viewheight;
	VectorMA(eye, VG_TM_REACH, fwd, end);
	trap_Trace(&tr, eye, NULL, NULL, end, ent->s.number, MASK_SOLID);

	verdict = vg_TM_JudgeWall(tr.startsolid ? 1.f : tr.fraction, tr.plane.normal[2],
	                          tr.entityNum == ENTITYNUM_WORLD ? 1 : 0,
	                          (tr.surfaceFlags & (SURF_SKY | SURF_NOIMPACT)) ? 1 : 0);
	if (verdict != VG_TM_PLACE_OK)
	{
		vg_TM_Refuse(ent, verdict);
		vg_TM_Refund(ent);
		return NULL;
	}
	VectorCopy(tr.plane.normal, normal);

	/* The wire: from the emitter (the drawn model's igniter tip, see
	 * vg_TM_Emitter in bg_vg_tripmine.h) along the normal to the first
	 * solid surface, at most _wire units. cgame draws the wire from the
	 * very same point, so the line that triggers is the line you see
	 * (before v0.16.0 it started 4 units in front of the wall, hidden
	 * inside the model). A corner so tight that the emitter is already
	 * inside the opposite brush reads as startsolid = "not enough room":
	 * the model would stick into that wall. */
	wireLen = vg_TM_Get(VG_TM_WIRE);
	vg_TM_Emitter(tr.endpos, normal, wireStart);
	VectorMA(wireStart, wireLen, normal, end);
	{
		trace_t wt;

		trap_Trace(&wt, wireStart, NULL, NULL, end, ent->s.number, MASK_SOLID);
		len     = wt.fraction * wireLen;
		verdict = vg_TM_JudgeWire(wt.fraction < 1.f ? 1 : 0, len, wt.startsolid ? 1 : 0);
		VectorCopy(wt.endpos, wireEnd);
	}
	if (verdict != VG_TM_PLACE_OK)
	{
		vg_TM_Refuse(ent, verdict);
		vg_TM_Refund(ent);
		return NULL;
	}

	vg_TM_Count(ent->s.number, client->sess.sessionTeam, &mineCount, &teamCount);
	verdict = vg_TM_JudgeLimits(mineCount, teamCount, vg_TM_Get(VG_TM_PER_PLAYER), vg_TM_Get(VG_TM_PER_TEAM));
	if (verdict != VG_TM_PLACE_OK)
	{
		vg_TM_Refuse(ent, verdict);
		vg_TM_Refund(ent);
		return NULL;
	}

	mine                      = G_Spawn();
	mine->classname           = "vg_tripmine";
	mine->s.eType             = ET_MISSILE;
	mine->s.weapon            = WP_VG_TRIPMINE;
	mine->methodOfDeath       = MOD_VG_TRIPMINE;
	mine->splashMethodOfDeath = MOD_VG_TRIPMINE;
	mine->splashDamage        = vg_TM_Get(VG_TM_DAMAGE);
	mine->splashRadius        = vg_TM_Get(VG_TM_RADIUS);
	mine->parent              = ent;
	/* Not the owner: the engine's traces skip entities whose r.ownerNum
	 * is the tracing entity, so the owner's own pliers would never hit
	 * his mine (found in the rig test). The owner is s.clientNum (sent
	 * to clients anyway) and parent; vg_TM_Explode restores r.ownerNum
	 * for G_ExplodeMissile's event. */
	mine->r.ownerNum          = ENTITYNUM_WORLD;
	mine->s.clientNum         = ent->s.number;
	mine->s.teamNum           = client->sess.sessionTeam;
	mine->count               = client->pers.enterTime;
	mine->takedamage          = qfalse;
	mine->health              = 0;
	/* CONTENTS_CORPSE like dynamite and landmines: the pliers trace
	 * (MASK_SHOT) finds it, players walk through it, and it never
	 * blocks a wire or another placement trace (MASK_SOLID). */
	mine->r.contents = CONTENTS_CORPSE;
	mine->clipmask   = 0;
	/* The box around the model as it is drawn (it stands
	 * VG_TM_MODEL_DEPTH units out of the wall since v0.16.0): a cube
	 * around the wall point was half inside the brush and missed the
	 * fuse end, so aiming the pliers at the visible fuse did nothing. */
	vg_TM_Bounds(normal, mine->r.mins, mine->r.maxs);

	mine->s.pos.trType = TR_STATIONARY;
	mine->s.pos.trTime = level.time;
	G_SetOrigin(mine, tr.endpos);
	VectorCopy(normal, mine->s.angles2);
	VectorCopy(wireEnd, mine->s.origin2);
	mine->s.time        = level.time;
	mine->s.effect1Time = level.time + vg_TM_Get(VG_TM_ARM);
	mine->s.effect2Time = 0;
	mine->s.effect3Time = 0;
	mine->s.modelindex2 = vg_TM_Get(VG_TM_WIRE_VISIBLE);
	mine->timestamp     = 0;

	mine->think     = vg_TM_Think;
	mine->nextthink = level.time + FRAMETIME;
	trap_LinkEntity(mine);

	/* Developer line; the wire ends let a rig test put a bot on the wire. */
	G_DPrintf("VG_Tripmine: place client=%d mine=%d team=%d at=(%.0f %.0f %.0f) end=(%.0f %.0f %.0f) wire=%.0f arm=%dms (player %d/%d, team %d/%d)\n",
	          ent->s.number, mine->s.number, mine->s.teamNum,
	          (double)mine->s.pos.trBase[0], (double)mine->s.pos.trBase[1], (double)mine->s.pos.trBase[2],
	          (double)mine->s.origin2[0], (double)mine->s.origin2[1], (double)mine->s.origin2[2],
	          (double)len, vg_TM_Get(VG_TM_ARM),
	          mineCount + 1, vg_TM_Get(VG_TM_PER_PLAYER), teamCount + 1, vg_TM_Get(VG_TM_PER_TEAM));
	return NULL;
}

/* ------------------------------------------------------------------ */
/* The mine's life                                                    */
/* ------------------------------------------------------------------ */

/**
 * @brief Is the owner still the same player in the same team? A mine
 *        is his trap: when he leaves or changes team it goes (the stock
 *        landmines do the same via G_ExplodeMines with
 *        g_landminetimeout; a trip mine owned by nobody could not even
 *        name a killer).
 */
static qboolean vg_TM_OwnerValid(gentity_t *mine)
{
	gentity_t *o = mine->parent;

	return (o && o->inuse && o->client && o->client->pers.connected == CON_CONNECTED
	        && o->client->pers.enterTime == mine->count
	        && (int)o->client->sess.sessionTeam == mine->s.teamNum) ? qtrue : qfalse;
}

/**
 * @brief Wire start (the model's emitter) from the mine's state; the
 *        same function cgame uses to draw it (vg_TM_Emitter).
 */
static void vg_TM_WireStart(gentity_t *mine, vec3_t out)
{
	vg_TM_Emitter(mine->s.pos.trBase, mine->s.angles2, out);
}

/**
 * @brief The blast: the stock missile explosion with the landmine's
 *        effect (cgame plays it for s.weapon WP_LANDMINE).
 */
static void vg_TM_Explode(gentity_t *mine)
{
	vec3_t org;

	G_DPrintf("VG_Tripmine: explode mine=%d owner=%d damage=%d radius=%d\n",
	          mine->s.number, mine->s.clientNum, mine->splashDamage, mine->splashRadius);

	/* Explode in front of the wall: from the wall point itself the
	 * radius damage's visibility traces could start inside the brush.
	 * VG_TM_WIRE_OFS along the normal, as before v0.16.0 (not the
	 * emitter: that sits ~17 units out at the model's igniter tip,
	 * which would shift the blast away from the wall). */
	VectorMA(mine->s.pos.trBase, VG_TM_WIRE_OFS, mine->s.angles2, org);
	G_SetOrigin(mine, org);
	/* The stock landmine explosion (sound, particles, mark) via
	 * EV_MISSILE_MISS + s.weapon; the kill is still MOD_VG_TRIPMINE
	 * because G_ExplodeMissile uses splashMethodOfDeath, and the
	 * attacker is mine->parent, the owner. */
	mine->s.weapon   = WP_LANDMINE;
	mine->think      = NULL;
	mine->r.ownerNum = mine->s.clientNum;   /* G_ExplodeMissile copies it into the event */
	G_ExplodeMissile(mine);
}

/**
 * @brief Re-trace the wire against the world (doors), see
 *        VG_TM_RETRACE_MS.
 */
static void vg_TM_Retrace(gentity_t *mine)
{
	vec3_t  start, end;
	trace_t tr;

	vg_TM_WireStart(mine, start);
	VectorMA(start, vg_TM_Get(VG_TM_WIRE), mine->s.angles2, end);
	trap_Trace(&tr, start, NULL, NULL, end, mine->s.number, MASK_SOLID);
	if (!VectorCompare(tr.endpos, mine->s.origin2))
	{
		VectorCopy(tr.endpos, mine->s.origin2);
	}
}

/**
 * @brief Does a living enemy touch the wire? Returns his client number
 *        or -1. All bodies in the wire's bounding box are tested, not
 *        only the first one a trace would hit: a teammate standing in
 *        the wire must not shield the enemy behind him.
 */
static int vg_TM_FindTrigger(gentity_t *mine)
{
	vec3_t start, mins, maxs;
	int    touch[MAX_GENTITIES];
	int    i, k, num;

	vg_TM_WireStart(mine, start);
	for (k = 0; k < 3; k++)
	{
		mins[k] = MIN(start[k], mine->s.origin2[k]) - 1.f;
		maxs[k] = MAX(start[k], mine->s.origin2[k]) + 1.f;
	}
	num = trap_EntitiesInBox(mins, maxs, touch, MAX_GENTITIES);
	for (i = 0; i < num; i++)
	{
		gentity_t *p = &g_entities[touch[i]];

		if (touch[i] >= MAX_CLIENTS || !p->inuse || !p->client)
		{
			continue;
		}
		if (p->client->ps.pm_flags & PMF_LIMBO)
		{
			continue;
		}
		if (!vg_TM_Triggers(mine->s.teamNum, p->client->sess.sessionTeam, p->health > 0 ? 1 : 0))
		{
			continue;
		}
		/* r.absmin/absmax: the current hull (standing, crouched or
		 * prone), already in world space. */
		if (vg_TM_SegmentHitsBox(start, mine->s.origin2, p->r.absmin, p->r.absmax))
		{
			return touch[i];
		}
	}
	return -1;
}

static void vg_TM_Think(gentity_t *mine)
{
	int victim;

	mine->nextthink = level.time + FRAMETIME;

	/* Defused: linger invisibly until every client heard the sound. */
	if (mine->s.effect3Time)
	{
		if (level.time >= mine->s.effect3Time + VG_TM_LINGER)
		{
			G_FreeEntity(mine);
		}
		return;
	}

	if (!vg_TM_OwnerValid(mine))
	{
		G_DPrintf("VG_Tripmine: remove mine=%d (owner left or changed team)\n", mine->s.number);
		G_FreeEntity(mine);
		return;
	}

	/* Cup mode can only come from a map change (vg_fun is latched),
	 * which frees every entity anyway; switching the feature off with
	 * rcon / !insanity disarms the live mines silently, so turning it
	 * off really means "no trip mines". */
	if (!vg_Fun_IsActive() || !vg_TM_Get(VG_TM_ON))
	{
		G_FreeEntity(mine);
		return;
	}

	if (mine->timestamp)
	{
		if (level.time >= mine->timestamp)
		{
			vg_TM_Explode(mine);
		}
		return;
	}

	if (level.time < mine->s.effect1Time)
	{
		return;   /* still arming (cgame beeps) */
	}

	if (level.time - mine->wait >= VG_TM_RETRACE_MS || level.time < mine->wait)
	{
		vg_TM_Retrace(mine);
		mine->wait = level.time;
	}

	victim = vg_TM_FindTrigger(mine);
	if (victim < 0)
	{
		return;
	}

	/* Click now (cgame plays it on the s.effect2Time change), boom
	 * after the delay. Once triggered it cannot be defused any more. */
	mine->s.effect2Time = level.time;
	mine->timestamp     = level.time + vg_TM_Get(VG_TM_DELAY);
	G_DPrintf("VG_Tripmine: trigger mine=%d victim=%d delay=%dms\n", mine->s.number, victim, vg_TM_Get(VG_TM_DELAY));
	if (level.time >= mine->timestamp)
	{
		vg_TM_Explode(mine);
	}
}

void vg_FunTripmine_Paused(gentity_t *mine)
{
	/* A paused match freezes the trap: arming, a running trigger delay
	 * and a defuse linger continue where they stopped. Shifting every
	 * timestamp by the paused frame keeps the remaining times. */
	mine->s.time += level.frameTime;
	mine->s.effect1Time += level.frameTime;
	if (mine->s.effect2Time)
	{
		mine->s.effect2Time += level.frameTime;
	}
	if (mine->s.effect3Time)
	{
		mine->s.effect3Time += level.frameTime;
	}
	if (mine->timestamp)
	{
		mine->timestamp += level.frameTime;
	}
	mine->nextthink += level.frameTime;
}

/* ------------------------------------------------------------------ */
/* Pliers                                                             */
/* ------------------------------------------------------------------ */

int vg_FunTripmine_ShowHint(gentity_t *mine, gentity_t *viewer)
{
	if (!viewer->client || mine->s.effect3Time || mine->timestamp)
	{
		return 0;
	}
	return vg_TM_CanDefuse(mine->s.teamNum, mine->s.clientNum, viewer->client->sess.sessionTeam, viewer->s.number);
}

void vg_FunTripmine_Pliers(gentity_t *mine, gentity_t *ent)
{
	qboolean owner;

	/* Triggered or already defused: too late / nothing left. */
	if (mine->s.effect3Time || mine->timestamp)
	{
		return;
	}
	if (!vg_TM_CanDefuse(mine->s.teamNum, mine->s.clientNum, ent->client->sess.sessionTeam, ent->s.number))
	{
		G_PrintClientSpammyCenterPrint(ent - g_entities, vg_Tr("Only the owner or an enemy can defuse this trip mine."));
		return;
	}

	mine->health = vg_TM_DefuseStep(mine->health,
	                                BG_IsSkillAvailable(ent->client->sess.skill, SK_EXPLOSIVES_AND_CONSTRUCTION, SK_ENGINEER_STAMINA) ? 1 : 0);
	if (mine->health < VG_TM_DISARM_DONE)
	{
		G_PrintClientSpammyCenterPrint(ent - g_entities, vg_Tr("Defusing trip mine..."));
		return;
	}

	owner = (mine->s.clientNum == ent->s.number) ? qtrue : qfalse;
	ent->lastTaskAchievedTime = level.time;
	if (owner)
	{
		trap_SendServerCommand(ent - g_entities, va("cp \"%s\" 1", vg_Tr("Trip mine taken back.")));
	}
	else
	{
		trap_SendServerCommand(ent - g_entities, va("cp \"%s\" 1", vg_Tr("Trip mine defused.")));
		/* The landmine's reward for defusing an enemy mine. */
		G_AddSkillPoints(ent, SK_EXPLOSIVES_AND_CONSTRUCTION, 4.f, "defusing trip mine");
	}
	G_DPrintf("VG_Tripmine: defuse mine=%d by=%d owner=%d\n", mine->s.number, ent->s.number, owner ? 1 : 0);

	/* Inert and invisible from now on, freed after VG_TM_LINGER. */
	mine->s.effect3Time = level.time;
	mine->r.contents    = 0;
	trap_LinkEntity(mine);
}

/* ------------------------------------------------------------------ */
/* Command and info                                                   */
/* ------------------------------------------------------------------ */

void vg_FunTripmine_Cmd(gentity_t *ent, unsigned int dwCommand, int value)
{
	const char *msg;

	(void)dwCommand;   /* the command table's signature (g_cmds_ext.c) */
	(void)value;

	if (!ent->client)
	{
		return;
	}
	/* The cgame handles the command itself while the player holds the
	 * mine (it selects it); reaching the server means he does not, so
	 * the answer is always a reason. */
	switch (vg_TM_GateFor(ent))
	{
	case VG_TM_NO_FUN:
		msg = vg_Tr("^3Trip mine:^7 only available in fun mode (vg_fun 1).");
		break;
	case VG_TM_OFF:
		msg = vg_Tr("^3Trip mine:^7 trip mines are switched off on this server (vg_fun_tripmines 0).");
		break;
	case VG_TM_WAR:
		msg = vg_Tr("^3Trip mine:^7 not available during a weapon war.");
		break;
	case VG_TM_NO_CLASS:
		/* Engineer only (the old class mask is deprecated): name the
		 * class so the player knows what to switch to. */
		msg = vg_Tr("^3Trip mine:^7 only engineers carry trip mines.");
		break;
	default:
		if (COM_BitCheck(ent->client->ps.weapons, WP_VG_TRIPMINE))
		{
			/* Weapon bank 7 = the landmine key (cg_weapons.c
			 * weapBanksMultiPlayer): pressing it again switches
			 * landmine <-> trip mine. */
			msg = vg_Tr("^3Trip mine:^7 press your landmine key (weapon bank 7) again to switch to it, then place it on a wall with fire.");
		}
		else
		{
			msg = vg_Tr("^3Trip mine:^7 you get it as soon as you are alive in a team.");
		}
		break;
	}
	trap_SendServerCommand(ent - g_entities, va("cpm \"%s\n\"", msg));
}

void vg_FunTripmine_AddInfo(char *buf, int size)
{
	if (!vg_Fun_IsActive() || !vg_TM_Get(VG_TM_ON))
	{
		return;
	}
	if (buf[0])
	{
		Q_strcat(buf, size, ", ");
	}
	Q_strcat(buf, size, vg_Tr("trip mines (%d per player, %d per team)", vg_TM_Get(VG_TM_PER_PLAYER), vg_TM_Get(VG_TM_PER_TEAM)));
}

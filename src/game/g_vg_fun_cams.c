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
 * g_vg_fun_cams.c — server half of the fun-mode cameras (v0.14.0):
 *
 *   missile cam  vg_fun_missilecam (bits: 1 rocket, 2 mortar)
 *   killer cam   vg_fun_killercam (0/1), vg_fun_killercam_time (1..10 s)
 *
 * The cameras themselves are drawn by cgame (cg_vg_funcams.c). What the
 * server must add is DATA: a client only receives the entities in its
 * own PVS. A mortar shell high above the map, a rocket that flew round
 * a corner, or a killer on the other side of a wall are simply not in
 * the snapshot, and a camera following them would show an empty world
 * or vanish.
 *
 * Why a portal entity (and not SVF_SELF_PORTAL)
 * ----------------------------------------------
 * The engine merges a second viewpoint into a snapshot for "portal"
 * entities: an entity with SVF_PORTAL that is itself in the client's
 * PVS makes the server add everything visible from its s.origin2 as
 * well (sv_snapshot.c, SV_AddEntitiesVisibleFromPoint; the area bits of
 * both points are OR-ed by CM_WriteAreaBits, so the normal view loses
 * nothing). So each client that needs a camera gets ONE invisible
 * entity of its own: SVF_PORTAL | SVF_SINGLECLIENT (only he receives
 * it, so only his snapshot grows), no model (cgame's CG_General draws
 * nothing without one), no contents (nothing collides with it), placed
 * at his eye (always in his own PVS) with origin2 at the followed
 * rocket/shell or at his killer's eye. Once per server frame, after all
 * entities moved (G_RunFrame, right before the snapshots are built),
 * this file moves it; when nothing is to be followed it is freed.
 *
 * The obvious flag on the player himself, SVF_SELF_PORTAL, must NOT be
 * used: the stock ETLegacy engine checks it again inside its own
 * recursive call (sv_snapshot.c, "FIXME: portal qtrue?!") and recurses
 * until the stack overflows - the server crashed with the first rocket
 * on the v0.14.0 test rig. A portal entity is protected against that by
 * the engine's "don't double add an entity through portals" counter.
 * We cannot fix the engine: servers run stock ETLegacy binaries.
 *
 * Entity budget: at most one per playing human, only while a camera
 * runs, and none while fewer than VG_CAMS_ENTITY_RESERVE slots are
 * free (G_Spawn ends the server with "no free entities" when it runs
 * out; the camera just stays off then).
 *
 * What the extra data reveals: the area around your own projectile
 * (which you are about to see in the camera anyway) and, for N seconds
 * while you are dead, the area around your killer — the point of a
 * killer cam. Both only in fun mode, with the feature switched on.
 * WolfGuard and the engine's own anti-wallhack culling stay in force.
 *
 * Priority: killer cam over missile cam (a mortar shell may still be in
 * the air after its owner died; the killer is the more interesting
 * view, and there is only one portal per player). Never while the
 * player is in limbo (the stock limbo camera has its own viewpoint,
 * SVF_SELF_PORTAL_EXCLUSIVE) or a bot (bots read no snapshots).
 *
 * Cup lock: both cvars come through vg_Fun_GetInt (0 with vg_fun 0);
 * with both off, vg_FunCams_Frame only frees portals it made itself and
 * returns. The cgame half reads the same values from CS_VG_FUN.
 *
 * Clean-room note: missile and killer cams exist in other ET mods
 * (NoQuarter's "insanity" list was the community's example). This is
 * built only on ETLegacy's own SVF_PORTAL entities and the stock missile
 * camera HUD component; no other mod's code was looked at.
 */

#include "g_local.h"
#include "g_vanguard.h"

/* Per-slot state. Reset on map start (vg_FunCams_Init). */
static int  s_kcKiller[MAX_CLIENTS];    /* killer slot + 1, 0 = none        */
static int  s_kcUntil[MAX_CLIENTS];     /* level.time the cam window ends   */
static int  s_kcConnect[MAX_CLIENTS];   /* killer's connectTime (slot reuse) */
static gentity_t *s_portal[MAX_CLIENTS]; /* his camera portal entity, NULL = none */

/* Keep this many entity slots free before spawning a portal (same idea
 * as !lol's reserve, g_vg_fun_admin.c). */
#define VG_CAMS_ENTITY_RESERVE 128
#define VG_CAMS_CLASSNAME      "vg_funcam_portal"

void vg_FunCams_Init(void)
{
	memset(s_kcKiller, 0, sizeof(s_kcKiller));
	memset(s_kcUntil, 0, sizeof(s_kcUntil));
	memset(s_kcConnect, 0, sizeof(s_kcConnect));
	/* The entities themselves went with the old level (g_entities is
	 * cleared on map start); only forget the pointers. */
	memset(s_portal, 0, sizeof(s_portal));
}

/**
 * @brief Free client i's portal entity, if he has one.
 */
static void vg_CAMS_PortalOff(int i)
{
	gentity_t *p = s_portal[i];

	s_portal[i] = NULL;
	/* Only free what is still ours: the slot may have been reused if
	 * something else freed it (nothing should, but a wrong free would
	 * delete a stranger's entity). */
	if (p && p->inuse && p->classname && !Q_stricmp(p->classname, VG_CAMS_CLASSNAME))
	{
		G_FreeEntity(p);
	}
}

/**
 * @brief Point client i's portal at `point`; spawn it if needed.
 */
static void vg_CAMS_PortalOn(gentity_t *ent, int i, const vec3_t point)
{
	gentity_t *p = s_portal[i];
	vec3_t    eye;

	if (!p || !p->inuse || !p->classname || Q_stricmp(p->classname, VG_CAMS_CLASSNAME))
	{
		if (level.num_entities > MAX_GENTITIES - VG_CAMS_ENTITY_RESERVE)
		{
			s_portal[i] = NULL;
			return;   /* server busy: no camera rather than a crash */
		}
		p               = G_Spawn();
		p->classname    = VG_CAMS_CLASSNAME;
		p->s.eType      = ET_GENERAL;
		p->s.modelindex = 0;          /* invisible (CG_General)        */
		p->r.contents   = 0;          /* nothing collides with it      */
		p->r.svFlags    = SVF_PORTAL | SVF_SINGLECLIENT;
		p->r.singleClient = i;        /* only his snapshot             */
		VectorClear(p->r.mins);
		VectorClear(p->r.maxs);
		s_portal[i] = p;
	}
	/* At his eye: inside his own PVS and area, so the engine always
	 * reaches the portal branch for it. */
	VectorCopy(ent->client->ps.origin, eye);
	eye[2] += ent->client->ps.viewheight;
	G_SetOrigin(p, eye);
	VectorCopy(point, p->s.origin2);
	trap_LinkEntity(p);
}

/**
 * @brief Effective killer-cam length in ms, 0 = killer cam off.
 */
static int vg_CAMS_KillerMs(void)
{
	int sec;

	if (!vg_Fun_GetInt("vg_fun_killercam", 0))
	{
		return 0;
	}
	sec = vg_Fun_GetInt("vg_fun_killercam_time", 3);
	sec = sec < 1 ? 1 : (sec > 10 ? 10 : sec);
	return sec * 1000;
}

void vg_FunCams_PlayerDie(gentity_t *self, gentity_t *attacker)
{
	int slot, ms;

	if (!self || !self->client)
	{
		return;
	}
	slot = (int)(self - g_entities);
	if (slot < 0 || slot >= MAX_CLIENTS)
	{
		return;
	}
	s_kcKiller[slot] = 0;

	ms = vg_CAMS_KillerMs();
	/* A killer cam needs a killer: another player (not the world, not
	 * self-kill, not /kill). Team kills count — you still want to see
	 * who did it. */
	if (!ms || !attacker || !attacker->client || attacker == self)
	{
		return;
	}
	s_kcKiller[slot]  = (int)(attacker - g_entities) + 1;
	s_kcConnect[slot] = attacker->client->pers.connectTime;
	s_kcUntil[slot]   = level.time + ms;
}

/**
 * @brief Is this missile one the missile cam follows (allowed bits)?
 *        Same weapon rules as the cgame side (cg_vg_funcams.c).
 */
static qboolean vg_CAMS_CamMissile(const gentity_t *m, int bits)
{
	if (m->s.eType != ET_MISSILE || m->s.pos.trType == TR_STATIONARY
	    || !IS_VALID_WEAPON(m->s.weapon))
	{
		return qfalse;
	}
	if ((bits & VG_CAM_ROCKET) && (GetWeaponTableData(m->s.weapon)->type & WEAPON_TYPE_PANZER))
	{
		return qtrue;
	}
	if ((bits & VG_CAM_MORTAR) && CHECKBITWISE(GetWeaponTableData(m->s.weapon)->type, WEAPON_TYPE_MORTAR | WEAPON_TYPE_SET))
	{
		return qtrue;
	}
	return qfalse;
}

void vg_FunCams_Frame(void)
{
	gentity_t *newest[MAX_CLIENTS];
	int       newestTime[MAX_CLIENTS];
	int       camBits, killerMs, i;

	camBits  = vg_Fun_GetInt("vg_fun_missilecam", 0) & (VG_CAM_ROCKET | VG_CAM_MORTAR);
	killerMs = vg_CAMS_KillerMs();

	memset(newest, 0, sizeof(newest));
	memset(newestTime, 0, sizeof(newestTime));

	/* One pass over the entities: each client's newest live rocket or
	 * shell (the last one fired is the one the player watches; cgame
	 * follows the same one). */
	if (camBits)
	{
		for (i = MAX_CLIENTS; i < level.num_entities; i++)
		{
			gentity_t *m = &g_entities[i];
			int       o;

			if (!m->inuse || !vg_CAMS_CamMissile(m, camBits))
			{
				continue;
			}
			o = m->r.ownerNum;
			if (o < 0 || o >= MAX_CLIENTS)
			{
				continue;
			}
			if (!newest[o] || m->s.pos.trTime >= newestTime[o])
			{
				newest[o]     = m;
				newestTime[o] = m->s.pos.trTime;
			}
		}
	}

	for (i = 0; i < level.maxclients; i++)
	{
		gentity_t *ent = &g_entities[i];
		gclient_t *cl  = ent->client;
		vec3_t    point;
		qboolean  have = qfalse;

		if (!ent->inuse || !cl || cl->pers.connected != CON_CONNECTED)
		{
			vg_CAMS_PortalOff(i);
			continue;
		}

		/* The limbo camera has its own viewpoint (exclusive portal on the
		 * player, stock code): stay out. */
		if (!(cl->ps.pm_flags & PMF_LIMBO) && !(ent->r.svFlags & SVF_SELF_PORTAL_EXCLUSIVE)
		    && !level.intermissiontime && !(ent->r.svFlags & SVF_BOT))
		{
			/* Killer cam: dead (wounded or tapping out), window open,
			 * killer still the same connected player. */
			if (killerMs && s_kcKiller[i] && level.time < s_kcUntil[i]
			    && (ent->health <= 0 || cl->ps.pm_type == PM_DEAD))
			{
				gentity_t *k = &g_entities[s_kcKiller[i] - 1];

				if (k->inuse && k->client && k->client->pers.connected == CON_CONNECTED
				    && k->client->pers.connectTime == s_kcConnect[i])
				{
					VectorCopy(k->client->ps.origin, point);
					point[2] += k->client->ps.viewheight;
					have      = qtrue;
				}
			}
			/* Missile cam: the newest own rocket / shell. */
			if (!have && newest[i])
			{
				VectorCopy(newest[i]->r.currentOrigin, point);
				have = qtrue;
			}
		}

		if (have)
		{
			vg_CAMS_PortalOn(ent, i, point);
		}
		else if (s_portal[i])
		{
			vg_CAMS_PortalOff(i);
		}
	}
}

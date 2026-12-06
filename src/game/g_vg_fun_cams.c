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
 * Why SVF_SELF_PORTAL
 * -------------------
 * The engine already has the mechanism: a player entity with
 * SVF_SELF_PORTAL gets, IN ADDITION to his own PVS, everything visible
 * from his s.origin2 (sv_snapshot.c SV_AddEntitiesVisibleFromPoint;
 * the area bits of both points are OR-ed, so his normal view loses
 * nothing). The stock limbo cameras use the exclusive variant
 * (SVF_SELF_PORTAL_EXCLUSIVE) the same way. So once per server frame,
 * after all entities moved (G_RunFrame, right before the engine builds
 * the snapshots), this file points origin2 at the player's newest own
 * rocket/shell or at his killer's eye, and sets the flag; when nothing
 * is to be followed, it clears the flag again. ClientThink_real clears
 * both portal flags on every input, so setting it every frame here is
 * required anyway.
 *
 * What the extra data reveals: the area around your own projectile
 * (which you are about to see in the camera anyway) and, for N seconds
 * while you are dead, the area around your killer — the point of a
 * killer cam. Both only in fun mode, with the feature switched on.
 * WolfGuard and the engine's own anti-wallhack culling stay in force.
 *
 * Priority: killer cam over missile cam (a mortar shell may still be in
 * the air after its owner died; the killer is the more interesting
 * view, and there is only one origin2). Never while the player is in
 * limbo (the limbo camera owns origin2 and sets the exclusive flag).
 *
 * Cup lock: both cvars come through vg_Fun_GetInt (0 with vg_fun 0);
 * with both off, vg_FunCams_Frame only clears flags it set itself and
 * returns. The cgame half reads the same values from CS_VG_FUN.
 *
 * Clean-room note: missile and killer cams exist in other ET mods
 * (NoQuarter's "insanity" list was the community's example). This is
 * built only on ETLegacy's own SVF_SELF_PORTAL and the stock missile
 * camera HUD component; no other mod's code was looked at.
 */

#include "g_local.h"
#include "g_vanguard.h"

/* Per-slot state. Reset on map start (vg_FunCams_Init). */
static int  s_kcKiller[MAX_CLIENTS];    /* killer slot + 1, 0 = none        */
static int  s_kcUntil[MAX_CLIENTS];     /* level.time the cam window ends   */
static int  s_kcConnect[MAX_CLIENTS];   /* killer's connectTime (slot reuse) */
static byte s_portalSet[MAX_CLIENTS];   /* we set SVF_SELF_PORTAL on him    */

void vg_FunCams_Init(void)
{
	memset(s_kcKiller, 0, sizeof(s_kcKiller));
	memset(s_kcUntil, 0, sizeof(s_kcUntil));
	memset(s_kcConnect, 0, sizeof(s_kcConnect));
	memset(s_portalSet, 0, sizeof(s_portalSet));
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
			s_portalSet[i] = 0;
			continue;
		}

		/* The limbo camera owns origin2 (exclusive portal): stay out. */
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
			VectorCopy(point, ent->s.origin2);
			ent->r.svFlags |= SVF_SELF_PORTAL;
			s_portalSet[i]  = 1;
		}
		else if (s_portalSet[i])
		{
			/* Only the flag we set; the exclusive limbo flag and its
			 * origin2 belong to the stock code. */
			ent->r.svFlags &= ~SVF_SELF_PORTAL;
			s_portalSet[i]  = 0;
		}
	}
}

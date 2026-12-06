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
 * g_vg_throwknife.c — fun-mode throwing knives (vg_fun_throwknives).
 *
 * What it does
 * ------------
 * With `vg_fun 1` and `vg_fun_throwknives 1` a player holding the knife
 * (WP_KNIFE / WP_KNIFE_KABAR) can throw it. The knife flies on a gravity
 * arc, damages the first player (or damageable entity) it hits, then
 * drops to the ground, where anyone who has thrown knives can pick it up
 * again by walking over it. It disappears `vg_fun_throwknives_lifetime`
 * seconds after the throw. Every player gets `vg_fun_throwknives_count`
 * knives per life.
 *
 * Clean-room note: other ET mods have a throwing knife too; only the
 * idea ("the knife can be thrown") was taken from them. This file is
 * written from scratch on top of our ETLegacy code: the projectile uses
 * the stock trajectory code (BG_EvaluateTrajectory), the stock knife
 * impact events (EV_MISSILE_HIT/MISS with s.weapon = the knife, which
 * the stock cgame already turns into the knife hit sound + particles)
 * and the stock knife model, referenced by path only (no asset of ours).
 *
 * Input — why a client command and not a button
 * ----------------------------------------------
 * The throw is the client command `vg_throwknife`. Our cgame sends it
 * when `weapalt` (default bind MOUSE2) is pressed with the knife
 * selected and the feature is on (cg_weapons.c::CG_AltWeapon_f). The
 * knife has no alternative weapon, so weapalt did nothing useful there
 * before (at most a quick-chat vsay). Anyone can also bind the command
 * directly (`bind f vg_throwknife`): the engine forwards unknown console
 * commands to the server, so that even works with a stock cgame.
 * A button bit (WBUTTON_ATTACK2) was rejected because Omni-bots press
 * it for their own alt-fire logic: bots would start throwing knives
 * randomly. With a client command bots never throw (they do not send
 * client commands); they are still hit, killed and unaffected otherwise.
 *
 * Why the projectile is ET_GENERAL with its own think, not ET_MISSILE
 * ------------------------------------------------------------------
 * ET_MISSILE entities run G_RunMissile / G_MissileImpact, which is built
 * around explosives (splash, bounce flags, grenade fuse). A knife needs
 * none of that and must end up as a pick-up trigger. ET_GENERAL renders
 * `cgs.gameModels[s.modelindex]` at the interpolated trajectory position
 * with interpolated angles in every cgame (ours and stock), so the
 * server only has to set s.pos / s.apos. The think below traces the
 * path once per server frame.
 *
 * Hit detection
 * -------------
 * The per-frame trace is a point trace against MASK_SHOT (bodies of the
 * dead are ignored like the melee knife does). On a player, G_Damage
 * runs the normal VanguardMod multi-region hitbox path: we set the
 * global `muzzleTrace` (the start point g_combat.c's mdx_hit_test traces
 * from) to the knife's position at the start of this frame, so the
 * capsule test sees the same "ray entering the AABB" geometry as a
 * bullet. Region multipliers (head/arms/legs) therefore apply exactly
 * as for every other direct hit. With strict hitboxes on, a graze that
 * touches the AABB but no capsule does no damage — same as a bullet.
 * Not lag-compensated: like every projectile in ET (grenades, panzer,
 * rifle grenades) the knife flies in server time, so the thrower must
 * lead moving targets. Antilag (G_HistoricalTrace) is only meaningful
 * for instant traces.
 *
 * Damage rules (decided for fun mode, documented in docs/VG_FUN_MODE.md)
 *   - flat vg_fun_throwknives_damage (default 50), no random add, no
 *     covert-ops doubling, no backstab: MOD_BACKSTAB needs a melee
 *     position check that makes no sense at range;
 *   - region multipliers as above (multi-region hitbox mode); with the
 *     legacy hitbox mode (vanguard_hitbox_mode 0) MOD_KNIFE is not
 *     headshot-capable upstream, so there is no head bonus there;
 *   - means of death = the knife's own MOD (MOD_KNIFE / MOD_KNIFE_KABAR).
 *     No new MOD_* value: the MOD enum is mirrored in bg_misc.c's
 *     modTable, cgame obituaries, the stats code, Lua constants and
 *     Omni-bot, and a new entry would shift or break them. Kill feed
 *     shows "was stabbed by"; stats count it as a knife kill.
 *   - friendly fire, spawn shields, etc. are handled by G_Damage as for
 *     the melee knife, because the thrower is passed as inflictor AND
 *     attacker (exactly what Weapon_Knife does).
 *
 * State (no new globals, CLAUDE.md): per player two gclient_t fields
 * (vgKnivesThrown, vgKnifeNextThrowTime). ClientSpawn memsets gclient_t,
 * so both reset on every spawn — that is what makes the count "per
 * life" (a revive is a ClientSpawn too and also refills). Per knife the
 * stock gentity_t fields are reused, see the VG_TK_* defines below.
 */

#include "g_local.h"
#include "g_vanguard.h"
#include "bg_vg_i18n.h"          /* vg_Tr: translatable player texts (docs/I18N.md) */
#include "wolfguard/wg_host.h"  /* WG_Host_WeaponFire: the throw is a shot */

/* The ray start for g_combat.c's multi-region capsule test (defined in
 * g_weapon.c, also declared extern in g_combat.c). Not a new global. */
extern vec3_t muzzleTrace;

/* Entity classname; also lets admins find stray knives with entity
 * listings and keeps the projectile out of any classname-based code. */
#define VG_TK_CLASSNAME          "vg_thrown_knife"

/* Knife life cycle, stored in gentity_t::count:
 *   FLYING  — thrown, damages the first thing it hits (MASK_SHOT)
 *   FALLING — hit something, harmless, falls through players (MASK_SOLID)
 *   RESTING — lies on the ground as a pick-up trigger until it expires */
#define VG_TK_STATE_FLYING       0
#define VG_TK_STATE_FALLING      1
#define VG_TK_STATE_RESTING      2

/* Upper limits for the admin cvars. They keep typos (e.g. count 1000)
 * from flooding the map with entities or making one-hit kills across
 * the map; lower limits keep the feature meaningful. */
#define VG_TK_COUNT_MAX          20
#define VG_TK_DAMAGE_MIN         1
#define VG_TK_DAMAGE_MAX         500
#define VG_TK_SPEED_MIN          300
#define VG_TK_SPEED_MAX          3000
#define VG_TK_LIFETIME_MIN       5
#define VG_TK_LIFETIME_MAX       300

/* Minimum time between two throws of one player (ms). Fixed, not a
 * cvar: it is an anti-spam guard (a bound key repeat could otherwise
 * empty all knives in one frame), not a gameplay tunable. 500 ms is
 * about the time of a melee knife swing (nextShotTime 400 + switch). */
#define VG_TK_COOLDOWN_MS        500

/* Spin of the flying knife around its pitch axis in degrees per second
 * (purely visual, cgame interpolates s.apos). */
#define VG_TK_SPIN_DEG_PER_SEC   1080.0f

/* A surface whose normal has at least this Z component counts as floor
 * (the knife comes to rest); steeper ones (walls, ceilings) make it drop
 * off. 0.7 is the same "walkable slope" limit pmove uses (MIN_WALK_NORMAL). */
#define VG_TK_FLOOR_NORMAL_Z     0.7f

/* Speed with which the knife bounces off a wall before falling, and how
 * many wall bounces are allowed before it simply stays where it is (a
 * knife wedged between two steep surfaces must not bounce forever).
 * The bounce count lives in gentity_t::health (the knife never takes
 * damage, so the field is otherwise unused). */
#define VG_TK_BOUNCE_SPEED       60.0f
#define VG_TK_MAX_BOUNCES        4

/* Pick-up trigger box of a resting knife. Generous on purpose: the model
 * is tiny and the player should not have to stand on the exact spot. */
#define VG_TK_PICKUP_XY          12.0f
#define VG_TK_PICKUP_ZMIN        -4.0f
#define VG_TK_PICKUP_ZMAX        12.0f

/* Models: stock game assets referenced by path only (W:ET pak0 / the
 * ETLegacy base pak every ETLegacy client has), never shipped by
 * VanguardMod. The axis knife model exists in pak0 as .mdc; the renderer
 * finds it through the .md3 name exactly like knife.weap does. The Ka-Bar
 * model comes with ETLegacy's base pak (it is the model of the allied
 * knife in the player's hand).
 *
 * No extra throw/pick-up sound on purpose: a server-side G_Sound with a
 * .wav path goes through cgame's EV_GENERAL_SOUND handler, which first
 * looks the name up as a sound *script* and prints a yellow
 * "cannot find sound script" warning on every client for each event
 * (seen in the rig test). The knife impact events below already play
 * the stock knife hit sounds from knife.weap, which is the audible part
 * that matters. */
#define VG_TK_MODEL_KNIFE        "models/multiplayer/knife/knife.md3"
#define VG_TK_MODEL_KABAR        "models/weapons2/knife_kbar/knife.md3"

/* Diagnostics: one server-log line per knife event, only with
 * g_developer 1 (same convention as the VG_Falldmg lines in g_active.c).
 * The feature itself can only be on when vg_fun is 1, so no extra mode
 * check is needed. Format: "VG_ThrowKnife: <event> key=value ...". */
#define VG_TK_DIAG (g_developer.integer != 0)

/**
 * @brief Is the feature on? vg_Fun_GetInt returns the cup default 0
 *        whenever vg_fun is 0, so cup servers can never enable it, no
 *        matter what vg_fun_throwknives is set to.
 */
static qboolean vg_TK_Enabled(void)
{
	return vg_Fun_GetInt("vg_fun_throwknives", 0) != 0 ? qtrue : qfalse;
}

/**
 * @brief Knives per life, clamped to [0, VG_TK_COUNT_MAX]. 0 means the
 *        feature is on but nobody has a knife to throw (harmless).
 */
static int vg_TK_MaxKnives(void)
{
	int n = vg_Fun_GetInt("vg_fun_throwknives_count", 3);

	if (n < 0)
	{
		n = 0;
	}
	else if (n > VG_TK_COUNT_MAX)
	{
		n = VG_TK_COUNT_MAX;
	}
	return n;
}

/**
 * @brief Class filter, same bitmask convention as
 *        vg_fun_doublejump_classes: 0 = all classes, otherwise
 *        bit (1 << class) with soldier=1, medic=2, engineer=4,
 *        field ops=8, covert ops=16.
 *
 *        Uses sess.playerType (the class the player spawned as), the
 *        same value pmove sees as STAT_PLAYER_CLASS and the cgame side
 *        checks before sending the command.
 */
static qboolean vg_TK_ClassAllowed(const gclient_t *client)
{
	int classes = vg_Fun_GetInt("vg_fun_throwknives_classes", 0);

	if (classes == 0)
	{
		return qtrue;
	}
	return (classes & (1 << client->sess.playerType)) ? qtrue : qfalse;
}

/**
 * @brief Knives this player can still throw in this life. Never
 *        negative, also when an admin lowers the count mid-life.
 */
static int vg_TK_Remaining(const gclient_t *client)
{
	int left = vg_TK_MaxKnives() - client->vgKnivesThrown;

	return left > 0 ? left : 0;
}

/**
 * @brief Short notice in the thrower's chat/popup area ("cpm"), e.g.
 *        "Throwing knives: 2/3". This is the knife count display: the
 *        count is server-side state only, so instead of a new HUD
 *        element (which would need a playerState field or a new
 *        server command in cgame) the stock popup message is used.
 *        The text is a vg_Tr sentence (i18n), which VanguardMod's own
 *        cgame — always shipped in the mod pk3 — shows translated.
 */
static void vg_TK_NotifyCount(gentity_t *ent)
{
	trap_SendServerCommand(ent - g_entities,
	                       va("cpm \"%s\n\"",
	                          vg_Tr("^7Throwing knives: ^3%d^7/%d",
	                                vg_TK_Remaining(ent->client), vg_TK_MaxKnives())));
}

/**
 * @brief Precache the knife models so the first throw of a
 *        map does not register a new configstring mid-game (that makes
 *        every client load the model in the middle of a fight).
 *        Called from vg_Fun_Init on every map start. Only in fun mode:
 *        cup servers (vg_fun 0, latched) can never throw, so they do
 *        not spend configstring slots on it.
 */
void vg_ThrowKnife_Init(void)
{
	if (!vg_Fun_IsActive())
	{
		return;
	}
	G_ModelIndex(VG_TK_MODEL_KNIFE);
	G_ModelIndex(VG_TK_MODEL_KABAR);
}

/**
 * @brief Touch callback of a resting knife (G_TouchTriggers calls it for
 *        every player whose capsule overlaps the trigger box).
 *
 *        Anyone may pick up any knife (also the enemy's, it is fun
 *        mode), but only to refill: a player who has not thrown any
 *        knife this life is "full" and walks over it. That also keeps
 *        bots — which never throw — from vacuuming knives off the map.
 */
static void vg_TK_Touch(gentity_t *knife, gentity_t *other, trace_t *trace)
{
	(void)trace;

	if (knife->count != VG_TK_STATE_RESTING)
	{
		return;
	}
	if (!other->client || other->health <= 0
	    || other->client->sess.sessionTeam == TEAM_SPECTATOR
	    || (other->client->ps.pm_flags & PMF_LIMBO))
	{
		return;
	}
	/* Admin switched the feature off after the throw, or the class may
	 * not throw: leave the knife lying, it expires on its own. */
	if (!vg_TK_Enabled() || !vg_TK_ClassAllowed(other->client))
	{
		return;
	}
	if (other->client->vgKnivesThrown <= 0)
	{
		return;
	}

	other->client->vgKnivesThrown--;
	vg_TK_NotifyCount(other);
	if (VG_TK_DIAG)
	{
		G_Printf("VG_ThrowKnife: pickup client=%d knife=%d left=%d\n",
		         (int)(other - g_entities), (int)(knife - g_entities),
		         vg_TK_Remaining(other->client));
	}
	G_FreeEntity(knife);
}

/**
 * @brief Turn the knife into a pick-up trigger lying at pos.
 * @param[in] pos     resting position (trace end point)
 * @param[in] normal  surface normal there, or NULL (lift-off skipped)
 */
static void vg_TK_Rest(gentity_t *knife, const vec3_t pos, const vec3_t normal)
{
	vec3_t restPos;

	VectorCopy(pos, restPos);
	if (normal)
	{
		/* One unit off the surface so the model does not z-fight with
		 * the floor and the trigger box is not created inside it. */
		VectorMA(restPos, 1.0f, normal, restPos);
	}

	knife->count = VG_TK_STATE_RESTING;

	knife->s.pos.trType = TR_STATIONARY;
	knife->s.pos.trTime = level.time;
	VectorCopy(restPos, knife->s.pos.trBase);
	VectorClear(knife->s.pos.trDelta);

	/* Stop the spin; keep the yaw of the throw. With pitch/roll 0 the
	 * stock knife model stands upright on the ground (its long axis is
	 * the model's Z axis), which reads as "stuck in the floor" and is
	 * easier to spot than a flat knife (seen in the rig screenshots). */
	knife->s.apos.trType = TR_STATIONARY;
	knife->s.apos.trTime = level.time;
	knife->s.apos.trBase[PITCH] = 0.0f;
	knife->s.apos.trBase[ROLL]  = 0.0f;
	VectorClear(knife->s.apos.trDelta);

	VectorCopy(restPos, knife->r.currentOrigin);
	VectorCopy(knife->s.apos.trBase, knife->r.currentAngles);

	VectorSet(knife->r.mins, -VG_TK_PICKUP_XY, -VG_TK_PICKUP_XY, VG_TK_PICKUP_ZMIN);
	VectorSet(knife->r.maxs, VG_TK_PICKUP_XY, VG_TK_PICKUP_XY, VG_TK_PICKUP_ZMAX);
	/* CONTENTS_TRIGGER only: G_TouchTriggers finds it, but it is in no
	 * movement or shot mask, so it never blocks players or bullets. */
	knife->r.contents = CONTENTS_TRIGGER;
	knife->touch      = vg_TK_Touch;

	/* Nothing to simulate any more; wake up once to expire. */
	knife->nextthink = knife->timestamp;

	trap_LinkEntity(knife);

	if (VG_TK_DIAG)
	{
		G_Printf("VG_ThrowKnife: rest knife=%d pos=(%.0f %.0f %.0f) expires_in=%dms\n",
		         (int)(knife - g_entities), (double)restPos[0], (double)restPos[1],
		         (double)restPos[2], knife->timestamp - level.time);
	}
}

/**
 * @brief Start (or restart) a harmless free fall from pos with the given
 *        velocity. Used after hitting a player (the knife drops at the
 *        victim's feet) and after hitting a wall (it bounces off).
 */
static void vg_TK_Fall(gentity_t *knife, const vec3_t pos, const vec3_t velocity)
{
	knife->count = VG_TK_STATE_FALLING;

	knife->s.pos.trType = TR_GRAVITY;
	knife->s.pos.trTime = level.time;
	VectorCopy(pos, knife->s.pos.trBase);
	VectorCopy(velocity, knife->s.pos.trDelta);

	/* Keep spinning, slower, from the current angle. */
	BG_EvaluateTrajectory(&knife->s.apos, level.time, knife->s.apos.trBase, qtrue, knife->s.effect2Time);
	knife->s.apos.trTime          = level.time;
	knife->s.apos.trDelta[PITCH] *= 0.5f;

	VectorCopy(pos, knife->r.currentOrigin);
	trap_LinkEntity(knife);
}

/**
 * @brief The knife hit a damageable entity: impact effect + damage.
 * @param[in] start  knife position at the start of this frame (ray start
 *                   for the multi-region capsule test)
 */
static void vg_TK_HitEntity(gentity_t *knife, gentity_t *victim, const trace_t *tr, const vec3_t start)
{
	gentity_t *attacker = knife->parent;
	gentity_t *tent;
	vec3_t    dir;

	/* Stock knife impact effect: EV_MISSILE_HIT on players (blood +
	 * flesh sound), EV_MISSILE_MISS on anything else, with s.weapon set
	 * to the knife so cgame uses knife.weap's impact sounds/particles.
	 * Same fields Weapon_Knife (g_weapon.c) fills. */
	tent                   = G_TempEntity((vec_t *)tr->endpos, victim->client ? EV_MISSILE_HIT : EV_MISSILE_MISS);
	tent->s.otherEntityNum = victim->s.number;
	tent->s.eventParm      = DirToByte((vec_t *)tr->plane.normal);
	tent->s.weapon         = knife->s.weapon;
	tent->s.clientNum      = knife->r.ownerNum;

	/* The thrower left (or the slot was reused by someone else, which
	 * the spawn count would not tell us cheaply): no attacker to credit,
	 * so no damage. The knife still drops and can be picked up. */
	if (!attacker || !attacker->inuse || !attacker->client
	    || attacker->client->pers.connected != CON_CONNECTED)
	{
		return;
	}

	/* Direction of flight at impact, for knockback and the gib/death
	 * direction. */
	BG_EvaluateTrajectoryDelta(&knife->s.pos, level.time, dir, qfalse, knife->s.effect2Time);
	VectorNormalize(dir);

	/* Multi-region hitbox: g_combat.c traces the capsules from the
	 * global muzzleTrace to `point`. For a bullet that is the muzzle;
	 * for the knife it is where the knife was at the start of this
	 * frame, so the ray enters the target's box from the right side. */
	VectorCopy(start, muzzleTrace);

	if (VG_TK_DIAG)
	{
		G_Printf("VG_ThrowKnife: hit knife=%d attacker=%d victim=%d damage=%d mod=%d dist=%.0f\n",
		         (int)(knife - g_entities), (int)(attacker - g_entities),
		         (int)(victim - g_entities), knife->damage, (int)knife->methodOfDeath,
		         (double)VectorDistance(attacker->r.currentOrigin, (vec_t *)tr->endpos));
	}

	/* inflictor = attacker, like the melee knife: every team / friendly
	 * fire / obituary check sees a plain knife attack by this player. */
	G_Damage(victim, attacker, attacker, dir, (vec_t *)tr->endpos, knife->damage, 0,
	         (meansOfDeath_t)knife->methodOfDeath);
}

/**
 * @brief Per-frame simulation of a thrown knife (FLYING and FALLING),
 *        and expiry of a RESTING one.
 *
 *        Moves the knife along its trajectory to level.time with one
 *        point trace from last frame's position. Called through
 *        G_RunThink, scheduled every frame with nextthink = level.time+1.
 */
static void vg_TK_Think(gentity_t *knife)
{
	vec3_t    start, end, velocity;
	trace_t   tr;
	gentity_t *hit;

	if (level.time >= knife->timestamp)
	{
		if (VG_TK_DIAG)
		{
			G_Printf("VG_ThrowKnife: expire knife=%d\n", (int)(knife - g_entities));
		}
		G_FreeEntity(knife);
		return;
	}
	if (knife->count == VG_TK_STATE_RESTING)
	{
		/* Woken early (should not happen); sleep until expiry. */
		knife->nextthink = knife->timestamp;
		return;
	}

	VectorCopy(knife->r.currentOrigin, start);
	BG_EvaluateTrajectory(&knife->s.pos, level.time, end, qfalse, knife->s.effect2Time);

	/* Ignore corpses like the melee knife (G_TempTraceIgnoreBodies);
	 * a falling knife only collides with world/solids so it drops
	 * through the player it just hit. */
	G_TempTraceIgnoreBodies();
	trap_Trace(&tr, start, NULL, NULL, end, knife->r.ownerNum,
	           knife->count == VG_TK_STATE_FLYING ? MASK_SHOT : MASK_SOLID);
	G_ResetTempTraceIgnoreEnts();

	if (tr.startsolid || tr.allsolid)
	{
		/* Spawned or pushed into a solid: stay put (still pickable if
		 * reachable, expires otherwise). */
		vg_TK_Rest(knife, start, NULL);
		return;
	}

	if (tr.fraction >= 1.0f)
	{
		/* Free flight this frame. */
		VectorCopy(end, knife->r.currentOrigin);
		trap_LinkEntity(knife);
		knife->nextthink = level.time + 1;
		return;
	}

	/* Sky / no-impact surfaces: the knife left the playable area. */
	if (tr.surfaceFlags & (SURF_SKY | SURF_NOIMPACT))
	{
		G_FreeEntity(knife);
		return;
	}

	hit = &g_entities[tr.entityNum];

	if (knife->count == VG_TK_STATE_FLYING && tr.entityNum != ENTITYNUM_WORLD && hit->takedamage)
	{
		vg_TK_HitEntity(knife, hit, &tr, start);

		/* Drop at the victim's feet with a little backwards push, so it
		 * does not land inside the victim's box out of reach. */
		BG_EvaluateTrajectoryDelta(&knife->s.pos, level.time, velocity, qfalse, knife->s.effect2Time);
		velocity[0] *= -0.1f;
		velocity[1] *= -0.1f;
		velocity[2]  = 0.0f;
		vg_TK_Fall(knife, tr.endpos, velocity);
		knife->nextthink = level.time + 1;
		return;
	}

	if (knife->count == VG_TK_STATE_FLYING)
	{
		/* First contact with the world: stock knife wall-hit effect. */
		gentity_t *tent = G_TempEntity(tr.endpos, EV_MISSILE_MISS);

		tent->s.otherEntityNum = tr.entityNum;
		tent->s.eventParm      = DirToByte(tr.plane.normal);
		tent->s.weapon         = knife->s.weapon;
		tent->s.clientNum      = knife->r.ownerNum;
	}

	if (tr.plane.normal[2] >= VG_TK_FLOOR_NORMAL_Z || knife->health >= VG_TK_MAX_BOUNCES)
	{
		vg_TK_Rest(knife, tr.endpos, tr.plane.normal);
		return;
	}

	/* Wall or ceiling: bounce off along the normal and fall. */
	knife->health++;
	VectorScale(tr.plane.normal, VG_TK_BOUNCE_SPEED, velocity);
	VectorMA(tr.endpos, 1.0f, tr.plane.normal, end);
	vg_TK_Fall(knife, end, velocity);
	knife->nextthink = level.time + 1;
}

/**
 * @brief Spawn the flying knife for ent.
 */
static void vg_TK_Launch(gentity_t *ent)
{
	gentity_t *knife;
	vec3_t    forward, right, up, eye, start;
	trace_t   tr;
	int       speed, damage, lifetime;
	int       weapon = ent->client->ps.weapon;

	speed = vg_Fun_GetInt("vg_fun_throwknives_speed", 1500);
	speed = speed < VG_TK_SPEED_MIN ? VG_TK_SPEED_MIN : (speed > VG_TK_SPEED_MAX ? VG_TK_SPEED_MAX : speed);

	damage = vg_Fun_GetInt("vg_fun_throwknives_damage", 50);
	damage = damage < VG_TK_DAMAGE_MIN ? VG_TK_DAMAGE_MIN : (damage > VG_TK_DAMAGE_MAX ? VG_TK_DAMAGE_MAX : damage);

	lifetime = vg_Fun_GetInt("vg_fun_throwknives_lifetime", 30);
	lifetime = lifetime < VG_TK_LIFETIME_MIN ? VG_TK_LIFETIME_MIN : (lifetime > VG_TK_LIFETIME_MAX ? VG_TK_LIFETIME_MAX : lifetime);

	/* Start at the knife's muzzle point (eye height, offset to the
	 * weapon hand, from the weapon table) — but trace there from the
	 * eye first, so a player standing at a wall cannot throw through
	 * it (same idea as the grenade toss code). */
	AngleVectors(ent->client->ps.viewangles, forward, right, up);
	CalcMuzzlePoint(ent, weapon, forward, right, up, start);
	VectorCopy(ent->r.currentOrigin, eye);
	eye[2] += ent->client->ps.viewheight;
	trap_Trace(&tr, eye, NULL, NULL, start, ent->s.number, MASK_SOLID);
	VectorCopy(tr.endpos, start);

	knife            = G_Spawn();
	knife->classname = VG_TK_CLASSNAME;
	knife->s.eType   = ET_GENERAL;
	knife->s.weapon  = weapon;
	knife->s.modelindex = G_ModelIndex(weapon == WP_KNIFE_KABAR ? VG_TK_MODEL_KABAR : VG_TK_MODEL_KNIFE);
	knife->s.teamNum = ent->client->sess.sessionTeam;

	/* Owner: excluded from the knife's traces (cannot hit yourself) and
	 * the attacker credited with the damage. */
	knife->r.ownerNum = ent->s.number;
	knife->parent     = ent;

	/* Not solid while flying: it only traces, nothing collides with it. */
	knife->r.contents = 0;
	knife->clipmask   = MASK_SHOT;

	knife->damage        = damage;
	knife->methodOfDeath = GetWeaponTableData(weapon)->mod;
	knife->count         = VG_TK_STATE_FLYING;
	knife->health        = 0;                       /* wall bounces so far */
	knife->timestamp     = level.time + lifetime * 1000;

	/* Gravity arc straight along the view direction. No extra upward
	 * lift: the knife leaves along the crosshair and then drops, so
	 * close throws land where the player aims. */
	knife->s.pos.trType = TR_GRAVITY;
	knife->s.pos.trTime = level.time;
	VectorCopy(start, knife->s.pos.trBase);
	VectorScale(forward, (float)speed, knife->s.pos.trDelta);
	SnapVector(knife->s.pos.trDelta);

	/* Spin end over end in the throw direction. */
	knife->s.apos.trType = TR_LINEAR;
	knife->s.apos.trTime = level.time;
	VectorSet(knife->s.apos.trBase, 0.0f, ent->client->ps.viewangles[YAW], 0.0f);
	VectorSet(knife->s.apos.trDelta, VG_TK_SPIN_DEG_PER_SEC, 0.0f, 0.0f);

	VectorCopy(start, knife->r.currentOrigin);
	VectorCopy(knife->s.apos.trBase, knife->r.currentAngles);

	knife->think     = vg_TK_Think;
	knife->nextthink = level.time + 1;

	trap_LinkEntity(knife);

	if (VG_TK_DIAG)
	{
		G_Printf("VG_ThrowKnife: throw client=%d knife=%d weapon=%d speed=%d damage=%d\n",
		         (int)(ent - g_entities), (int)(knife - g_entities), weapon, speed, damage);
	}
}

/**
 * @brief Client command `vg_throwknife` (registered in g_cmds_ext.c's
 *        aCommandInfo table; sent by our cgame on weapalt with the
 *        knife, or bound directly by the player).
 *
 *        All checks are server-side: a modified client can send the
 *        command at any time, so nothing on the cgame side is trusted.
 */
void vg_ThrowKnife_Cmd(gentity_t *ent, unsigned int dwCommand, int value)
{
	gclient_t *client = ent->client;
	int       weapon;

	(void)dwCommand;
	(void)value;

	if (!client)
	{
		return;
	}

	if (!vg_TK_Enabled())
	{
		/* Tell the player once per press; cup servers always end here.
		 * vg_Tr: translated in the player's cl_lang (docs/I18N.md). */
		CP(va("print \"%s\n\"", vg_Tr("Throwing knives are disabled on this server (fun mode feature: vg_fun 1 + vg_fun_throwknives 1).")));
		return;
	}

	/* Silent rejects: states in which no weapon can be used anyway. */
	if (client->sess.sessionTeam == TEAM_SPECTATOR
	    || ent->health <= 0
	    || client->ps.pm_type != PM_NORMAL
	    || (client->ps.pm_flags & PMF_LIMBO)
	    /* lying still while playing dead (vg_fun_playdead, QA v0.13.0) */
	    || vg_FunPD_IsDown(ent)
	    || level.match_pause != PAUSE_NONE
	    || BG_PlayerMounted(client->ps.eFlags)
	    || client->ps.persistant[PERS_HWEAPON_USE])
	{
		return;
	}

	weapon = client->ps.weapon;
	if (weapon != WP_KNIFE && weapon != WP_KNIFE_KABAR)
	{
		CP(va("cpm \"%s\n\"", vg_Tr("^7Select your knife to throw it.")));  /* i18n: vg_Tr */
		return;
	}

	/* Not while the knife is being raised/lowered or mid-stab: keeps
	 * throw and stab from stacking in one swing. */
	if (client->ps.weaponstate != WEAPON_READY || client->ps.weaponTime > 0)
	{
		return;
	}

	if (!vg_TK_ClassAllowed(client))
	{
		CP(va("cpm \"%s\n\"", vg_Tr("^7Your class cannot throw knives on this server.")));  /* i18n: vg_Tr */
		return;
	}

	if (level.time < client->vgKnifeNextThrowTime)
	{
		return;
	}

	if (vg_TK_Remaining(client) <= 0)
	{
		CP(va("cpm \"%s\n\"", vg_Tr("^7No throwing knives left - pick one up.")));  /* i18n: vg_Tr */
		return;
	}

	vg_TK_Launch(ent);

	client->vgKnivesThrown++;
	client->vgKnifeNextThrowTime = level.time + VG_TK_COOLDOWN_MS;

	/* Weapon stats: a throw is an attempt with the knife, so the
	 * `ws`/`weaponstats` accuracy stays hits <= attempts (FireWeapon
	 * does the same for every normal shot). */
	client->sess.aWeaponStats[GetWeaponTableData(weapon)->indexWeaponStat].atts++;

	/* WolfGuard / telemetry: record the throw as a `fire` of the knife,
	 * so a knife `hit` at range has a matching shot in the data. The
	 * ray start is the eye position + view angles at the throw. */
	{
		vec3_t eye;

		VectorCopy(ent->r.currentOrigin, eye);
		eye[2] += client->ps.viewheight;
		WG_Host_WeaponFire(ent, eye);
	}

	vg_TK_NotifyCount(ent);
}

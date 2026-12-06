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
 * g_vg_fun_drop.c — fun mode #1: drop / give items to teammates
 * (vg_fun_drop, command /vg_drop).
 *
 *   /vg_drop weapon   drop the weapon in hand (primary; pistols only with
 *                     vg_fun_drop_weapons bit 2) as a normal weapon item
 *   /vg_drop nade     drop vg_fun_drop_nades grenades as a pickup (NOT a
 *                     live grenade: nothing explodes)
 *   /vg_drop clip     drop vg_fun_drop_clips clips of reserve ammo of the
 *                     weapon in hand
 *   /vg_drop          weapon, or a grenade while the grenade is in hand
 *
 * Each kind is enabled by a bit of vg_fun_drop (1 weapon, 2 grenade,
 * 4 clip). Players bind it: /bind g "vg_drop nade". It is a server
 * command, so it works with every client — no cgame change.
 *
 * Design decisions
 * ----------------
 *  - Weapons go through the stock G_DropWeapon (the same code that drops
 *    a dead player's primary), so the item, its model, the 30 s sink,
 *    the pickup rules (class check; vg_fun_pickany relaxes it) and the
 *    Omni-bot "weapon removed" event are exactly the stock ones. Like
 *    the death drop, the item holds the weapon's CLIP; the dropper keeps
 *    his reserve (it is useless to him without the weapon, and handing
 *    out a full reserve with every drop would make /vg_drop a free
 *    ammo duplicator together with field ops).
 *  - Grenades and clips are our own pickups: an ET_ITEM that shows a
 *    team model via s.modelindex2 (the team's stock grenade; for a clip
 *    VanguardMod's own magazine models by wahke - until v0.13.1 it was
 *    the field-ops ammo pack, as WET ships no single-magazine model and
 *    the SDK's ammo_* items have none) with its own touch function,
 *    because the stock Pickup_Weapon would treat a grenade item as "the grenade
 *    weapon" (class check, primary swap) and IT_AMMO items can never be
 *    grabbed (BG_CanItemBeGrabbed). Pickup is server-only, as for every
 *    item in ET: Legacy (cgame does not predict pickups).
 *  - Anti-abuse: a cooldown per player (vg_fun_drop_cooldown), a cap of
 *    live grenade/clip drops per player and on the whole map
 *    (vg_fun_drop_perplayer, vg_fun_drop_max; ET has 1024 entities),
 *    a lifetime (vg_fun_drop_lifetime), and for vg_fun_drop_teamonly
 *    seconds only the dropper's team can pick an item up — the point is
 *    giving to teammates, not feeding the enemy. Dropping is refused
 *    while reloading, switching, firing, with a mounted/set weapon and
 *    for wounded or limbo players. Nothing here can create ammo: every
 *    grenade/bullet in a drop is taken from the dropper first.
 *  - Objectives are not touched (that is the stock /dropobj).
 *
 * Clean-room: the idea (a "drop weapon" command) exists in other ET
 * mods; this implementation is written from the behaviour description
 * on top of ETLegacy's LaunchItem / G_DropWeapon / Add_Ammo.
 */

#include "g_local.h"
#include "g_vanguard.h"
#include "bg_vg_i18n.h"
#include "g_vg_fun_a.h"

/* Team magazine models of a clip drop (see vg_Drop_Clip). Paths inside
 * the mod pk3; a pure server checks the pk3 as a whole. */
#define VG_DROP_CLIP_MODEL_AXIS   "models/vanguard/clip/clip_axis.md3"
#define VG_DROP_CLIP_MODEL_ALLIES "models/vanguard/clip/clip_allies.md3"

/* How long the dropper cannot re-take his own grenade/clip drop just by
 * touching it (ms). Long enough to toss it and step back, short enough
 * that a drop nobody wants is not lost to him. Not a cvar: it is a
 * usability fix, not a gameplay value. */
#define VG_DROP_SELF_GRACE 3000

/* Same spot and toss as the stock G_DropWeapon: 64 units in front of the
 * eyes' half height, 75 u/s along the (pitch-clamped) view, a small hop. */
#define VG_DROP_OFFSET   64.0f
#define VG_DROP_SPEED    75.0f
#define VG_DROP_HOP      50.0f

/**
 * @brief Tell the player why nothing happened. One helper so every
 *        refusal goes through vg_Tr (translated, docs/I18N.md).
 */
static void vg_Drop_Say(gentity_t *ent, const char *msg)
{
	CP(va("print \"%s\n\"", msg));
}

/**
 * @brief Count live /vg_drop grenade and clip items: on the whole map,
 *        and those of one dropper. Weapon drops are not counted: they
 *        are ordinary weapon items that replace the dropper's weapon
 *        (he can drop at most one primary per pickup), exactly as many
 *        as dead players leave behind anyway.
 */
static void vg_Drop_Count(gentity_t *owner, int *total, int *mine)
{
	int       i;
	gentity_t *e;

	*total = 0;
	*mine  = 0;
	for (i = MAX_CLIENTS; i < level.num_entities; i++)
	{
		e = &g_entities[i];
		if (!e->inuse || (e->vgDropKind != VG_FUNA_KIND_NADE && e->vgDropKind != VG_FUNA_KIND_CLIP))
		{
			continue;
		}
		/* Already picked up, waiting to be freed after its event. */
		if (e->r.svFlags & SVF_NOCLIENT)
		{
			continue;
		}
		(*total)++;
		if (e->parent == owner)
		{
			(*mine)++;
		}
	}
}

/**
 * @brief Launch an item from the player like the stock G_DropWeapon
 *        does (same position, same toss), and tag it as a vg_drop item.
 */
static gentity_t *vg_Drop_Launch(gentity_t *ent, gitem_t *item, int kind)
{
	gclient_t *client = ent->client;
	vec3_t    angles, velocity, org, offset, mins, maxs;
	trace_t   tr;
	gentity_t *drop;

	VectorCopy(client->ps.viewangles, angles);
	if (angles[PITCH] < -30)
	{
		angles[PITCH] = -30;
	}
	else if (angles[PITCH] > 30)
	{
		angles[PITCH] = 30;
	}

	AngleVectors(angles, velocity, NULL, NULL);
	VectorScale(velocity, VG_DROP_OFFSET, offset);
	offset[2] += client->ps.viewheight / 2.f;
	VectorScale(velocity, VG_DROP_SPEED, velocity);
	velocity[2] += VG_DROP_HOP + random() * 35;

	VectorAdd(client->ps.origin, offset, org);

	/* Never spawn the item inside a wall: trace the item box from the
	 * player to the spot and use where it stops. */
	VectorSet(mins, -ITEM_RADIUS, -ITEM_RADIUS, 0);
	VectorSet(maxs, ITEM_RADIUS, ITEM_RADIUS, 2 * ITEM_RADIUS);
	trap_Trace(&tr, client->ps.origin, mins, maxs, org, ent->s.number, MASK_SOLID);
	VectorCopy(tr.endpos, org);

	drop = LaunchItem(item, org, velocity, client->ps.clientNum);

	drop->vgDropKind      = kind;
	drop->vgDropTeam      = client->sess.sessionTeam;
	drop->vgDropTeamUntil = level.time + vg_FunA()->dropTeamOnly * 1000;
	drop->parent          = ent;
	return drop;
}

/**
 * @brief Where a grenade weapon keeps its count. ET: Legacy's hand
 *        grenades are clip-less (useClip qfalse): pmove spends and the
 *        HUD shows ps.ammo[ammoIndex]; only a clip weapon would use the
 *        clip slot. Asking the table keeps us right if that ever changes.
 */
static int *vg_Drop_NadeSlot(gclient_t *cl, weapon_t gw)
{
	if (GetWeaponTableData(gw)->useClip)
	{
		return &cl->ps.ammoclip[GetWeaponTableData(gw)->clipIndex];
	}
	return &cl->ps.ammo[GetWeaponTableData(gw)->ammoIndex];
}

/* ------------------------------------------------------------------ */
/* Pickup                                                             */
/* ------------------------------------------------------------------ */

/*
 * Team-only window, for every vg_drop item (weapons too). Called from
 * Touch_Item (weapons, stock pickup path) and from vg_Drop_Touch
 * (grenades, clips). Returns qfalse when "other" must not take it yet.
 * Items that are not ours (vgDropKind 0) are never blocked.
 */
qboolean vg_FunDrop_CanTouch(gentity_t *item, gentity_t *other)
{
	if (!item->vgDropKind || !other->client)
	{
		return qtrue;
	}
	if (level.time < item->vgDropTeamUntil && other->client->sess.sessionTeam != item->vgDropTeam)
	{
		return qfalse;
	}
	/* The dropper does not take his own drop straight back. A tossed
	 * grenade or clip lands within touch reach of his feet, and with
	 * cg_autoactivate 1 (the default) G_TouchTriggers would hand it
	 * back in the very next frame, so the item seemed never to leave.
	 * He can still take it back on purpose with +activate, or by touch
	 * once VG_DROP_SELF_GRACE ms have passed (rig C test, 2026-12-05).
	 * Weapons are not affected: G_DropWeapon items keep the stock
	 * dropWeaponTime rule and need +activate anyway. */
	if (other == item->parent && item->vgDropKind != VG_FUNA_KIND_WEAPON
	    && level.time < item->spawnTime + VG_DROP_SELF_GRACE
	    && !(other->client->pers.cmd.buttons & BUTTON_ACTIVATE))
	{
		return qfalse;
	}
	return qtrue;
}

/**
 * @brief Hide a fully picked-up drop and let the frame loop free it
 *        once the pickup event went out (same as Touch_Item does for
 *        dropped items: freeing it right inside the touch callback
 *        would race with G_TouchTriggers' entity list).
 */
static void vg_Drop_Consume(gentity_t *self)
{
	self->r.svFlags     |= SVF_NOCLIENT;
	self->flags         |= FL_NODRAW;
	self->r.contents     = 0;
	self->nextthink      = 0;
	self->think          = 0;
	self->freeAfterEvent = qtrue;
	trap_LinkEntity(self);
}

/**
 * @brief Grenade pickup: give up to self->count grenades of the PICKER's
 *        own grenade type (an Allied player picking up an Axis grenade
 *        gets pineapples: the item stands for "a grenade", and ammo of
 *        the other team's grenade would be unusable), capped at the
 *        picker's class maximum. Returns the number given.
 */
static int vg_Drop_GiveNades(gentity_t *self, gentity_t *other)
{
	gclient_t *cl = other->client;
	weapon_t  gw;
	int       cap, have, give;
	int       *slot;

	gw = BG_GetPlayerClassInfo(cl->sess.sessionTeam, cl->sess.playerType)->classGrenadeWeapon.weapon;
	if (!IS_VALID_WEAPON(gw) || !(GetWeaponTableData(gw)->type & WEAPON_TYPE_GRENADE))
	{
		return 0;
	}

	slot = vg_Drop_NadeSlot(cl, gw);
	cap  = BG_MaxAmmoForWeapon(gw, cl->sess.skill, cl->sess.playerType);
	have = *slot;
	if (have >= cap)
	{
		return 0;
	}

	give = self->count;
	if (give > cap - have)
	{
		give = cap - have;
	}

	/* A class that started without grenades left (or a weapon war
	 * loadout) gets the grenade "launcher" bit back, as Add_Ammo does. */
	COM_BitSet(cl->ps.weapons, gw);
	*slot += give;
	return give;
}

/**
 * @brief Clip pickup: ammo of the dropped weapon for a picker who holds
 *        that weapon or its other-team equivalent (MP40 <-> Thompson,
 *        Luger <-> Colt, ...). Add_Ammo caps at the class/skill maximum;
 *        the amount actually added is returned.
 */
static int vg_Drop_GiveClip(gentity_t *self, gentity_t *other)
{
	gclient_t *cl = other->client;
	weapon_t  w   = (weapon_t)self->vgDropWeapon;
	weapon_t  ammoIdx;
	int       before, after, give;

	if (!IS_VALID_WEAPON(w))
	{
		return 0;
	}
	if (!COM_BitCheck(cl->ps.weapons, w))
	{
		w = GetWeaponTableData(w)->weapEquiv;
		if (!IS_VALID_WEAPON(w) || !COM_BitCheck(cl->ps.weapons, w))
		{
			return 0;
		}
	}

	ammoIdx = GetWeaponTableData(w)->ammoIndex;
	before  = cl->ps.ammo[ammoIdx];
	give    = self->count;
	Add_Ammo(other, w, give, qfalse);
	after = cl->ps.ammo[ammoIdx];
	return after > before ? after - before : 0;
}

/*
 * Touch function of grenade and clip drops. Follows the stock rules of
 * Touch_Item_Auto: players who set "pick up with +activate only"
 * (PICKUP_ACTIVATE) take it with +activate (Cmd_Activate_f forces the
 * touch), everybody else by walking over it. A partial pickup (picker
 * nearly full) leaves the rest on the ground.
 */
static void vg_Drop_Touch(gentity_t *self, gentity_t *other, trace_t *trace)
{
	int given;

	(void)trace;

	if (!other->client || other->health <= 0
	    || (other->client->sess.sessionTeam != TEAM_AXIS && other->client->sess.sessionTeam != TEAM_ALLIES))
	{
		return;
	}
	if (other->client->pers.autoActivate == PICKUP_ACTIVATE)
	{
		return;
	}
	if (other->client->pers.autoActivate == PICKUP_FORCE)
	{
		/* consumed by this touch, like Touch_Item_Auto */
		other->client->pers.autoActivate = PICKUP_ACTIVATE;
	}
	if (!vg_FunDrop_CanTouch(self, other))
	{
		return;
	}

	given = (self->vgDropKind == VG_FUNA_KIND_NADE) ? vg_Drop_GiveNades(self, other) : vg_Drop_GiveClip(self, other);
	if (given <= 0)
	{
		return;
	}

	self->count -= given;
	/* "Picked up a Grenade" for grenade drops (their entity is an ammo
	 * pack in disguise, see vg_Drop_Nade), "an Ammo Pack" for clips. */
	G_AddEvent(other, EV_ITEM_PICKUP, (self->vgDropKind == VG_FUNA_KIND_NADE)
	           ? (int)GetWeaponTableData(self->vgDropWeapon)->item : self->s.modelindex);
	G_LogPrintf("Item: %i %s\n", other->s.number, self->classname);
	vg_FunA_Diag("drop pickup kind=%d client=%d given=%d left=%d", self->vgDropKind,
	             other->s.number, given, self->count);

	if (self->count <= 0)
	{
		vg_Drop_Consume(self);
	}
}

/* ------------------------------------------------------------------ */
/* The three kinds of drop                                            */
/* ------------------------------------------------------------------ */

/**
 * @brief The base weapon for a weapon in hand: a scoped rifle or a
 *        rifle with the grenade launcher attached is dropped as the
 *        plain rifle item (their weapAlts), the same mapping the stock
 *        pickup code uses the other way round.
 */
static weapon_t vg_Drop_BaseWeapon(weapon_t w)
{
	if ((GetWeaponTableData(w)->type & (WEAPON_TYPE_SCOPED | WEAPON_TYPE_RIFLENADE))
	    && IS_VALID_WEAPON(GetWeaponTableData(w)->weapAlts))
	{
		return GetWeaponTableData(w)->weapAlts;
	}
	return w;
}

static qboolean vg_Drop_Weapon(gentity_t *ent)
{
	gclient_t *client = ent->client;
	weapon_t  w       = vg_Drop_BaseWeapon((weapon_t)client->ps.weapon);
	gitem_t   *item;
	gentity_t *drop;
	qboolean  isPrimary, isPistol;

	if (!IS_VALID_WEAPON(w))
	{
		vg_Drop_Say(ent, vg_Tr("^7You have no weapon in your hands to drop."));
		return qfalse;
	}

	isPrimary = vg_FunA_IsAnyClassPrimary(w);
	isPistol  = (GetWeaponTableData(w)->type & WEAPON_TYPE_PISTOL) ? qtrue : qfalse;

	if ((isPrimary && (vg_FunA()->dropWeapons & VG_FUNA_DROPW_PRIMARY))
	    || (isPistol && (vg_FunA()->dropWeapons & VG_FUNA_DROPW_PISTOL)))
	{
		/* allowed */
	}
	else
	{
		vg_Drop_Say(ent, vg_Tr("^7This weapon cannot be dropped (knife, tools and class items stay with you)."));
		return qfalse;
	}

	/* G_DropWeapon raises a fatal Com_Error when the weapon has no
	 * matching weapon item; check first instead of trusting the table. */
	item = BG_GetItem(GetWeaponTableData(w)->item);
	if (!item || item->giType != IT_WEAPON || item->giWeapon != w)
	{
		vg_Drop_Say(ent, vg_Tr("^7This weapon cannot be dropped (knife, tools and class items stay with you)."));
		return qfalse;
	}

	drop = G_DropWeapon(ent, w);
	if (!drop)
	{
		return qfalse;
	}
	drop->vgDropKind      = VG_FUNA_KIND_WEAPON;
	drop->vgDropTeam      = client->sess.sessionTeam;
	drop->vgDropTeamUntil = level.time + vg_FunA()->dropTeamOnly * 1000;
	drop->vgDropWeapon    = w;

	/* Do not grab it straight back (Pickup_Weapon's own 1 s guard). */
	client->dropWeaponTime = level.time;

	/* The weapon in hand is gone: the class's sess.playerWeapon still
	 * names it, which is right — the player respawns with his chosen
	 * weapon, as after a death drop. */
	vg_FunA_Diag("drop weapon client=%d weapon=%d clip=%d", ent->s.number, (int)w, drop->count);
	return qtrue;
}

static qboolean vg_Drop_Nade(gentity_t *ent)
{
	gclient_t *client = ent->client;
	weapon_t  gw;
	int       n;
	int       *slot;
	gentity_t *drop;

	gw = BG_GetPlayerClassInfo(client->sess.sessionTeam, client->sess.playerType)->classGrenadeWeapon.weapon;
	if (!IS_VALID_WEAPON(gw) || !COM_BitCheck(client->ps.weapons, gw))
	{
		vg_Drop_Say(ent, vg_Tr("^7You have no grenades to drop."));
		return qfalse;
	}
	slot = vg_Drop_NadeSlot(client, gw);
	if (*slot <= 0)
	{
		vg_Drop_Say(ent, vg_Tr("^7You have no grenades to drop."));
		return qfalse;
	}
	/* A grenade that is being cooked is in the player's hand, not in
	 * the pouch: dropping "one" now would duplicate it. */
	if (client->ps.weapon == gw && client->ps.grenadeTimeLeft > 0)
	{
		vg_Drop_Say(ent, vg_Tr("^7Throw or put away the cooked grenade first."));
		return qfalse;
	}

	n = vg_FunA()->dropNades;
	if (n > *slot)
	{
		n = *slot;
	}

	/* The entity is an ammo-pack item that wears the grenade's world
	 * model (s.modelindex2). The grenade weapon items themselves are not
	 * drawable on the ground: cgame draws an IT_WEAPON item with the
	 * weapon's pickup model (cg_ents.c CG_Item, W_PU_MODEL), and
	 * grenade.weap defines none, so the renderer drew its placeholder
	 * (coloured axis lines, rig C GIF check, 2026-12-05). With
	 * modelindex2 set, CG_Item uses that model instead. The pickup event
	 * still names the grenade (vg_Drop_Touch sends the grenade item). */
	drop = vg_Drop_Launch(ent, BG_GetItem(ITEM_WEAPON_MAGICAMMO), VG_FUNA_KIND_NADE);
	/* The Axis stick grenade item names models/weapons2/grenade/
	 * grenade.md3, which stock WET does not ship (that also drew the
	 * placeholder): use the thrown grenade's model from grenade.weap
	 * instead. The Allied pineapple's item model exists. */
	drop->s.modelindex2 = G_ModelIndex(gw == WP_GRENADE_LAUNCHER ? "models/ammo/grenade1.md3"
	                                   : BG_GetItem(GetWeaponTableData(gw)->item)->world_model[0]);
	drop->classname    = "vg_drop_nade";
	drop->count        = n;
	drop->vgDropWeapon = gw;
	drop->touch        = vg_Drop_Touch;
	drop->think        = G_MagicSink;
	drop->nextthink    = level.time + vg_FunA()->dropLifetime * 1000;
	drop->s.time       = drop->nextthink;   /* simple-items colouring, as LaunchItem */

	*slot -= n;
	vg_FunA_Diag("drop nade client=%d weapon=%d n=%d left=%d", ent->s.number, (int)gw, n, *slot);
	return qtrue;
}

static qboolean vg_Drop_Clip(gentity_t *ent)
{
	gclient_t *client = ent->client;
	weapon_t  w       = vg_Drop_BaseWeapon((weapon_t)client->ps.weapon);
	weapon_t  ammoIdx;
	int       amount;
	gentity_t *drop;

	/* Only real magazine weapons: grenades, rifle grenades, launchers,
	 * syringes, dynamite & co. are class resources, not clips. */
	if (!IS_VALID_WEAPON(w) || !GetWeaponTableData(w)->useAmmo || !GetWeaponTableData(w)->useClip
	    || (GetWeaponTableData(w)->type & (WEAPON_TYPE_GRENADE | WEAPON_TYPE_RIFLENADE)))
	{
		vg_Drop_Say(ent, vg_Tr("^7Hold the weapon whose ammo you want to drop."));
		return qfalse;
	}

	ammoIdx = GetWeaponTableData(w)->ammoIndex;
	amount  = GetWeaponTableData(w)->maxClip * vg_FunA()->dropClips;
	if (amount > client->ps.ammo[ammoIdx])
	{
		amount = client->ps.ammo[ammoIdx];
	}
	if (amount <= 0)
	{
		vg_Drop_Say(ent, vg_Tr("^7You have no spare ammo for this weapon."));
		return qfalse;
	}

	drop = vg_Drop_Launch(ent, BG_GetItem(ITEM_WEAPON_MAGICAMMO), VG_FUNA_KIND_CLIP);
	/* Show a single magazine of the DROPPER's team instead of the field
	 * ops ammo pack, which players mistook for a real ammo pack (and
	 * expected a full refill from). VanguardMod's own models by wahke,
	 * shipped in the mod pk3 (etmain/models/vanguard/clip/, sources in
	 * assets-source/clip/): clip_axis.md3 an MP40-style stick magazine,
	 * clip_allies.md3 a Thompson-style one. Each MD3 names its own TGA,
	 * so no skin or shader script is needed. Same modelindex2 path as
	 * the grenade drop above: CG_Item draws modelindex2 instead of the
	 * item's own model and keeps everything else of an item - lying flat
	 * at the item's yaw (the model's origin is at its bottom, Z = 0, like
	 * an item's), the 1.5x item scale, RF_MINLIGHT, the crosshair
	 * highlight and the simple-items icon. Item, pickup box, touch and
	 * pickup event stay the ammo pack's, so nothing changes in play. */
	drop->s.modelindex2 = G_ModelIndex(client->sess.sessionTeam == TEAM_AXIS ? VG_DROP_CLIP_MODEL_AXIS
	                                   : VG_DROP_CLIP_MODEL_ALLIES);
	drop->classname    = "vg_drop_clip";
	drop->count        = amount;
	drop->vgDropWeapon = w;
	drop->touch        = vg_Drop_Touch;
	drop->think        = G_MagicSink;
	drop->nextthink    = level.time + vg_FunA()->dropLifetime * 1000;
	drop->s.time       = drop->nextthink;

	client->ps.ammo[ammoIdx] -= amount;
	/* ent= is the item's entity number, so rig tests can aim the
	 * vg_fund_test "goto" helper at the clip (pickup by another player). */
	vg_FunA_Diag("drop clip client=%d weapon=%d amount=%d reserve=%d ent=%d", ent->s.number, (int)w, amount,
	             client->ps.ammo[ammoIdx], drop->s.number);
	return qtrue;
}

/* ------------------------------------------------------------------ */
/* /vg_drop                                                           */
/* ------------------------------------------------------------------ */

void vg_FunDrop_Cmd(gentity_t *ent, unsigned int dwCommand, int value)
{
	const vg_funa_t *fa = vg_FunA();
	gclient_t       *client;
	char            arg[16];
	int             kind, bit, total, mine;
	qboolean        ok;

	(void)dwCommand;
	(void)value;

	if (!ent || !(client = ent->client))
	{
		return;
	}
	if (!fa->drop)
	{
		vg_Drop_Say(ent, vg_Tr("^7Dropping items is disabled on this server (fun mode feature: vg_fun 1 + vg_fun_drop)."));
		return;
	}

	/* Alive, playing, not in limbo, nothing in the way. */
	if ((client->sess.sessionTeam != TEAM_AXIS && client->sess.sessionTeam != TEAM_ALLIES)
	    || ent->health <= 0 || client->ps.pm_type != PM_NORMAL || (client->ps.pm_flags & PMF_LIMBO)
	    /* playing dead = lying still, hands off the gear (QA v0.13.0) */
	    || vg_FunPD_IsDown(ent))
	{
		return;
	}
	/* Mid-reload / mid-switch / mid-shot: the weapon state is in motion
	 * and the clip counts are not final (drop-reload exploit). A mounted
	 * MG or a set mortar/MG cannot be "dropped" either. */
	if (client->ps.weaponstate != WEAPON_READY || client->ps.weaponTime > 0
	    || client->ps.persistant[PERS_HWEAPON_USE]
	    || (GetWeaponTableData(client->ps.weapon)->type & WEAPON_TYPE_SET))
	{
		vg_Drop_Say(ent, vg_Tr("^7You cannot drop anything right now."));
		return;
	}
	if (level.time < client->vgDropNextTime)
	{
		vg_Drop_Say(ent, vg_Tr("^7Wait %d.%d s before dropping again.",
		                       (client->vgDropNextTime - level.time) / 1000,
		                       ((client->vgDropNextTime - level.time) % 1000) / 100));
		return;
	}

	trap_Argv(1, arg, sizeof(arg));
	if (!arg[0])
	{
		/* No argument: what the player obviously means. */
		kind = (GetWeaponTableData(client->ps.weapon)->type & WEAPON_TYPE_GRENADE) ? VG_FUNA_KIND_NADE : VG_FUNA_KIND_WEAPON;
	}
	else if (!Q_stricmp(arg, "weapon") || !Q_stricmp(arg, "w"))
	{
		kind = VG_FUNA_KIND_WEAPON;
	}
	else if (!Q_stricmp(arg, "nade") || !Q_stricmp(arg, "grenade") || !Q_stricmp(arg, "n") || !Q_stricmp(arg, "g"))
	{
		kind = VG_FUNA_KIND_NADE;
	}
	else if (!Q_stricmp(arg, "clip") || !Q_stricmp(arg, "ammo") || !Q_stricmp(arg, "c"))
	{
		kind = VG_FUNA_KIND_CLIP;
	}
	else
	{
		vg_Drop_Say(ent, vg_Tr("^7Usage: /vg_drop [weapon|nade|clip]"));
		return;
	}

	bit = (kind == VG_FUNA_KIND_WEAPON) ? VG_FUNA_DROP_WEAPON
	      : (kind == VG_FUNA_KIND_NADE) ? VG_FUNA_DROP_NADE : VG_FUNA_DROP_CLIP;
	if (!(fa->drop & bit))
	{
		vg_Drop_Say(ent, vg_Tr("^7This server does not allow dropping that (vg_fun_drop)."));
		return;
	}

	if (kind != VG_FUNA_KIND_WEAPON)
	{
		vg_Drop_Count(ent, &total, &mine);
		if (mine >= fa->dropPerPlayer || total >= fa->dropMax)
		{
			vg_Drop_Say(ent, vg_Tr("^7Too many dropped items lying around - pick some up first."));
			return;
		}
	}

	switch (kind)
	{
	case VG_FUNA_KIND_WEAPON: ok = vg_Drop_Weapon(ent); break;
	case VG_FUNA_KIND_NADE:   ok = vg_Drop_Nade(ent);   break;
	default:                  ok = vg_Drop_Clip(ent);   break;
	}

	if (ok)
	{
		client->vgDropNextTime = level.time + fa->dropCooldown;
		G_LogPrintf("VG_Drop: %d %d\n", ent->s.number, kind);
	}
}

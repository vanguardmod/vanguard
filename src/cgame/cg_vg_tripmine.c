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
 * cg_vg_tripmine.c — cgame side of the fun-mode trip mine (v0.15.0).
 *
 * Assets, per piece
 * -----------------
 * weapons/tripmine.weap names only stock files; vg_CG_TripmineRegister
 * swaps single pieces for the owner's files when they exist (table in
 * bg_vg_tripmine.h). Each file is probed with trap_FS_FOpenFile before
 * it is registered, so a missing piece never produces a renderer
 * "default" box or a missing-sound warning.
 *
 * Why every sound is played here
 * ------------------------------
 * The server only changes the mine's networked timestamps (placed,
 * armed, triggered, defused); cgame notices the change and plays the
 * sound locally. A server-side EV_GENERAL_SOUND with a .wav path would
 * make the stock cgame print "cannot find sound script" for every event
 * (see the throwing knives in docs/VG_FUN_MODE.md), and the beep must
 * repeat every VG_TM_BEEP_MS for two seconds: 4 events per mine over the
 * network for something the client can time itself from one number.
 *
 * Who sees the wire
 * -----------------
 * The mine's own team, spectators (they see everything anyway) and, if
 * the server allows it (s.modelindex2, vg_fun_tripmines_wire_visible),
 * the enemy. The mine itself is always drawn: it sits on the wall in
 * plain view, the wire is the hard part to notice.
 */

#include "cg_local.h"
#include "cg_vg_tripmine.h"
#include "../game/bg_vg_tripmine.h"
#include "../game/bg_vg_funwar.h"   /* vg_WW_Parse: no trip mine during a weapon war (limbo loadout) */

/* cg_weapons.c, not in cg_local.h. */
qboolean CG_CheckCanSwitch(void);

/* Wire widths in world units and the length one texture repeat covers.
 * The owner's single wire (128x16, thin opaque centre) is drawn 1 unit
 * wide and repeats every 8 units (keeps its 8:1 aspect). The delivered
 * team ropes (64x64, rope band across the middle ~40 % of the height)
 * are drawn 2 units wide and repeat every 2 units (square texels), so
 * the rope itself is ~0.8 units thick. The stock beam is a 1-unit line
 * of a mono glow texture, vertex-tinted steel grey. */
#define VG_CG_TM_WIDTH_SINGLE  1.0f
#define VG_CG_TM_TILE_SINGLE   8.0f
#define VG_CG_TM_WIDTH_TEAM    2.0f
#define VG_CG_TM_TILE_TEAM     2.0f
#define VG_CG_TM_WIDTH_STOCK   0.8f

static struct
{
	qboolean registered;
	qhandle_t model;          /* world model: own or the stock landmine     */
	qboolean ownModel;        /* delivered model loaded (else the landmine)  */
	int wireChoice;           /* vg_TM_WireChoice: 0 stock, 1 single, 2 team */
	qhandle_t wire[3];        /* [0] single or stock, [1] axis, [2] allies   */
	sfxHandle_t sndPlace;
	sfxHandle_t sndArm;
	sfxHandle_t sndTrigger;
	sfxHandle_t sndDefuse;
} s_vg_tm;

/*
 * Per-entity sound state, indexed by entity number. `stamp` is the
 * mine's placement time (s.time): when a slot is reused by a new mine
 * the stamp differs and the state starts over, without needing an
 * "entity removed" callback.
 */
typedef struct
{
	int stamp;
	int lastBeep;
	qboolean placed;
	qboolean armed;
	int trigger;              /* the s.effect2Time already clicked for */
	qboolean defused;
} vg_cg_tm_state_t;

static vg_cg_tm_state_t s_vg_tm_ent[MAX_GENTITIES];

/**
 * @brief Does a usable (non-empty) file exist in the search path?
 */
static int vg_CG_TM_Exists(const char *path)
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

/**
 * @brief The own sound when installed, else the stock one.
 */
static sfxHandle_t vg_CG_TM_Sound(const char *own, const char *stock)
{
	return trap_S_RegisterSound(vg_CG_TM_Exists(own) ? own : stock, qfalse);
}

/**
 * @brief An icon shader by its TGA path without the extension (the
 *        renderer adds it), as the .weap parser registers icons.
 */
static qhandle_t vg_CG_TM_Icon(const char *tgaPath)
{
	char name[MAX_QPATH];

	COM_StripExtension(tgaPath, name, sizeof(name));
	return trap_R_RegisterShaderNoMip(name);
}

void vg_CG_TripmineRegister(weaponInfo_t *weaponInfo)
{
	int have, rh, rt, oh, ot;

	/* World model (drawn by vg_CG_TripmineDraw and as the third-person
	 * weapon in the hand). Shipped in the mod pk3 since v0.16.0; the
	 * stock landmine from tripmine.weap stays the fallback, also when
	 * the file is there but the renderer cannot load it (handle 0, e.g.
	 * a damaged pk3): an invisible mine on the wall would be worse than
	 * a landmine-shaped one. */
	s_vg_tm.ownModel = qfalse;
	if (vg_CG_TM_Exists(VG_TM_MODEL))
	{
		qhandle_t h = trap_R_RegisterModel(VG_TM_MODEL);

		if (h)
		{
			s_vg_tm.ownModel                          = qtrue;
			s_vg_tm.model                             = h;
			weaponInfo->weaponModel[W_TP_MODEL].model = h;
			weaponInfo->missileModel                  = h;
		}
	}
	if (!s_vg_tm.ownModel)
	{
		s_vg_tm.model = weaponInfo->missileModel;   /* the stock landmine from tripmine.weap */
	}

	/* First-person model: the delivered v_tripmine.md3 is the stock
	 * v_landmine.md3 with the mine swapped (same hand mesh, one static
	 * frame, no tags), so it hangs on tag_weapon of the stock landmine
	 * hands exactly like v_landmine does, and the hands play ETLegacy's
	 * landmine weapon.cfg (raise, idle, place, drop; why not the
	 * delivered weapon.cfg: see weapons/tripmine.weap). Its "hand"
	 * surface names the Axis sleeve:
	 * the team skins dress it per team like the stock pliers / knife
	 * (cgame draws the gun with skin[team], CG_AddWeaponWithPowerups).
	 * The skins are set only with this model: v_landmine's surfaces
	 * have other names and would turn into the default shader. */
	if (vg_CG_TM_Exists(VG_TM_MODEL_VIEW))
	{
		qhandle_t h = trap_R_RegisterModel(VG_TM_MODEL_VIEW);

		if (h)
		{
			weaponInfo->weaponModel[W_FP_MODEL].model = h;
			if (vg_CG_TM_Exists(VG_TM_SKIN_VIEW_AXIS) && vg_CG_TM_Exists(VG_TM_SKIN_VIEW_ALLIES))
			{
				weaponInfo->weaponModel[W_FP_MODEL].skin[TEAM_AXIS]   = trap_R_RegisterSkin(VG_TM_SKIN_VIEW_AXIS);
				weaponInfo->weaponModel[W_FP_MODEL].skin[TEAM_ALLIES] = trap_R_RegisterSkin(VG_TM_SKIN_VIEW_ALLIES);
			}
		}
	}

	/* Icons: the selection icon is used for the kill feed too while
	 * the own HUD icon is missing (an own icon beats the landmine's:
	 * the kill feed should say "trip mine" at a glance). */
	have = vg_CG_TM_Exists(VG_TM_ICON_SELECT);
	if (have)
	{
		weaponInfo->weaponIcon[1] = vg_CG_TM_Icon(VG_TM_ICON_SELECT);
	}
	if (vg_CG_TM_Exists(VG_TM_ICON))
	{
		weaponInfo->weaponIcon[0] = vg_CG_TM_Icon(VG_TM_ICON);
	}
	else if (have)
	{
		weaponInfo->weaponIcon[0] = weaponInfo->weaponIcon[1];
	}

	/* Wire: shader names from etmain/scripts/vanguard_tripmine.shader;
	 * a shader is only registered when its image exists, so the
	 * renderer never loads a missing texture. */
	s_vg_tm.wireChoice = vg_TM_WireChoice(vg_CG_TM_Exists(VG_TM_WIRE_TEX),
	                                      vg_CG_TM_Exists(VG_TM_WIRE_TEX_AXIS),
	                                      vg_CG_TM_Exists(VG_TM_WIRE_TEX_ALLIES));
	switch (s_vg_tm.wireChoice)
	{
	case 1:
		s_vg_tm.wire[0] = trap_R_RegisterShader("vanguard/tripwire");
		break;
	case 2:
		s_vg_tm.wire[1] = trap_R_RegisterShader("vanguard/tripwire_axis");
		s_vg_tm.wire[2] = trap_R_RegisterShader("vanguard/tripwire_allies");
		break;
	default:
		s_vg_tm.wire[0] = trap_R_RegisterShader("vanguard/tripwire_stock");
		break;
	}

	s_vg_tm.sndPlace   = vg_CG_TM_Sound(VG_TM_SND_PLACE, VG_TM_STOCK_PLACE);
	s_vg_tm.sndArm     = vg_CG_TM_Sound(VG_TM_SND_ARM, VG_TM_STOCK_ARM);
	s_vg_tm.sndTrigger = vg_CG_TM_Sound(VG_TM_SND_TRIGGER, VG_TM_STOCK_TRIGGER);
	s_vg_tm.sndDefuse  = vg_CG_TM_Sound(VG_TM_SND_DEFUSE, VG_TM_STOCK_DEFUSE);

	s_vg_tm.registered = qtrue;

	/* One developer line so an operator can see what the client uses. */
	vg_TM_AssetsSummary(vg_CG_TM_Exists, &rh, &rt, &oh, &ot);
	if (developer.integer)
	{
		CG_Printf("VG_TRIPMINE assets: %d/%d required, %d/%d optional; model %s, wire %s\n", rh, rt, oh, ot,
		          s_vg_tm.ownModel ? "own" : "stock landmine",
		          s_vg_tm.wireChoice == 1 ? "own" : (s_vg_tm.wireChoice == 2 ? "team pair" : "stock beam"));
	}
}

/**
 * @brief The wire as one camera-facing quad from a to b, with the
 *        texture repeated along it (CG_DrawLine draws one stretched
 *        texture, which smears a rope over 500 units).
 */
static void vg_CG_TM_DrawWire(const vec3_t a, const vec3_t b, float width, float tile, qhandle_t shader, const byte rgba[4])
{
	polyBuffer_t *pb;
	vec3_t       dir, diff, side;
	float        len, s;
	int          vert, k;

	pb = CG_PB_FindFreePolyBuffer(shader, 4, 6);
	if (!pb)
	{
		return;
	}
	VectorSubtract(b, a, dir);
	len = VectorNormalize(dir);
	s   = tile > 0.f ? len / tile : 1.f;

	/* Facing the camera at the middle of the wire: from the side it is
	 * a ribbon of `width`, as thin as a wire can be drawn. */
	VectorMA(a, len * .5f, dir, diff);
	VectorSubtract(diff, cg.refdef_current->vieworg, diff);
	CrossProduct(dir, diff, side);
	VectorNormalize(side);
	VectorScale(side, width * .5f, side);

	vert = pb->numVerts;
	VectorAdd(a, side, pb->xyz[vert + 0]);
	Vector2Set(pb->st[vert + 0], 0.f, 0.f);
	VectorSubtract(a, side, pb->xyz[vert + 1]);
	Vector2Set(pb->st[vert + 1], 0.f, 1.f);
	VectorAdd(b, side, pb->xyz[vert + 2]);
	Vector2Set(pb->st[vert + 2], s, 0.f);
	VectorSubtract(b, side, pb->xyz[vert + 3]);
	Vector2Set(pb->st[vert + 3], s, 1.f);
	for (k = 0; k < 4; k++)
	{
		Com_Memcpy(pb->color[vert + k], rgba, sizeof(*pb->color));
	}
	pb->numVerts = vert + 4;

	pb->indicies[pb->numIndicies++] = (unsigned int)(vert + 2);
	pb->indicies[pb->numIndicies++] = (unsigned int)(vert + 0);
	pb->indicies[pb->numIndicies++] = (unsigned int)(vert + 1);
	pb->indicies[pb->numIndicies++] = (unsigned int)(vert + 1);
	pb->indicies[pb->numIndicies++] = (unsigned int)(vert + 3);
	pb->indicies[pb->numIndicies++] = (unsigned int)(vert + 2);
}

/**
 * @brief May the local viewer see this mine's wire?
 */
static qboolean vg_CG_TM_WireVisible(const entityState_t *s)
{
	int team = cg.snap->ps.persistant[PERS_TEAM];

	if (team == TEAM_SPECTATOR || team == s->teamNum)
	{
		return qtrue;
	}
	return s->modelindex2 ? qtrue : qfalse;
}

void vg_CG_TripmineDraw(centity_t *cent)
{
	entityState_t    *s = &cent->currentState;
	vg_cg_tm_state_t *st;
	refEntity_t      re;
	vec3_t           n, wireStart, wireEnd;

	if (!s_vg_tm.registered || s->number < 0 || s->number >= MAX_GENTITIES)
	{
		return;
	}
	st = &s_vg_tm_ent[s->number];
	if (st->stamp != s->time)
	{
		Com_Memset(st, 0, sizeof(*st));
		st->stamp = s->time;
	}

	/* Defused: one sound, nothing drawn for the short linger. */
	if (s->effect3Time)
	{
		if (!st->defused)
		{
			st->defused = qtrue;
			trap_S_StartSound(cent->lerpOrigin, s->number, CHAN_AUTO, s_vg_tm.sndDefuse);
		}
		return;
	}

	/* Place sound once, only for a fresh mine (not for one that comes
	 * into view later, e.g. after a respawn or for a late joiner). */
	if (!st->placed)
	{
		st->placed = qtrue;
		if (cg.time - s->time < 1000)
		{
			trap_S_StartSound(cent->lerpOrigin, s->number, CHAN_AUTO, s_vg_tm.sndPlace);
		}
		st->lastBeep = cg.time;
	}

	/* Arming beep every VG_TM_BEEP_MS until armed; a last beep marks
	 * the moment the wire is live. */
	if (cg.time < s->effect1Time)
	{
		if (cg.time - st->lastBeep >= VG_TM_BEEP_MS)
		{
			st->lastBeep = cg.time;
			trap_S_StartSound(cent->lerpOrigin, s->number, CHAN_AUTO, s_vg_tm.sndArm);
		}
	}
	else if (!st->armed)
	{
		st->armed = qtrue;
		if (cg.time - s->effect1Time < 1000)
		{
			trap_S_StartSound(cent->lerpOrigin, s->number, CHAN_AUTO, s_vg_tm.sndArm);
		}
	}

	/* The click when someone walked into the wire. */
	if (s->effect2Time && st->trigger != s->effect2Time)
	{
		st->trigger = s->effect2Time;
		trap_S_StartSound(cent->lerpOrigin, s->number, CHAN_AUTO, s_vg_tm.sndTrigger);
	}

	/* The mine. Both models use one frame (bg_vg_tripmine.h, "Why the
	 * model frame lives here"): local +X out of the wall, local +Z up
	 * along the wall. The delivered model's back face lies 1.17 units
	 * behind its origin, so its origin goes that far out of the wall
	 * (vg_TM_ModelOrigin); the landmine's base is its origin. Until
	 * v0.16.0 the stock landmine got +Z out of the wall and lay
	 * sideways, half inside the brush, at a random roll. */
	VectorCopy(s->angles2, n);
	if (VectorNormalize(n) == 0.f)
	{
		return;   /* broken state: nothing sensible to draw */
	}
	Com_Memset(&re, 0, sizeof(re));
	re.hModel = s_vg_tm.model;
	vg_TM_ModelOrigin(s->pos.trBase, n, s_vg_tm.ownModel ? 1 : 0, re.origin);
	VectorCopy(re.origin, re.oldorigin);
	/* Light it from the wall point: the origin of the delivered model is
	 * only 1.17 units further out, and the wall point is the same for
	 * both models, so a fallback client sees the same brightness. */
	VectorCopy(s->pos.trBase, re.lightingOrigin);
	re.renderfx = RF_MINLIGHT;
	vg_TM_AxisFromNormal(n, re.axis);
	if (re.hModel)
	{
		trap_R_AddRefEntityToScene(&re);
	}

	/* The wire, once armed and if this viewer may see it. */
	if (cg.time < s->effect1Time || !vg_CG_TM_WireVisible(s))
	{
		return;
	}
	if (s_vg_tm.ownModel)
	{
		orientation_t tag;

		/* From the emitter: the delivered model's igniter tip, the same
		 * point qagame traced the wire from (vg_TM_Emitter), so the
		 * drawn wire IS the wire that triggers. */
		vg_TM_Emitter(s->pos.trBase, n, wireStart);
		/* A later model may carry tag_wire (the delivered one has no
		 * tags; R_LerpTag then returns -1 without a warning): the wire
		 * then leaves from the tag. The tag origin is in model
		 * coordinates, so the refEntity's own frame and origin turn it
		 * into the world. */
		if (trap_R_LerpTag(&tag, &re, "tag_wire", 0) >= 0)
		{
			vg_TM_LocalToWorld(re.origin, re.axis, tag.origin, wireStart);
		}
	}
	else
	{
		/* Fallback model: from the landmine's fuse, parallel to the
		 * server's line (1.5 units above it, see VG_TM_STANDIN_EMIT_*). */
		vg_TM_StandinEmitter(s->pos.trBase, n, wireStart);
	}
	/* Straight along the normal to the plane of the server's end point:
	 * from the emitter this is exactly s->origin2; the stand-in's fuse or
	 * an off-line tag_wire gets a parallel wire instead of a slanted one. */
	vg_TM_WireEnd(wireStart, n, s->origin2, wireEnd);

	{
		byte rgba[4];

		switch (s_vg_tm.wireChoice)
		{
		case 1:
			rgba[0] = rgba[1] = rgba[2] = rgba[3] = 255;
			vg_CG_TM_DrawWire(wireStart, wireEnd, VG_CG_TM_WIDTH_SINGLE, VG_CG_TM_TILE_SINGLE, s_vg_tm.wire[0], rgba);
			break;
		case 2:
			rgba[0] = rgba[1] = rgba[2] = rgba[3] = 255;
			vg_CG_TM_DrawWire(wireStart, wireEnd, VG_CG_TM_WIDTH_TEAM, VG_CG_TM_TILE_TEAM,
			                  s->teamNum == TEAM_AXIS ? s_vg_tm.wire[1] : s_vg_tm.wire[2], rgba);
			break;
		default:
			/* Steel grey, mostly opaque: subtle but findable. */
			rgba[0] = 150;
			rgba[1] = 150;
			rgba[2] = 160;
			rgba[3] = 200;
			vg_CG_TM_DrawWire(wireStart, wireEnd, VG_CG_TM_WIDTH_STOCK, 0.f, s_vg_tm.wire[0], rgba);
			break;
		}
	}
}

void vg_CG_Tripmine_f(void)
{
	/* Holding one: toggle back to the previous weapon, like pressing
	 * the bank key of the item you already hold would cycle away. */
	if (cg.snap && CG_WeaponSelectable(WP_VG_TRIPMINE, qfalse))
	{
		if (!CG_CheckCanSwitch())
		{
			return;
		}
		if (cg.weaponSelect == WP_VG_TRIPMINE)
		{
			CG_LastWeaponUsed_f();
		}
		else
		{
			CG_FinishWeaponChange(cg.weaponSelect, WP_VG_TRIPMINE);
		}
		return;
	}
	/* Not carrying one (feature off, other class, cup mode, dead, ...):
	 * the server knows why and answers in the player's language. */
	trap_SendClientCommand("vg_tripmine");
}

/* ------------------------------------------------------------------ */
/* Limbo panel: the trip mine in the engineer's loadout               */
/* ------------------------------------------------------------------ */

/*
 * Why a tag on the weapon card (and not a third weapon slot)
 * ---------------------------------------------------------
 * The limbo panel only lets the player CHOOSE things: the primary and
 * the secondary weapon (lights "1" / "2", cgs.ccSelectedWeaponSlot is
 * 0 or 1 everywhere in cg_limbopanel.c and in the "team"/"class"
 * commands sent to the server). The engineer's fixed tools (pliers,
 * dynamite, landmine) are not listed at all in stock ET. The trip mine
 * is also fixed equipment: there is nothing to choose, the server
 * hands it to every engineer while vg_fun_tripmines is on. A third
 * selectable slot would therefore be a button that does nothing, and
 * would have to touch the weapon-choice protocol.
 *
 * So the panel SHOWS it instead: a small tag "[icon] + TRIP MINE" in the
 * free lower-left corner of the weapon card, i.e. right where the
 * player looks when he picks the engineer's weapons. It appears exactly
 * when the server will give the mine to the class and team the panel
 * shows (same vg_TM_Gate as qagame), so a soldier, a spectator, a cup
 * server or a server with trip mines off sees the stock card.
 *
 * Clean-room: own code on top of ETLegacy's limbo panel drawing helpers.
 */

/* Tag geometry in 640x480 virtual units: icon square, gap, text scale.
 * Sized to the card's free corner (the stock card is 140 x 56, the
 * "1of2" counter sits in the lower RIGHT corner). */
#define VG_CG_TM_TAG_ICON   12.f
#define VG_CG_TM_TAG_PAD    2.f
#define VG_CG_TM_TAG_SCALE  0.16f
/* Room kept free for the "NofM" counter at the right of the card
 * (CG_LimboPanel_WeaponPanel_DrawWeapon draws it there, ~25 units). */
#define VG_CG_TM_TAG_KEEP   34.f

qboolean vg_CG_TripmineInLimboLoadout(void)
{
	const char *cs = CG_ConfigString(CS_VG_FUN);
	int        war;

	/* Empty CS_VG_FUN: cup server or a server older than the key. */
	if (!cs || !cs[0])
	{
		return qfalse;
	}
	/* vg_WW_Parse: "", "off", "none", "0" and typos are VG_WW_NONE, the
	 * same reading qagame's vg_FunWeaponWar_Mode starts from. */
	war = vg_WW_Parse(Info_ValueForKey(cs, "vg_fun_weaponwar"), NULL) != VG_WW_NONE ? 1 : 0;

	return vg_TM_LimboShows(atoi(Info_ValueForKey(cs, "vg_fun")) ? 1 : 0,
	                        atoi(Info_ValueForKey(cs, "vg_fun_tripmines")) ? 1 : 0,
	                        CG_LimboPanel_GetTeam(), CG_LimboPanel_GetClass(), war) ? qtrue : qfalse;
}

void vg_CG_TripmineLimboDraw(const rectDef_t *card)
{
	static vec4_t back = { 0.f, 0.f, 0.f, 0.55f };   /* dark plate: readable over any gun picture */
	const char    *label;
	float         x, y, w, h, scale, maxW;
	int           textW;
	qhandle_t     icon;

	if (!card || !vg_CG_TripmineInLimboLoadout())
	{
		return;
	}

	/* weaponIcon[1] is the selection icon: the owner's
	 * iconw_tripmine_1_select when shipped, else the stock landmine
	 * icon from tripmine.weap (vg_CG_TripmineRegister). Registered for
	 * every weapon at cgame start (CG_RegisterGraphics), so it exists
	 * before the first limbo frame. */
	icon  = cg_weapons[WP_VG_TRIPMINE].weaponIcon[1];
	label = va("+ %s", __("TRIP MINE"));   /* __() = CG_TranslateString, extractor form */

	/* Long translations ("+ STOLPERDRAHT-MINE") must not run into the
	 * "1of2" counter in the card's lower right corner: the tag may use
	 * the card width minus VG_CG_TM_TAG_KEEP; a longer label is drawn
	 * with a proportionally smaller font instead. */
	scale = VG_CG_TM_TAG_SCALE;
	textW = CG_Text_Width_Ext(label, scale, 0, &cgs.media.limboFont2);
	maxW  = card->w - VG_CG_TM_TAG_KEEP - VG_CG_TM_TAG_ICON - 3 * VG_CG_TM_TAG_PAD - 3;
	if (textW > maxW && textW > 0)
	{
		scale *= maxW / (float)textW;
		textW  = CG_Text_Width_Ext(label, scale, 0, &cgs.media.limboFont2);
	}

	h = VG_CG_TM_TAG_ICON + 2 * VG_CG_TM_TAG_PAD;
	w = VG_CG_TM_TAG_ICON + 3 * VG_CG_TM_TAG_PAD + textW;
	x = card->x + 3;
	y = card->y + card->h - h - 3;

	CG_FillRect(x, y, w, h, back);
	if (icon)
	{
		trap_R_SetColor(NULL);
		CG_DrawPic(x + VG_CG_TM_TAG_PAD, y + VG_CG_TM_TAG_PAD, VG_CG_TM_TAG_ICON, VG_CG_TM_TAG_ICON, icon);
	}
	/* Text baseline: vertically centred on the icon (limboFont2 at 0.16
	 * is ~7 units tall). */
	CG_Text_Paint_Ext(x + VG_CG_TM_TAG_ICON + 2 * VG_CG_TM_TAG_PAD, y + h * .5f + 3.5f,
	                  scale, scale, colorWhite, label, 0, 0, 0, &cgs.media.limboFont2);
}

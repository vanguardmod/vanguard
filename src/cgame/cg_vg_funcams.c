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
 * cg_vg_funcams.c — client half of the fun-mode cameras (v0.14.0).
 *
 * Missile cam (rocket / mortar)
 * -----------------------------
 * ETLegacy already ships a picture-in-picture "missile camera": the HUD
 * component `missilecamera` (CG_DrawMissileCamera, cg_draw.c) renders
 * the scene from cg.latestMissile along its flight direction. Stock
 * cgame only fills cg.latestMissile with sv_cheats on or in demo
 * playback (cg_ents.c CG_Missile), so on a normal server it never
 * shows. This file adds a third condition: the server allows the cam
 * for that projectile type (vg_fun_missilecam in CS_VG_FUN, fun mode
 * only) AND the player did not switch it off (cg_vgMissileCam, same
 * bits). Everything else — the window position and size (HUD editor),
 * the rendering — is the stock component, so a HUD that hides the
 * component also hides the cam. The server half (g_vg_fun_cams.c) keeps
 * the projectile and its surroundings in the snapshot.
 *
 * Killer cam
 * ----------
 * After the own death (EV_OBITUARY with us as target and another
 * player as attacker) the main view is replaced for
 * vg_fun_killercam_time seconds by a chase view behind the killer:
 * camera 96 units behind and 24 above his eye along his yaw, pulled in
 * front of walls with a trace, looking at him. The killer entity is in
 * the snapshot because the server points this client's camera portal
 * entity at the killer during that window (g_vg_fun_cams.c).
 *
 * Decided fallback (documented in docs/VG_FUN_MODE.md): when the killer
 * is NOT in the snapshot anyway (older server without the portal,
 * killer disconnected, snapshot dropped), there is no data to film. A
 * frozen picture of where he was a moment ago would just be a wrong
 * picture, so the normal death view stays and only the banner says who
 * it was ("Killed by X") for the same time. The camera ends early when
 * the player is revived, goes to limbo, or starts following someone.
 *
 * Opt-out: cg_vgKillerCam 0. Neither camera exists in cup mode: both
 * read vg_fun from CS_VG_FUN first.
 */

#include "cg_local.h"
#include "cg_vg_funcams.h"
#include "../game/bg_vg_funwar.h"

/* Chase camera geometry (units). 96 behind keeps the killer about a
 * third of the screen high at the default fov; 24 above his eye looks
 * slightly down at him, so a wall right behind him rarely fills the
 * view. */
#define VG_KC_BACK 96.0f
#define VG_KC_UP   24.0f

/* Eye heights of other players, which cgame only knows from their
 * entity flags (their playerState is not sent). Stock values: standing
 * DEFAULT_VIEWHEIGHT 40, crouching CROUCH_VIEWHEIGHT 16, prone
 * PRONE_VIEWHEIGHT -8. */

static struct
{
	int killer;       /* client number of the killer, -1 = none       */
	int deathTime;    /* cg.time of the own death, 0 = none            */
	int active;       /* the chase view replaced the view this frame   */
} s_kc = { -1, 0, 0 };

/**
 * @brief Read an integer key of CS_VG_FUN; 0 when vg_fun is off there
 *        (cup server) or the key is missing (older server).
 */
static int CG_VG_FunCs(const char *key)
{
	const char *cs = CG_ConfigString(CS_VG_FUN);

	if (!cs || !cs[0] || atoi(Info_ValueForKey(cs, "vg_fun")) == 0)
	{
		return 0;
	}
	return atoi(Info_ValueForKey(cs, key));
}

qboolean CG_VG_MissileCamFor(const centity_t *cent)
{
	int bits, type;

	if (!cent || cg.demoPlayback || !IS_VALID_WEAPON(cent->currentState.weapon))
	{
		return qfalse;
	}
	bits = vg_CAM_MissileBits(CG_VG_FunCs("vg_fun_missilecam"), cg_vgMissileCam.integer);
	if (!bits)
	{
		return qfalse;
	}
	type = GetWeaponTableData(cent->currentState.weapon)->type;
	if ((bits & VG_CAM_ROCKET) && (type & WEAPON_TYPE_PANZER))
	{
		return qtrue;
	}
	if ((bits & VG_CAM_MORTAR) && CHECKBITWISE(type, WEAPON_TYPE_MORTAR | WEAPON_TYPE_SET))
	{
		return qtrue;
	}
	return qfalse;
}

void CG_VG_FunCams_Obituary(int target, int attacker)
{
	/* Only the own death while playing (not when following someone:
	 * then cg.snap->ps.clientNum differs from cg.clientNum and the
	 * followed player's death is not "ours"). */
	if (target != cg.clientNum || cg.snap == NULL || cg.snap->ps.clientNum != cg.clientNum)
	{
		return;
	}
	if (attacker < 0 || attacker >= MAX_CLIENTS || attacker == target
	    || !CG_VG_FunCs("vg_fun_killercam") || !cg_vgKillerCam.integer)
	{
		s_kc.killer    = -1;
		s_kc.deathTime = 0;
		return;
	}
	s_kc.killer    = attacker;
	s_kc.deathTime = cg.time;
}

/**
 * @brief Is the killer-cam window open and are we still lying dead?
 */
static qboolean CG_VG_KillerCamWindow(void)
{
	if (s_kc.killer < 0 || !cg.snap)
	{
		return qfalse;
	}
	if (!vg_CAM_KillerCamActive(s_kc.deathTime, cg.time, CG_VG_FunCs("vg_fun_killercam_time"))
	    || !cg_vgKillerCam.integer || !CG_VG_FunCs("vg_fun_killercam"))
	{
		s_kc.killer = -1;
		return qfalse;
	}
	/* Revived, in limbo (respawn menu / waiting for the wave), following
	 * someone, or the intermission: the camera ends. */
	if (cg.snap->ps.stats[STAT_HEALTH] > 0 || (cg.snap->ps.pm_flags & PMF_LIMBO)
	    || cg.snap->ps.clientNum != cg.clientNum || cg.snap->ps.pm_type == PM_INTERMISSION)
	{
		s_kc.killer = -1;
		return qfalse;
	}
	return qtrue;
}

void CG_VG_KillerCam_View(void)
{
	centity_t *k;
	vec3_t    eye, pos, ang;
	trace_t   tr;
	vec3_t    mins = { -4.f, -4.f, -4.f };
	vec3_t    maxs = { 4.f, 4.f, 4.f };
	float     yaw;

	s_kc.active = 0;
	if (!CG_VG_KillerCamWindow())
	{
		return;
	}
	k = &cg_entities[s_kc.killer];
	if (!k->currentValid || k->currentState.eType != ET_PLAYER)
	{
		return;   /* fallback: banner only (see the file comment) */
	}

	VectorCopy(k->lerpOrigin, eye);
	if (k->currentState.eFlags & EF_PRONE)
	{
		eye[2] += PRONE_VIEWHEIGHT;
	}
	else if (k->currentState.eFlags & EF_CROUCHING)
	{
		eye[2] += CROUCH_VIEWHEIGHT;
	}
	else
	{
		eye[2] += DEFAULT_VIEWHEIGHT;
	}
	yaw = k->lerpAngles[YAW];

	vg_CAM_ChasePosition(eye, yaw, VG_KC_BACK, VG_KC_UP, pos, ang);

	/* Keep the camera on the killer's side of any wall behind him. */
	CG_Trace(&tr, eye, mins, maxs, pos, s_kc.killer, MASK_SOLID);
	VectorCopy(tr.endpos, cg.refdef_current->vieworg);
	VectorCopy(ang, cg.refdefViewAngles);
	s_kc.active = 1;
}

void CG_VG_FunCams_Draw2D(void)
{
	const char *name;
	const char *text;
	float      w;

	if (!CG_VG_KillerCamWindow())
	{
		return;
	}
	name = cgs.clientinfo[s_kc.killer].name;
	/* Banner: with the camera running "KILLER CAM: X", in the fallback
	 * (killer not in the snapshot) just "Killed by X". __() = the
	 * cgame's own catalogue (assets/locale), see docs/I18N.md. */
	if (s_kc.active)
	{
		text = va("^1%s^7 %s", __("KILLER CAM:"), name);
	}
	else
	{
		text = va("%s %s", __("Killed by"), name);
	}
	w = CG_Text_Width_Ext(text, 0.25f, 0, &cgs.media.limboFont1);
	CG_Text_Paint_Ext(Ccg_WideX(SCREEN_WIDTH) / 2.f - w / 2.f, 40, 0.25f, 0.25f, colorWhite, text, 0, 0,
	                  ITEM_TEXTSTYLE_SHADOWED, &cgs.media.limboFont1);
}

void CG_VG_FunCams_Reset(void)
{
	s_kc.killer    = -1;
	s_kc.deathTime = 0;
	s_kc.active    = 0;
}

/* ------------------------------------------------------------------ */
/* Bindable switches (v0.15.0, Options -> Controls -> VANGUARDMOD)      */
/* ------------------------------------------------------------------ */

/**
 * @brief Shared body of /vg_killercam and /vg_missilecam.
 *
 * Why client commands and not just the cvars: the key-bindings menu
 * binds commands (ETL bind items), a cvar cannot be bound there, and
 * the player wants to SEE what the key did. "toggle cg_vgMissileCam"
 * would also turn the bitmask 3 into 1 on the way back (see
 * vg_CAM_ToggleValue). The cvar stays the single source of truth
 * (CVAR_ARCHIVE, so the choice survives a restart); these commands only
 * set it and tell the player the result - including the case where the
 * server has the camera off, so a bound key never looks "broken".
 *
 * @param cvar       cg_vgKillerCam / cg_vgMissileCam
 * @param onValue    value for "on" (1 / 3 = rocket and mortar)
 * @param serverOn   the server allows this camera right now (CS_VG_FUN)
 * @param msgOn      translated "on" line
 * @param msgOff     translated "off" line
 * @param msgSrvOff  translated "on, but this server has it off" line
 * @param msgUsage   translated usage line
 */
static void CG_VG_CamSwitch(const char *cvar, int onValue, qboolean serverOn,
                            const char *msgOn, const char *msgOff,
                            const char *msgSrvOff, const char *msgUsage)
{
	char buf[16];
	int  value;

	/* Read the cvar itself, not the vmCvar copy: a key pressed twice
	 * within one frame (or a bind "vg_killercam; vg_killercam") must see
	 * the value the first press just set, and the vmCvar is only
	 * refreshed by CG_UpdateCvars once per frame. */
	trap_Cvar_VariableStringBuffer(cvar, buf, sizeof(buf));
	value = vg_CAM_ToggleValue(atoi(buf), CG_Argv(1), onValue);
	if (value < 0)
	{
		CG_Printf("%s\n", msgUsage);
		return;
	}
	trap_Cvar_Set(cvar, va("%d", value));
	if (!value)
	{
		CG_Printf("%s\n", msgOff);
	}
	else
	{
		CG_Printf("%s\n", serverOn ? msgOn : msgSrvOff);
	}
}

void CG_VG_KillerCam_f(void)
{
	/* __() = cgame catalogue (assets/locale/de.po), docs/I18N.md. Whole
	 * sentences per case, never glued pieces, so German can reorder. */
	CG_VG_CamSwitch("cg_vgKillerCam", 1, CG_VG_FunCs("vg_fun_killercam") ? qtrue : qfalse,
	                __("^7Killer cam: ^2on"),
	                __("^7Killer cam: ^1off"),
	                __("^7Killer cam: ^2on^7 - but this server has it switched off (vg_fun_killercam)."),
	                __("Usage: /vg_killercam [on|off]"));
}

void CG_VG_MissileCam_f(void)
{
	/* "on" = both cameras (3), the cvar's default; a player who wants
	 * only the rocket cam still sets cg_vgMissileCam 1 by hand. The
	 * server bits are masked like in CG_VG_MissileCamFor. */
	CG_VG_CamSwitch("cg_vgMissileCam", VG_CAM_ROCKET | VG_CAM_MORTAR,
	                (CG_VG_FunCs("vg_fun_missilecam") & (VG_CAM_ROCKET | VG_CAM_MORTAR)) ? qtrue : qfalse,
	                __("^7Missile cam: ^2on"),
	                __("^7Missile cam: ^1off"),
	                __("^7Missile cam: ^2on^7 - but this server has it switched off (vg_fun_missilecam)."),
	                __("Usage: /vg_missilecam [on|off]"));
}

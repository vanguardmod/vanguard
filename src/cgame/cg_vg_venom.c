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
 * cg_vg_venom.c — cgame side of the fun-mode Venom (v0.14.0).
 *
 * Asset gate
 * ----------
 * The weapon table names weapons/venom.weap, and CG_RegisterWeapon
 * registers every weapon at load time. Parsing it without the models
 * and sounds would print a warning per missing file and leave
 * default-shader icons. So CG_RegisterWeapon first asks
 * vg_CG_VenomCanRegister, which checks the REQUIRED files of the asset
 * contract (bg_vg_venom.c) - the same list the server checks before it
 * ever hands the gun out. Without them the weapon stays unregistered,
 * and since the server refuses the Venom in the same situation, no
 * snapshot ever asks cgame to draw it.
 *
 * Spin and sound
 * --------------
 * The own player (and the player a spectator follows) carries the spin
 * in the predicted playerState (STAT_VG_VENOM_SPIN, advanced by pmove
 * on both sides). Other players' playerStates are not sent, but their
 * entityState carries EF_FIRING, which is exactly pmove's "wants to
 * spin" input; cgame runs the same vg_Venom_StepSpin on it with the
 * server's settings (CS_VG_FUN key "vgv"). The simulated spin can lag
 * a snapshot behind the real one - it only drives the barrel animation
 * and the sounds, never a hit.
 *
 * "Firing" for the sound machine is "a fire event arrived within the
 * last few shot intervals" (centity firedTime, set by CG_FireWeapon for
 * every EV_FIRE_WEAPON): at full speed but overheated or empty no
 * bullets leave the gun, and the firing loop must stop although the
 * barrels still whirl.
 *
 * The one-shots (spin-up, spin-down) go to CHAN_ITEM of the player
 * entity, so a spin-down cuts off a still running spin-up and the other
 * way round, without touching CHAN_WEAPON, which the reload and switch
 * sounds use (an empty belt starts the reload and the spin-down in the
 * same moment).
 *
 * State per client lives in this file (MAX_CLIENTS small structs):
 * cgame has no per-client slot for it, and centity_t is upstream.
 *
 * Clean-room: our own design (see bg_vg_venom.c).
 */

#include "cg_local.h"
#include "cg_vg_venom.h"
#include "../game/bg_vg_venom.h"

/* Media of the sound machine and the optional files. Filled by
 * vg_CG_VenomRegisterExtras; all zero while the gun is unregistered. */
static struct
{
	int checked;                /* asset check done (once per cgame start) */
	qboolean ok;                /* all required assets present             */
	sfxHandle_t spinup;
	sfxHandle_t fire;
	sfxHandle_t spindown;
	sfxHandle_t fireFar;        /* optional                                */
	qhandle_t vBarrel;          /* optional, first person                  */
	qhandle_t wBarrel;          /* optional, world                         */
} s_vg_venom_media;

/* Per-client spin/sound state (index = client number). */
typedef struct
{
	int lastTime;               /* cg.time of the last update (0 = never) */
	int spin;                   /* 0..VG_VENOM_SPIN_FULL                  */
	int snd;                    /* VG_VSND_*                              */
	float angle;                /* barrel roll, degrees 0..360            */
} vg_cg_venom_state_t;

static vg_cg_venom_state_t s_vg_venom_cl[MAX_CLIENTS];

/* Distance beyond which the distant firing loop replaces the near one
 * (when venom_fire_far.wav exists): the same order as the stock echo
 * range of the bullet weapons (512..4096, CG_FireWeapon), placed where
 * the near loop's falloff has already made it faint. */
#define VG_CG_VENOM_FAR_DIST 1200.0f

/**
 * @brief trap_FS_FOpenFile as the existence callback (length > 0).
 */
static int vg_CG_VenomFileExists(const char *path)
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

qboolean vg_CG_VenomCanRegister(void)
{
	if (!s_vg_venom_media.checked)
	{
		s_vg_venom_media.checked = 1;
		s_vg_venom_media.ok      = vg_Venom_AssetsPresent(vg_CG_VenomFileExists, NULL) ? qtrue : qfalse;
	}
	return s_vg_venom_media.ok;
}

/**
 * @brief Register an optional file only if it exists, so a missing one
 *        stays silent (trap_R_RegisterModel / trap_S_RegisterSound warn
 *        about missing files).
 */
static qhandle_t vg_CG_VenomOptionalModel(const char *path)
{
	return vg_CG_VenomFileExists(path) ? trap_R_RegisterModel(path) : 0;
}

static sfxHandle_t vg_CG_VenomOptionalSound(const char *path)
{
	return vg_CG_VenomFileExists(path) ? trap_S_RegisterSound(path, qfalse) : 0;
}

void vg_CG_VenomRegisterExtras(weaponInfo_t *wi)
{
	sfxHandle_t empty;

	/* Required (vg_CG_VenomCanRegister checked them). */
	s_vg_venom_media.spinup   = trap_S_RegisterSound("sound/weapons/venom/venom_spinup.wav", qfalse);
	s_vg_venom_media.fire     = trap_S_RegisterSound("sound/weapons/venom/venom_fire.wav", qfalse);
	s_vg_venom_media.spindown = trap_S_RegisterSound("sound/weapons/venom/venom_spindown.wav", qfalse);

	/* Optional. */
	s_vg_venom_media.fireFar = vg_CG_VenomOptionalSound("sound/weapons/venom/venom_fire_far.wav");
	s_vg_venom_media.vBarrel = vg_CG_VenomOptionalModel("models/weapons2/venom/v_venom_barrel.md3");
	s_vg_venom_media.wBarrel = vg_CG_VenomOptionalModel("models/weapons2/venom/venom_barrel.md3");

	/* Own empty click replaces the stock one named in venom.weap. */
	empty = vg_CG_VenomOptionalSound("sound/weapons/venom/venom_empty.wav");
	if (empty && wi)
	{
		wi->noAmmoSound = empty;
	}
}

/**
 * @brief The spin of a player this frame: predicted for the player we
 *        see through (own or followed), simulated for everyone else.
 */
static int vg_CG_VenomSpin(centity_t *cent, vg_cg_venom_state_t *st, int msec)
{
	int want;

	if (cent->currentState.clientNum == cg.snap->ps.clientNum)
	{
		/* Pmove's own result (bit-identical to the server's, see
		 * bg_pmove.c vg_pm_venom_frame). */
		return cg.predictedPlayerState.stats[STAT_VG_VENOM_SPIN];
	}

	/* Same "wants to spin" input pmove uses (EF_FIRING), minus what a
	 * remote entity cannot tell us (water level, mount state - a mounted
	 * player does not hold the Venom anyway). */
	want = (cent->currentState.eFlags & EF_FIRING)
	       && !(cent->currentState.eFlags & (EF_DEAD | EF_PRONE_MOVING | EF_VG_PLAYDEAD));
	vg_BG_VenomSync(cg.time, 0);
	return vg_Venom_StepSpin(st->spin, want ? 1 : 0, msec,
	                         vg_BG_VenomSetting(VG_VENOM_SPINUP), vg_BG_VenomSetting(VG_VENOM_SPINDOWN));
}

void vg_CG_VenomPlayerFrame(centity_t *cent)
{
	vg_cg_venom_state_t *st;
	int                 clientNum, msec, spin, snd, firing, window;

	/* Live players only: corpses share the client number. */
	if (cent->currentState.eType != ET_PLAYER)
	{
		return;
	}
	clientNum = cent->currentState.clientNum;
	if (clientNum < 0 || clientNum >= MAX_CLIENTS)
	{
		return;
	}
	st = &s_vg_venom_cl[clientNum];

	/* Once per frame and client (the predicted entity and a packet
	 * entity can both describe the same client). */
	if (st->lastTime == cg.time)
	{
		return;
	}
	msec         = (st->lastTime > 0 && cg.time > st->lastTime) ? cg.time - st->lastTime : 0;
	st->lastTime = cg.time;

	if (cent->currentState.weapon != WP_VENOM || !s_vg_venom_media.ok)
	{
		/* Switched away (or never had it): the barrels stop at once by
		 * rule, so no spin-down sound either. */
		st->spin = 0;
		st->snd  = VG_VSND_IDLE;
		return;
	}

	spin = vg_CG_VenomSpin(cent, st, msec);

	/* "Bullets are leaving the gun": a fire event within three shot
	 * intervals (+ a snapshot of slack for remote players). */
	vg_BG_VenomSync(cg.time, 0);
	window = 3 * vg_BG_VenomSetting(VG_VENOM_FIRERATE) + 60;
	firing = (cent->firedTime && cg.time - cent->firedTime >= 0 && cg.time - cent->firedTime < window) ? 1 : 0;

	snd = vg_Venom_SoundState(st->snd, st->spin, spin, firing);
	if (snd != st->snd)
	{
		/* Developer trace of the sound machine (silent with developer 0,
		 * the default): lets a test read the spin-up -> fire -> spin-down
		 * order from the client log, also on a box without audio. */
		static const char *const names[] = { "IDLE", "SPINUP", "FIRE", "SPINDOWN" };

		CG_DPrintf("VG_VENOM snd client %d: %s -> %s (spin %d)\n", clientNum, names[st->snd & 3], names[snd & 3], spin);

		if (snd == VG_VSND_SPINUP && s_vg_venom_media.spinup)
		{
			trap_S_StartSound(NULL, cent->currentState.number, CHAN_ITEM, s_vg_venom_media.spinup);
		}
		else if (snd == VG_VSND_SPINDOWN && s_vg_venom_media.spindown)
		{
			trap_S_StartSound(NULL, cent->currentState.number, CHAN_ITEM, s_vg_venom_media.spindown);
		}
	}
	if (snd == VG_VSND_FIRE)
	{
		sfxHandle_t loop = s_vg_venom_media.fire;

		if (s_vg_venom_media.fireFar && clientNum != cg.snap->ps.clientNum
		    && Distance(cent->lerpOrigin, cg.refdef_current->vieworg) > VG_CG_VENOM_FAR_DIST)
		{
			loop = s_vg_venom_media.fireFar;
		}
		if (loop)
		{
			/* Looping sounds are re-added every frame and stop by
			 * themselves when no longer added. */
			trap_S_AddLoopingSound(cent->lerpOrigin, vec3_origin, loop, 255, 0);
		}
	}

	st->angle += vg_Venom_BarrelStep(spin, msec);
	while (st->angle >= 360.0f)
	{
		st->angle -= 360.0f;
	}
	st->spin = spin;
	st->snd  = snd;
}

void vg_CG_VenomAddBarrel(const refEntity_t *gun, centity_t *cent, playerState_t *ps)
{
	refEntity_t barrel;
	vec3_t      angles;
	qhandle_t   model;
	int         clientNum;

	if (cent->currentState.weapon != WP_VENOM)
	{
		return;
	}
	model = ps ? s_vg_venom_media.vBarrel : s_vg_venom_media.wBarrel;
	if (!model)
	{
		return;   /* optional asset: the barrels are part of the gun model */
	}
	clientNum = ps ? ps->clientNum : cent->currentState.clientNum;
	if (clientNum < 0 || clientNum >= MAX_CLIENTS)
	{
		return;
	}

	Com_Memset(&barrel, 0, sizeof(barrel));
	VectorCopy(gun->lightingOrigin, barrel.lightingOrigin);
	barrel.shadowPlane = gun->shadowPlane;
	barrel.renderfx    = gun->renderfx;   /* first-person depth hack etc. as the gun */
	barrel.hModel      = model;

	/* Roll around the barrel axis (+X of tag_barrel). */
	VectorClear(angles);
	angles[ROLL] = s_vg_venom_cl[clientNum].angle;
	AnglesToAxis(angles, barrel.axis);
	CG_PositionRotatedEntityOnTag(&barrel, gun, "tag_barrel");
	trap_R_AddRefEntityToScene(&barrel);
}

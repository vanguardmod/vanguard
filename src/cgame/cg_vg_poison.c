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
 * cg_vg_poison.c — poison screen vignette (fun mode "poison syringes",
 * server side: src/game/g_vg_fun_poison.c).
 *
 * While the viewed player (yourself, or the player you follow as a
 * spectator) is poisoned, a green border is drawn over the whole screen:
 * the picture gfx/vanguard/poison_vignette.tga ("Poison vignette:
 * wahke"), 512x512, green with alpha about 100/255 at the edges fading
 * to 0 about 100 px in, so the centre stays clear. It fades in and out
 * in CG_VGPO_FADE_MS (200 ms) and breathes gently while it is up.
 *
 * Signal: the server sets STAT_VG_POISONED in stats[STAT_PS_FLAGS]
 * (bg_public.h explains why that slot). cgame reads it from the
 * snapshot playerState (cg.snap->ps), not from the predicted one: the
 * bit is never predicted, and the snapshot is also what a spectator
 * sees of the followed player.
 *
 * Gate (cg_vg_poison_core.c, unit-tested): the server's CS_VG_FUN must
 * announce vg_fun and vg_fun_poison (cup lock on the client too), the
 * client cvar cg_vg_poisonVignette (0..1, default 1, archived) scales
 * or disables it, and it stays off in the limbo menu, intermission and
 * demo free cam.
 *
 * Draw order: called from cg_draw.c CG_DrawFlashBlendBehindHUD, the
 * place of the stock blood and fire screen flashes, i.e. after the 3D
 * view but before the HUD (CG_DrawActiveHud), so ammo, health and
 * chat stay readable on top of it. It comes after the blood flash,
 * because the poison ticks keep that red flash up the whole time (see
 * the comment at the call). It is not drawn with cg_draw2D 0,
 * exactly like the blood flash.
 *
 * Widescreen: drawn with trap_R_DrawStretchPic in real screen pixels
 * (0, 0, vidWidth, vidHeight), not through the 640x480 virtual screen.
 * That covers the full width on any aspect ratio (no side bars) and is
 * not shrunk by the HUD editor's 0.78 preview scale (CG_AdjustFrom640).
 */

#include "cg_local.h"
#include "cg_vg_poison_core.h"

/** Shader handle (0 = not registered / missing, then nothing is drawn). */
static qhandle_t s_vgpoShader;
/** Current fade level 0..1 (CG_VGPoisonCore_Fade). */
static float s_vgpoFade;
/** cg.time of the last update, to measure the frame and spot gaps. */
static int s_vgpoLastTime;

/**
 * If the vignette was not updated for this long (cg_draw2D 0,
 * intermission, scoreboard-only frames...), the old fade level is
 * dropped: it would otherwise resume at a stale strength. 250 ms is
 * longer than any normal frame and shorter than a noticeable pause.
 */
#define CG_VGPO_STALE_MS 250

void CG_VG_PoisonInit(void)
{
	/* NoMip: a fullscreen overlay must never be blurred by r_picmip.
	 * The shader itself (etmain/scripts/vanguard_gfx_2d.shader) also
	 * says nopicmip + clampMap, so the edges do not wrap around. */
	s_vgpoShader   = trap_R_RegisterShaderNoMip("gfx/vanguard/poison_vignette");
	s_vgpoFade     = 0.0f;
	s_vgpoLastTime = 0;
}

void CG_VG_DrawPoisonVignette(void)
{
	cg_vgpo_gate_t g;
	const char     *cs;
	int            dt;
	float          alpha;
	vec4_t         col;

	if (!cg.snap || !s_vgpoShader)
	{
		return;
	}

	/* Frame time from cg.time (scaled by timescale and demo speed, as
	 * the rest of the HUD). A long gap resets the fade, see above. */
	dt = cg.time - s_vgpoLastTime;
	if (s_vgpoLastTime == 0 || dt > CG_VGPO_STALE_MS || dt < 0)
	{
		s_vgpoFade = 0.0f;
		dt         = 0;
	}
	s_vgpoLastTime = cg.time;

	cs                = CG_ConfigString(CS_VG_FUN);
	g.vgFun           = atoi(Info_ValueForKey(cs, "vg_fun")) != 0;
	g.poisonFeature   = atoi(Info_ValueForKey(cs, "vg_fun_poison")) != 0;
	g.poisonedBit     = (cg.snap->ps.stats[STAT_PS_FLAGS] & STAT_VG_POISONED) != 0;
	g.alive           = cg.snap->ps.stats[STAT_HEALTH] > 0;
	g.pmNormal        = cg.snap->ps.pm_type == PM_NORMAL;
	g.limbo           = (cg.snap->ps.pm_flags & PMF_LIMBO) != 0;
	g.following       = (cg.snap->ps.pm_flags & PMF_FOLLOW) != 0;
	g.intermission    = cg.snap->ps.pm_type == PM_INTERMISSION;
	g.limboMenu       = cg.showGameView ? 1 : 0;
#ifdef FEATURE_EDV
	g.demoFreeCam = (cgs.demoCamera.renderingFreeCam || cgs.demoCamera.renderingWeaponCam) ? 1 : 0;
#else
	g.demoFreeCam = 0;
#endif

	s_vgpoFade = CG_VGPoisonCore_Fade(s_vgpoFade, CG_VGPoisonCore_Wanted(&g), dt);
	alpha      = CG_VGPoisonCore_Alpha(s_vgpoFade, cg_vg_poisonVignette.value, cg.time);
	if (alpha <= 0.0f)
	{
		return;
	}

	/* White vertex colour keeps the artwork's green; only the alpha is
	 * scaled (shader: rgbGen vertex + alphaGen vertex). */
	Vector4Set(col, 1.0f, 1.0f, 1.0f, alpha);
	trap_R_SetColor(col);
	trap_R_DrawStretchPic(0, 0, cgs.glconfig.vidWidth, cgs.glconfig.vidHeight, 0, 0, 1, 1, s_vgpoShader);
	trap_R_SetColor(NULL);
}

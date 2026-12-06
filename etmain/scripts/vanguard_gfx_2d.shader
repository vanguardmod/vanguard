//========================================//
// vanguard_gfx_2d.shader
// VanguardMod's own 2D screen overlays.
// Kept apart from the legacy_*.shader files, which mirror ETLegacy's
// legacy pack, so a resync from upstream never touches our entries.
//========================================//


//========================================//
// Fun mode "poison syringes": screen-edge vignette while poisoned.
// Artwork: "Poison vignette: wahke" (gfx/vanguard/poison_vignette.tga,
// 512x512 TGA, green with alpha ~100/255 at the edges, clear centre).
// Drawn fullscreen by src/cgame/cg_vg_poison.c.
//   nomipmaps/nopicmip - a fullscreen overlay must stay sharp at any
//                        r_picmip and needs no mip chain (always 1:1-ish)
//   clampMap           - stretched over the whole screen: without clamp
//                        the bilinear filter wraps the opposite edge in
//   blendFunc blend    - ordinary alpha blend; the picture's alpha does
//                        the fade from the edges to the clear centre
//   rgbGen/alphaGen vertex - cgame scales the strength (fade in/out,
//                        pulse, cg_vg_poisonVignette) via trap_R_SetColor
//========================================//
gfx/vanguard/poison_vignette
{
	nomipmaps
	nopicmip
	{
		clampMap gfx/vanguard/poison_vignette.tga
		blendFunc GL_SRC_ALPHA GL_ONE_MINUS_SRC_ALPHA
		rgbGen vertex
		alphaGen vertex
	}
}

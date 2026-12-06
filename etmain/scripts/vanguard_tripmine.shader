//========================================//
// vanguard_tripmine.shader
// Wire shaders of the fun-mode trip mine (v0.15.0), drawn by
// src/cgame/cg_vg_tripmine.c as one camera-facing quad per wire with
// the texture repeated along it (s grows with the wire length, t goes
// across the wire). cgame registers a shader only when its image is in
// the pk3, so a missing texture is never loaded (see the per-piece
// table in src/game/bg_vg_tripmine.h).
//   cull none        - the quad faces the camera, but the wire must not
//                      vanish when the winding flips between frames
//   nopicmip         - a 1-2 unit wide wire is only a few texels on
//                      screen; picmip would blur it away
//   blendFunc blend  - the textures' alpha cuts the wire out of its quad
//   rgbGen/alphaGen vertex - cgame tints the stock beam steel grey and
//                      passes white for the owner's textures
//========================================//

// The owner's single wire (wishlist 3.5: gfx/vanguard/tripwire.tga,
// 128x16, thin opaque centre, transparent edges, tiles along x).
vanguard/tripwire
{
	nopicmip
	cull none
	{
		map gfx/vanguard/tripwire.tga
		blendFunc GL_SRC_ALPHA GL_ONE_MINUS_SRC_ALPHA
		rgbGen vertex
		alphaGen vertex
	}
}

// Team-coloured rope wires (delivered 2026-12-06, 64x64, rope band
// across the middle, tiles along x): red for Axis, blue for Allies.
// Credits: see NOTICE / ACKNOWLEDGEMENTS.md (source / author to be
// supplied by the owner).
vanguard/tripwire_axis
{
	nopicmip
	cull none
	{
		map gfx/vanguard/tripwire_axis.tga
		blendFunc GL_SRC_ALPHA GL_ONE_MINUS_SRC_ALPHA
		rgbGen vertex
		alphaGen vertex
	}
}

vanguard/tripwire_allies
{
	nopicmip
	cull none
	{
		map gfx/vanguard/tripwire_allies.tga
		blendFunc GL_SRC_ALPHA GL_ONE_MINUS_SRC_ALPHA
		rgbGen vertex
		alphaGen vertex
	}
}

// Stand-in while no own wire texture is installed: the stock thin rail
// core image of W:ET (pak0, gfx/misc/railcorethin_mono.jpg, on every
// client), tinted by cgame. Not stretched-tiled: one copy along the
// whole wire, which suits a plain line.
vanguard/tripwire_stock
{
	nopicmip
	cull none
	{
		map gfx/misc/railcorethin_mono.jpg
		blendFunc GL_SRC_ALPHA GL_ONE_MINUS_SRC_ALPHA
		rgbGen vertex
		alphaGen vertex
	}
}

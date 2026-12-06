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

// The trip mine model (v0.16.0, owner's delivery of 2026-12-06).
// Both delivered models (models/vanguard/tripmine/tripmine.md3 and
// v_tripmine.md3) name the texture of their "s-mine" surface
// "models/weapons2/tripmine/s-mine.jpg", a path from the mod they were
// made for. The renderer looks a model's shader name up WITHOUT the
// extension, so this entry answers for that name and points it at the
// texture where VanguardMod ships it.
// Why remap instead of shipping the jpg at the referenced path:
//   - every VanguardMod model asset lives under models/vanguard/ (the
//     asset contract, src/game/bg_vg_tripmine.h); a file under the stock
//     "models/weapons2/" tree could collide with a same-named file of
//     another pk3 a player keeps in etmain
//   - the md3 files stay byte-identical to the delivery, so their
//     sha256 in the delivery's PROVENANCE.txt still identifies them
// A plain model shader otherwise: diffuse texture, default lighting.
models/weapons2/tripmine/s-mine
{
	{
		map models/vanguard/tripmine/s-mine.jpg
		rgbGen lightingDiffuse
	}
}

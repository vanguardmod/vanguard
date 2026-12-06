# Acknowledgements

VanguardMod stands on the work of many people in the Wolfenstein:
Enemy Territory community. This page says thank you and records where
our code and our ideas come from. The binding licence and copyright
information is in [`LICENSE`](LICENSE), [`COPYING.txt`](COPYING.txt),
[`COPYRIGHT`](COPYRIGHT) and [`NOTICE`](NOTICE); if this page and those
files ever disagree, those files win.

## Foundations (code we build on)

- **[ET: Legacy](https://www.etlegacy.com)**
  ([source](https://github.com/etlegacy/etlegacy)), GPL-3.0-or-later.
  VanguardMod is the ET: Legacy 2.83.2 source tree with our additions on
  top: large parts of `src/`, `etmain/` and `vendor/` and most of
  `cmake/` come from upstream. Our changes are marked `VANGUARD` / `vg_`
  so the diff against upstream stays auditable. Thanks to the
  ET: Legacy team and contributors for keeping the game alive.
- **Wolfenstein: Enemy Territory GPL Source Code**, Copyright (C)
  1999-2010 id Software LLC, a ZeniMax Media company, released under the
  GPL in 2010 together with its additional terms. ET: Legacy, and
  therefore VanguardMod, derive from it. It in turn builds on the
  **Quake III Arena GPL Source Code** (Copyright (C) 1999-2005 Id
  Software, Inc., GPL-2.0-or-later). Wolfenstein: Enemy Territory was
  developed by Splash Damage. The per-file headers in `src/` keep the
  original notices.
- **[Omni-bot](https://github.com/jswigart/omni-bot)** provides the
  bots. Its interface headers are vendored in
  [`vendor/Omnibot/`](vendor/Omnibot/); the Omni-bot runtime (bot
  libraries, navigation and scripts) is the package the ET: Legacy team
  distributes, fetched at build time and shipped unchanged in the server
  ZIP. It is a separate program that `qagame` loads at run time. Neither
  the package nor the headers state a licence; see [`NOTICE`](NOTICE)
  for what we found.
- **Bone-tracked hitbox math** by Christopher Lais ("Zinx Verituse"),
  zlib-style licence, used by the multi-region hitbox code
  (`src/game/g_mdx.c`, `src/cgame/cg_vanguard_mdx.c`).
- **Bundled libraries** under [`vendor/`](vendor/), each under its own
  licence: cJSON (Dave Gamble and contributors, MIT), the SHA-1
  implementation by Paul E. Jones (freeware licence in
  `vendor/sha-1/license.txt`) and [Monocypher](https://monocypher.org)
  (Loup Vaillant, Michael Savage, Fabio Scotoni; CC0-1.0 or
  BSD-2-Clause, `vendor/monocypher/LICENCE.md`; Ed25519 check of the
  global WolfGuard ban list, qagame only) are compiled into the release
  modules; since v0.15.0 also [SQLite](https://www.sqlite.org) 3.54.1
  (public domain, `vendor/sqlite3/`), [Lua](https://www.lua.org) 5.4.9
  (Lua.org, PUC-Rio, MIT, `vendor/lua/LICENSE`) and LuaSQL (Kepler
  Project, MIT, `vendor/luasql/LICENSE`) in qagame and tvgame, for XP
  save, prestige, skill rating and Lua scripts. tinydir (tinydir
  authors, BSD-2-Clause) is only in the source tree. The release builds
  link no other libraries (no SDL2, zlib, curl, ...).
- **Fonts and sounds** in the pk3, inherited from ET: Legacy: Liberation
  Sans, Courier Prime and JetBrains Mono (SIL Open Font License 1.1,
  licence text inside the pk3) and "Ticking Clock 2.WAV" by vince2323
  ([freesound.org](https://freesound.org/s/408303/), CC BY 4.0).

The full list with versions, upstream links, paths and licence texts is
in [`NOTICE`](NOTICE).

## Artwork (VanguardMod's own)

- **Dog tag models: wahke.** The two dog tag models of the fun mode
  "dog tags" (`vg_fun_dogtags`), `dogtag_axis.md3` and
  `dogtag_allies.md3` with their textures in
  [`etmain/models/vanguard/dogtag/`](etmain/models/vanguard/dogtag/),
  are wahke's own work, made for VanguardMod and shipped in the mod
  pk3. The Blender sources (OBJ, MTL, TGA) are in
  [`assets-source/dogtag/`](assets-source/dogtag/).
- **Clip models: wahke.** The two magazine models a `/vg_drop clip`
  shows on the ground (fun mode, `vg_fun_drop`), `clip_axis.md3`
  (MP40-style) and `clip_allies.md3` (Thompson-style) with their
  textures in
  [`etmain/models/vanguard/clip/`](etmain/models/vanguard/clip/), are
  wahke's own work; the textures are derived from wahke's own photos.
  Sources (OBJ, MTL, TGA) in [`assets-source/clip/`](assets-source/clip/).
- **Poison vignette: wahke.** The green screen-edge overlay a poisoned
  player sees (fun mode "poison syringes", `vg_fun_poison`),
  [`etmain/gfx/vanguard/poison_vignette.tga`](etmain/gfx/vanguard/poison_vignette.tga),
  is wahke's own work, made for VanguardMod and shipped in the mod pk3.
  It is a flat 512x512 image, so the TGA itself is the source.

## Artwork (third-party, credit pending)

- **Trip mine models, wire and selection icon: source / author to be
  supplied by the owner** (Quelle / Urheber: wird vom Owner
  nachgereicht). The fun mode's trip mine (`vg_fun_tripmines`) ships
  files from the owner's asset deliveries of 2026-12-06, unchanged:
  [`etmain/gfx/vanguard/tripwire_axis.tga`](etmain/gfx/vanguard/tripwire_axis.tga)
  and
  [`etmain/gfx/vanguard/tripwire_allies.tga`](etmain/gfx/vanguard/tripwire_allies.tga)
  (red / blue rope wire),
  [`etmain/icons/iconw_tripmine_1_select.tga`](etmain/icons/iconw_tripmine_1_select.tga)
  (weapon selection icon) and, since v0.16.0, the mine itself:
  [`etmain/models/vanguard/tripmine/tripmine.md3`](etmain/models/vanguard/tripmine/tripmine.md3)
  (placed mine),
  [`etmain/models/vanguard/tripmine/v_tripmine.md3`](etmain/models/vanguard/tripmine/v_tripmine.md3)
  (held in first person) and their texture
  [`etmain/models/vanguard/tripmine/s-mine.jpg`](etmain/models/vanguard/tripmine/s-mine.jpg).
  This entry is completed as soon as the owner names the source. The
  sounds and the HUD icon are still stock W:ET / ETLegacy stand-ins,
  see `docs/VG_FUN_MODE.md`.

## Inspiration (ideas, not code)

These projects influenced our design. We took concepts from public
documentation and openly licensed code only, never code.

- **ETPro.** Several cup-mode (`vg_fun 0`) defaults are aligned with
  the conventions of public ETPro cup configs (see
  [`docs/CUP_VS_PUBLIC.md`](docs/CUP_VS_PUBLIC.md)). For WolfGuard, the
  concept of server-defined client cvar restriction rules and of a
  signed list of known cheats comes from public documentation:
  WolfWiki's [Cvar Restrictions](https://wolfwiki.anime.net/index.php/Cvar_Restrictions),
  [Server Configuration](https://wolfwiki.anime.net/index.php/Server_Configuration)
  and [Client cvar list](https://wolfwiki.anime.net/index.php/Client_cvar_list)
  pages, and the [ET: Legacy FAQ](https://github.com/etlegacy/etlegacy/wiki/FAQ).
- **N!tmod.** The colour-coded mod list in the mod menu follows an idea
  from N!tmod (our own implementation, see
  [`docs/VG_BRANDING.md`](docs/VG_BRANDING.md)). For WolfGuard we
  reviewed the GPL-3.0 reconstruction of its client anti-cheat,
  [laguaize10/nitmod_custom](https://github.com/laguaize10/nitmod_custom),
  for ideas only; no code was taken.

## How we work

WolfGuard, VanguardMod's anti-cheat, is designed clean-room:

- Ideas come from public documentation and openly licensed code, and
  are written down in our own words.
- No code, constants, file formats or protocols are copied from
  closed-source mods.
- Material derived from closed-source mods is never committed to our
  repositories or published.

The architecture keeps that boundary clear: owner decision D1 keeps the
mod (cgame, ui, qagame and the WolfGuard host in `src/game/wolfguard/`)
fully open under GPL-3.0, while the judging logic runs in a separate
agent process and the vanguardmod.com backend, never linked into the
GPL modules. See [`docs/WOLFGUARD.md`](docs/WOLFGUARD.md).

Contributors to VanguardMod itself are listed in
[`COPYRIGHT`](COPYRIGHT) and in the git history.

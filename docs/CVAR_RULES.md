# Cup client cvar rules

Since v0.8.1 a cup server (`vanguard_netcode_profile cup`) applies a
vetted set of 30 client cvar restrictions on every map load. The file is
`configs/vanguard_cvarrules_cup.cfg` inside the mod pk3 (source:
`etmain/configs/vanguard_cvarrules_cup.cfg`); every rule there has a
comment with the reason.

The mechanism itself is ETLegacy's (`legacy` mod code that VanguardMod is
built from): the server command `sv_cvar <cvar> <mode> <v1> [v2]` adds a
rule, `sv_cvarempty` clears all rules, the set travels to every client in
the configstring `CS_SVCVAR`, and the client's cgame checks the values
every frame (`src/cgame/cg_view.c`, `CG_ProcessCvars`). VanguardMod adds
the rule set, applies it per map, and guards the byte limit.

Design and sources (public pages and the ETLegacy source only):
WolfGuard design §6.11 (task MOD-11).

## Turning it on and off

| Setting | Effect |
|---|---|
| `vanguard_netcode_profile cup` + `vanguard_cup_cvarrules 1` (default) | Rules applied on **every** map load and `map_restart`. Console line: `VG_Netcode: applying cup client cvar rules (...)` |
| `vanguard_cup_cvarrules 0` | Cup profile without the rules (next map). Console line: `VG_Netcode: cup client cvar rules disabled` |
| `vanguard_netcode_profile public` / `custom` | Rules never applied automatically |
| `rcon exec configs/vanguard_cvarrules_cup.cfg` | Apply by hand, on any profile; lasts until the next map load |
| `.config` file (`g_customConfig`) | Add `command "exec configs/vanguard_cvarrules_cup.cfg"` to its `init` block to get the rules on every map without the cup profile |
| `rcon sv_cvarempty` | Remove all rules for the current map |

Why per map: the rules live in the game module's level state, which is
wiped on every map load. An `exec` in `server.cfg` therefore only covers
the first map (and fails before the first map, when the game module is
not loaded yet). The cup profile code already runs at every map load,
so it re-applies the rules there.

The file does **not** call `sv_cvarempty`. Rules from a `.config` (for
example the 4 network rules of ETLegacy's default `defaultpublic.config`)
stay, and a rule for the same cvar is replaced by ours (e.g.
`snaps EQ 20` from `defaultpublic.config` becomes `snaps EQ 40`).

## What a player sees

- A value outside a rule is **silently set back** to a compliant value,
  every frame. No kick, no warning, no message to the player.
- Nothing is logged on the server and the server does not learn about
  it. Violation reporting (`cvar_violation` log lines) is planned for
  v0.9.x.
- On disconnect the player's own values are restored (console:
  `Restoring CVARS forced by server`).
- Latched renderer cvars (`r_mapOverBrightBits`, `r_subdivisions`,
  `r_colorMipLevels`) are set, but only take effect after the player's
  next `vid_restart` (the console shows `latched: "<value>"`). An
  automatic `vid_restart` at a safe moment is planned.
- This is honest-client enforcement: the client polices itself. It
  stops old configs, accidents and naive scripts, not a modified
  client.

## The rules

**A. Tripwires.** A stock ETLegacy client cannot change these at all
(`CVAR_CHEAT` while `sv_cheats 0`), so honest players never notice them.
They exist for a later version that reports clients still showing them
off their default — only a modified engine or memory patching can do
that.

| Rule | Why |
|---|---|
| `r_drawworld EQ 1`, `r_drawentities EQ 1` | world off / models only = wallhack |
| `r_showtris EQ 0`, `r_shownormals EQ 0` | wireframe overlays draw players through walls |
| `r_lightmap EQ 0`, `r_ambientScale EQ 0.5` | full-bright / lighting changes remove the shadows players hide in |
| `r_nocull EQ 0`, `r_novis EQ 0`, `r_lockpvs EQ 0`, `r_clear EQ 0` | visibility debug switches reveal geometry behind walls |
| `r_znear EQ 3`, `r_zfar EQ 0` | near-plane abuse looks through walls while leaning (ETLegacy chose 3 "because of lean/fov cheats") |
| `r_drawfoliage EQ 1` | foliage off removes cover on outdoor maps |

**B. Visual advantage** (a stock client may change these).

| Rule | Why |
|---|---|
| `r_mapOverBrightBits LE 2` | 3 brightens every lightmap and dark corner (latched) |
| `r_lodCurveError GE 60`, `r_subdivisions IN 1 20` | coarse curves open see-through gaps (values from ETLegacy's `legacy1.config`; `r_subdivisions` latched) |
| `r_colorMipLevels EQ 0` | debug mip colouring makes distant models stand out (latched) |
| `cg_shadows LE 1` | only off and blob shadows; `LE`, not `IN 0 1` (see gotchas) |
| `cg_fov IN 75 130` | very wide FOV = peripheral vision advantage |
| `r_picmip LE 2` | **commented out** in the file: the engine already clamps picmip to 0–3 and low-detail textures are a long-standing player preference |

**C. Network and input.**

| Rule | Why |
|---|---|
| `snaps EQ 40` | matches `sv_fps 40` of the cup profile |
| `rate IN 25000 45000`, `cl_maxpackets IN 100 125`, `com_maxfps IN 40 250` | fair, stable netcode (values from `legacy1.config`); note `com_maxfps 0` (unlimited) becomes 40 |
| `cl_timenudge EQ 0` | negative nudge extrapolates other players |
| `cl_freelook EQ 1`, `cl_yawspeed EQ 0`, `cl_pitchspeed EQ 0` | blocks keyboard-turn scripts (instant 180° turns) |
| `m_pitch OUT -0.015 0.015` | tiny vertical sensitivity damps recoil; inverted mice (negative values) stay allowed, a value inside the band becomes about `0.0151` |
| `m_yaw IN -0.022 0.022` | stops turn-macro sensitivities |
| `cg_autoAction WB 1` | every client records a demo of each match (evidence for disputes); other `cg_autoAction` bits stay the player's choice |

Size: 30 rules, **633 bytes** of `CS_SVCVAR` (limit 1024).

## Gotchas when editing or adding rules

- **0 means "no bound" in `IN` and `OUT`.** `IN 0 1` does not stop `-1`.
  Whenever a bound would be 0, use `GE` / `LE` instead (as `cg_shadows`
  does).
- **Byte limit.** The whole set is one info string of at most 1024
  bytes. Since v0.8.1 the server warns at 960 bytes (`sv_cvar: WARNING
  client cvar rules use <n> of 1024 bytes ...`) and **drops** a rule
  that does not fit (`sv_cvar: WARNING rule for <cvar> dropped ...`)
  instead of silently breaking the whole set. Combining this file with
  a full ETLegacy competition `.config` (30–38 rules of its own) can hit
  the limit.
- `EQ` compares strings: write the value exactly as the engine stores
  its default (`0.5`, not `.5`).
- Values cannot contain spaces.
- Only cvars that exist in ETLegacy. Vanilla-era cvars (`r_ati_*`,
  `r_nv_*`, `r_depthbits`, ...) produce false violations on ETLegacy
  clients.
- To customise, do not edit the file in the pk3 (that changes the pk3
  checksum every client has to match). Set `vanguard_cup_cvarrules 0`
  and put your own `sv_cvar` lines into a `.config` `init` block (or
  copy this file under another name next to it and exec that).

## Verified on the test rig (v0.8.1)

Cup profile, one client, 6 bots: `CS_SVCVAR` 633 bytes / 30 rules;
`cg_fov 150`, `cl_timenudge -20`, `cl_yawspeed 300`, `m_pitch 0.005`,
`com_maxfps 0`, `rate 5000`, `cg_autoAction 0`, `cl_freelook 0`,
`cg_shadows 2`, `r_drawworld 0` were all set back within a frame
(`r_mapOverBrightBits 3` / `r_subdivisions 50` stay latched until
`vid_restart`, as described). The rules were still active after a map
change (`oasis` → `battery`) and after `map_restart`;
`vanguard_cup_cvarrules 0` left only `defaultpublic.config`'s 4 rules.
The budget warning and the drop warning fired as described.

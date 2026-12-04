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

Since v0.9.0 the rule set is chosen by the server cvar `wg_cvarrules`
(WolfGuard design §6.11.4, task MOD-12). The v0.8.1 switch
`vanguard_cup_cvarrules` keeps working unchanged. Precedence:

| `wg_cvarrules` | Profile / `vanguard_cup_cvarrules` | Set applied on every map load |
|---|---|---|
| `""` (default) | `cup` + `1` (default) | `cup` — exactly the v0.8.1 behaviour |
| `""` | `cup` + `0` | none |
| `""` | `public` / `custom` | none |
| `<name>` | any | `configs/vanguard_cvarrules_<name>.cfg` |
| `off` or `none` | any | none, also on the cup profile |

Only one place in the code execs a set (WolfGuard, `wg_cvarrules.c`),
so the cup file is never applied twice. Changing `wg_cvarrules`
mid-map takes effect at the next map or `map_restart` (the console says
so); the running map keeps its rules.

| Other ways | Effect |
|---|---|
| `rcon exec configs/vanguard_cvarrules_cup.cfg` | Apply by hand, on any profile; lasts until the next map load (no measurement, no log line) |
| `.config` file (`g_customConfig`) | Its `sv_cvar` lines run before the named set, so both combine (same-named cvars: the set wins) |
| `rcon sv_cvarempty` | Remove all rules for the current map |

**Set names** may use letters, digits, `_` and `-` (at most 32
characters). The file is looked up like any config: in the mod pk3
(the shipped `cup` set) or in `<fs_homepath>/vanguard/configs/` for
your own. Do not put your own set into the pk3 (that changes its
checksum); put it next to it in the homepath.

**What happens at map load:** at the first server frame the mod
decides the set, checks that the file exists, and queues
`exec configs/vanguard_cvarrules_<name>.cfg`. Half a second after the
file has run (when the commands of a `.config` and the `map_restart`
it queues have settled) it measures the `CS_SVCVAR` configstring and
logs once per map (console and `games.log`):

    WolfGuard: cvarrules=<name> rules=<n> bytes=<b>

`rules` and `bytes` describe the whole configstring the clients get,
including rules from a `.config`. Above **960 bytes** the set is
**refused**: every rule the set added is removed again and every rule
it changed gets its previous value back (rules from a `.config` or typed
by hand stay), and the server logs

    WolfGuard: [warn] cvarrules=<name> refused: <b> bytes > 960 - previous rules kept (rules=<n> bytes=<b>)

Other messages: `WolfGuard: [warn] cvarrules=<name> file <path> not
found - no set applied`, `WolfGuard: [warn] cvarrules name invalid ...`,
and on the console `WolfGuard: cvarrules none (<reason>)` /
`WolfGuard: cvarrules applying <path> (<reason>)`.

`wg_status` shows the line
`Cvar rules: set=<name> rules=<n> bytes=<b>/1024 (wg_cvarrules "<value>")`
(`set=-` when no set was applied on this map).

Why per map: the rules live in the game module's level state, which is
wiped on every map load. An `exec` in `server.cfg` therefore only covers
the first map (and fails before the first map, when the game module is
not loaded yet).

The shipped file does **not** call `sv_cvarempty`. Rules from a `.config` (for
example the 4 network rules of ETLegacy's default `defaultpublic.config`)
stay, and a rule for the same cvar is replaced by ours (e.g.
`snaps EQ 20` from `defaultpublic.config` becomes `snaps EQ 40`).

## Server-side `rate` / `snaps` check (v0.9.0)

`rate` and `snaps` are the two restricted cvars the server can see
itself: the client sends them in its userinfo, and the server uses
exactly those values. Whenever a player's userinfo changes (and once
for every player after a set was applied) — but only after the
player's **grace period** (below) — the server compares them
with the active `sv_cvar` rules for `rate` / `snaps` — from any source,
named set or `.config` — using the same semantics as the client
(including "a bound of 0 means no bound"). A value that **changes into**
a violating one is logged:

    WolfGuard: cvar_violation client=<slot> guid_hash=<16 hex|-> cvar=<rate|snaps> rule=<MODE> value=<v> src=userinfo class=net count=<k>

- Identity as in the `check=` lines: slot and salted GUID pseudonym,
  never a name, IP or raw GUID.
- `count` = findings for this slot and cvar on this map, including
  rate-limited ones; at most one line per slot and cvar per 30 s.
- Re-sending the same bad value (e.g. a name change) is not a new
  finding. Bots are skipped.
- **Grace period: 10 s after the player enters the map**
  (`ClientBegin`, on every map). At connect the server only knows the
  client's own defaults (e.g. `snaps 20`): the rules reach the client
  in the gamestate, and its cgame applies them (every frame) only once
  it runs. Without the grace every player with a default config was
  logged at connect (v0.9.0-rc1). The value that counts is the one the
  client has at the **end** of the grace, not the connect-time one;
  after that every change into a bad value is logged at once. Why 10 s:
  cgame applies the rules in its first frame, but the engine's
  `sv_userInfoFloodProtect` (on by default) holds a userinfo update up
  to 5 s if the client sent another one shortly before (common right
  at connect); 10 s covers that plus loading and latency. A team
  change does not restart the grace.
- So an honest client is never logged — also not after a map change,
  where the client puts its own values back and snaps them again
  inside the next grace. A finding means the value was still wrong
  10 s after entering, or changed into a bad one later (a bind or
  script, or a client that ignores the rules).
- Log only: nobody is kicked. The finding also counts in the `cv`
  column of `wg_players`.

## What a player sees

- A value outside a rule is **silently set back** to a compliant value,
  every frame. No kick, no warning, no message to the player.
- Nothing is logged for client-side snaps; the server does not learn
  about them. Exception since v0.9.0: `rate` / `snaps`, which the server
  sees in the userinfo (section above). Reporting of the other cvars
  (client compliance report) is planned for v0.9.x.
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
  checksum every client has to match). Copy it to
  `<fs_homepath>/vanguard/configs/vanguard_cvarrules_<yourname>.cfg`,
  edit it and set `wg_cvarrules <yourname>` (v0.9.0), or put your own
  `sv_cvar` lines into a `.config` `init` block and set
  `wg_cvarrules off`.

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

## Verified on the test rig (v0.9.0)

One client, 6 bots, `g_customConfig defaultpublic`:

- Cup profile, `wg_cvarrules ""`: `WolfGuard: cvarrules=cup rules=30
  bytes=633` on every load (v0.8.1 behaviour kept, file executed once
  per module instance).
- Public profile with an own 2-rule set (`rate IN 25000 45000`,
  `snaps EQ 40`) from the homepath: logged `rules=4 bytes=86`
  (together with the `.config`'s rules) after `oasis` → `battery` →
  `radar` → `oasis` and `map_restart`, without any `.config` line for
  it.
- A 40-rule set: `refused: 1011 bytes > 960 - previous rules kept
  (rules=4 bytes=80)`, `wg_status` shows `set=-` and the refusal.
  `wg_cvarrules off` → `cvarrules none`, back to `""` → `cup` again.
- Client started with `rate 5000`: `cvar_violation ... cvar=rate
  rule=IN value=5000 src=userinfo class=net count=1`, `cv` = 1 in
  `wg_players`; no player name in any WolfGuard line.

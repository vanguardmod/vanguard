# VanguardMod

[![ci](https://github.com/vanguardmod/vanguard/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/vanguardmod/vanguard/actions/workflows/ci.yml)
[![release](https://github.com/vanguardmod/vanguard/actions/workflows/release.yml/badge.svg)](https://github.com/vanguardmod/vanguard/actions/workflows/release.yml)

A competitive Wolfenstein: Enemy Territory mod for the
[ETLegacy](https://www.etlegacy.com) runtime (ETLegacy 2.83.2 tree),
built for cup/ESL play and for relaxed public servers from the same
binaries. VanguardMod is **not** a fork of NoQuarter, NitMod, Jaymod,
silEnT or ETPub: it is the upstream ETLegacy source with VanguardMod
additions on top (marked `VANGUARD` / `vg_` so the diff against
upstream stays auditable).

Website: <https://vanguardmod.com>

## Status

<!-- Keep this section short and update it with every release: it is
     the first thing people read, and the old README claimed
     "no gameplay code yet" long after v0.7 shipped. -->

- **Latest release: [v0.16.0](https://github.com/vanguardmod/vanguard/releases/tag/v0.16.0)**
  (2026-12-06): the fun mode **Hide 'n Seek** (`vg_fun_hns`, `!hns`),
  rotating **server banners** (`!banner`) and an in-game **level
  editor** (`!level`) in the admin menu, trip mines engineer only on the
  landmine key with a limbo tag, and zero-padded pk3 names
  (`vanguard_v000.016.000.pk3`) so the newest release always wins.
  Config: Pterodactyl needs egg v1.3.0; add `leveledit` to your owner
  level by hand.
- **Previous:** [v0.15.0](https://github.com/vanguardmod/vanguard/releases/tag/v0.15.0)
  (2026-12-06): key bindings for every mod command, XP save, prestige,
  skill rating and Lua in the release builds, dog tag stats, trip mines.

## Screenshots

<!-- Images live in vanguardmod/media (© VanguardMod, all rights
     reserved) and are shown here straight from that repo, never copied
     into this GPL repo. Keep them current: after a release that changes
     one of these screens, swap in the new media file (file names and
     versions: the folder INDEX.md files in the media repo). State of
     2026-12-06: every screen below matches the v0.16.0 release (dog tag
     models since v0.14.0), except the trip mine shots on the wall / in
     the hand: they were taken before the owner's trip mine models landed
     (vanguard#122) and still show the landmine stand-in; the media repo
     re-shoots them under the same file names, so these links pick the new
     shots up by themselves. menus-adminbanners-en.png is left out on
     purpose: its test banner file still lists an old discord.gg invite
     (the mod links https://vanguardmod.com/discord since v0.16.0). -->

<table>
<tr>
<td width="50%"><a href="https://github.com/vanguardmod/media/blob/main/menus/menus-controls-vanguardmod-en.png"><img src="https://raw.githubusercontent.com/vanguardmod/media/main/menus/menus-controls-vanguardmod-en.png" alt="Options, Controls, VanguardMod: the key bindings page for the mod's own commands"></a><br>Key bindings for every mod command (Options → Controls → VANGUARDMOD)</td>
<td width="50%"><a href="https://github.com/vanguardmod/media/blob/main/progress/progress-skill-rating.png"><img src="https://raw.githubusercontent.com/vanguardmod/media/main/progress/progress-skill-rating.png" alt="Scoreboard in the Skill Rating view with win probability and map bias"></a><br>Skill rating in the scoreboard (double-TAB switches to the Prestige view)</td>
</tr>
<tr>
<td><a href="https://github.com/vanguardmod/media/blob/main/gifs/fun-modes-hns-release.gif"><img src="https://raw.githubusercontent.com/vanguardmod/media/main/gifs/fun-modes-hns-release.gif" alt="Hide 'n Seek: the seeker's blindfold lifts and the seek phase starts"></a><br>Hide 'n Seek (fun mode, v0.16.0): the seekers' blindfold lifts</td>
<td><a href="https://github.com/vanguardmod/media/blob/main/fun-modes/fun-modes-hns-radar-ping.png"><img src="https://raw.githubusercontent.com/vanguardmod/media/main/fun-modes/fun-modes-hns-radar-ping.png" alt="Hide 'n Seek: radar pings of the hiders after a taunt"></a><br>Hide 'n Seek: radar ping of the hiders after a taunt</td>
</tr>
<tr>
<td><a href="https://github.com/vanguardmod/media/blob/main/banners/banners-positions-en.png"><img src="https://raw.githubusercontent.com/vanguardmod/media/main/banners/banners-positions-en.png" alt="Server banners at the top, as a popup, as a centre print and in the chat"></a><br>Server banners (v0.16.0): top, popup, centre and chat at once</td>
<td><a href="https://github.com/vanguardmod/media/blob/main/menus/menus-adminlevels-en.png"><img src="https://raw.githubusercontent.com/vanguardmod/media/main/menus/menus-adminlevels-en.png" alt="Admin menu, LEVELS page: the in-game level editor with the rights of level 5"></a><br>In-game level editor (admin menu → LEVELS, `!level`)</td>
</tr>
<tr>
<td><a href="https://github.com/vanguardmod/media/blob/main/fun-modes/fun-modes-hns-round-end.png"><img src="https://raw.githubusercontent.com/vanguardmod/media/main/fun-modes/fun-modes-hns-round-end.png" alt="Hide 'n Seek round end: THE HIDERS WIN with the survivor count"></a><br>Hide 'n Seek: round end, XP for every hider who survived</td>
<td><a href="https://github.com/vanguardmod/media/blob/main/fun-modes/fun-modes-trip-mine-limbo.png"><img src="https://raw.githubusercontent.com/vanguardmod/media/main/fun-modes/fun-modes-trip-mine-limbo.png" alt="Engineer limbo weapon card with the + TRIP MINE tag"></a><br>Trip mines are engineer only since v0.16.0: "+ TRIP MINE" tag in the limbo menu</td>
</tr>
<tr>
<td><a href="https://github.com/vanguardmod/media/blob/main/fun-modes/fun-modes-trip-mine.png"><img src="https://raw.githubusercontent.com/vanguardmod/media/main/fun-modes/fun-modes-trip-mine.png" alt="Trip mines mounted on a corridor wall with Axis (red) and Allied (blue) wires"></a><br>Trip mines (fun mode): the mine on the wall with Axis and Allied wire</td>
<td><a href="https://github.com/vanguardmod/media/blob/main/fun-modes/fun-modes-trip-mine-killfeed.png"><img src="https://raw.githubusercontent.com/vanguardmod/media/main/fun-modes/fun-modes-trip-mine-killfeed.png" alt="A trip mine kill in the kill feed with the trip mine icon"></a><br>A trip mine kill in the kill feed</td>
</tr>
<tr>
<td><a href="https://github.com/vanguardmod/media/blob/main/fun-modes/fun-modes-dog-tag-model.png"><img src="https://raw.githubusercontent.com/vanguardmod/media/main/fun-modes/fun-modes-dog-tag-model.png" alt="VanguardMod's own Axis and Allied dog tag models"></a><br>Dog tags (fun mode), VanguardMod's own models by wahke</td>
<td><a href="https://github.com/vanguardmod/media/blob/main/fun-modes/fun-modes-dogtag-award.png"><img src="https://raw.githubusercontent.com/vanguardmod/media/main/fun-modes/fun-modes-dogtag-award.png" alt="Roll of honor with the Soul Collector award"></a><br>The "Soul Collector" award for the most dog tags</td>
</tr>
</table>

More screenshots, English and German, in
[vanguardmod/media](https://github.com/vanguardmod/media) (© VanguardMod,
all rights reserved, not covered by this repository's GPL) and in the
[manual](https://github.com/vanguardmod/docs/releases/latest).

## Download

- **GitHub Releases:** <https://github.com/vanguardmod/vanguard/releases>.
  Every tag has two archives:
  - `vanguard-<tag>-server.zip` — server modules (`qagame`/`tvgame`)
    for every [supported platform](#supported-platforms) plus the
    multi-platform `.pk3`, with
    `INSTALL.md` (= [`docs/INSTALL_SERVER.md`](docs/INSTALL_SERVER.md)).
  - `vanguard-<tag>-client.zip` — only the `.pk3` clients need, with
    `INSTALL.md` (= [`docs/INSTALL_CLIENT.md`](docs/INSTALL_CLIENT.md)).
  - The **manual** as PDF, English (`vanguardmod-manual-<manual tag>.pdf`)
    and German (`vanguardmod-manual-<manual tag>-de.pdf`), is
    attached to the release on its own and included in the server
    archive under `manual/` (not in the client archive). The
    manual release bundled is pinned in
    [`docs/MANUAL_VERSION`](docs/MANUAL_VERSION) (releases after
    v0.9.0).
- **Website:** [vanguardmod.com](https://vanguardmod.com) gets a
  downloads page (`/en/downloads`, `/de/downloads`) that lists the
  latest mod build, the manual and the config builder, read from the
  same GitHub releases.
  <!-- As of 2026-12-04 the live site is still the "coming soon" page;
       downloads, server list and ban list exist only on the website's
       staging branch. Drop this note once they are deployed. -->
  It is not live yet; until then use GitHub Releases.
- **Game server panels:** the Pterodactyl egg
  [`egg-vanguardmod.json`](https://github.com/vanguardmod/pterodactyl/releases/latest/download/egg-vanguardmod.json)
  and the Docker image `ghcr.io/vanguardmod/gameserver` (x86_64 + ARM64)
  from [vanguardmod/pterodactyl](https://github.com/vanguardmod/pterodactyl)
  install the latest ETLegacy and VanguardMod releases (or pinned versions)
  with one of the official profiles cup, fun or insanity, and update them on
  reinstall. A weekly CI run there tests the latest ETLegacy with the mod.
  Manual: chapter 2, "Hosting with Pterodactyl".

## Features

### Cup mode and fun mode (`vg_fun`)

One master cvar picks the mode; it is latched, so it only changes at
the next `map_restart` and a match can never switch mode halfway.

| `vg_fun` | Mode | What it means |
|---|---|---|
| `0` (default) | cup | Every `vg_fun_*` sub-cvar is ignored and the cup default (= upstream engine value) is used. |
| `1` | fun | The `vg_fun_*` sub-cvars are live and admins can tune them. |

Kill, connect, disconnect, weapon-stats and init log lines carry
`mode=cup|fun`, so stats from the two modes are never mixed. Fun-mode
features (all off / at cup values unless `vg_fun 1`):

| Feature | Cvars | Since |
|---|---|---|
| Falldamage per band | `vg_fun_falldmg_dmg_10/15/25/50`, `vg_fun_falldmg_gib_health` | v0.7.1 |
| Double-jump (per class, height, stamina) | `vg_fun_doublejump`, `vg_fun_doublejump_height`, `_classes`, `_stamina` | v0.7.2; airborne fix + cgame prediction in v0.7.4 |
| Falldamage tier 2: landing thresholds and stun times | `vg_fun_falldmg_delta_*`, `vg_fun_falldmg_kb_*` | v0.7.4 |
| Fast-reload | `vg_fun_fastreload_multiplier` | v0.7.4 |
| Throwing knives (weapalt / MOUSE2 with the knife, pick-up refills) | `vg_fun_throwknives`, `_count`, `_damage`, `_speed`, `_classes`, `_lifetime` | v0.9.0 |
| Shove with `+activate` | `vg_fun_shove`, `_strength`, `_cooldown` | v0.10.0 |
| Goomba stomp | `vg_fun_goomba`, `_damage` | v0.10.0 |
| Weapon wars (panzer / sniper / rifle / knife) | `vg_fun_weaponwar`, `_ammo_regen`, `_damage`, `_reload` | v0.10.0 |
| Headshot-only, instagib | `vg_fun_headshotonly`, `vg_fun_instagib` | v0.10.0 |
| Infinite sprint, low gravity | `vg_fun_infinitesprint`, `vg_fun_lowgrav` | v0.10.0 |
| Health / ammo regeneration | `vg_fun_regen_health`, `_regen_health_delay`, `vg_fun_regen_ammo` | v0.10.0 |
| Knockback multiplier | `vg_fun_knockback` | v0.10.0 |
| Medics drag wounded teammates | `vg_fun_dragbodies` | v0.10.0 |
| Free gravity (absolute value, e.g. moon maps) | `vg_fun_gravity` | v0.11.0 |
| Map settings for mappers (worldspawn keys / `maps/<mapname>.vgfun`) | `vg_fun_mapsettings` (operator switch) | v0.11.0 |
| Play dead (`/vg_playdead`, stock death / revive animations) | `vg_fun_playdead`, `_classes`, `_mintime`, `_maxtime`, `_cooldown`, `_getup`, `_objective`, `_bots` | v0.13.0 |
| Poison syringes (cured by health packs / cabinets / adrenaline); since v0.14.0 a green screen vignette while poisoned, client cvar `cg_vg_poisonVignette` | `vg_fun_poison`, `_damage`, `_interval`, `_duration`, `_lethal`, `_cure`, `_cooldown`, `_ammo`, `_range`, `_effects`, `_slow` | v0.13.0 |
| Dog tags (`/vg_dogtags`, kill confirmed / denied); since v0.14.0 VanguardMod's own dog tag models; since v0.15.0 a scoreboard column, +stats row, "Soul Collector" award, games.log stats block | `vg_fun_dogtags`, `_lifetime`, `_max`, `_xp`, `_deny`, `_revive`, `_announce`, `_anydeath` | v0.13.0 |
| Wounded players are slower | `vg_fun_hurtspeed`, `_start`, `_floor`, `_classes` | v0.13.0 |
| Drop / give items (`/vg_drop weapon\|nade\|clip`); since v0.14.0 VanguardMod's own clip models | `vg_fun_drop`, `_weapons`, `_cooldown`, `_teamonly`, `_lifetime`, `_nades`, `_clips`, `_max`, `_perplayer` | v0.13.0 |
| Any class picks up any weapon | `vg_fun_pickany`, `_classes`, `_weapons` | v0.13.0 |
| Pack throwing (further, higher, lobs) | `vg_fun_packthrow`, `_pitch`, `_up`, `_packs` | v0.13.0 |
| Medics share adrenaline (`/vg_adrenother`, syringe, `+activate`) | `vg_fun_adrenshare`, `_range`, `_duration`, `_self`, `_xp` | v0.13.0 |
| Take over a dead teammate's class | `vg_fun_classsteal`, `_ms`, `_classes`, `_ammo`, `_keep`, `_charge`, `_limits` | v0.13.0 |
| Steal a uniform from behind (victim stays alive) | `vg_fun_livesteal`, `_ms`, `_range`, `_cone`, `_cooldown`, `_notify`, `_xp` | v0.13.0 |
| More weapon wars: grenade, riflenade, flamethrower, poison, smoke, binoculars, pliers, mortar, smg, mg, pistol | `vg_fun_weaponwar`, `_charge`, `_pliers_damage`, `_pliers_rate`, `_smoke_damage` | v0.14.0 |
| Missile cam / mortar cam (picture-in-picture, players opt out with `cg_vgMissileCam`) | `vg_fun_missilecam` | v0.14.0 |
| Killer cam (view follows your killer after death, `cg_vgKillerCam 0` opts out) | `vg_fun_killercam`, `_time` | v0.14.0 |
| Venom rotary gun (available only once its weapon assets are installed; the mod does not ship them yet) | `vg_fun_venom`, `_spinup`, `_spindown`, `_firerate`, `_damage`, `_spread`, `_clip`, `_ammo`, `_heat`, `_heat_time`, `_heat_recovery`, `_cooldown` | v0.14.0 |
| Trip mines: engineers mount a mine on a wall, a wire spans the corridor, enemies set it off; owner / enemy engineers defuse with pliers; own mine model (first and third person) since v0.16.0, stock W:ET stand-ins for the sounds | `vg_fun_tripmines` (engineers only, landmine key 7, limbo loadout tag since v0.16.0), `_classes` (deprecated), `_arm`, `_wire`, `_damage`, `_radius`, `_delay`, `_per_player`, `_per_team`, `_wire_visible`, `_charge` | v0.15.0 |
| Hide 'n Seek: rounds of hiding (seekers frozen and blind, the server does not even send them the hiders) and seeking; found hiders join the seekers; taunts (sound / radar ping) against camping; XP and `VG_HnS` log lines; Omni-bots seek; `!hns on\|off\|restart` | `vg_fun_hns`, `_hidetime`, `_seektime`, `_seekers`, `_infect`, `_blind`, `_taunt`, `_bots`, ... (29 cvars, see `docs/VG_FUN_MODE.md`) | v0.16.0 |

`vg_status` (server console) prints the mode and every registered
sub-cvar with its cup default plus the active features; players get the
same list on join and with `/vg_funinfo`. Details: [`docs/VG_FUN_MODE.md`](docs/VG_FUN_MODE.md).

**Key bindings (since v0.15.0):** every player command of the
mod (drop ammo / weapon / grenade, throw knife, play dead, trip mine, give
adrenaline, `/vg_funinfo`, dog tags, killer / missile cam switches, the
admin menus) can be bound in **Options → Controls → VANGUARDMOD**, with
the stock "press a key" flow. Nothing is bound by default; suggested
free keys: [`docs/INSTALL_CLIENT.md`](docs/INSTALL_CLIENT.md#key-bindings-v0150).

**For mappers:** a map can choose its own fun settings (e.g. always
`vg_fun_weaponwar sniper`, or `vg_fun_gravity 200` on a moon map) with
worldspawn keys in the .bsp or a sidecar file `maps/<mapname>.vgfun` in
its pk3. They apply only in fun mode, only for that map, never write
the operator's cvars and can be switched off with
`vg_fun_mapsettings 0`. Only `vg_fun_*` gameplay settings are allowed,
never `vg_fun` itself. See [For mappers](docs/VG_FUN_MODE.md#for-mappers).

### Netcode profiles

`vanguard_netcode_profile` = `public` (default, engine values), `cup`
(`sv_fps 40`, re-asserts `g_antilag 1` / `g_antiwarp 1` and verifies
them) or `custom` (VanguardMod touches nothing). Latched like `vg_fun`
and independent of it. Details: [`docs/CUP_VS_PUBLIC.md`](docs/CUP_VS_PUBLIC.md).

### Cup client cvar rules

Since v0.8.1 the `cup` profile also applies 30 client cvar restrictions
on every map load (`configs/vanguard_cvarrules_cup.cfg` in the pk3):
wallhack-style renderer switches, brightness / FOV / curve-detail
limits, and fair network and input values (`snaps 40`, `rate`,
`cl_timenudge 0`, no keyboard-turn scripts, demo recording on). A
client value outside a rule is silently set back; nothing is kicked or
logged yet. `vanguard_cup_cvarrules 0` turns it off. Rules, reasons and
gotchas: [`docs/CVAR_RULES.md`](docs/CVAR_RULES.md).

Since v0.9.0 the set is chosen with `wg_cvarrules <name>` (any profile;
the server execs `configs/vanguard_cvarrules_<name>.cfg` on every map
load, logs `WolfGuard: cvarrules=<name> rules=<n> bytes=<b>` and refuses
a set above 960 bytes). Empty (default) keeps the v0.8.1 behaviour,
`off` disables it. The server also checks each player's `rate` and
`snaps` from userinfo against the active rules and logs
`WolfGuard: cvar_violation ... src=userinfo` (slot + GUID hash, never a
name).

### Multi-region hitbox

Bone-aligned hit testing with per-region damage (head, chest, gut,
groin, shoulders, knees, legs): `vanguard_hitbox_mode` (latched,
`1` = multi-region, `0` = vanilla bounding box),
`vanguard_hitbox_strict`, `vanguard_dmg_<region>`. Format of the hit
data: [`docs/HITS_FORMAT.md`](docs/HITS_FORMAT.md).

### WolfGuard

<!-- The WolfGuard paragraphs are maintained together with the
     WolfGuard implementation work (feat/wolfguard-phase1); update them
     there rather than here so the README matches the code. -->

WolfGuard is VanguardMod's anti-cheat. The mod side is open source
(`src/game/wolfguard/`); the judging logic will live in a separate,
closed agent process and the vanguardmod.com backend. Bans follow one
five-tier model shared by the mod, the website ban list and the
manual: **observed → flagged → kick → temp ban → global ban**.
Every build links the open **bridge provider** (`wg_bridge.c`, since
v0.9.0; it replaced the no-op provider `wg_stub.c`). It connects the
server to a WolfGuard agent on the same machine over a Unix socket /
named pipe, mutually authenticated, using a public protocol
([`docs/WG_BRIDGE.md`](docs/WG_BRIDGE.md)); an open test agent ships as
`tools/wg_test_agent.py`. It is **off by default** (`wg_bridge ""`) and
then costs nothing. The startup banner says
`WolfGuard: phase 2 bridge (verdicts via agent)` and
`Provider: bridge off (no enforcement)` — no agent verdicts; the
global ban list below is enforced regardless — (or `agent connected
(enforcing)`, …); `wg_status` re-prints it and lists provider,
enforcement, bridge, deny cache, telemetry, check and integrity state
below it. With an agent connected the mod carries out its verdicts
(kick, temp ban, global ban) with a fixed message on the player's
disconnect screen; banned GUIDs are refused at connect from a persisted
**deny cache**, which also works while the agent is down. The
serverinfo keys `wg_agent` / `wg_proof` (read-only) show the agent
state. Details: [`docs/WOLFGUARD.md`](docs/WOLFGUARD.md#enforcement-v090).

**Global ban list (no setup needed).** Every server downloads the
signed WolfGuard ban list from vanguardmod.com every 5 minutes (in a
background thread) and refuses listed players at connect with the usual
ban message; players already on the server are removed when a new list
lists them. This works without an agent and without `wg_bridge`. The
list is Ed25519-signed (root key compiled into the mod), expires after
7 days and can never be rolled back to an older serial, so it is
fetched over plain HTTP on purpose; redirects are not followed. It
contains only SHA-256 hashes of player GUIDs and public ban ids — no
names, IPs or reasons. The banner and `wg_status` show a `Ban list`
line; the serverinfo key `wg_bl` holds the serial. Details:
[`docs/WOLFGUARD.md`](docs/WOLFGUARD.md#global-ban-list).

Phase 1 (v0.8.0) adds open, server-side signal collection that runs in
every build. It only collects and logs — nothing is kicked or banned:

| Cvar | Default | What it does |
|------|---------|--------------|
| `wg_telemetry` | `0` | `1` / `2`: write aim, shot, hit and session telemetry as JSON Lines to `wolfguard/telemetry/` ([`docs/WG_TELEMETRY.md`](docs/WG_TELEMETRY.md)); `2` adds every usercmd. No IPs or names; GUIDs only as salted hashes |
| `wg_telemetry_salt` | auto | secret key for the GUID hashes, generated on first start and archived (`etconfig_server.cfg`); never printed. On containers/panels without a persistent `fs_homepath`, set it in `server.cfg`, otherwise the hashes change on every restart |
| `wg_checks` | `1` | usercmd plausibility checks, log only (`WolfGuard: check=...` lines in `games.log`, player as slot + GUID hash, no names). On by default; costs a few dozen operations per human usercmd, `0` disables it |
| `wg_bridge` | `""` | socket path / pipe name of the WolfGuard agent; empty = bridge off. Command line only (`CVAR_INIT`) |
| `wg_bridge_secret` | `""` | path of the bridge secret file; empty = `bridge.secret` next to the socket. Command line only |
| `wg_banlist` | `1` | download and enforce the signed global ban list; `0` = off |
| `wg_banlist_url` | vanguardmod.com | `http://` URL of the list (https and redirects are not supported — the list is signed). Command line only |
| `wg_banlist_interval` | `300` | seconds between checks (minimum `60`) |
| `wg_bl` | read-only | serverinfo key: serial of the enforced global ban list, `none` or `off` |
| `wg_integrity` | read-only | serverinfo key: `ok` or `weak:<cvars>` for `sv_pure 1`, `sv_cheats 0`, `g_antiwarp 1`, `sv_wh_active 1` (a self-report, not a protection claim) |
| `wg_cvarrules` | empty | v0.9.0: name of the client cvar rule set applied on every map load (`configs/vanguard_cvarrules_<name>.cfg`); empty = `cup` on the cup profile while `vanguard_cup_cvarrules 1`, else none; `off` = none on every profile ([`docs/CVAR_RULES.md`](docs/CVAR_RULES.md)) |

| Command | Who | What it shows |
|---------|-----|---------------|
| `wg_status` (rcon/console) | admin | banner, provider, collectors, integrity, cvar rule set (name, rules, bytes), agent state |
| `wg_banlist_status` (rcon/console) | admin | global ban list: serial, entries, last update, expiry, source, last error |
| `wg_banlist_refresh` (rcon/console) | admin | download the global ban list now (`wg_banlist refresh` works too) |
| `wg_players [anon]` (rcon/console) | admin | v0.9.0: per player slot, GUID hash, WolfGuard tier and source, per-session check/cvar counters, name (`anon` omits it); recent actions this map. Never written to `games.log` |
| `/wg_players [anon]` (client) | referees | the same table in the referee's console; others get "not allowed" |
| `/wg_status` (client) | everyone | server-level state only: provider, agent, integrity, cvar rule set, global ban list, actions this map |

Hook surface (API v2), checks and tiers: [`docs/WOLFGUARD.md`](docs/WOLFGUARD.md).

## XP save, prestige, skill rating and Lua (v0.15.0)

The server module carries SQLite and Lua (statically linked, nothing to
install), so these ETLegacy features work on every platform:

| Feature | Cvars | Default |
|---|---|---|
| XP save: XP and medals come back on reconnect (by GUID) | `g_xpSaver` (bitmask, e.g. `15`), `g_xpSaverMaxAge` (seconds, `0` = keep forever) | off |
| Prestige (collect at intermission once every skill is maxed) | `g_prestige` | on (`1`) |
| Skill rating (not in Stopwatch / LMS) | `g_skillRating` (`1`, `2` = with map bias) | on (`2`) |
| Lua scripts (ETLegacy Lua API, `luasql.sqlite3`; no native C modules) | `lua_modules`, `g_luaModuleList`, `lua_allowedModules` | none loaded |

The data lives in the mod's own database `vg_progress.db` in the mod
folder of the server homepath (`vg_progressdb`), not in the engine's
`etl.db`. Details: the release notes (`docs/RELEASE_NOTES.md`, v0.15.0)
and the manual's server admin chapter.

## Admin system

Built in (no Lua needed): admins get a **level** with named permissions
and use familiar `!commands` in chat, as `/!command` in the console, or
over rcon (`!kick 3`, `vg_adm kick 3`). Phase 1 commands: `!help`,
`!admintest`, `!time`, `!listplayers`, `!kick`, `!ban` (time-limited or
permanent, **local** to this server and separate from WolfGuard bans),
`!unban`, `!showbans`, `!mute`/`!unmute` (with duration, survives
reconnects), `!warn`, `!put`, `!spec999`, `!setlevel`, `!levlist`,
`!levinfo`, `!readconfig`, `!lock`/`!unlock`, `!shuffle`, `!swap`,
`!restart`, `!map`, `!nextmap`, `!cancelvote`, `!passvote`, `!rename`.
Phase 2: an **in-game admin menu** (`/vg_adminmenu`, bind a key:
`bind F9 vg_adminmenu`) with player list, kick/ban/mute/warn/put/rename,
map and team controls; a name history (hashed id, names, first/last
seen — no IPs) with `!finger` and `!seen`; admin chat (`!ac`, `/ac`);
`!report <player> <reason>` for players; offline bans by id
(`!ban #1a2b3c4d 7d`); `/!` tab completion.
Since v0.14.0: `!bot` (Omni-bot control: add / kick bots, min / max
bots, difficulty, team balance, humans vs bots) and a **BOTS ...**
panel in the admin menu, behind the permission `bot` (letter `I`, by
default only levels 4 and 5), and `!war` / `!insanity` for fun servers
(permissions `war` / `X` and `insanity` / `N`, by default only `*`);
since v0.16.0 also `!hns` for Hide 'n Seek (permission
`insanity`).
Since v0.16.0: **server banners** — rotating messages in chat, centre,
top line, popup or console, each with its own conditions (game phase,
cup/fun mode, team, player count), placeholders (`{hostname}`, `{map}`,
`{nextmap}`, `{players}`, `{maxplayers}`, `{version}`, `{time}`) and an
optional German text for players with `cl_lang de`; edited with
`!banner` or the admin menu's **BANNERS ...** page and stored in
`vg_banners.cfg` (permission `banner`, letter `d`). And a **level
editor**: `!level` and the **LEVELS ...** page edit names, greetings
and permissions of `vg_adminlevels.cfg` in the game, show the admins of
each level and change their level (also offline, `!setlevel #id`); the
server only lets an admin edit levels below his own and grant what he
has himself, keeps the owner level intact, backs the file up and
reloads it (permission `leveledit`, letter `C`, not part of `*`: by
default only level 5).
Players are identified by `guid_sha256` (never the raw GUID); an admin
can only act on lower levels; ambiguous names are refused, slot numbers
are exact. First admin: `vg_admin_setlevel <slot> 5` from the server
console or rcon.

| Cvar | Default | What it does |
|------|---------|--------------|
| `vg_admin` | `1` | master switch (read at map start); `0` = no admin commands and no local ban check |
| `vg_adminlevels` | `vg_adminlevels.cfg` | levels file (names, greetings, permissions); written with defaults when missing |
| `vg_admindb` | `vg_admin.db` | admins, local bans, mutes, warnings, name history; rewritten atomically on every change |
| `vg_adminlog` | `vg_admin.log` | admin action log (short ids, no IPs); empty = off |
| `vg_admin_warnexpire` | `1d` | how long a warning counts |
| `vg_admin_warnlimit` | `0` | warnings until an automatic kick, `0` = never |
| `vg_admin_historyexpire` | `90d` | how long the name history of a player is kept after his last visit; `perm` = forever, `off` = no history |
| `vg_banners` | `1` | server banner rotation on/off (v0.16.0) |
| `vg_banners_interval` | `90` | seconds between two banners (10–3600) |
| `vg_banners_order` | `0` | `0` = file order, `1` = random without repeat |
| `vg_banners_file` | `vg_banners.cfg` | the banners file (also the import/export format) |

Design, file formats and security notes: [`docs/ADMIN.md`](docs/ADMIN.md).

## Languages

VanguardMod's own texts (server replies, fun-mode and admin messages,
menus) are available in **English and German**. The mod follows the
language of the ET: Legacy client: Options → System → Language, or
`/cl_lang de` (German) / `/cl_lang en` (English) in the console. Server
messages switch at once, menus after `/vid_restart`; texts without a
translation stay English. How it works, how to translate a new string
and the CI check: [`docs/I18N.md`](docs/I18N.md).

## Linking your player to your website account

On a vanguardmod.com-verified server, type the 8-character code from
your account page on vanguardmod.com in the console:

    /vg_link ABCD-1234

The server answers "Link request sent. Reload your account page on
vanguardmod.com in about a minute." The mod makes no web request: it
publishes a hash of the code and your GUID hash in the serverinfo key
`vg_link` for 120 s, where the website's server poller picks it up.
The code itself is never shown to other players or logged. One request
per 10 s; clients without a valid `cl_guid` (bots, old 2.60b clients)
cannot link.

| Cvar / key | Default | What it does |
|------------|---------|--------------|
| `vg_link_enable` | `1` | `0` turns `/vg_link` off and withdraws pending requests (archived) |
| `vg_link` | read-only | serverinfo key: up to 3 pending requests `<c>.<g>` (c = first 16 hex of SHA-256("VGLINK:"+code), g = guid_sha256); empty = none. Contract in `src/game/g_vg_link_core.h` |

## Building

Full instructions: [`docs/BUILDING.md`](docs/BUILDING.md) (the same
commands CI runs). Short version on Debian/Ubuntu:

    sudo apt-get install -y build-essential cmake pkg-config git
    git clone https://github.com/vanguardmod/vanguard.git   # full history: version comes from git describe
    cd vanguard
    cmake -B build \
        -DCROSS_COMPILE32=OFF -DBUILD_MOD_PK3=OFF -DFEATURE_OMNIBOT=ON \
        -DBUILD_CLIENT=OFF -DBUILD_SERVER=OFF -DBUILD_MOD=ON \
        -DBUNDLED_LIBS=ON -DFEATURE_LUA=ON \
        -DFEATURE_DBMS=ON -DFEATURE_RATING=ON -DFEATURE_PRESTIGE=ON \
        -DINSTALL_EXTRA=OFF
    cmake --build build -j

Output in `build/vanguard/` (`MODNAME` is `vanguard`):
`cgame.mp.x86_64.so`, `ui.mp.x86_64.so`, `qagame.mp.x86_64.so`,
`tvgame.mp.x86_64.so`.

- **All modules are native shared libraries** (`.so` / `.dll`).
  ETLegacy only loads mods natively; its QVM load path is compiled
  out, so there is no QVM build.
- **Other platforms:** Windows x64/x86 (MinGW cross), Linux
  i386/aarch64/armv7 (multilib / cross toolchains) and macOS
  (universal, on a Mac); see BUILDING.md and
  [Supported platforms](#supported-platforms) below.
- **Client `.pk3`:** build the other platforms first, then configure
  the Linux build with `-DBUILD_MOD_PK3=ON` →
  `build/vanguard/vanguard_<version>.pk3` (cgame + ui of every
  platform found in one pak; ETLegacy will not download loose
  `.so`/`.dll` files to clients).
- **Logos:** the menu logos are generated from
  `assets-source/branding/logo_master.png` by
  `scripts/branding/make-logos.py` (see BUILDING.md, "UI logo assets").
- **WolfGuard:** there is one build; it always links the bridge
  provider (inert until `wg_bridge` is set). The former `-DFEATURE_WOLFGUARD` switch was removed in
  v0.8.0 (the closed part is a separate agent process) and now fails
  at configure time.
- **Releases:** pushing a `v*` tag runs `release.yml` (which builds
  all platforms through the reusable `build-all.yml`, the same build
  every PR runs) and publishes the two zips above
  ([`docs/RELEASE_PROCESS.md`](docs/RELEASE_PROCESS.md),
  [`docs/CI.md`](docs/CI.md)).

## Supported platforms

Every release (and every PR, as a CI check) is built for all platforms
ET: Legacy ships an engine for:

| Platform | Client (`cgame`/`ui` in the pk3) | Server (`qagame`/`tvgame` in the server ZIP) | Bots (Omni-bot) |
|---|---|---|---|
| Linux x86_64 | yes | yes | yes |
| Linux i386 (32-bit) | yes | yes | yes |
| Linux aarch64 (ARM64) | yes | yes | yes |
| Linux armv7 (32-bit ARM) — best effort, self-compiled engines only | yes | yes | no |
| Windows x64 | yes | yes | yes |
| Windows x86 (32-bit) | yes | yes | yes |
| macOS, universal (Intel + Apple Silicon) | yes | yes | yes |

Not built: Windows ARM64 (no such ET: Legacy engine; Windows-on-ARM runs
the x64 build), Android (not yet), BSDs. Details, file names and the
engine source they are derived from: `docs/BUILDING.md` → "Platform
matrix".

## Testing locally

[`docs/TESTING.md`](docs/TESTING.md) sets up a local `etlded` server
(`scripts/testserver/run.sh`), the client, Omni-bot bots and the
`vanguard_dev` hitbox visualisation. You need the original ET paks
(`pak0-2.pk3`); they are never committed.

## Project repositories

<!-- Keep this table identical in every public VanguardMod README
     (vanguard, docs, server-tools, media, pterodactyl, org profile);
     only public repositories, the website and the manual. -->

| Repo | What |
|---|---|
| [vanguardmod/vanguard](https://github.com/vanguardmod/vanguard) | The mod (this repository). GPL-3.0-or-later. Releases: <https://github.com/vanguardmod/vanguard/releases> |
| [vanguardmod/docs](https://github.com/vanguardmod/docs) | The manual, English and German (AsciiDoc → PDF/HTML). Releases: <https://github.com/vanguardmod/docs/releases> |
| [vanguardmod/server-tools](https://github.com/vanguardmod/server-tools) | Tools for server operators: the config builder (GUI + CLI for `server.cfg`), the updater `vanguard-update`, the stats-shipper (finished matches to vanguardmod.com) and the configuration of the official servers |
| [vanguardmod/pterodactyl](https://github.com/vanguardmod/pterodactyl) | Pterodactyl egg and Docker image (`ghcr.io/vanguardmod/gameserver`) for VanguardMod game servers. MIT |
| [vanguardmod/media](https://github.com/vanguardmod/media) | Screenshots and GIFs used by the manual, the website and these READMEs, plus the asset guide and check scripts for model, texture and sound makers. All rights reserved (check scripts: MIT) |
| [vanguardmod.com](https://vanguardmod.com) | Website. Downloads, online manual, public server list and WolfGuard ban list are being rolled out (the live site still shows "coming soon") |

## Contributing

Bug reports, ideas and pull requests are welcome: start with
[`CONTRIBUTING.md`](CONTRIBUTING.md) (Deutsch:
[`CONTRIBUTING.de.md`](CONTRIBUTING.de.md)) — build, tests, code rules
and how to write the changelog entry. What changed:
[`docs/RELEASE_NOTES.md`](docs/RELEASE_NOTES.md) (the changelog; see
[`CHANGELOG.md`](CHANGELOG.md)). **WolfGuard / anti-cheat bypasses and
security problems: report them privately** (*Security → Report a
vulnerability*, see
[SECURITY.md](https://github.com/vanguardmod/.github/blob/main/SECURITY.md)),
never in a public issue.

## More documentation in this repo

- [`docs/ADMIN.md`](docs/ADMIN.md) — design of the built-in admin system
  (levels, `!commands`, local bans, storage, security, GUI plan)
- [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) — repositories, build and trust model
- [`docs/CODING_STYLE.md`](docs/CODING_STYLE.md) — conventions for VanguardMod code
- [`docs/CVAR_RULES.md`](docs/CVAR_RULES.md) — the cup client cvar rules (table with reasons, on/off, gotchas)
- [`docs/I18N.md`](docs/I18N.md) — in-game languages (English/German):
  `vg_Tr` server texts, catalogue workflow, CI check
- [`docs/INSTALL_CLIENT.md`](docs/INSTALL_CLIENT.md) — client install
  and the key bindings page (Options → Controls → VANGUARDMOD) with the
  suggested free keys
- [`docs/RELEASE_NOTES.md`](docs/RELEASE_NOTES.md) — per-release notes;
  the in-game CHANGELOG menu shows the same notes, generated into
  `etmain/changelogs/` by `tools/gen_changelogs.py` (see
  [`docs/RELEASE_PROCESS.md`](docs/RELEASE_PROCESS.md) "In-game changelog")
- [`docs/VG_BRANDING.md`](docs/VG_BRANDING.md) — branding rules

## License

GPL-3.0-or-later, like ETLegacy, which VanguardMod is built on. See
[`LICENSE`](LICENSE), [`COPYING.txt`](COPYING.txt) (full GPL-3.0 text),
[`COPYRIGHT`](COPYRIGHT) and [`NOTICE`](NOTICE) (third-party
components with version, upstream link, path and the full text of every
permissive licence compiled into the modules). Both release ZIPs carry
these files. The Omni-bot runtime in the server ZIP is ET: Legacy's
unchanged package; no licence is stated for it (details in `NOTICE`).
Wolfenstein: Enemy Territory game data (`pak0-2.pk3`) is not part of
this project.

Credits for the projects VanguardMod builds on and the ideas that
inspired it: [`ACKNOWLEDGEMENTS.md`](ACKNOWLEDGEMENTS.md). VanguardMod's
own artwork (dog tag models, clip models, poison vignette: wahke) is
listed there and in the in-game credits menu. The third-party trip
mine files (wire and selection icon since v0.15.0, the mine models and
their texture since v0.16.0) are listed in ACKNOWLEDGEMENTS.md and
NOTICE; their source / author is still to be supplied by the owner.

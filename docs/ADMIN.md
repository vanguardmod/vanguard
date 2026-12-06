# VanguardMod admin system — design

Owner decision (2026-12-05): VanguardMod gets its **own** admin system,
built into the game module (qagame). No Lua suite: release builds were
configured with `FEATURE_LUA=OFF` at the time, and an admin system is too
central to depend on an optional scripting layer (Lua scripts are
available since v0.15.0, but stay optional and admin-loaded). Phase 2 adds the in-game admin
menu on top of the same commands (see [In-game admin menu](#in-game-admin-menu)
and [GUI plan](#gui-plan)).

This document is the design reference. The user-facing description is
chapter 3 ("Server Admin") of the manual
([vanguardmod/docs](https://github.com/vanguardmod/docs)).

Clean-room note: the design and code are VanguardMod's own. Command
names (`!kick`, `!ban`, `!setlevel`, `!put`, ...) and the idea of
numbered levels with permission letters follow the public documentation
of the "shrubbot" family of admin systems, because ET admins know them
(phase 2 adds `!finger`, `!seen`, `!ac` and `!report` in the same spirit).
No code from closed mods is used; the permission letters are
VanguardMod's own and do **not** match any other mod one to one.

## Contents

- [Overview](#overview)
- [Identity](#identity)
- [Levels and permissions](#levels-and-permissions)
- [Issuing commands](#issuing-commands)
- [Targeting players](#targeting-players)
- [Commands (phase 1)](#commands-phase-1)
- [Commands (phase 2)](#commands-phase-2)
- [Bot control (v0.14.0)](#bot-control-v0140)
- [Server banners (v0.16.0)](#server-banners-v0160)
- [Level editor (v0.16.0)](#level-editor-v0160)
- [In-game admin menu](#in-game-admin-menu)
- [Admin panel](#admin-panel)
- [Admin menu protocol](#admin-menu-protocol)
- [Storage](#storage)
- [Name history](#name-history)
- [Local bans and WolfGuard bans](#local-bans-and-wolfguard-bans)
- [Logging and privacy](#logging-and-privacy)
- [Security](#security)
- [Cvars](#cvars)
- [Code layout and tests](#code-layout-and-tests)
- [GUI plan](#gui-plan)
- [Phase 3](#phase-3)

## Overview

- Players get a **level** (0..N, default 0). Each level has a name, an
  optional greeting and a set of **permissions**.
- Admins type `!commands` in chat (or in the console as `/!command`);
  the server console and rcon run the same commands with unlimited
  rights.
- An admin can only act on players of a **lower** level.
- State lives in two plain text files in the mod's home directory: the
  **levels file** (configuration, hand- or tool-edited) and the
  **admin database** (admins, local bans, mutes, warnings; written by
  the mod). Every action is appended to the **admin log**.

## Identity

Admins and banned players are identified by **`guid_sha256`**: the
lowercase hex SHA-256 of the client's `cl_guid` (etkey hash), computed
by `WG_GuidSha256Hex` in `src/game/wolfguard/wg_sha256.c` — the same
value WolfGuard and the website (`/vg_link`) use. Consequences:

- The raw `cl_guid` is **never** written to a file or log by the admin
  system. Files and logs only hold the hash.
- A player without a valid `cl_guid` (empty, `unknown`, `NO_GUID`, not
  32 hex characters — validated like `/vg_link` does) has no identity:
  always level 0, cannot be promoted, cannot be banned locally (kick
  still works; IP bans remain available through the engine's `addip`).
- Bots have no identity either (level 0, kick/put/mute work, ban is
  refused).
- In-game lists show a **short id**: the first 8 hex characters of the
  hash. It is enough to tell players apart and to target one
  (`#1a2b3c4d`), and reveals nothing new (the hash is not reversible).
- Website accounts (phase 3): `/vg_link` already ties `guid_sha256` to
  a vanguardmod.com account, so a later website admin panel can grant
  levels per account without any new identity in the mod.

## Levels and permissions

A level is a number (0 = everybody, higher = more trusted), a name, a
greeting and a permission set. Levels are defined in the levels file:

```ini
[level]
level    = 2
name     = Moderator
greeting = ^3Moderator ^7[n] ^3has connected
flags    = help admintest time listplayers kick mute warn put spec999 showbans
```

### Permission names and letters

Every command has a permission named after it. A few permissions are not
commands. Each permission also has a single-letter alias for admins used
to letter strings (key `letters`, see below).

| Permission | Letter | Grants |
|------------|--------|--------|
| `help` | `h` | `!help` |
| `admintest` | `a` | `!admintest` |
| `time` | `t` | `!time` |
| `listplayers` | `i` | `!listplayers` |
| `kick` | `k` | `!kick` |
| `ban` | `b` | `!ban` with a duration |
| `permban` | `P` | `!ban` without a duration (permanent) |
| `unban` | `u` | `!unban` |
| `showbans` | `B` | `!showbans` |
| `mute` | `m` | `!mute`, `!unmute` |
| `warn` | `w` | `!warn` |
| `put` | `p` | `!put` |
| `spec999` | `S` | `!spec999` |
| `setlevel` | `s` | `!setlevel` |
| `levlist` | `l` | `!levlist`, `!levinfo` |
| `readconfig` | `G` | `!readconfig` |
| `lock` | `K` | `!lock`, `!unlock` |
| `shuffle` | `f` | `!shuffle` |
| `swap` | `W` | `!swap` |
| `restart` | `r` | `!restart` |
| `map` | `M` | `!map` |
| `nextmap` | `n` | `!nextmap` |
| `cancelvote` | `c` | `!cancelvote` |
| `passvote` | `V` | `!passvote` |
| `rename` | `R` | `!rename` |
| `finger` | `F` | `!finger` (phase 2) |
| `seen` | `E` | `!seen` (phase 2) |
| `adminchat` | `A` | `!ac` / `/ac`, and **receiving** admin chat and player reports (phase 2) |
| `report` | `T` | `!report` (phase 2; meant for everybody) |
| `slap` | `x` | `!slap` (v0.13.0, fun mode only, see [Fun commands](#fun-commands-v0130)) |
| `fling` | `y` | `!fling` (v0.13.0, fun mode only) |
| `launch` | `L` | `!launch` (v0.13.0, fun mode only) |
| `throw` | `o` | `!throw` (v0.13.0, fun mode only) |
| `pip` | `j` | `!pip` (v0.13.0, fun mode only) |
| `pop` | `O` | `!pop` (v0.13.0, fun mode only) |
| `burn` | `U` | `!burn` (v0.13.0, fun mode only) |
| `lol` | `D` | `!lol` (v0.13.0, fun mode only) |
| `war` | `X` | `!war` (v0.14.0, fun mode only, see [Weapon wars and insanity switches](#weapon-wars-and-insanity-switches-v0140)) |
| `insanity` | `N` | `!insanity` (v0.14.0, fun mode only); `!hns` (v0.16.0, see [Hide 'n Seek](#hide-n-seek-hns-v0160)) |

| `bot` | `I` | `!bot` (v0.14.0, Omni-bot control, see [Bot control](#bot-control-v0140)) |
| `banner` | `d` | `!banner` and the admin menu's BANNERS page (v0.16.0, see [Server banners](#server-banners-v0160)) |
| `leveledit` | `C` | `!level` and editing on the admin menu's LEVELS page (v0.16.0, see [Level editor](#level-editor-v0160)); **not** part of `*` |
| `immune` | `!` | cannot be targeted by anyone but the console |

Two keys hold the permissions of a level; both are optional and they
add up:

- `letters = ahtik` — one character per permission, as admins of
  letter-based systems are used to. `*` inside the string grants
  everything except `immune` and `leveledit`; after a `-`, the following letters are
  removed (`*-sG`).
- `flags = help kick ban` — permission **names**, space-separated,
  read left to right after `letters`: a name grants it, `*` grants
  everything except `immune` and `leveledit`, `-name` removes
  (`* -setlevel`).

Why two keys and not letters mixed into `flags`: a misspelt name such
as `kik` consists only of valid letters (k, i) and would silently grant
the wrong permissions. Keeping letters in their own key makes every
token unambiguous. `immune` is never part of `*`, so a broad grant
cannot make a level untouchable by accident; the same holds for
`leveledit` (v0.16.0): rewriting the permission table is the owner's
decision and must be granted by name.

Unknown tokens are reported once at load time and ignored.

### Protection rule

An admin may target a player only if the admin's level is **strictly
higher** than the target's level and the target does not have
`immune`. The console/rcon is above every level and ignores `immune`.
`!setlevel` additionally limits the new level to below the admin's own.
Self-targeting is allowed for harmless commands (`!put` yourself) and
refused for kick/ban.

### Default levels

If the levels file does not exist, the mod writes this default and uses
it:

| Level | Name | Flags |
|-------|------|-------|
| 0 | Guest | `help admintest time report` |
| 1 | Regular | + `listplayers seen` |
| 2 | Moderator | + `kick mute warn put spec999 showbans finger adminchat` |
| 3 | Admin | + `ban unban lock shuffle swap restart map nextmap cancelvote passvote rename levlist` |
| 4 | Senior Admin | `*` (everything but `immune` and `leveledit`) |
| 5 | Server Owner | `* immune leveledit` |

An admin record whose level is not defined in the levels file keeps
its number (protection still works) but has no permissions; the load
reports it.

**Upgrading from phase 1:** the mod writes the default levels only when
the levels file is missing, so an existing `vg_adminlevels.cfg` keeps
its permissions. Levels with `*` get the four new permissions
automatically; for the others add them by hand (or with the config
builder) and run `!readconfig` — at least `report` for level 0, so
players can call an admin.

**Upgrading to v0.13.0:** the eight fun commands (`slap fling launch
throw pip pop burn lol`) are granted only by `*` (levels 4 and 5 of the
default file). Give them to lower levels by name (`flags = ... pip pop`)
if you want; they also need `vg_fun 1` and `vg_fun_tyranny 1`.

**Upgrading to v0.14.0:** `war` and `insanity` are granted only by `*`
as well. They need `vg_fun 1`, but not `vg_fun_tyranny`.

**Upgrading to v0.14.0:** `bot` (`!bot`, letter `I`) is granted only by
`*` as well, so after the update only levels 4 and 5 of the default
file can change the bots. Add `bot` to a lower level's `flags` if your
admins should manage bots, or remove it with `*-I` / `* -bot`.

**Upgrading to v0.16.0:** `banner` (letter `d`) is part of `*`, so
levels 4 and 5 of an existing file can edit the server banners at once.
`leveledit` (letter `C`) is **not** part of `*`: an existing
`vg_adminlevels.cfg` keeps working, but nobody can edit levels in the
game until the owner adds `leveledit` to his level by hand
(`flags = * immune leveledit`) and runs `!readconfig`. Fresh servers
get it on level 5 from the default file.

## Issuing commands

| Source | Syntax | Rights |
|--------|--------|--------|
| Chat (say, team, fireteam) | `!kick foo spam` | the player's level |
| Client console | `/!kick foo spam` | the player's level |
| Client console, admin chat | `/ac text` (= `/!ac text`) | the player's level |
| In-game admin menu | buttons send `/!kick 3 ...` | the player's level |
| Server console / rcon | `!kick foo spam` or `vg_adm kick foo spam` | unlimited ("console") |
| Bootstrap | `vg_admin_setlevel <player> <level>` | console/rcon only |

- A chat line whose first word is a **known** admin command is
  consumed: it is not shown to other players (an admin's `!ban` must
  not announce itself before it happens), the result is printed to the
  issuer, and public effects are announced by the command. A `!word`
  that is not a command stays normal chat (`!!!`, `!gg`).
- A command the issuer may not use answers "no permission" (logged),
  so probing is visible to admins.
- Muted players can still use admin commands (an admin may be muted by
  mistake; rate limits still apply).
- `!help` lists only the commands the issuer may use; `!help CMD` shows
  the syntax.
- Tab completion (phase 2): at every map start, and whenever the level
  changes, the server sends the client its level and the commands it
  may use (`vgadm_perms`, see [Admin menu protocol](#admin-menu-protocol)).
  cgame registers them as console commands, so `/!k<Tab>` completes to
  `/!kick`, and after a command `<Tab>` offers the names of the
  connected players (names with a blank, `;`, `"` or `\` are left out:
  a crafted name must not run a command in the admin's console; the
  slot number always works).

## Targeting players

A target argument is resolved in this order:

1. **Slot number** — all digits (`!kick 3`). Exact and unambiguous.
2. **Short id** — `#` + at least 4 hex characters of `guid_sha256`
   (`!ban #1a2b3c4d 1d`). Phase 2: `!ban`, `!finger` and `!seen` also
   reach players who are **not connected**: a `#id` that matches nobody
   here is looked up in the database (history, admins, bans, mutes,
   warnings). Offline it needs at least 8 hex digits (the short id) and
   must name exactly one stored identity; a full 64-digit id that is
   stored nowhere (from another server's log or the website) is accepted
   for `!ban`. A connected player always wins over a stored one.
3. **Name** — color codes are stripped and case is ignored. An exact
   name match wins; otherwise a substring match. If more than one
   player matches, nothing happens and the matches are listed with slot
   numbers and short ids, so the admin can repeat the command with the
   slot.

This is the anti-impersonation rule: a player who copies an admin's or
a victim's name can never redirect a command — two equal names are
ambiguous, and the slot/short id are unique.

## Commands (phase 1)

`<player>` = target as above, `<duration>` = number + unit
(`30s`, `10m`, `2h`, `7d`, `1w`, combinable: `1h30m`), or `perm`.
A plain number without a unit is refused (is `7` seven minutes or
seven days?).

| Command | Syntax | What it does |
|---------|--------|--------------|
| `!help` | `[command]` | list allowed commands / show one |
| `!admintest` | | announce your level publicly |
| `!time` | | server time (UTC and local) |
| `!listplayers` | | slot, level, short id, team, mute/warn marks, name |
| `!kick` | `<player> [reason]` | drop the player (no ban) |
| `!ban` | `<player> [duration] [reason]` | local ban; no duration = permanent (needs `permban`) |
| `!unban` | `<ban#>` | remove a local ban by its number |
| `!showbans` | `[page]` | list local bans (number, name, short id, expiry, by, reason) |
| `!mute` | `<player> [duration] [reason]` | mute chat and voice chat; persists across reconnects |
| `!unmute` | `<player>` | lift a mute |
| `!warn` | `<player> <reason>` | warn; shows the player's warning count |
| `!put` | `<player> <r\|b\|s>` | move to axis / allies / spectators (bots: axis / allies only, see below) |
| `!spec999` | | move every player with ping 999 to spectators |
| `!setlevel` | `<player> <level>` | set a connected player's level |
| `!levlist` | | list defined levels |
| `!levinfo` | `<level>` | permissions of one level |
| `!readconfig` | | reload levels file and database |
| `!lock` / `!unlock` | | lock/unlock both teams |
| `!shuffle` | | shuffle teams by XP (restarts the map) |
| `!swap` | | swap teams |
| `!restart` | | restart the map (`map_restart`) |
| `!map` | `<mapname>` | change map (name validated, must exist) |
| `!nextmap` | | advance the map rotation (`vstr nextmap`) |
| `!cancelvote` / `!passvote` | | cancel / pass the running vote |
| `!rename` | `<player> <new name>` | change a player's name |

Bots never go to the spectators: `!put <bot> s` (also the admin menu's
PUT SPEC button) is refused. Stock Omni-bot scripts keep their weapon
and class tables only for Axis and Allies; a spectator bot makes them
fail (`getind` / `setind` errors), Omni-bot then drops the bot and its
bot manager adds another one. Lower `bot maxbots` to have fewer bots.
`!spec999` skips bots for the same reason.

Warnings expire after `vg_admin_warnexpire`; with `vg_admin_warnlimit`
> 0, reaching the limit kicks the player automatically.

Skipped on purpose: joke commands (`!slap`, `!lol`, `!gib`, ...).

## Commands (phase 2)

| Command | Syntax | What it does |
|---------|--------|--------------|
| `!finger` | `<player\|#id>` | level and level name, short id, online slot or "offline", first/last seen (UTC), aliases, active warnings, mute and local ban with end time. Read-only: no protection rule, self allowed |
| `!seen` | `<name\|#id>` | searches every stored name (old aliases too, color codes and case ignored), newest visit first, at most 5 lines: short id, newest name, "online now (slot n)" or "3d 4h ago", other names |
| `!ac` | `<message>` | admin chat: goes to every connected player whose level has `adminchat` and to the server console; also `/ac <message>`; logged |
| `!report` | `<player> <reason>` | sends "X reports Y (slot, short id): reason" to every connected admin with `adminchat`; the reporter learns how many admins got it ("no admin is online, logged" otherwise); logged. No protection rule (reporting an admin must be possible), no self-report, one report per 30 s per player |
| `!ban` | `#<id> [duration] [reason]` | offline ban: same duration and `permban` rules and the same protection rule (the stored level counts); nobody is dropped, the ban applies at the next connect. Confirmed to the issuer only (an absent player is not named in public chat) |

## Fun commands (v0.13.0)

Code: `src/game/g_vg_fun_admin.c`; headless test
`tests/fun_c/admin_smoke.sh`. The classic "tyranny" toys, for fun
servers only. Each command needs **all** of:

1. its own permission (table above; default only via `*`);
2. `vg_fun 1` **and** `vg_fun_tyranny 1`. `vg_fun_tyranny` is a fun
   cvar, so on a cup server (`vg_fun 0`) it is always off, whatever is
   written in it, and maps cannot set it;
3. a per-admin cooldown (`vg_fun_tyranny_cooldown`, ms; the console has
   none) and, for the target `all`, `vg_fun_tyranny_all 1`;
4. the protection rule: higher or equal levels and `immune` players are
   never affected, also not by `all` (silently skipped there).

Every use is announced to everybody in the chat (players should know
it was an admin, not a bug) and written to the admin log, one line per
target. Not during the intermission. Targets must be alive on a team
(`!pip` also works on wounded players).

| Command | Syntax | What it does |
|---------|--------|--------------|
| `!slap` | `<player\|all>` | `vg_fun_tyranny_slap_damage` damage (default 10, never lethal unless `vg_fun_tyranny_slap_kill 1`) and a push of `vg_fun_tyranny_slap_force` in a random direction |
| `!fling` | `<player\|all>` | throws the player in a random direction at `vg_fun_tyranny_fling_speed` (default 1500); the landing can hurt (normal fall damage) |
| `!throw` | `<player\|all>` | the same along his view direction |
| `!launch` | `<player\|all>` | the same straight up |
| `!pip` | `<player\|all>` | a harmless shower of sparks at his feet |
| `!pop` | `<player\|all>` | knocks his helmet off (the stock helmet loss, no damage); "no helmet left" if it is already gone |
| `!burn` | `<player\|all>` | sets him on fire like a flamethrower hit (stock burn damage, can kill; counts as self-inflicted) |
| `!lol` | `<player\|all>` | drops a ring of `vg_fun_tyranny_lol_count` (default 6, max 16) live grenades of his team around him; they are his grenades (his kills, friendly-fire rules apply). Refused while fewer than 128 entity slots are free |

| Cvar | Default | Range | Meaning |
|------|---------|-------|---------|
| `vg_fun_tyranny` | `0` | 0/1 | the switch; needs `vg_fun 1` |
| `vg_fun_tyranny_cooldown` | `2000` | 0..60000 ms | per-admin wait between two fun commands |
| `vg_fun_tyranny_all` | `0` | 0/1 | allow `all` as target |
| `vg_fun_tyranny_slap_damage` | `10` | 0..100 | slap damage |
| `vg_fun_tyranny_slap_kill` | `0` | 0/1 | a slap may kill |
| `vg_fun_tyranny_slap_force` | `400` | 0..2000 | slap push (units/s) |
| `vg_fun_tyranny_fling_speed` | `1500` | 100..3000 | fling/throw/launch speed (units/s) |
| `vg_fun_tyranny_lol_count` | `6` | 1..16 | grenades of `!lol` |

They work typed (`!slap name`), from the console (`vg_adm slap 3`) and
from the **FUN panel** of the admin menu (FUN ... button, see
[FUN panel](#fun-panel-v0130)).

## Weapon wars and insanity switches (v0.14.0)

`!war [mode|off]` sets the weapon war (`vg_fun_weaponwar`, from the
next spawn) and `!insanity [feature] [0|1]` lists or switches the
"insanity" fun features (instant spawn, unlimited ammo, unlimited
charge, rocket/mortar cam, guided/homing rockets, dog tags, poison,
killer health, kickable dynamite, killer cam). Without arguments both
show the current state.

- They can only set the cvars of their two tables (the whitelist in
  `src/game/bg_vg_funwar.c`); a cvar name is never taken from the admin.
- Gates: the permission (`war` / `insanity`, only `*` by default), fun
  mode (`vg_fun 1`; on a cup server they refuse with a message), not
  during the intermission. No `vg_fun_tyranny` and no target: they
  change server settings like rcon, nobody is hurt.
- Every change is announced to all players and written to the admin
  log (`war smoke`, `insanity ammo 1 (vg_fun_infiniteammo 0 -> 3)`).
  Since v0.15.0 the announcement names the switch in each player's
  language ("insanity: wahke switched on: killer cam", German
  "Insanity: wahke hat eingeschaltet: Killerkamera") instead of the
  command word; the log keeps the command word.
- Modes, switch names and what each one sets: `docs/VG_FUN_MODE.md`,
  section "Weapon wars, cameras, `!war` and `!insanity` (v0.14.0)".

## Hide 'n Seek: `!hns` (v0.16.0)

`!hns` shows the state of the fun mode Hide 'n Seek (switch, round,
phase, time left, seeking team, hiders left, round wins). `!hns on|off`
switches it (`vg_fun_hns`; exactly like `!insanity hns 1/0`, same
permission `insanity`, same gates and announcement), `!hns restart`
cancels the running round (logged as aborted, e.g. when a hider is stuck
in a wall) and the next one starts after the short pause. Not in Last
Man Standing. The FUN panel has a **HIDE+SEEK** button in the weapon-war
row. Rules, settings, bots and log lines: `docs/VG_FUN_MODE.md`, section
"Hide 'n Seek (v0.16.0)".

## Bot control (v0.14.0)

Code: `src/game/g_vg_admin_bot.c` (command, state cache), the parser in
`src/game/g_vg_admin_core.c` (`vg_Admin_BotParse`,
`vg_Admin_BotConsole`) and the Omni-bot glue in
`src/game/etbot/g_etbot_interface.cpp`. `!bot` lets an admin control
the Omni-bots without rcon: one permission, `bot` (letter `I`), for all
subcommands - a level that may change the bot count may also look at
it. Default only for levels 4 and 5 (`*`): the bot population changes
the game for everybody, and Omni-bot keeps it across map changes (it
saves its settings to `omni-bot.cfg`).

| Subcommand | Syntax | What it does |
|------------|--------|--------------|
| `status` | `!bot` or `!bot status` | bots (Axis/Allies), human players, slots; minbots, maxbots, difficulty, move skill; team balance and humans vs bots. Not logged |
| `add` | `!bot add [auto\|axis\|allies] [any\|soldier\|medic\|engineer\|fieldops\|covertops]` | one more bot; without team and class Omni-bot chooses both. Short forms `r`/`b`, `s`/`m`/`e`/`f`/`c` and the numbers 0..2 / 0..5 also work |
| `kick` | `!bot kick <slot\|name>` | kicks one **bot**; a human is refused ("use !kick for players", which has the protection rule, reason and ban options) |
| `kickall` | `!bot kickall` | sets minbots and maxbots to off (-1) and kicks every bot - without the first two Omni-bot would add bots again within seconds (the stock vote menu does the same) |
| `minbots`, `maxbots` | `!bot minbots <n>`, `!bot maxbots <n>` (`min`/`max`) | Omni-bot keeps at least `minbots` bots and fills the server up to `maxbots` players (humans count); `-1` = off. Clamped to -1..sv_maxclients-1 |
| `difficulty` | `!bot difficulty <-1..6>` (`diff`) | aim and reaction; -1 = random per bot. Clamped |
| `moveskill` | `!bot moveskill <0..4>` | combat movement; 4 = random per bot. Clamped |
| `balance` | `!bot balance <on\|off>` | Omni-bot moves bots to keep the teams even |
| `versus` | `!bot versus <axis\|allies> [1..10]`, `!bot versus off` (`vs`) | humans vs bots: all bots on one team, the humans on the other, `n` bots per human (default 3) |

**Security.** Only the subcommands above exist; anything else is
"unknown subcommand" plus the usage, and nothing reaches the server
console. Every number is a strict decimal (no `+`, no `6;quit`, no
overflow) and is **clamped** into its range rather than refused - the
reply says so ("9 is outside -1..6, using 6"). The console text is
assembled by `vg_Admin_BotConsole` only from fixed words and the
parsed integers; `!bot kick` resolves the target with the normal
matcher and sends the **slot number**, never the typed text.
`tests/admin` pins the exact console text of every subcommand and the
refusal of out-of-range values even when they do not come from the
parser.

**Omni-bot's own rules, said up front.** Omni-bot ties minbots and
maxbots together (`minbots` cannot exceed the current `maxbots`, which
also means "maxbots off forces minbots off"; `maxbots` cannot go below
`minbots`). The command applies the same rule before sending, so
announcement, admin log and reply name the value that takes effect and
explain why. `!bot add` with maxbots set warns that Omni-bot may remove
the extra bot again; `!bot kick` warns that Omni-bot may refill;
`!bot versus` warns when `g_teamForceBalance` would keep bots out of
their team. Humans vs bots uses Omni-bot's `botwar` command, not
`humanteam` (the stock `humanteam` sets the BOT team).

**Announce and log.** Every change is announced to everybody in the
chat ("bot: maxbots set to 6 by Name") and written to the admin log
(`bot ok ... args="maxbots 6"`, `bot ok ... target="Name" args="kick"`;
parse errors as `bot usage`, a human target as `bot denied`). `status`
is neither announced nor logged.

**Without Omni-bot** (`omnibot_enable 0`, or the library failed to
load) every subcommand answers "Omni-bot is not running on this server"
(German: "Omni-bot läuft auf diesem Server nicht.") and logs
`bot failed`; the BOTS button of the admin menu is greyed.

**Cup mode: allowed.** `!bot` works on cup servers as well (`vg_fun 0`
does not switch it off, unlike the fun commands): it is server
administration, like `!map` - leagues that play with bots, or warm up
with them, need it, and leagues without bots do not run Omni-bot at
all (then the command only says it is not running). Who may use it is
decided by the levels file, as for every admin command.

**How the state is read.** Omni-bot answers its console commands one
frame later, so their output cannot be captured. The glue instead runs
a short read-only gm snippet through Omni-bot's `script_run` (called
directly with an argument array, so no console tokenizer touches the
quotes), which prints one tagged line with the eight values; the glue
takes that line out of the console and `vg_Admin_BotParseState`
accepts exactly eight integers. The server reads it every 2 s and
0.3 s after every change, keeps the bot and human counts itself, and
pushes `vgadm_bot` to panel clients only when something changed.

### BOTS panel

The **BOTS ...** button of the admin menu (MATCH column, hotkey B) opens
`etmain/ui/vg_adminbots.menu`. It takes the admin menu's place on
screen like the FUN panel; BACK or ESC return. It is live only if the
admin's level holds `bot` **and** Omni-bot runs; otherwise it is
greyed, and Enter, a click or the hotkey only say which of the two is
missing.

- **Status:** two lines, refreshed live: bots per team, human players,
  slots; minbots, maxbots, difficulty, team balance, humans vs bots.
- **Add a bot:** team (auto, Axis, Allies) and class (any, soldier ...
  covert ops) selectors and ADD BOT (hotkey A; German BOT HINZUFÜGEN,
  H).
- **Kick:** KICK SELECTED BOT (hotkey K; German G) kicks the player
  selected in the admin menu's list if it is a bot ("The selected
  player is not a bot." otherwise); KICK ALL BOTS (hotkey L; German A)
  sends `!bot kickall`.
- **Settings:** min bots, max bots and difficulty selectors, preset
  from the server's values when the panel opens, each with APPLY; team
  balance ON / OFF; humans vs bots BOTS ON AXIS / BOTS ON ALLIES / OFF.
- **Last results:** the sent line (`> !bot maxbots 6`) and the
  server's replies; the change itself is announced in the chat.

The hotkeys are the `^_`-underlined letters of the labels: ETL
registers them when a menu opens, from the translated text, so German
has its own letters. The buttons only send `!bot ...` with fixed words
and the selector values; the server checks everything again.

## Server banners (v0.16.0)

Rotating messages the server shows by itself: a welcome line, the
website, a key-binding hint, a warmup note. Each banner has its own
position and conditions; the rotation shows one banner every
`vg_banners_interval` seconds (10..3600, default 90), in file order or
at random (`vg_banners_order 0/1`; random never repeats the last one
while there is another candidate). The first banner comes one interval
after the map start. `vg_banners 0` stops the rotation; `!banner test`
still works.

Per banner:

| Field | Values | Meaning |
|-------|--------|---------|
| `position` | `chat`, `center`, `top`, `popup`, `console` | chat line, centre print (`cp`), banner line at the top (`bp`), popup message on the left (`cpm`), console only (never the notify lines; new client command `vgcon` prints with `[skipnotify]`) |
| `text` | up to 200 characters | English text with colour codes and placeholders |
| `text_de` | optional | German text: a player with `cl_lang de` gets it instead |
| `enabled` | `0`/`1` | `0` keeps the banner in the list but out of the rotation |
| `phase` | `any`, `warmup`, `match`, `intermission` | only in this game phase |
| `mode` | `any`, `cup`, `fun` | only with `vg_fun 0` / only with `vg_fun 1` |
| `team` | `any`, `axis`, `allies`, `spectators` | only players of this team get it (sent per player) |
| `minplayers`, `maxplayers` | 0..64, `0` = no limit | players on Axis and Allies |

Placeholders, filled in on the server when the banner is shown:
`{hostname}`, `{map}`, `{nextmap}` (follows `vstr` chains of the map
rotation up to 8 steps; `-` when unknown, e.g. in a campaign),
`{players}`, `{maxplayers}` (`sv_maxclients` minus private slots),
`{version}` (`mod_version`), `{time}` (server time, HH:MM). `{{` gives
a literal `{`; unknown names stay as they are. Inserted values are
cleaned (no quotes or control bytes).

The German text travels in a bilingual `vg_Tr` segment (reserved msgid
`{lang}`, see [docs/I18N.md](I18N.md)): the server does not know the
client's language, so every client gets both texts and cgame picks one
by its latched `cl_lang`. A banner without `text_de` is sent as plain
text.

**Commands** (permission `banner`; every change is written at once and
logged):

| Command | Does |
|---------|------|
| `!banner` / `!banner list` | status line and the numbered list |
| `!banner add <position> <text>` | append a banner |
| `!banner edit <n> <field> <value>` | change one field (`text`, `de`, `position`, `on`, `phase`, `mode`, `team`, `minplayers`, `maxplayers`); `de -` clears the German text |
| `!banner set <n\|new> <on> <pos> <phase> <mode> <team> <min> <max> <text> [<german text>]` | the whole banner in one command (what the BANNERS page sends) |
| `!banner del <n>` | delete |
| `!banner move <n> <up\|down\|new number>` | reorder |
| `!banner test <n>` | show it now regardless of its conditions: to the issuer only, or to everybody from the console |
| `!banner on` / `off` | the rotation (`vg_banners`) |
| `!banner interval <s>` / `order <seq\|random>` | `vg_banners_interval` / `vg_banners_order` |
| `!banner reload` | read the file again (after a hand edit) |

**BANNERS page** of the admin menu (button BANNERS ... or
`/vg_adminmenu banners`, bindable in Options → Controls →
VANGUARDMOD): the list, NEW / MOVE UP / MOVE DOWN / DELETE / TEST, an
edit form with English and German text (each with a colour preview
line), selectors for position, shown, phase, mode, team and min/max
players, SAVE BANNER, interval and order with SET, and a small mock
screen that marks where the chosen position appears. Every button sends
one `!banner` command, so the server checks, rate-limits, writes and
logs exactly as for a typed command; its answer appears under LAST
RESULTS and the list refreshes. Hotkeys N (new), T (test), S (save);
German: N, T, S.

**Storage:** `vg_banners_file` (default `vg_banners.cfg` in the mod
folder of the homepath), a text file in the style of the levels file:

```
# vg_banners 1
[banner]
enabled = 1
position = chat
text = ^7Welcome to {hostname}^7! Map ^3{map}^7, next ^3{nextmap}
text_de = ^7Willkommen auf {hostname}^7! Karte ^3{map}^7, danach ^3{nextmap}
phase = any
mode = any
team = any
minplayers = 0
maxplayers = 0
```

The file is the import/export format at the same time: edit it by hand
(then `!banner reload` or change the map), copy it to another server,
or let the config builder write it. Unknown keys and bad lines are
reported and skipped, a banner without text is dropped, everything else
loads. Writes go through the same safe path as the levels file (see
[Level editor](#level-editor-v0160)). If the file exists but cannot be
read at map start, the mod does not overwrite it (every `!banner`
change answers "NOT saved") until it is fixed and reloaded. At most 32
banners.

Why a text file and not the database: banners must work in every build
(the database is optional), stay editable with any editor, and be the
same file the config builder and the official server packages ship.

## Level editor (v0.16.0)

`!level` and the admin menu's LEVELS page edit `vg_adminlevels.cfg`
from the game. Viewing needs `levlist` (or `leveledit`), editing needs
`leveledit`, the admin list of a level needs `setlevel` (or
`leveledit`).

| Command | Does |
|---------|------|
| `!level list` | levels with admin count, letters and name |
| `!level add <n> <name>` | new level without permissions |
| `!level del <n>` | delete a level |
| `!level name <n> <name>` / `!level greeting <n> <text\|->` | rename / greeting (`[n]` = player name, `[l]` = level name; `-` clears) |
| `!level perms <n> <letters\|->` | set the whole permission set (letters, `-` = none; what the LEVELS page sends) |
| `!level grant <n> <names...>` / `!level revoke <n> <names...>` | add / remove permissions by name |

**Safety rules**, enforced on the server for typed commands and the GUI
alike (`vg_AdminLvl_*` in `g_vg_admin_core.c`, unit-tested):

1. **Rank:** a player edits only levels **below** his own (the console
   edits every level).
2. **Grant:** nobody can give a permission his own level lacks;
   removing is allowed, keeping one he lacks is allowed.
3. **Top level:** the highest level cannot be deleted or lose a
   permission while an admin holds it — not even from the console, so a
   typo cannot lock the owner out (edit the file by hand for that). An
   empty top level (e.g. a level added above the owner's by mistake) is
   not protected and can be removed again.
4. **Level 0** cannot be deleted.
5. **In use:** a level that stored admins hold cannot be deleted; move
   them first (`!setlevel`).

Every change and every refused attempt goes to the admin log with who
did what (`level ok ... args="perms 3: +permban -kick"`, `level denied
... args="del 0: zero"`).

**Safe write** (`vg_Admin_WriteTextFile`, also used by the banners):
the file name is checked, the existing file is opened for appending
first (a read-only file answers "NOT saved, nothing changed: ... is
read-only" and the levels in memory go back to the state before the
edit), the old file is copied to `<name>.YYYYMMDD-HHMM.bak` (one backup
per minute; the engine cannot delete files, so old backups stay until
the owner removes them), and the new content is written to a temporary
file and renamed over the old one. Then everything is reloaded
(`!readconfig` behaviour), so every player gets his new command list at
once. Levels are stored as permission names (`flags`), in the shorter
of a plain list or `* -missing extras`.

**LEVELS page** (button LEVELS ... or `/vg_adminmenu levels`): the
levels with their admin count; for the selected level a check list of
all permissions with readable labels (`[x]` granted, `[ ]` not, `[-]`
the admin cannot grant it), TOGGLE (or double-click) and SAVE
PERMISSIONS (one `!level perms` per save, so the rate limit of 5
commands per 10 s is never in the way), rename and greeting fields, NEW
LEVEL / DELETE LEVEL, and the stored admins of the level (short id,
name, slot or "offline"; 10 per page) with SET LEVEL, which sends
`!setlevel #<shortid> <n>`. Without `leveledit` the page is view-only.
Hotkeys T (toggle), S (save); German U, S.

`!setlevel` accepts `#<shortid>` for stored admins who are offline
(v0.16.0); the change is logged and answered, but not announced.

## In-game admin menu

`/vg_adminmenu` (bind it: `bind F9 vg_adminmenu`) opens the admin menu
for a player the server reports with a level above 0; for everybody else
it prints "You have no admin level on this server". The menu
(`etmain/ui/vg_admin.menu`, code `src/ui/ui_vg_admin.c`) shows:

- **Player list:** slot, name, team, admin level, marks (`M` muted,
  `W<n>` warnings, `B` bot), refreshed on open, after every action and
  with REFRESH. Names and teams come from the public player
  configstrings; level and marks from `vgadm_list`, which the server
  answers only for `listplayers`.
- **Inputs:** framed boxes for reason (kick, ban, mute, warn, report)
  and new name (rename), and a duration selector (10 minutes, 30 minutes,
  1 hour, 1 day, 1 week, permanent; click = next value, right-click =
  previous).
- **Player buttons:** FINGER, KICK, BAN, MUTE CHAT, UNMUTE CHAT, WARN,
  PUT AXIS / ALLIES / SPEC, RENAME, REPORT, INFO PANEL (v0.12.0, opens
  the [admin panel](#admin-panel)), REFRESH, LIST PLAYERS, SHOW BANS,
  FUN ... (v0.13.0, opens the [FUN panel](#fun-panel-v0130)).
- **Last results (v0.12.0):** four rows under the inputs with the
  server's answers to this admin's commands (the same rows as the
  panel's RESULTS tab), so the result of a button is visible without
  the console. Since v0.13.1 a long answer continues on the next row
  instead of being cut at the right edge.
- **Match buttons:** RESTART THIS MAP, LOAD NEXT MAP, LOCK / UNLOCK
  BOTH TEAMS, SHUFFLE TEAMS, SWAP SIDES, CANCEL VOTE, PASS VOTE,
  SPEC 999, BOTS ... (v0.14.0, opens the [BOTS panel](#bots-panel),
  hotkey B), and the MAP LIST of installed maps with CHANGE MAP.
- **Bottom row (v0.16.0):** BANNERS ... and LEVELS ... open the
  [server banners](#server-banners-v0160) and
  [level editor](#level-editor-v0160) pages, next to CLOSE.
- **Permission state (v0.11.1):** a button whose command is not in the
  admin's own `vgadm_perms` list is greyed out; hovering it shows "Not
  allowed at your admin level", clicking it only prints that line.
  Without `map` the map list is replaced by a one-line note. The UI
  keeps one non-archived cvar per button command
  (`ui_vg_admp_<command>` = 1/0, set from the list cgame passes on);
  forging one only re-enables a button the server still refuses.
  REFRESH is always active (`vgadm_list` answers every admin). When the
  admin's level changes while the menu is open, the list is refreshed
  at once.

Every button sends the **same client command** an admin could type,
always with the **slot number** (`!kick 3 reason`, `!ban 3 1d reason`,
`!put 3 r`, `!map oasis`), so permissions, the protection rule, the
rate limit and the log stay in one place on the server; the greying is
only a convenience, the server still answers "no permission" to a
command the level lacks. The menu never
puts a player name into a command (names are chosen by players). Text
typed into the menu is cleaned before it goes into the client's command
buffer (`;`, line breaks, `"`, `\`, `//`), and again on the server.

Labels are English in the menu file; the UI translates every menu text
at load time through the mod's language catalog (`cl_lang`), so the
German menu needs only the catalog entries. A label whose English text
is already an upstream ETLegacy msgid gets upstream's German (our
`assets/locale/de.po` must not repeat it); where that German does not
match the community wording ("KARTEN NEUSTART", "SPERRE TEAMS",
"Stufe", "STUMM"), the label uses its own English ("RESTART THIS MAP",
"LOCK BOTH TEAMS", "Lvl", "MUTE CHAT") so the catalog can say "MAP NEU
STARTEN", "TEAMS SPERREN", "Level", "STUMMSCHALTEN".

Opening: `vg_adminmenu` does what `UI_SetActiveMenu` does for the stock
in-game menus - take the keys (`KEYCATCH_UI`), close open menus, open
`vg_admin` on the modal stack - and, since v0.11.1, also sets the
cursor visible and clears `cl_bypassMouseInput`. Before, the menu kept
the cursor state of the last menu (after a quick-chat, team or class
menu, or on a client that connected directly, no cursor was drawn), so
the mouse looked dead.

Since v0.12.0 the ESC menu has an **ADMIN** entry under EXIT for
players whose `ui_vg_adminlevel` is not 0 (the window grows by one row
and the logo moves down; everybody else sees the stock menu). It runs
`vg_adminmenu`.

### FUN panel (v0.13.0)

The FUN ... button of the admin menu opens a panel
(`etmain/ui/vg_adminfun.menu`) with one button per
[fun command](#fun-commands-v0130): SLAP, FLING, THROW, LAUNCH, PIP,
POP, BURN, LOL (German: OHRFEIGE, SCHLEUDERN, WERFEN, HOCHSCHIESSEN,
FUNKEN, HELM AB, ANZÜNDEN, GRANATENRING). It takes the admin menu's
place on screen; BACK or ESC return to it with the selection kept.

- **Target:** the player selected in the admin menu's list (slot and
  name at the top). The buttons send `!<command> <slot>`.
- **All players:** a tick box shown only while the server has
  `vg_fun_tyranny_all 1`; ticked, the buttons send `!<command> all`.
  Otherwise the line says "Sending to all players is off on this
  server." The UI clears the box when the server turns `all` off.
- **Button state:** a button is live only if the admin's level holds
  that command **and** the server runs `vg_fun 1` + `vg_fun_tyranny 1`.
  Otherwise it is greyed; Enter or a click on it prints which of the two
  is missing. The FUN ... button itself is live only if at least one of
  the eight is; it is greyed on cup servers and for levels without any
  fun command.
- **Last results:** each button writes the sent line (`> !slap 2`);
  on success the command only announces to everybody in the chat, a
  refusal (cooldown, protection rule) appears under it.

The UI learns the server state from `vgadm_fun` (see
[Admin menu protocol](#admin-menu-protocol)); it asks again
(`vgadm_perms`) every time the admin menu or the FUN panel opens, so a
`vg_fun_tyranny` change during the game is picked up without
reconnecting. The cvars are `ui_vg_admf_<command>`, `ui_vg_admf_any`,
`ui_vg_admfunall` (from the server) and `ui_vg_adm_funall` (the tick
box); like every admin menu cvar they only change what is drawn, the
server checks every command again.

**WEAPON WAR and INSANITY rows (v0.14.0).** Below the eight commands:
one button per war mode (PANZER ... PISTOL, OFF; sends `!war <mode>`)
and one per [`!insanity` switch](#weapon-wars-and-insanity-switches-v0140)
(INSTANT SPAWN ... KILLER CAM; a click toggles it, `!insanity <name>
on|off`). The running war mode and every switch that is on have a green
frame. The rows need the permission (`war` / `insanity`) and `vg_fun 1`,
not `vg_fun_tyranny`; otherwise they are greyed and a click says why.
The FUN ... button opens the panel if any of its buttons is usable;
`/vg_adminmenu fun` opens it directly (bindable:
`bind F10 "vg_adminmenu fun"`). The
state comes from `vgadm_war` (sent with `vgadm_fun`, and again to the
admin right after each change, so the frames move at once); cvars
`ui_vg_admw_live`, `ui_vg_admi_live`, `ui_vg_admw_cur`,
`ui_vg_admi_<switch>`.

## Admin panel

Since v0.12.0. Nothing an admin needs should require the console. The
panel (`etmain/ui/vg_adminpanel.menu`, code in `src/ui/ui_vg_admin.c`)
opens with INFO PANEL in the admin menu or `/vg_adminpanel` (bindable)
and has three tabs:

- **RESULTS:** the answers to every admin command of this admin - menu
  buttons and typed ones - newest at the bottom, each answer under a
  `> !command` header, long lines wrapped. Up to 256 rows; CLEAR empties
  it.
- **BANS:** one page (10) of local bans as a table (number, short id,
  time left, name, banned by, reason) with PREVIOUS PAGE, NEXT PAGE,
  RELOAD and UNBAN for the selected row (`!unban <number>`, then the
  page is reloaded). Needs `showbans` (UNBAN: `unban`); without it the
  table says so. WolfGuard bans are not listed (they are not this
  server's to lift).
- **ADMIN CHAT:** incoming admin chat (`/ac`) and player reports
  (`!report`) with the local time, and a field + SEND TO ADMINS to answer with
  `/ac`. A "new: N" marker next to the tabs counts lines that arrived
  while the tab was not open.

Above the tabs, on every tab: a search field (name, part of a name,
slot or `#id`) with FINGER and SEEN (FINGER without a text uses the
player selected in the admin menu), and PLAYER LIST, LEVELS
(`!levlist`), LEVEL INFO (`!levinfo` of the level typed in the search
field, else the admin's own), HELP, ADMIN TEST, TIME. Their answers go
to RESULTS. All buttons follow the level like the admin menu's.

**Console and chat stay unchanged:** the server sends the panel data in
addition to the normal `print`/`chat` output, and only to a client that
announced it understands it (userinfo `cg_vgadmpanel`, a USERINFO cvar
cgame registers); older clients never see an unknown command. Each tab
is its own menuDef, because a permission-aware button already uses its
one `cvarTest`; the shared top part is the `PANELTOP` macro.

## Admin menu protocol

Defined in `src/game/bg_vg_admin_proto.{c,h}` (a `bg_` file: compiled
into qagame and cgame, and into the unit tests).

| Direction | Command | Content |
|-----------|---------|---------|
| server → client | `vgadm_perms <level> [command ...]` | the client's level and the admin commands it may use; sent at every `ClientBegin`, after `!setlevel` (to the target) and after `!readconfig` (to everybody); `vgadm_perms 0` with `vg_admin 0`. cgame passes level and validated names on to the UI as `vgadm_ui_perms` (tab completion, button state) |
| server → client | `vgadm_fun <tyranny> <all>` | v0.13.0, only to admins (level > 0) with a panel client, right after `vgadm_perms`: `tyranny` 1 if the fun commands can run (`vg_fun 1` and `vg_fun_tyranny 1`), `all` 1 if they accept `all` (`vg_fun_tyranny_all 1`); each 0 or 1, anything else counts as 0. cgame passes them on as `vgadm_ui_fun` (FUN panel) |
| server → client | `vgadm_war <funmode> <mode> <bits>` | v0.14.0, same audience and moment as `vgadm_fun`, and to the admin after each `!war` / `!insanity` change: `funmode` 1 with `vg_fun 1`; `mode` the index of the running war mode in the table of `src/game/bg_vg_funwar.c` (0 = off); `bits` bit *i* = `!insanity` switch *i* (table order) is on. cgame range-checks all three (out of range = 0) and passes them on as `vgadm_ui_war` (FUN panel) |
| client → server | `vgadm_perms` | ask for `vgadm_perms` (and `vgadm_fun`) again; sent by cgame at start and by the admin menu / FUN panel when they open; one answer per second |

| server → client | `vgadm_bot <on> <bots> <axis> <allies> <humans> <maxclients> <minbots> <maxbots> <difficulty> <moveskill> <balance> <versus> <ratio>` | v0.14.0, only to admins whose level holds `bot`, with a panel client: right after `vgadm_fun`, and again whenever the state changes. `on` 0 = Omni-bot not running, 1 = running but settings not read yet, 2 = all fields valid; `versus` 0 off, 1/2 = bots on Axis/Allies. 13 integers, each range-checked by `vg_AdmProto_ParseBot` (counts 0..64, min/max -1..64, difficulty -1..6, moveskill 0..4); cgame passes them on as `vgadm_ui_bot` (BOTS panel), the UI checks them again |
| client → server | `vgadm_perms` | ask for `vgadm_perms` (and `vgadm_fun`, `vgadm_bot`) again; sent by cgame at start and by the admin menu / FUN panel when they open; one answer per second |
| client → server | `vgadm_list` | request the player list (permission `listplayers`, one answer per second) |
| server → client | `vgadm_list <first> <slot>:<level>:<shortid>:<marks> ...` | one entry per connected player, 16 per command, `first` = 1 on the first chunk; `-` for no short id / no marks |
| server → client | `vgadm_out <command> "<text>"` | v0.12.0, only to panel clients: the reply to a command THIS client issued, the same chunk (with `vg_Tr` segments, lines split by `\n`) as the `print` it also gets; `<command>` = `[a-z0-9]` name or `-` |
| server → client | `vgadm_chat <kind> "<text>"` | v0.12.0: an admin chat line (`ac`) or report (`report`), with the normal `chat` line, to every admin holding `adminchat` |
| client → server | `vgadm_bans <page>` | v0.12.0: one page of local bans (permission `showbans`, one answer per second, not logged) |
| server → client | `vgadm_bans <page> <pages> <total>` then `vgadm_ban <num> <shortid> <secsleft> "<name>" "<by>" "<reason>"` | header + one command per ban (10 per page); `secsleft` -1 permanent, 0 expired |
| client → server | `vgadm_banners` | v0.16.0: the banner list (permission `banner`, one answer per second); also pushed to the issuer after every `!banner` change |
| server → client | `vgadm_bnrs <on> <interval> <order> <count> <writable>` then `vgadm_bnr <num> <enabled> <pos> <phase> <mode> <team> <min> <max> "<text>" "<text_de>"` | header (5 integers, `vg_AdmProto_ParseBannerHdr`) + one line per banner (8 integers, `vg_AdmProto_ParseBanner`); texts raw (colour codes, placeholders) |
| client → server | `vgadm_levels` | v0.16.0: the levels (permission `levlist` or `leveledit`, two answers per second) |
| server → client | `vgadm_lvls <mylevel> <canedit> 1 <count> <myletters>` then `vgadm_lvl <level> <admins> <letters> "<name>" "<greeting>"` | header + one line per level; letters checked by `vg_AdmProto_ValidLetters` (`[A-Za-z!]`, each once, or `-`) |
| client → server | `vgadm_lvladm <level> <page>` | v0.16.0: stored admins of a level (permission `setlevel` or `leveledit`; two per second, a request inside the limit is kept and served when allowed - the latest one wins) |
| server → client | `vgadm_lvlah <level> <page> <pages> <total>` then `vgadm_lvla <level> <shortid> <slot> "<name>"` | header + up to 10 admins; `slot` -1 = offline |

Trust model: the client is never trusted — `vgadm_perms` only decides
whether the menu opens and what tab-completes; the server checks every
command again. In the other direction cgame copies server data into its
own console (the UI module cannot receive server commands), so every
field is validated strictly (slot 0..63, level digits, short id exactly
8 lower-case hex digits, marks `[A-Z0-9]`, command names `[a-z0-9]`) and
the console text is rebuilt from the validated values: a broken or
hostile server cannot inject a command through it.

The panel texts (v0.12.0) cannot be "rebuilt" - they are free text with
player names and reasons - so they take a different road: cgame checks
every number by range and every name by character class
(`vg_AdmProto_ParseInt`, `vg_AdmProto_ValidSid`,
`vg_AdmProto_ValidCmdName`, `vg_AdmProto_ValidChatKind`), translates
the text into the player's language (`vg_TrDecode`), removes control
bytes and quotes (`vg_AdmProto_CleanText`) and passes it to the UI
**hex-encoded** (`vgadm_ui_out <cmd> <hex>`, `vgadm_ui_chat`,
`vgadm_ui_bans`, `vgadm_ui_ban`). A hex string has no `;`, quote or
line break, so no text can end the console command or start another,
and it arrives byte for byte (colour codes included). The UI decodes
(`vg_AdmProto_HexDecode` refuses odd length, non-hex, NUL and
overlength) and cleans again: anybody can type `vgadm_ui_out x 41` into
his own console, and the worst it does is put a line into his own
panel. All helpers are SDK-free, compiled into qagame, cgame and the
UI, and pinned by `tests/admin` (one block per message type).

## Storage

### Decision: plain text files, not SQLite

When this was decided (v0.11.0), the mod modules were built without
SQLite: in `cmake/ETLBuildMod.cmake` qagame only linked SQLite together
with Lua (`FEATURE_LUASQL`), and using it would have meant compiling and
shipping SQLite into qagame for all seven release platforms — a sizeable
binary and build-matrix change for a data set of a few hundred records.
Since v0.15.0 the release modules do carry SQLite (for XP save, prestige
and skill rating in `vg_progress.db`, see `docs/BUILDING.md`), so the
size argument is gone, but the admin data stays in text files on
purpose: the points below still decide it, and admins edit these files
by hand. The text files win on the points that matter here:

- **Robustness:** a line-based format with sections survives partial
  edits; unknown keys and sections are skipped, a bad record is
  reported and dropped, the rest loads. Writes go to a temporary file
  that is renamed over the database (atomic on POSIX; the engine's
  rename falls back to copy+delete on Windows). At every map start the
  loaded database is also written to `<db>.bak`.
- **Backup and migration:** copying one file is the backup; `diff`
  shows what changed. Files start with a version line
  (`# vg_admindb 1`); the parser ignores unknown keys, so a newer mod
  can add fields without breaking older files, and a format change
  bumps the version.
- **Tooling:** the levels file is meant to be generated by the
  config builder (server-tools) and edited by hand; both are trivial
  with text.
- **v0.15.0 note:** the release modules now do carry SQLite (for XP
  save, prestige and skill rating, in a separate `vg_progress.db`). The
  points above still hold for admin data, so the admin database stays a
  text file.
- **Multi-server sharing (phase 3):** a shared SQLite file on a network
  share is unsafe (file locking over NFS/SMB) and does not reach servers
  on other hosts anyway. Sharing will go through the website backend
  (sync of admins and bans by `guid_sha256`), which works the same for
  any local storage. Two servers on one host must use different
  `fs_homepath`s or different `vg_admindb` names.

### Files

Both live in `fs_homepath/<fs_game>/` (e.g. `~/.etlegacy/vanguard/`).

**Levels file** (`vg_adminlevels`, default `vg_adminlevels.cfg`) —
configuration. The mod only writes it once, with the defaults, when it
is missing.

```ini
# vg_adminlevels 1
[level]
level    = 0
name     = Guest
greeting =
letters  =
flags    = help admintest time
```

**Admin database** (`vg_admindb`, default `vg_admin.db`) — written by
the mod on every change (the name history lazily, see
[Name history](#name-history)); safe to edit by hand while the server
is stopped (or followed by `!readconfig`).

```ini
# vg_admindb 1
[admin]
id      = <64 hex: guid_sha256>
name    = last known name
level   = 5
by      = console
created = 1764933000

[ban]
num     = 1
id      = <64 hex>
name    = name at ban time
reason  = wallhack
by      = AdminName
created = 1764933000
expires = 1765537800      # 0 = permanent

[mute]
id = ... name = ... reason = ... by = ... created = ... expires = ...

[warn]
id = ... name = ... reason = ... by = ... created = ...

[player]                  # phase 2: name history
id    = <64 hex>
first = 1764930000        # first visit
last  = 1764933000        # last visit (connect, map start, disconnect)
alias = newest name       # repeatable, newest first, at most 6
alias = older name
```

Times are Unix seconds (UTC). Limits per file: 32 levels, 1024
admins, 1024 bans, 256 mutes, 1024 warnings, 2048 `[player]` records
of 6 names each; values are sanitised and truncated (names 35, reasons
127 characters). Expired bans, mutes and warnings are pruned on load
and on save. The version line stays `# vg_admindb 1`: phase 1 mods
skip the unknown `[player]` section (but would drop it on their next
save).

## Name history

Phase 2 remembers, per identity (`guid_sha256`), the names a player
used and when he was first and last here. It feeds `!seen`, `!finger`
and the offline `!ban #id`.

- **What is stored:** the hashed id, the first and the last visit, up
  to 6 names (newest first; the oldest falls off). Never an IP, never
  the raw GUID. Bots and clients without a valid `cl_guid` are not
  recorded.
- **When:** at every `ClientBegin` (connect and map start), on a name
  change during the map (checked once per second), and at disconnect
  ("last seen" is the time he left). A name that differs only in color
  codes or case updates the spelling of the existing entry.
- **Saving:** the history changes all the time, so it is not written on
  every change: at most once a minute while it has changes, at map end
  (`G_ShutdownGame`), and with every other database save.
- **Retention:** `vg_admin_historyexpire` (default `90d`): a player not
  seen for that long is dropped at the next map start. `perm` (or `0`)
  keeps everybody; `off` records nothing and removes the stored history
  at the next map start (`!seen` then says so). The table holds 2048
  players; when it is full, the one seen longest ago makes room.
- Bans, mutes, warnings and admin records are not affected by the
  retention; `!finger` shows their names even without history.

## Local bans and WolfGuard bans

Two ban sources, kept strictly apart:

| | Local ban (this system) | WolfGuard ban |
|--|--|--|
| Who decides | an admin on this server | the WolfGuard agent / backend |
| Scope | this server (this database) | global: every server through the signed global ban list (no agent needed), plus agent verdicts where an agent runs |
| Storage | `vg_admin.db` `[ban]` | `wolfguard/banlist.txt` (global list, see `docs/WOLFGUARD.md`) / WolfGuard deny cache / agent |
| Lifted by | `!unban` | the WolfGuard backend only |

Both are checked in `ClientConnect` at the same place, before anything
of the player becomes visible: the local check runs first, then the
WolfGuard gate (`WG_Host_ClientConnect`). The refusal text names its
source ("Banned from this server (local ban #12) ..." vs. the WolfGuard
message), so a player and the support team know where to turn. The
local system never reads or edits WolfGuard data and vice versa. With
`vg_admin 0` local bans are **not** enforced (the whole system is off).

## Logging and privacy

`vg_adminlog` (default `vg_admin.log`, empty = off) gets one line per
admin action, including refused ones:

```
2026-12-05T14:03:11Z kick ok actor="Admin" actor_id=1a2b3c4d level=5 target="Cheater" target_id=9f8e7d6c args="spam"
```

- `level=-1` and `actor_id=console` mark the server console/rcon.
- Identities are the 8-character short id in the log (enough to find
  the full record in the database); never the raw GUID, never IPs.
- Names and arguments are sanitised (quotes, control characters) so a
  crafted name cannot forge log lines.
- Retention: the database prunes expired records itself; the name
  history follows `vg_admin_historyexpire` (see
  [Name history](#name-history)). The log is append-only; rotate it
  with the host's tools (e.g. logrotate, keep 30-90 days) — the manual
  describes this.
- Phase 2: an offline target is logged with its name and short id like
  a connected one (`target_id=1a2b3c4d`, never the full id); `!ac`
  messages and `!report` reasons are logged as `args`.
- `games.log` gets a short `vg_admin:` line per action as well, so
  existing log parsers see admin actions.

## Security

- **Rate limit:** at most 5 commands per 10 seconds per player
  (console unlimited); excess is refused and logged once. Phase 2 adds
  one `!report` per 30 s per player and one `vgadm_list` answer per
  second.
- **No console injection:** commands act through game functions
  (`trap_DropClient`, `SetTeam`, session flags). The few that go through
  the server console use fixed strings (`map_restart 0`, `vstr nextmap`,
  `shuffle_teams`, ...); the only user value that reaches the console is
  the map name of `!map`, which must match `[A-Za-z0-9_-]` and exist as
  `maps/<name>.bsp`. Every user text that is printed to clients
  (reasons, names) is sanitised: `"` -> `'`, `;` -> `,`, `\` -> `/`,
  control characters -> space.
- **File names:** the file cvars are checked (no `..`, no absolute
  path, no `.pk3`/`.so`/`.dll`/`.dylib`/`.exe`, only
  `[A-Za-z0-9_./-]`); a bad value is refused with a warning and the
  default is used.
- **Anti-impersonation:** see [Targeting players](#targeting-players);
  the issuer is always identified by `guid_sha256`, never by name.
- **First admin (bootstrap):** nobody has a level after installation.
  The server owner promotes the first admin from the server console or
  rcon: `vg_admin_setlevel <slot|name> 5` (or `!setlevel` from rcon).
  There is no in-game "claim admin" password.
- **Failure modes:** a missing database is normal (fresh install) and
  is created on the first change. The engine cannot tell "missing" from
  "unreadable", so the guard is on the content: a database file that
  yields parse errors and not a single valid record (wrong
  `vg_admindb`, damaged file) is never overwritten — saving stays
  disabled, with a console message, until the file is fixed and
  `!readconfig` succeeds. Single bad records are dropped and reported;
  the rest loads and is saved normally.

## Cvars

| Cvar | Default | Flags | Meaning |
|------|---------|-------|---------|
| `vg_admin` | `1` | archive | master switch: `0` = no admin commands, no local ban check |
| `vg_adminlevels` | `vg_adminlevels.cfg` | archive | levels file (read at map start / `!readconfig`) |
| `vg_admindb` | `vg_admin.db` | archive | admin database |
| `vg_adminlog` | `vg_admin.log` | archive | admin action log, empty = off |
| `vg_admin_warnexpire` | `1d` | archive | how long a warning counts (duration syntax) |
| `vg_admin_warnlimit` | `0` | archive | warnings until automatic kick, `0` = never |
| `vg_admin_historyexpire` | `90d` | archive | phase 2: how long the name history of a player is kept after his last visit (duration syntax); `perm`/`0` = forever, `off` = no history |
| `vg_banners` | `1` | archive | v0.16.0: banner rotation on/off |
| `vg_banners_interval` | `90` | archive | seconds between two banners (10..3600) |
| `vg_banners_order` | `0` | archive | `0` file order, `1` random (no repeat) |
| `vg_banners_file` | `vg_banners.cfg` | archive | the banners file (same name rules as the other admin files) |

Client-side (phase 2, set by the menu, not archived): `ui_vg_adminlevel`
(the level the server announced, shown in the menu), `ui_vg_adm_reason`,
`ui_vg_adm_duration`, `ui_vg_adm_newname` (the menu's input fields);
v0.16.0: `ui_vg_admban_*` (BANNERS page form) and `ui_vg_admlvl_*`
(LEVELS page fields).

Server commands: `vg_adm <command> [args]` (prefix-less), `!<command>`,
`vg_admin_setlevel <player> <level>`. Client commands: `/!<command>`,
`/ac <text>`, `/vg_adminmenu` (UI), `vgadm_list` (used by the menu).

## Code layout and tests

| File | Content |
|------|---------|
| `src/game/g_vg_admin_core.{c,h}` | SDK-free core: permissions, flags/letters parser, duration parser/formatter, text sanitiser, name cleaning, player matching, protection rule, file-name check, map-name check, tokenizer, database model + text format (parse/write), prune |
| `src/game/g_vg_admin.c` | game glue: cvars, file I/O, chat/console dispatch, rate limit, connect check, greeting, mute expiry, log, core commands |
| `src/game/g_vg_admin_cmds.c` | moderation and match commands; phase 2: `!finger`, `!seen`, `!ac`, `!report`, offline `!ban` |
| `src/game/g_vg_admin_bot.c` | v0.14.0: `!bot` (Omni-bot control): command, Omni-bot state cache, `vgadm_bot`; the Omni-bot side (`Bot_Vg_Loaded`, `Bot_Vg_QueryState`) is in `src/game/etbot/g_etbot_interface.cpp` |
| `src/game/bg_vg_admin_proto.{c,h}` | phase 2: admin menu wire protocol (format + validators), shared by qagame and cgame |
| `src/cgame/cg_vg_admin.{c,h}` | phase 2: receives `vgadm_perms`/`vgadm_list`, registers `!commands` for tab completion, completes player names, hands validated data to the UI |
| `src/ui/ui_vg_admin.{c,h}`, `etmain/ui/vg_admin.menu`, `etmain/ui/vg_adminpanel.menu`, `etmain/ui/vg_adminfun.menu` | phase 2: the in-game admin menu (`/vg_adminmenu`, feeders `FEEDER_VG_ADMINPLAYERS`/`FEEDER_VG_ADMINMAPS`, `uiScript vgAdmin <action>`); v0.12.0: the admin panel (`/vg_adminpanel`, feeders `FEEDER_VG_ADMINOUT`/`FEEDER_VG_ADMINCHAT`/`FEEDER_VG_ADMINBANS`), the ESC-menu ADMIN entry (`etmain/ui/ingame_main.menu`); v0.13.0: the FUN panel (`vgadm_ui_fun`, `uiScript vgAdmin funopen / fun <command> / fundenied`); v0.14.0: the BOTS panel (`etmain/ui/vg_adminbots.menu`, `vgadm_ui_bot`, `uiScript vgAdmin botsopen / bot <action> / botsdenied`) |
| `src/game/g_vg_banner_core.{c,h}` | v0.16.0: SDK-free banner core: names, text cleaning, placeholders, nextmap walk, conditions, rotation, edit operations, file format |
| `src/game/g_vg_banner.c` | v0.16.0: banner glue: cvars, load/save, rotation in `vg_Admin_Frame`, sending per position and language, `!banner`, `vgadm_bnrs`/`vgadm_bnr` |
| `src/game/g_vg_admin_levels.c` | v0.16.0: `!level` (level editor glue: backup/restore, safe write, reload, log), the paced GUI list sender (`vg_AdminGui_Frame`: banners, levels, admins of a level, 4 lines per frame) |
| `src/ui/ui_vg_admin_pages.c`, `etmain/ui/vg_adminbanners.menu`, `etmain/ui/vg_adminlevels.menu` | v0.16.0: BANNERS and LEVELS pages (feeders `FEEDER_VG_ADMBANNERS`, `FEEDER_VG_ADMLEVELS`, `FEEDER_VG_ADMLVLPERMS`, `FEEDER_VG_ADMLVLADMINS`; `uiScript vgAdmin bnr... / lvl...`); the UI's copy of the permission table is checked against the core by `tests/admin/test_permtable.py` |
| `tests/banners/` | v0.16.0: unit tests of the banner core and the bilingual `vg_Tr` segment (`run_tests.sh`, C90, in CI) |
| `tests/admin/` | unit tests of the core and the protocol (`run_tests.sh`, C90 `-pedantic -Werror`, like `tests/vg_link`; in CI) and the headless smoke test (`smoke.sh <etlded> <qagame.so> <mod-dir> <etmain>`: own `etlded` on port 27993 with a throw-away homepath, Omni-bots, a seeded name history, every phase 1 and phase 2 command and `!bot` over rcon; run by hand) |

What the smoke test cannot cover headless: commands issued by a real
player (chat and `/!cmd`, permission refusals, rate limit, greeting) and
a local ban of a real `cl_guid` at connect — bots have no identity. The
decisions behind those paths are in the core and unit-tested; the
player-side glue still needs a manual check with a real client before
the release (checklist: `!help` as level 0 shows only help/admintest/
time; `!kick` as level 0 is refused and logged as `denied`; six fast
commands trigger the rate limit; `!ban <you> 1m` from a second admin
refuses the reconnect with "local ban #N" until it expires; `!mute`
survives a reconnect). Phase 2 adds, for a real client: `/vg_adminmenu`
as level 0 prints the refusal, as admin opens the menu with levels and
marks filled in; each button acts on the selected slot; `/!k<Tab>`
completes; `/ac hi` reaches a second admin; `!report` from a level 0
player reaches the admins; `!seen`/`!finger` show the real player's
history after a reconnect with another name.

Like `/vg_link`, the core is split from the glue so CI can test it
without building the game.

## GUI plan

a. **In-game admin menu** — done in phase 2, see
   [In-game admin menu](#in-game-admin-menu).
b. **Config builder** (server-tools): edit levels (name, greeting,
   permission checkboxes from the table above) and write
   `vg_adminlevels.cfg`; set the cvars. Since v0.16.0 levels and
   banners can also be edited in the game (LEVELS / BANNERS pages).
c. **Website remote admin** (later): manage admins and bans by
   `guid_sha256`/linked account on vanguardmod.com; needs an agent or
   backend channel to the server (same transport question as
   WolfGuard), so it waits for that.

## Phase 3

Done in phase 2: `!finger`, name/alias history and `!seen`, admin chat
(`!ac`, `/ac`), `!report`, offline ban by id, the in-game admin menu
and `/!` tab completion. Still open:

- multi-server shared database through the website backend
- website remote admin (manage admins and bans per linked account)
- optional salted IP hash for evasion checks (privacy review first)
- `!rename` lock, `!nextmap` preview, per-user permission overrides
- offline `!mute` by id (offline `!setlevel #id` came in v0.16.0)

(Per-permission buttons came in v0.11.1, the console-free admin panel
and the ESC-menu entry in v0.12.0.)

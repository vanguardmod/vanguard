# VanguardMod admin system — design

Owner decision (2026-12-05): VanguardMod gets its **own** admin system,
built into the game module (qagame). No Lua suite: release builds are
configured with `FEATURE_LUA=OFF`, and an admin system is too central to
depend on an optional scripting layer. A GUI comes later, on top of the
same commands (see [GUI plan](#gui-plan)).

This document is the design reference. The user-facing description is
chapter 3 ("Server Admin") of the manual
([vanguardmod/docs](https://github.com/vanguardmod/docs)).

Clean-room note: the design and code are VanguardMod's own. Command
names (`!kick`, `!ban`, `!setlevel`, `!put`, ...) and the idea of
numbered levels with permission letters follow the public documentation
of the "shrubbot" family of admin systems, because ET admins know them.
No code from closed mods is used; the permission letters are
VanguardMod's own and do **not** match any other mod one to one.

## Contents

- [Overview](#overview)
- [Identity](#identity)
- [Levels and permissions](#levels-and-permissions)
- [Issuing commands](#issuing-commands)
- [Targeting players](#targeting-players)
- [Commands (phase 1)](#commands-phase-1)
- [Storage](#storage)
- [Local bans and WolfGuard bans](#local-bans-and-wolfguard-bans)
- [Logging and privacy](#logging-and-privacy)
- [Security](#security)
- [Cvars](#cvars)
- [Code layout and tests](#code-layout-and-tests)
- [GUI plan](#gui-plan)
- [Phase 2](#phase-2)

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
- Website accounts (phase 2): `/vg_link` already ties `guid_sha256` to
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
| `immune` | `!` | cannot be targeted by anyone but the console |

Two keys hold the permissions of a level; both are optional and they
add up:

- `letters = ahtik` — one character per permission, as admins of
  letter-based systems are used to. `*` inside the string grants
  everything except `immune`; after a `-`, the following letters are
  removed (`*-sG`).
- `flags = help kick ban` — permission **names**, space-separated,
  read left to right after `letters`: a name grants it, `*` grants
  everything except `immune`, `-name` removes (`* -setlevel`).

Why two keys and not letters mixed into `flags`: a misspelt name such
as `kik` consists only of valid letters (k, i) and would silently grant
the wrong permissions. Keeping letters in their own key makes every
token unambiguous. `immune` is never part of `*`, so a broad grant
cannot make a level untouchable by accident.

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
| 0 | Guest | `help admintest time` |
| 1 | Regular | + `listplayers` |
| 2 | Moderator | + `kick mute warn put spec999 showbans` |
| 3 | Admin | + `ban unban lock shuffle swap restart map nextmap cancelvote passvote rename levlist` |
| 4 | Senior Admin | `*` (everything but `immune`) |
| 5 | Server Owner | `* immune` |

An admin record whose level is not defined in the levels file keeps
its number (protection still works) but has no permissions; the load
reports it.

## Issuing commands

| Source | Syntax | Rights |
|--------|--------|--------|
| Chat (say, team, fireteam) | `!kick foo spam` | the player's level |
| Client console | `/!kick foo spam` | the player's level |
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
- Tab completion: the server cannot extend the client's completion
  without a client-side change. Phase 2 (with the in-game menu) sends
  the allowed command list to cgame so `/!` completes; phase 1 relies
  on `!help`.

## Targeting players

A target argument is resolved in this order:

1. **Slot number** — all digits (`!kick 3`). Exact and unambiguous.
2. **Short id** — `#` + at least 4 hex characters of `guid_sha256`
   (`!ban #1a2b3c4d 1d`).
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
| `!put` | `<player> <r\|b\|s>` | move to axis / allies / spectators |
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

Warnings expire after `vg_admin_warnexpire`; with `vg_admin_warnlimit`
> 0, reaching the limit kicks the player automatically.

Skipped on purpose: joke commands (`!slap`, `!lol`, `!gib`, ...).

## Storage

### Decision: plain text files, not SQLite

SQLite is bundled in the tree (`FEATURE_DBMS`), but the mod modules are
built without it: in `cmake/ETLBuildMod.cmake` qagame only links SQLite
together with Lua (`FEATURE_LUASQL`). Using it would mean compiling and
shipping SQLite into qagame for all seven release platforms (including
the cross builds) — a sizeable binary and build-matrix change for a
data set of a few hundred records. The text files win on the points
that matter here:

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
- **Multi-server sharing (phase 2):** a shared SQLite file on a network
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
the mod on every change; safe to edit by hand while the server is
stopped (or followed by `!readconfig`).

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
```

Times are Unix seconds (UTC). Limits per file: 32 levels, 1024
admins, 1024 bans, 256 mutes, 1024 warnings; values are sanitised and
truncated (names 35, reasons 127 characters). Expired bans, mutes and
warnings are pruned on load and on save.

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
- Retention: the database prunes expired records itself. The log is
  append-only; rotate it with the host's tools (e.g. logrotate, keep
  30-90 days) — the manual describes this.
- `games.log` gets a short `vg_admin:` line per action as well, so
  existing log parsers see admin actions.

## Security

- **Rate limit:** at most 5 commands per 10 seconds per player
  (console unlimited); excess is refused and logged once.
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

Server commands: `vg_adm <command> [args]` (prefix-less), `!<command>`,
`vg_admin_setlevel <player> <level>`.

## Code layout and tests

| File | Content |
|------|---------|
| `src/game/g_vg_admin_core.{c,h}` | SDK-free core: permissions, flags/letters parser, duration parser/formatter, text sanitiser, name cleaning, player matching, protection rule, file-name check, map-name check, tokenizer, database model + text format (parse/write), prune |
| `src/game/g_vg_admin.c` | game glue: cvars, file I/O, chat/console dispatch, rate limit, connect check, greeting, mute expiry, log, core commands |
| `src/game/g_vg_admin_cmds.c` | moderation and match commands |
| `tests/admin/` | unit tests of the core (`run_tests.sh`, C90 `-pedantic -Werror`, like `tests/vg_link`; in CI) and the headless smoke test (`smoke.sh <etlded> <qagame.so> <mod-dir> <etmain>`: own `etlded` on port 27992 with a throw-away homepath, Omni-bots, every phase 1 command over rcon; run by hand) |

What the smoke test cannot cover headless: commands issued by a real
player (chat and `/!cmd`, permission refusals, rate limit, greeting) and
a local ban of a real `cl_guid` at connect — bots have no identity. The
decisions behind those paths are in the core and unit-tested; the
player-side glue still needs a manual check with a real client before
the release (checklist: `!help` as level 0 shows only help/admintest/
time; `!kick` as level 0 is refused and logged as `denied`; six fast
commands trigger the rate limit; `!ban <you> 1m` from a second admin
refuses the reconnect with "local ban #N" until it expires; `!mute`
survives a reconnect).

Like `/vg_link`, the core is split from the glue so CI can test it
without building the game.

## GUI plan

a. **In-game admin menu** (phase 2): a cgame/ui menu that lists the
   players (from `!listplayers`-like data the server sends to admins
   only) with buttons kick / ban (duration picker) / mute / put / warn.
   The buttons send the **same** `!commands` as client commands
   (`/!kick 3 reason`), so permissions, protection and logging stay in
   one place. Phase 1 groundwork: every command already accepts slot
   numbers and the client-console form `/!cmd`, which is all a menu
   needs to send.
b. **Config builder** (server-tools): edit levels (name, greeting,
   permission checkboxes from the table above) and write
   `vg_adminlevels.cfg`; set the cvars.
c. **Website remote admin** (later): manage admins and bans by
   `guid_sha256`/linked account on vanguardmod.com; needs an agent or
   backend channel to the server (same transport question as
   WolfGuard), so it waits for that.

## Phase 2

- `!finger`-like details (level, first/last seen, aliases, warnings)
- name/alias history per `guid_sha256`, `!seen`
- admin chat (`/ac`, `!ac`), `!report` for players
- offline ban by id (`!ban #<full hash>`, from the log or website)
- multi-server shared database through the website backend
- website remote admin, in-game admin menu, `/!` tab completion
- optional salted IP hash for evasion checks (privacy review first)
- `!rename` lock, `!nextmap` preview, per-user permission overrides

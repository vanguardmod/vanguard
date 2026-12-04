# WolfGuard telemetry format (JSON Lines)

The WolfGuard telemetry collector (`src/game/wolfguard/wg_telemetry.c`,
DESIGN.md task P1.3) records what players do on a server so that aim,
trigger and timing behaviour can be analysed offline (P1.4) and later by
the WolfGuard agent. It collects signals only; nothing in the mod judges
them.

## Switching it on

| Cvar | Default | Values |
|------|---------|--------|
| `wg_telemetry` | `0` | `0` off · `1` events + per-second aim summaries · `2` like 1 plus every usercmd |

- Not archived (`CVAR_ARCHIVE` is not set): put it into `server.cfg` if
  a server should record permanently.
- Takes effect within one second, also mid-map. Switching to `0` writes
  the footer and closes the file.
- With `0` no file is opened and the hooks return immediately; server
  behaviour and CPU use are unchanged.
- `wg_status` shows the level, the number of lines written, dropped
  records and the current file.

Rough volume per player: level 1 about 1–2 lines per second plus one
line per shot and hit; level 2 adds one line per usercmd (about 125 per
second at `com_maxfps 125`, ~10 KB/s).

## Files

    <fs_homepath>/<fs_game>/wolfguard/telemetry/YYYYMMDD-HHMMSS_<map>.jsonl

One file per map load (map change and `map_restart` start a new file).
The timestamp is the server's local wall-clock time at opening. Each
line is one complete JSON object; files are UTF-8 (all non-ASCII bytes
are escaped, see below).

Writing: records are buffered in memory and appended once per second
(earlier if the buffer is a quarter full), so a crash loses at most
about one second. If the buffer ever overflows, records are dropped,
never reordered; the count is in the footer and in `wg_status`.

## Common fields

| Field | Meaning |
|-------|---------|
| `type` | record type (below) |
| `t` | `level.time` in ms (game clock of this map; stops while the match is paused) |
| `c` | client slot number 0–63 (slots are reused; use `begin` to see who is in a slot) |

Angles are in degrees: `p` = pitch (negative = looking up), `y` = yaw
(-180..180). Strings (map name) are written byte for byte, with
`"` `\` escaped and every control character and every byte ≥ 0x7f
written as `\u00XX`. Decoding with any JSON parser therefore gives the
original bytes as Latin-1 characters.

## Privacy (owner decision D9)

The files contain **no IP addresses, no player names and no raw
`cl_guid`**. A player is identified only by the client slot `c` and,
on `begin`/`present` lines, by `guid_hash`:

    guid_hash = first 16 hex chars (lowercase) of HMAC-SHA1(key = wg_telemetry_salt, message = cl_guid)

- `wg_telemetry_salt` is a per-server secret (`CVAR_ARCHIVE`; a
  dedicated server saves it in `etconfig_server.cfg` in
  `fs_homepath/<fs_game>/`). If it is empty at map start the server
  generates a random 32-hex value and logs only
  `WolfGuard: generated a new telemetry salt (wg_telemetry_salt, archived)`;
  the value itself is never printed, written to telemetry or put in
  serverinfo. An admin may set an own value in `server.cfg`.
- Same GUID → same hash on one server, as long as the salt is kept, so
  a player can be followed across sessions and maps. Different servers
  have different salts, so their files cannot be joined on the hash.
- Changing or deleting the salt starts a new pseudonym space; old and
  new hashes no longer match.
- **Containers, game panels, any setup where `fs_homepath` is not
  persistent:** the archived value is lost on every restart, a new salt
  is generated and all pseudonyms change (players can then no longer be
  followed across restarts). On such hosts set a fixed value in
  `server.cfg`, e.g. `set wg_telemetry_salt "<32 random hex chars>"`
  (`openssl rand -hex 16`), and keep that file private.
- The same pseudonym appears in the `WolfGuard: check=...` lines of
  `games.log` (`guid_hash=`), so findings can be matched with telemetry.
- Clients without a GUID (bots) get an empty `guid_hash`.
- HMAC-SHA1 is used because SHA-1 is the hash already linked into
  qagame; as a keyed pseudonym function it is unaffected by SHA-1
  collision attacks.

## Record types

### `header` — first line of every file

| Field | Meaning |
|-------|---------|
| `format` | format version, currently `2` (v0.8.0; `1` was a pre-release with raw GUIDs and names); bumped only for incompatible changes (new fields can appear without a bump) |
| `mod` | VanguardMod build version |
| `map` | map name |
| `level` | `wg_telemetry` value when the file was opened |
| `sv_fps` | server frame rate |
| `start` | local wall-clock time of opening, `YYYY-MM-DDTHH:MM:SS` |

### `begin` — player entered the game

Written at the end of `ClientBegin`: on joining, after every team
change and after a map change.

| Field | Meaning |
|-------|---------|
| `guid_hash` | salted pseudonym of `cl_guid` (16 hex characters, see Privacy; `cl_guid` is self-chosen by the client, so this is not proof of identity either) |
| `bot` | `1` for Omni-bot clients |
| `team` | 0 free, 1 axis, 2 allies, 3 spectator |

### `present` — player already in the game when the file was opened

Same fields as `begin`. Written right after the header for every
connected player, so slots can be mapped to GUID hashes even when telemetry
was switched on mid-map.

### `userinfo` — validated userinfo change

| Field | Meaning |
|-------|---------|
| `rate` | `rate` userinfo value |
| `snaps` | `snaps` userinfo value |

Name, GUID and IP address in the userinfo are never written (D9).

### `disconnect`

Only `t` and `c`.

### `aim` — per-player summary, about once per second

Emitted for every player that sent commands, after ~1 s of level time
(and when the round ends or the player leaves). Covers the commands
since the previous `aim` line of that player.

| Field | Meaning |
|-------|---------|
| `n` | number of usercmds |
| `ms_min`, `ms_max` | smallest / largest per-command `msec` (difference of consecutive client `serverTime` values) |
| `lead_min`, `lead_max` | smallest / largest `serverTime - level.time` at arrival (how far the client's clock runs ahead of / behind the server) |
| `yaw_sum`, `pitch_sum` | total absolute view movement in degrees |
| `turn_max` | largest single-command turn, `|Δyaw| + |Δpitch|` in degrees |

### `cmd` — one usercmd (level 2 only)

Taken in `ClientThink` exactly as received, before antiwarp and the
server's `serverTime` clamp.

| Field | Meaning |
|-------|---------|
| `st` | client `serverTime` of the command |
| `ms` | `st` minus the previous command's `st` (0 for the first command after connect) |
| `p`, `y` | view angles (raw command angles + server delta angles) |
| `b`, `wb` | `buttons` / `wbuttons` bit fields |
| `w` | selected weapon number |
| `f`, `r`, `u` | forward / right / up move, -128..127 |

### `fire` — a shot

Written in `FireWeapon` right before the weapon's fire function.

| Field | Meaning |
|-------|---------|
| `w` | weapon number |
| `p`, `y` | view angles at the moment of the shot |

### `hit` — player hit another player

Written in `G_DamageExt` after hit-region classification. Self-damage,
world damage and hits on non-player entities are not recorded.

| Field | Meaning |
|-------|---------|
| `a` | attacker slot |
| `v` | victim slot |
| `mod` | means of death number (`meansOfDeath_t`) |
| `dmg` | damage after region multipliers |
| `hr` | hit region: 0 head, 1 arms, 2 body, 3 legs, 4 unclassified (splash etc.) |
| `dist` | attacker origin to victim origin in game units, at the antilag-rewound position |
| `vis` | line of sight from the attacker's eyes to the victim's eyes or origin through world geometry: `1` visible, `0` blocked, `-1` unknown |

Fun mode note: with `vg_fun 1` and `vg_fun_throwknives 1` a knife
`hit` (`mod` = `MOD_KNIFE` / `MOD_KNIFE_KABAR`) can come from a thrown
knife, so its `dist` can be far beyond melee range. Every throw writes
a `fire` record with the knife weapon (`w` 1 or 48) first, taken at
the thrower's eye position and view angles. The open `wg_checks` only
look at usercmds and are not affected (the throw is a client command,
not a button).

### `flag` — a usercmd plausibility check fired

Written when `wg_checks` logs a finding (rate-limited like the log line,
see `docs/WOLFGUARD.md`).

| Field | Meaning |
|-------|---------|
| `check` | `clock_ahead`, `clock_drift`, `msec_spikes`, `turn_rate` or `fire_periodic` |
| `value` | measured value |
| `limit` | threshold it was compared with |

### `round_end`

Intermission started. Only `t`.

### `level` — `wg_telemetry` changed between 1 and 2

Written when the level changes while the file stays open, so readers
know from which `t` on `cmd` lines are (or are no longer) written. The
header's `level` is the value at opening. Switching to `0` closes the
file instead (footer).

| Field | Meaning |
|-------|---------|
| `level` | new level (`1` or `2`) |
| `prev` | level before the change |

Readers should ignore record types they do not know; new types are
added without a format bump (like new fields).

### `footer` — last line when the file is closed cleanly

| Field | Meaning |
|-------|---------|
| `lines` | lines in the file including this one |
| `dropped` | records lost to a full buffer |

A file without a footer was not closed cleanly (crash or kill), or is
still being written — the last line of a file that is still open may be
incomplete.

## Reading example

    import json
    with open(path, encoding="utf-8") as f:
        for line in f:
            rec = json.loads(line)
            if rec["type"] == "hit":
                print(rec["a"], rec["v"], rec["hr"], rec["dist"], rec["vis"])


---

**Copyright Notice**

Copyright (c) 2026 wahke <info@wahke.lu> (https://wahke.lu)  
Copyright (c) 2026 VanguardMod Project Contributors

Licensed under GPL-3.0-or-later. Part of VanguardMod project.
Built on ETLegacy (https://www.etlegacy.com).

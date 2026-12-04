# WolfGuard bridge protocol (version 1)

The bridge connects the game server's `qagame` module to a separate
**WolfGuard agent** process on the same machine. `qagame` sends game
events to the agent; the agent can send verdicts and a few control
messages back. This document is the complete, public specification of
that connection. Anything that implements it can be the agent: the
official WolfGuard agent is one such program, the open test agent
[`tools/wg_test_agent.py`](../tools/wg_test_agent.py) is another.

The mod side is open source and lives in `src/game/wolfguard/`:

| File | Role |
|------|------|
| `wg_bridge.c` | the bridge provider (connection state, events, verdict validation, deny cache use) |
| `wg_denycache.c/.h` | the deny cache: table, entry syntax, file (§7.2) |
| `wg_messages.c/.h` | the texts a player sees and their input checks (shared with the game host) |
| `wg_bridge_proto.c/.h` | framing and key/value encoding (this document in code) |
| `wg_bridge_io.c/.h` | Unix socket / named pipe, peer check, random bytes, secret file |
| `wg_sha256.c/.h` | SHA-256 and HMAC-SHA-256 (FIPS 180-4, RFC 2104) |

Design goals, in order: never slow down or stop the game; never let a
local attacker inject verdicts; stay simple enough to implement in any
language in an afternoon.

## 1. Configuration

| Cvar | Default | Meaning |
|------|---------|---------|
| `wg_bridge` | `""` | Unix socket path (Linux, macOS) or pipe name (Windows, e.g. `\\.\pipe\wolfguard`). **Empty = bridge off.** |
| `wg_bridge_secret` | `""` | Path of the secret file. Empty = `bridge.secret` in the socket's directory; on Windows `%ProgramData%\WolfGuard\bridge\bridge.secret`. |

Both are `CVAR_INIT`: they can only be set on the server command line
(`+set wg_bridge /run/wolfguard/wg.sock`) or in a config executed
before the first map loads. They cannot be changed over rcon, so an
rcon user cannot point the bridge at a fake agent. Both hold paths
only; the secret itself never appears in a cvar or a log line.

With `wg_bridge ""` the bridge is completely inert: no socket, no log
line, the per-usercmd hooks are not even installed. The startup banner
says `Provider: bridge off (no enforcement)`.

Recommended layout (Linux), set up by the agent:

```
/run/wolfguard/            owner: agent user, group wolfguard, mode 0750
/run/wolfguard/wg.sock     the listening socket, mode 0660
/run/wolfguard/bridge.secret   mode 0640, group wolfguard
```

The game server's user is a member of group `wolfguard`. This
directory is separate from the agent's private state directory (API
key, signing key), which the game server user must never be able to
read.

## 2. Roles and connection lifecycle

- The **agent listens**, `qagame` connects. One agent may serve several
  game servers on the same host.
- ETLegacy reloads the `qagame` library on every map change and
  `map_restart`. The bridge therefore opens **one connection per map**:
  it connects while the map loads, sends `server` and a snapshot of the
  connected players, and sends `map_end` before the module unloads.
  Players keep their **session id** across map changes (see §6), so the
  agent can join consecutive connections.
- A missing or lost agent is retried with exponential backoff: 1, 2, 4,
  … up to 30 seconds. After an authenticated session ends, the first
  retry comes after 1 second (an agent restart is the usual cause).
- The game never waits for the agent. All I/O is non-blocking; if the
  agent is absent, slow or broken, the server plays on exactly as
  without a bridge (fail-open).

## 3. Authentication

Two independent layers. Both must pass before any game event is sent.

### 3.1 Operating-system peer check (done by the mod)

- **Linux:** `SO_PEERCRED` on the connected socket gives the agent's
  uid. It must equal the **owner uid of the directory that holds the
  socket**. No extra setting is needed: the agent creates that
  directory.
- **macOS:** the same rule with `getpeereid()`.
- **Windows:** `GetNamedPipeServerProcessId` gives the pipe server's
  process; the account of that process must own the **directory of the
  secret file**. (A service running as LocalSystem is accepted when the
  directory owner is the Administrators group, which is what Windows
  assigns to files created by such a service.) The pipe is opened with
  identification-only impersonation rights.

A refused peer is logged once per map load:
`WolfGuard: [warn] bridge: refused peer: peer uid 1001 is not the bridge directory owner uid 998`.

The agent should do the same in the other direction and accept only
the game server's uid(s) (the test agent has `--allow-uid`).

### 3.2 Shared secret and mutual challenge

The agent writes a **fresh secret at every start**: 32 random bytes,
stored as exactly **64 hexadecimal characters** (an optional trailing
newline or whitespace is ignored). The mod reads the file anew on every
connection attempt, so a restarted agent is accepted without
restarting the game server. If the file is readable by every local
user, the mod logs a warning (anyone who can read it could pose as the
agent).

Handshake (frame types in §5):

```
agent                                       qagame
  |  <-------------- connect ----------------  |
  |                                            |  peer check (3.1)
  |  HELLO  proto, nonce_a, agent  ----------> |
  |                                            |  read secret file
  |  <---------- AUTH  proto, nonce_m, mac_m   |
  |  verify mac_m                              |
  |  AUTH_OK  mac_a  -----------------------> |  verify mac_a
  |                 (events flow)              |
```

- `nonce_a`, `nonce_m`: 32 random bytes each, sent as 64 hex chars.
- `mac_m = HMAC-SHA-256(key, "WGB1 mod->agent" || nonce_a || nonce_m)`
- `mac_a = HMAC-SHA-256(key, "WGB1 agent->mod" || nonce_a || nonce_m)`
- `key` = the 32 bytes decoded from the secret file. The labels are the
  ASCII bytes shown, without a terminator; `||` is concatenation of the
  raw bytes (not the hex text). MACs are sent as 64 hex chars and
  compared in constant time.
- A wrong MAC ends the connection on either side; the refusing side
  should send `ERROR` first. The mod logs each distinct failure once
  (`agent refused the connection: bad mac`, `agent failed
  authentication (wrong bridge secret?)`).
- `HELLO` must arrive within 5 s of connecting and `AUTH_OK` within
  5 s of `AUTH`, otherwise the mod closes and retries later.
- After the handshake the stream is trusted for its lifetime; there is
  no per-message MAC (a local stream socket or pipe cannot be injected
  into by a third process).

**Version negotiation:** `HELLO.proto` is the highest version the agent
speaks; the mod answers with the version it will use (the lower of the
two) in `AUTH.proto`. This document is version 1.

Threat summary: another local user can neither connect as the agent
(peer check, cannot read the secret) nor squat the socket path (peer
check, and cannot produce `mac_a`). Whoever can read the secret file is
the agent's user, the game server's user or root — they control the
server anyway.

## 4. Byte layout

### 4.1 Frame

```
offset  size  field
0       4     length   payload length in bytes, unsigned, big-endian
4       2     type     frame type, unsigned, big-endian
6       n     payload  `length` bytes
```

### 4.2 Payload

Zero or more lines, each `key=value` followed by `\n` (0x0A):

- **key:** 1–32 characters from `a-z`, `0-9`, `_`.
- **value:** printable ASCII (0x20–0x7E), no CR/LF, at most 1024 bytes.
  A trailing `\r` is tolerated and removed by the mod. Senders replace
  any other byte with `?`.
- A key may occur more than once (lists, e.g. `cmd_slot`, `entry`).
- Numbers are decimal; negative numbers have a leading `-`. Fractions
  use a dot and a fixed number of decimals, never an exponent.
- An empty value is allowed (`detail=`).

Example (`act`, type 0x41): `00 00 00 3a 00 41` followed by

```
id=t1
slot=3
sid=5e1c0a77
tier=KICK
reason=admin decision
```

### 4.3 Limits and robustness rules

| Limit | Value |
|-------|-------|
| Frame (header + payload) | 65536 bytes |
| Key | 32 bytes |
| Value | 1024 bytes |
| Frames processed by the mod per server frame | 64 |
| Bytes read by the mod per server frame | 64 KiB |
| Bytes written by the mod per server frame | 32 KiB |
| Mod outgoing queue | 256 KiB |

Both sides: a length above the frame limit is a protocol violation —
close at once, do not wait for the bytes. Unknown frame types are
ignored (except during the handshake), unknown keys are ignored,
malformed lines are skipped. Every value a receiver uses must be
validated (range, format) before use.

## 5. Frame types

| Type | Name | Direction |
|------|------|-----------|
| 0x01 | `hello` | agent → mod |
| 0x02 | `auth` | mod → agent |
| 0x03 | `auth_ok` | agent → mod |
| 0x04 | `error` | both (`reason=`), sender closes afterwards |
| 0x05 / 0x06 | `ping` / `pong` | both; `pong` answers `ping`, no fields |
| 0x10–0x1f | events | mod → agent (§6) |
| 0x40–0x45 | requests | agent → mod (§7) |

Handshake fields:

| Frame | Fields |
|-------|--------|
| `hello` | `proto`, `nonce`, `agent` (free-form name/version) |
| `auth` | `proto`, `nonce`, `mac`, `mod` (`vanguard`), `mod_version` |
| `auth_ok` | `mac` |

## 6. Events (mod → agent)

Common fields: `slot` (client number 0–63), `sid` (session id, see
below), `t` (game time in ms, `level.time`).

**Session id:** a short hex token per player connection. It is new
whenever a player really connects to a slot and stays the same when the
player is carried over to the next map. A verdict must name both slot
and session id; the mod ignores a verdict whose session id is not the
slot's current one (the player left, someone else may have the slot).

**Privacy:** no event contains a player name, an IP address or the raw
`cl_guid`. A player's identity is `guid_sha256` = SHA-256 of the
`cl_guid` string exactly as the client sent it, as 64 lowercase hex
characters (`-` when the client has none, e.g. bots). This is the same
key the WolfGuard ban list uses.

Always sent once connected:

| Type | Name | Fields |
|------|------|--------|
| 0x10 | `server` | `proto`, `t`, `map`, `net_port`, `maxclients`, `netcode` (`public`/`cup`/`custom`), `mode` (`cup-orthodox`/`fun-public`), `mod_version`, `integrity` (the `wg_integrity` serverinfo value), `game`, `module` (absolute path of the loaded qagame library, for hashing) |
| 0x11 | `client_connect` | `slot`, `sid`, `guid_sha256`, `first_time` (0 = carried over from the previous map), `bot`, `snapshot` (1 = part of the snapshot after connecting, not a live join), `t` |
| 0x12 | `client_begin` | `slot`, `sid`, `team` (1 axis, 2 allies, 3 spectator), `t` — also after team and map changes |
| 0x13 | `client_userinfo` | `slot`, `sid`, `rate`, `snaps`, `t` |
| 0x14 | `client_disconnect` | `slot`, `sid`, `t` |
| 0x1a | `console` | `line` (a server console / rcon command starting with `wg_` that the mod itself does not know), `t` |
| 0x1b | `act_result` | `id` (echo of the request), `slot`, `sid`, `tier`, `result` (`done` / `refused` / `stale` / `invalid`), `detail` |
| 0x1c | `stats` | every 10 s: `t`, `frames`, `bytes`, `queued`, `drop_cmd`, `drop_aim`, `drop_fire`, `drop_damage`, `connects`, `overflow_closes` |
| 0x1d | `map_end` | `t`, `restart`; the connection closes right after |
| 0x1e | `client_rejected` | `slot`, `guid_sha256`, `ban_id` (`-` = none), `tier`, `t` — a connect refused by the deny cache (§7.2). The player never got a session, so there is no `client_connect` for it. (v0.9.0) |
| 0x1f | `deny_ack` | answer to every `deny_sync`: `mode`, `last`, `added`, `removed`, `invalid`, `entries` (live cache size now), `staged` (entries collected of an unfinished multi-frame full sync) (v0.9.0) |

Right after the handshake the mod sends `server`, then for every
occupied slot `client_connect` (with `snapshot=1`) and, for players
already in the game, `client_begin`.

Subscribable classes (`subscribe`, §7). Before any `subscribe` only
`check` is on.

| Type | Name | Class | Fields |
|------|------|-------|--------|
| 0x15 | `check` | `check` | `slot`, `sid`, `check` (e.g. `turn_rate`), `value`, `limit`, `t` — exactly the rate-limited findings written as `WolfGuard: check=` lines |
| 0x16 | `aim` | `aim` | once per second per active player: `slot`, `sid`, `t`, `n` (commands), `ms_min`, `ms_max`, `lead_min`, `lead_max` (command time minus server time, ms), `yaw`, `pitch` (summed absolute view change, degrees), `turn_max` (largest single-command change). Same meaning as the telemetry `aim` record, see [`WG_TELEMETRY.md`](WG_TELEMETRY.md). |
| 0x17 | `fire` | `fire` | `slot`, `sid`, `t`, `weapon`, `pitch`, `yaw` |
| 0x18 | `damage` | `damage` | player-on-player hits only: `t`, `attacker`, `attacker_sid`, `target`, `target_sid`, `mod` (means of death), `damage`, `region` (0 head, 1 arms, 2 body, 3 legs, 4 none), `dist` |
| 0x19 | `cmd` | `cmd` | raw usercmd, only for selected slots, sampled: `slot`, `sid`, `t`, `server_time`, `msec`, `buttons`, `wbuttons`, `weapon`, `fwd`, `right`, `up`, `pitch`, `yaw` |

Bots produce events like humans (with `bot=1` at connect); the agent
decides what to ignore.

### 6.1 Drop policy

The mod queues outgoing frames (256 KiB) and writes at most 32 KiB per
server frame. If the agent reads too slowly:

1. `cmd` frames are dropped once the queue is half full,
2. `aim`, `fire`, `damage` once it is three quarters full,
3. everything else (lifecycle, `check`, `console`, `act_result`,
   `stats`) uses the last quarter and is **never dropped**. If even that
   is full, the agent has stopped reading: the mod closes the
   connection, counts an `overflow_close` and reconnects later with a
   fresh snapshot.

Every dropped frame is counted per class (`stats` event and
`wg_status`).

## 7. Requests (agent → mod)

| Type | Name | Fields |
|------|------|--------|
| 0x40 | `subscribe` | `classes` (comma list of `check`, `aim`, `fire`, `damage`, `cmd`; replaces the previous set; unknown names ignored), `cmd_every` (1–1000: send every N-th usercmd, default 8), `cmd_slot` (repeatable: a slot number or `all`; when present at all it replaces the previous selection) |
| 0x41 | `act` | `id` (optional, echoed), `slot`, `sid`, `tier` (`OBSERVED`, `FLAGGED`, `KICK`, `TEMP_BAN`, `GLOBAL_BAN` or 0–4), `ban_id`, `reason`, `until` (end of the ban, Unix seconds UTC: required for `TEMP_BAN`, optional for `GLOBAL_BAN`, ignored otherwise), `announce` (optional `0`/`1`: suppress / request the chat line for this action; absent = the server's `wg_announce` default), `source` (optional, `a-z` and `_`, at most 16: where the verdict comes from, e.g. `local`, `backend`, `banlist`; shown as `agent:<source>` in the log and in `wg_players`) |
| 0x42 | `deny_sync` | the agent's ban list for this server, §7.2: `mode` (`full`/`delta`), `last` (`0`/`1`, full syncs only), `entry` (repeatable), `remove` (repeatable, delta only) |
| 0x43 | `status` | `agent`, `proof`: short status words, shown by `wg_status` and published as the serverinfo keys `wg_agent` / `wg_proof` (only `[A-Za-z0-9._:+-]`, at most 32 characters are kept) |
| 0x44 | `log` | `level` (`debug`/`info`/`warn`/`alert`), `text` → one server log line `WolfGuard: bridge: agent: <text>` |
| 0x45 | `console_reply` | `text` (repeatable, one console line each) — the answer to a forwarded `console` command |

### 7.1 How the mod checks a verdict (`act`)

In this order; the first failing rule produces the `act_result`:

1. `slot` is 0–63 → else `invalid` (`bad slot`).
2. `tier` is a known tier → else `invalid` (`bad tier`).
3. the slot is occupied and `sid` is its current session id → else
   `stale`.
4. the player is not a bot → else `refused` (bots are never acted on).
5. `ban_id`, if present, has the public form `WG-XXXX-XXXX` (upper-case
   Crockford base32: digits and letters without I, L, O, U) → else
   `invalid`. `TEMP_BAN` and `GLOBAL_BAN` require one.
6. `until` is a Unix time; for `TEMP_BAN` it is present and in the
   future, for `GLOBAL_BAN` absent/`0` or in the future → else
   `invalid`. `announce` is `0`/`1`, `source` a short lower-case token →
   else `invalid`.
7. `reason` is reduced to printable ASCII without colour codes, quotes,
   backslash, `%` or `;`, at most 48 characters.
8. the action is handed to the game's WolfGuard host, which checks it
   again, formats the player message and executes it: `done` or
   `refused`.

What the host does per tier (since v0.9.0): `OBSERVED`/`FLAGGED` one log
line `WolfGuard: act …`; `KICK` drops the player with the kick message;
`TEMP_BAN` and `GLOBAL_BAN` drop the player with the ban message **and**
add the player's `guid_sha256` to the deny cache (`act_result` detail
`deny cache entry added`), so he is refused at every connect until the
ban ends. Messages and the optional chat line are described in
[`WOLFGUARD.md`](WOLFGUARD.md#enforcement-v090). The agent always learns
the real outcome from `act_result`; it must never assume a verdict took
effect. (Before v0.9.0's enforcement path the host refused `KICK` and
above.)

### 7.2 Deny cache (`deny_sync`)

The mod keeps a bounded table (4096 entries) of players who must not
join: the agent's ban list for this server plus the bans the mod carried
out. It is checked synchronously when a client connects; a match is
refused with the ban message on the connect screen and reported as
`client_rejected`. The table is persisted on the game server
(`fs_homepath/<fs_game>/wolfguard/denycache`) and keeps working while
the agent is down or after a server restart without it, until the
entries expire. Bots are never checked.

Entry syntax (the `entry` value, also one line of the cache file):

```
<guid_sha256>,<ban_id or ->,<TEMP_BAN|GLOBAL_BAN>,<until>,<reason>
```

- `guid_sha256`: 64 hex characters, the same key as in the lifecycle
  events (no raw GUID, no IP — the protocol never carries them, so the
  cache has no IP entries).
- `ban_id`: `WG-XXXX-XXXX`, or `-` for "Ban ID pending".
- tier: `TEMP_BAN` or `GLOBAL_BAN` (or `3` / `4`); other tiers are
  invalid (a kick leaves nothing behind).
- `until`: Unix seconds UTC, `0` = no end; `TEMP_BAN` needs a non-zero
  end. Expired entries are dropped.
- `reason`: the rest of the line (may contain commas), sanitised like a
  verdict's reason.

Malformed entries are skipped and counted (`invalid` in `deny_ack`).

- `mode=full`: the entries are the **complete** list and replace the
  cache. A list larger than one frame (about 400 entries per 64 KiB) is
  sent as several `full` frames with `last=0` and a final one with
  `last=1` (the default). The mod collects them and swaps the complete
  list in at once — a connect in between is checked against the old
  complete list. An unfinished sequence is discarded when the
  connection drops. The agent must include the bans it issued through
  `act` (they are part of its list); a `full` frame without entries
  empties the cache.
- `mode=delta`: `entry` adds or replaces (same `guid_sha256`), `remove=<guid_sha256>`
  deletes.

Every `deny_sync` is answered with `deny_ack` and logged as
`WolfGuard: bridge: deny_sync full|delta: +<added> -<removed> invalid=<n>, cache now <n> entries`.

## 8. Status on the server

- Startup banner: `Provider: bridge off (no enforcement)`, `agent not
  connected (deny cache only)`, `agent handshake (deny cache only)` or
  `agent connected (enforcing)`. The banner of a map is printed before
  the bridge connects, so a configured bridge shows `agent not
  connected` there; `wg_status` shows the live state.
- Serverinfo keys (read-only, see §7 `status`): `wg_agent` = `down`
  while no agent is authenticated, `up` or the agent's status word when
  connected; `wg_proof` = the agent's proof value while connected. Both
  absent with `wg_bridge ""`.
- `wg_status` (server console / rcon) adds:

```
  Enforcement:  enforcing; wg_announce 1; appeal https://vanguardmod.com/bans/
  Serverinfo:   wg_agent=ok wg_proof=-
  ...
  Bridge:       agent connected at /run/wolfguard/wg.sock
  Agent:        wg-test-agent/1.0, protocol 1, status ok
  Bridge I/O:   661 frames, 77619 bytes sent, 0 queued, connects=1 auth_failures=0 overflow_closes=0
  Deny cache:   1 entries, 0 connects refused this map, file ok
  Drops (hot):  cmd=0 aim=0 fire=0 damage=0
```

- `wg_denycache` lists the deny cache, `wg_denycache remove <WG-XXXX-XXXX
  | guid_sha256 prefix of >= 8 hex>` removes entries locally (logged;
  works without the agent). It is handled by the mod and never
  forwarded.

- Log lines (console and `games.log`), each problem logged once until
  it changes (the memory is per map load: the game module, and with it
  the bridge, is reloaded on every map change and `map_restart`, so a
  persistent problem shows up once at the start of each map): `bridge: agent connected (...)`, `bridge: agent
  disconnected`, `bridge: agent not connected (agent not running),
  retrying with backoff`, `bridge: refused peer: ...`, `bridge: agent
  failed authentication ...`, `bridge: agent refused the connection:
  ...`, `bridge: handshake timed out ...`, `bridge: agent is not
  reading (queue full), reconnecting`; deny cache: `bridge: deny cache:
  <n> active entries loaded`, `bridge: deny cache <path> ignored: ...`
  (corrupt file, once), `bridge: deny cache: cannot save ...`,
  `bridge: deny_sync ...`, `bridge: deny cache: <n> entries removed by
  console command (...)`.

## 9. Trying it out

```bash
# terminal 1: the open test agent (creates the directory and the secret)
tools/wg_test_agent.py --socket /tmp/wg/wg.sock --subscribe check,aim,fire,damage

# terminal 2: a server with the bridge on
./etlded +set fs_game vanguard +set wg_bridge /tmp/wg/wg.sock +map oasis
```

Type `help` in the test agent for its commands, e.g. `players`,
`act 3 OBSERVED - cheat detection`, `act 3 KICK - announce=1 cheat
detection`, `act 3 TEMP_BAN WG-7K2M-Q9XE until=+2h source=local cheat
detection`, `act 3 GLOBAL_BAN WG-7K2M-Q9XD`, `deny 1000 300` (full sync
of 1000 synthetic entries in frames of 300), `deny-add 3 TEMP_BAN -
+10m`, `deny-remove 3` (by slot — the agent remembers a kicked player's
hash — or by `guid_sha256`), `deny-clear`, `status ok proof123`,
`sub check,aim,cmd 4 all`, `stall 20`. Its switches `--wrong-secret`, `--skip-verify`,
`--no-hello` and `--stall-after` provoke the failure paths described
above. The automated version of all of this is
`tests/wolfguard/run_tests.sh`.

## 10. Compatibility rules

- New event fields and new frame types may be added in version 1;
  receivers ignore what they do not know.
- Changing the meaning of a field, removing one, or changing the
  framing or the handshake requires a new protocol version.

---

**Copyright Notice**

Copyright (c) 2026 wahke <info@wahke.lu> (https://wahke.lu)  
Copyright (c) 2026 VanguardMod Project Contributors

Licensed under GPL-3.0-or-later. Part of VanguardMod project.
Built on ETLegacy (https://www.etlegacy.com).

# WolfGuard — anti-cheat design

This document covers the **public** view of WolfGuard: what it can
observe, where it plugs in, and how it escalates. Detection internals
(rules, heuristics, thresholds) live in the private `wolfguard` repo and
in the vanguardmod.com backend and are deliberately not described here.

## Where the parts live

Owner decision D1 (2026-12-04): the mod stays fully open and only
**collects signals and enforces verdicts**. Judging happens in a
separate, closed **WolfGuard agent** process on the server host and in
the backend; it is never linked into the GPL modules.

| Part | Where | Open? |
|------|-------|-------|
| Hook surface (`wg_interface.h`, API v2) | `src/game/wolfguard/` | yes |
| Host side: dispatch, host services, signal collectors | `src/game/wolfguard/wg_host.c` + friends | yes |
| Bridge provider (linked into every build, talks to the agent) | `src/game/wolfguard/wg_bridge*.c`, protocol in [`WG_BRIDGE.md`](WG_BRIDGE.md) | yes (v0.9.0; replaced the null provider `wg_stub.c`) |
| Open test agent | `tools/wg_test_agent.py` | yes |
| Agent (judge, ban cache, backend link) | separate program | closed, planned |

All mod modules are native libraries — ETLegacy cannot load QVMs (its
QVM loader is compiled out in `src/qcommon/vm.c`). There is no sandbox
between qagame and a provider; the boundary below is a contract, not an
enforcement mechanism.

## Hook surface (API v2)

`src/game/wolfguard/wg_interface.h` defines two tables:

- **`wg_interface_t`** — the provider's hooks, called by the host.
  Starts with `api_version` and `struct_size`; the host rejects a
  provider whose `api_version` differs from `WG_API_VERSION` or whose
  table is shorter than the host needs, logs
  `WolfGuard: [ALERT] provider rejected (...)` and runs the map without
  a provider (fail-open, decision D10).
- **`wg_host_t`** — services the host offers the provider (`log`,
  `act`, `cvar_get`, `client_info`, `trace_visible`, `level_time`,
  `real_time`; appended in v0.9.0: `console_print`, `cmd_args`,
  `session_id`). It is passed to the provider's `init`.

Exactly one translation unit defines `WG_GetProvider()`: since v0.9.0
the bridge provider `wg_bridge.c` (until v0.8.x the null provider
`wg_stub.c`, a table of no-ops). The former `-DFEATURE_WOLFGUARD=ON`
build with a private provider inside qagame was removed in v0.8.0 (D1: closed code never in
the GPL modules); the old flag now fails at configure time. Two
definitions or none is a link error.

qagame code never calls a provider hook directly: every call site uses
a `WG_Host_*` function from `wg_host.h`, which validates, forwards to the
provider and feeds the open signal collectors.

| Hook | Called from | Frequency |
|------|-------------|-----------|
| `init` | `G_InitGame` (after the banner) | once per map |
| `shutdown` | `G_ShutdownGame` | once per map |
| `client_connect` | end of `ClientConnect` | per join and per map change (`firstTime` tells them apart) |
| `client_begin` | end of `ClientBegin` | per join, team change and map change |
| `client_userinfo_changed` | `ClientUserinfoChanged`, after validation | per userinfo change |
| `client_disconnect` | start of `ClientDisconnect` | per leave |
| `client_command` | `ClientCommand`, argv[0] only, before dispatch | per client command |
| `usercmd` *(optional)* | `ClientThink`, before antiwarp and the serverTime clamp | per usercmd (~125/s per player) |
| `weapon_fire` *(optional)* | `FireWeapon`, before the weapon's fire function | per shot |
| `damage` *(optional)* | `G_DamageExt`, after hit-region classification, before antilag restore | per hit |
| `console_command` *(optional)* | `ConsoleCommand`, only for commands the mod does not know | per rcon/console command |
| `frame` | `G_RunFrame` | every server frame |
| `snapshot_filter` *(optional, phase 3)* | `G_SnapshotCallbackExt` | per entity with a snapshot callback, per client, per snapshot |
| `check` *(optional, v0.9.0)* | `wg_checks.c`, when it writes a `check=` line | per (rate-limited) finding |
| `print_status` *(optional, v0.9.0)* | `wg_status` | on demand |
| `state_text` *(optional, v0.9.0)* | startup banner, `Provider:` line | per banner |

Optional hooks may be NULL; the host then skips them with one pointer
test. The bridge leaves `usercmd`, `weapon_fire` and `damage` NULL
until a connected agent subscribes to events that need them (it changes
those members of its table at run time; the host reads the table at
every call). Members appended in v0.9.0 are only read when the
provider's `struct_size` covers them, so no `WG_API_VERSION` bump was
needed. Not yet in the table: `binary_message` (client channel, phase
2B) — it will be appended when that phase starts.

Rules for changing the surface: append members only, never reorder;
bump `WG_API_VERSION` for incompatible changes; update `wg_bridge.c`,
the `WG_Host_*` wrapper, the call site and this table in the same
change.

## Open signal collection (host side)

Added in v0.8.0. These run in every build, with or without a provider,
and only collect — nothing in the mod judges.

| Collector | Cvar (default) | Output | Spec |
|-----------|----------------|--------|------|
| Telemetry | `wg_telemetry` (`0`); secret `wg_telemetry_salt` (auto-generated, archived) for the GUID pseudonyms | JSON Lines in `wolfguard/telemetry/` — no IPs, no names, GUIDs only as HMAC hashes | `docs/WG_TELEMETRY.md` |
| Usercmd plausibility checks | `wg_checks` (`1`) | log lines (below), `flag` telemetry records | `src/game/wolfguard/wg_checks.c` |
| Config integrity | `wg_integrity` (read-only serverinfo key) | serverinfo + log lines (below) | `src/game/wolfguard/wg_integrity.c` |

### Usercmd plausibility checks (log only)

On by default (`wg_checks 1`, owner decision). They run on every
command of every human client (bots are skipped) and cost a few dozen
integer/float operations per command, no I/O. The near-zero-cost path
is only `wg_checks 0` + `wg_telemetry 0` + the bridge off (`wg_bridge ""`,
the default; with an agent connected, only subscribed event classes
cost anything). They
**never kick or change anything**; they only write a line to the console
and `games.log`:

    WolfGuard: check=<name> client=<slot> guid_hash=<16 hex|-> value=<v> limit=<l> suppressed=<k>

The player is identified by slot and by the same salted GUID pseudonym
telemetry uses (see `docs/WG_TELEMETRY.md`, Privacy), never by name or
raw GUID (owner decision D9); `-` means the client has no GUID. Each check logs at most once per
player per 30 s; `suppressed` counts the findings of that kind skipped
since the previous line. At map end a summary line is written when
anything was found:

    WolfGuard: checks summary clock_ahead=<n> clock_drift=<n> msec_spikes=<n> turn_rate=<n> fire_periodic=<n>

| Check | Fires when | `value` / `limit` |
|-------|-----------|-------------------|
| `clock_ahead` | 5 commands in a row with `serverTime` more than 250 ms ahead of the server clock (stock clients trail it by ~40–160 ms) | lead in ms / 250 |
| `clock_drift` | two consecutive 10 s windows in which the commands cover more than 115 % of the elapsed server time | per mille / 1150 |
| `msec_spikes` | 20 or more commands in one 10 s window that each cover more than 250 ms | count / 20 |
| `turn_rate` | one command turns the raw view by ≥ 90° at ≥ 15° per ms | degrees / 90 |
| `fire_periodic` | 10 consecutive attack-press intervals (40–1000 ms) that differ by at most 1 ms (fire macro) | interval ms / 1 |

The thresholds are first guesses chosen for zero false positives in
normal play; phase-1 telemetry is meant to confirm or tune them. Movement
values and view pitch are not checked: a stock client can legitimately
produce every value.

`wg_status` prints the provider state and the collector status below the
startup banner.

### Startup banner

Printed once per map start (and again by `wg_status`). Every shipped
build looks like this (colour codes removed):

```
========================================================
  VANGUARDMOD v0.9.x
--------------------------------------------------------
  WolfGuard:    phase 2 bridge (verdicts via agent)
  Provider:     bridge off (no enforcement)
  Info:         https://vanguardmod.com
  Mode:         cup-orthodox
  Build mode:   community
  Ban list:     serial 1042 (311 entries)
========================================================
```

`Mode` is `fun-public` with `vg_fun 1`. The two WolfGuard lines say what
actually runs. The first line is static: every build is the phase 2
bridge — the open phase 1 collectors (telemetry, checks, integrity) run
underneath and only log, and every kick or ban the mod carries out is an
agent's verdict (live, or remembered in the deny cache); the mod never
decides one itself. Whether that applies right now is the second line's
job. (v0.9.0-rc1 and v0.8.x printed `phase 1 (log-only signal
collection)` here, which contradicted `agent connected (enforcing)` on
the line below it; changed for v0.9.0.) Since v0.9.0 the `Provider` line shows the
bridge state — `bridge off` (`wg_bridge ""`, the default), `agent not
connected`, `agent handshake` or `agent connected` — followed by what it
means for enforcement:

| Provider line | Meaning |
|---|---|
| `bridge off (no enforcement)` | no agent configured, so no agent verdicts; the signed global ban list (`Ban list` line, see [Global ban list](#global-ban-list)) is still enforced |
| `agent not connected (deny cache only)` | bridge configured, agent absent or restarting: play goes on (fail-open), known bans from the persisted deny cache are still refused at connect |
| `agent connected (enforcing)` | the agent's verdicts (KICK, TEMP_BAN, GLOBAL_BAN) are carried out |

The banner is printed before the bridge starts, so with a configured
bridge it always shows `agent not connected (deny cache only)`;
`wg_status` shows the live state. (v0.9.0 development builds before the
enforcement path printed `(no enforcement)` in every case; v0.8.x printed
`Provider: null (no enforcement)`.) v0.8.0 printed
`WolfGuard: [ NOT INCLUDED ]` / `Protection: disabled` here, which read as
"this build has no WolfGuard" and was reworded afterwards. A build with
a backend-verified provider (none is shipped; the bridge does not set
`WG_PROVIDER_ACTIVE`, because the mod cannot verify the agent's link to
the backend — that is the agent's address proof, `wg_proof`) prints
`WolfGuard: phase 1 + active provider`, `Provider: active v<version>`,
`Backend: api.vanguardmod.com` and `Build mode: protected` instead.

The last line, `Ban list`, is the state of the signed global ban list
(enforced by the host in every build, independent of the Provider
line): `serial N (M entries)` (green) when a valid list is enforced,
otherwise `not loaded`, `expired (serial N)` or `off (wg_banlist 0)`.
It shows the list stored on disk, which the banner loads before the
map starts.

### Config integrity (`wg_integrity` serverinfo key)

Every 5 s the server checks `sv_pure 1`, `sv_cheats 0`, `g_antiwarp 1`
and `sv_wh_active 1` and publishes the result in the serverinfo key
`wg_integrity` (`CVAR_SERVERINFO | CVAR_ROM`, so it cannot be set from the
console):

- `ok` — all four hold
- `weak:<list>` — comma-separated names of the cvars that do not, e.g.
  `weak:sv_cheats,sv_wh_active`

Changes are logged:

    WolfGuard: integrity ok
    WolfGuard: integrity weak:<list>
    WolfGuard: [warn] integrity weak:<list> - cup/protected servers should run sv_pure 1, sv_cheats 0, g_antiwarp 1, sv_wh_active 1

The `[warn]` form is used when `vanguard_netcode_profile` is `cup` or an
active WolfGuard provider is linked. `wg_status` lists each cvar.

Log volume: one line per map load (first evaluation 1 s into the map,
after the engine has applied `sv_cheats`) and one line per change in
between — never a line per check interval. A cup server that stays
"weak" therefore writes one `[warn]` line per map. The key adds about
20 bytes to the serverinfo string (`\wg_integrity\weak:sv_pure,sv_cheats,sv_wh_active`
at most ~50).

The key is a **self-report** of the server: whoever runs a modified build
can make it say anything. It is informational for players, trackers and
the website — it is **not** a "WolfGuard protected" claim. That status
comes from the backend's server-trust check (DESIGN.md §6.9).

### Client cvar rules (`wg_cvarrules`, v0.8.1 / v0.9.0)

The cup netcode profile applies a vetted set of 30 client cvar
restrictions on every map load (since v0.8.1), using ETLegacy's own
`sv_cvar` mechanism (rules travel in `CS_SVCVAR`, the client's cgame
sets out-of-range values back every frame). Since v0.9.0 (MOD-12) the
set is chosen by `wg_cvarrules <name>` on any profile; an empty value
(default) keeps the v0.8.1 rule (`cup` set on the cup profile unless
`vanguard_cup_cvarrules 0`), `off` disables it. Full table with reasons,
precedence and gotchas: [`CVAR_RULES.md`](CVAR_RULES.md).

Log lines (`games.log`):

    WolfGuard: cvarrules=<name> rules=<n> bytes=<b>
    WolfGuard: [warn] cvarrules=<name> refused: <b> bytes > 960 - previous rules kept (rules=<n> bytes=<b>)
    WolfGuard: cvar_violation client=<slot> guid_hash=<16 hex|-> cvar=<rate|snaps> rule=<MODE> value=<v> src=userinfo class=net count=<k>

What it is and is not, from WolfGuard's point of view:

- **Honest-client enforcement.** The client polices itself; a modified
  client can skip it. It stops old configs and naive scripts, not
  cheaters.
- **Mostly silent.** No kick, no player message. The server sees only
  `rate` and `snaps` (userinfo) and logs a `cvar_violation` with
  `src=userinfo` for them — slot and GUID hash, never a name — judged
  only after a 10 s grace period from `ClientBegin`, so the client's
  connect-time defaults (before cgame applied the rules) are not
  logged (see `CVAR_RULES.md`). Group A of
  the set ("tripwires": `CVAR_CHEAT` renderer cvars a stock client
  cannot change) only becomes useful once clients report their values —
  that compliance report (`src=client`) is planned for v0.9.x (MOD-13).
- **Byte budget.** `G_UpdateSvCvars` (`src/game/g_svcmds.c`) warns
  above 960 bytes and drops a rule that would push `CS_SVCVAR` past
  1024 bytes (v0.8.1); a named set that ends above 960 bytes is refused
  as a whole (v0.9.0).

### Per-player status: `wg_players` (v0.9.0)

Design §6.12, decision D26, task MOD-15. The WolfGuard host keeps, per
slot and session, the highest tier assigned (`OBSERVED` / `FLAGGED`),
where it came from, and per-session counters of the five usercmd checks
and of cvar violations. Server command (rcon / console):

```
wg_players [anon]

WolfGuard players (agent: -, judge: -, cvarrules: cup 30/633B)
slot guid_hash        tier     src            ca cd ms tr fp cv  name
   0 3f9a0c1d22b7e410 -        -               0  0  0  0  0  0  Alice
   4 b81e6d0f99a2c357 OBSERVED mod             0  0  0  2  0  1  Bob
  11 -                -        -               -  -  -  -  -  -  [BOT]Dan
recent actions this map: none
```

| Column | Content |
|---|---|
| `slot` | client number |
| `guid_hash` | the salted 16-hex pseudonym of the `check=` lines; `-` without GUID |
| `tier` | highest tier of this session: `-`, `OBSERVED`, `FLAGGED`. KICK and above remove the player and are listed under *recent actions this map* (slot, GUID hash, tier, ban id, source, time UTC; a deny-cache rejection appears there with source `denycache`) |
| `src` | `mod` (a local check or cvar finding — raises the display state to `OBSERVED` only), `agent` / `agent:local` / `agent:backend` / `agent:banlist`, `rcon`, `denycache` |
| `ca cd ms tr fp` | findings of `clock_ahead`, `clock_drift`, `msec_spikes`, `turn_rate`, `fire_periodic` this session as reported in `games.log`: per check, the sum of `1 + suppressed` over the `check=` lines of that slot (added when a line is written; findings still waiting for their next rate-limited line are not counted yet) |
| `cv` | cvar violations this session as reported in `games.log`: the sum of the `count=` increments of the slot's `cvar_violation` lines (today: `rate` / `snaps` from userinfo) |
| `name` | current name, display only; omitted with `anon` |

Bots show `-` in every column (they are never checked). Without an
agent, `agent`/`judge` in the header read `-` and only `mod` tiers
appear; everything else works.

**Where the state lives.** qagame is unloaded on every map change, so
each slot's state is kept in a hidden cvar `wg_pl<slot>` (`CVAR_ROM |
CVAR_TEMP`: not settable from the console, never archived, never on
disk), holding the session id, tier, source and counters — no name, no
GUID. It survives map changes and `map_restart`, starts fresh on a real
connect, and is emptied on disconnect. The recent-actions list is per
map and lives in memory only.

**Privacy (D9, D26).** The command prints with `G_Printf` only, never
`G_LogPrintf`, so no name reaches `games.log`. Under rcon the engine
sends the output back to the requester and does not write it to the
console log; typed on a local server console with `logfile` on it does
land in `etconsole.log` — use `wg_players anon` there and for stream
overlays or screenshots.

**Client commands.**

- `/wg_players [anon]` — logged-in referees only (`ref <password>`),
  same table in the referee's console. Everyone else gets
  `wg_players: not allowed (referees only) - try /wg_status`.
- `/wg_status` — everyone; server-level state only, never anything
  about a player: provider state with its enforcement meaning (same
  words as the banner), agent and judge state, `wg_integrity`,
  active cvar rule set (name, rules, bytes), and the number of enforced
  WolfGuard actions on this map (KICK and above, deny-cache rejections;
  `OBSERVED`/`FLAGGED` are not counted, they are unreviewed suspicion).

`wg_status` (rcon) gained two lines: `Cvar rules: set=... rules=...
bytes=.../1024` and `Players: agent=... judge=... actions this map=...`.

**For provider / bridge code** (`wg_players.h`): `WG_Pl_NoteAct(slot,
tier, ban_id, src)` records a tier that took effect (the host's `act`
service calls it for every tier that took effect, with the source the
provider passed, e.g. `agent:banlist`),
`WG_Pl_NoteDenyCache(guid_hash, tier, ban_id)` a connect refused by the
deny cache, `WG_Pl_SetAgentState(agent, judge)` the header state, and
`WG_Pl_SessionId(slot)` returns the 8-hex per-session id. The session
is opened by `WG_Host_ClientSessionStart`, called in `ClientConnect`
right before the WolfGuard gate (see *Enforcement*) and before its
`ClientUserinfoChanged`, so the first `rate`/`snaps` finding of a new
player already counts in the new session. (v0.9.0 also fixed the time
column of *recent actions*, which showed `00:00 UTC` for every entry.)

## Ban tiers

WolfGuard escalates through five tiers. Tier semantics are public; what
triggers each tier is not. The same model (same names, same order) is used
by the website ban database and the manual, chapter 08. In code it is
`wg_ban_tier_t` in `wg_interface.h` (values 0–4).

| Tier                 | Action                                                        |
|----------------------|---------------------------------------------------------------|
| `WG_TIER_OBSERVED`   | Logged only. Player notices nothing.                          |
| `WG_TIER_FLAGGED`    | Queued for review by a human. No action against the player yet. |
| `WG_TIER_KICK`       | Player kicked from the current match. Can rejoin.             |
| `WG_TIER_TEMP_BAN`   | Time-limited ban on this server only.                         |
| `WG_TIER_GLOBAL_BAN` | Ban on every VanguardMod server via the vanguardmod.com backend; publicly listed. |

A hardware-ID based "network ban" is deliberately not part of the model
for now (it needs client-side hardware fingerprinting and a privacy
decision first).

Global bans are issued conservatively and reviewed by a small set of
trusted admins before they become permanent. Automatic actions stop at
the local temp-ban.

## Provider contract

A provider:

  1. Fills `api_version = WG_API_VERSION` and
     `struct_size = sizeof(wg_interface_t)`, sets `WG_PROVIDER_ACTIVE`
     in `flags` only when it is a backend-verified provider (the bridge
     leaves it clear, which selects the community banner whose
     `Provider` line states the bridge/enforcement state).
  2. Keeps every mandatory hook non-NULL; the hot-path hooks
     (`usercmd`, `weapon_fire`, `damage`), `console_command` and
     `snapshot_filter` may be NULL.
  3. Runs on the main game thread only and never blocks — judging and
     any network I/O to the backend belong into the agent process; the
     bridge's local socket I/O is non-blocking and budgeted per frame.
  4. Treats every pointer it receives as valid only for the duration of
     the call (the `wg_host_t` table excepted: valid until `shutdown`).

## Bridge to the WolfGuard agent (v0.9.0)

The provider in every build is the **bridge**: open code that connects
`qagame` to a separate WolfGuard agent process on the same host over a
Unix domain socket (Linux, macOS) or a named pipe (Windows). The full
protocol — byte layout, limits, authentication, every event and
request — is public: [`WG_BRIDGE.md`](WG_BRIDGE.md). Any program that
implements it can be the agent; `tools/wg_test_agent.py` (Python 3,
standard library only) is the open reference used for testing.

| Cvar | Default | Meaning |
|------|---------|---------|
| `wg_bridge` | `""` | socket path / pipe name of the agent; empty = bridge off |
| `wg_bridge_secret` | `""` | path of the secret file; empty = `bridge.secret` next to the socket (Windows: `%ProgramData%\WolfGuard\bridge\bridge.secret`) |

Both are `CVAR_INIT` (command line only, not rcon).

What the bridge guarantees:

- **Inert by default.** With `wg_bridge ""` there is no socket, no log
  line and no per-usercmd work; the server behaves exactly like v0.8.x.
- **Never blocks the game.** Non-blocking I/O, a bounded 256 KiB queue
  drained at most 32 KiB per frame, budgets for reading, reconnect with
  backoff (1 s doubling to 30 s). Overflow drops raw usercmds first,
  then aim/fire/damage, never lifecycle events or verdict results;
  drops are counted in `wg_status` and in the `stats` event.
- **Mutual authentication.** OS peer check (the agent must run as the
  owner of the bridge directory: `SO_PEERCRED`, `getpeereid`, pipe
  server account) plus an HMAC-SHA-256 challenge over fresh nonces with
  the 32-byte secret the agent writes at every start. SHA-256 and HMAC
  are implemented in-tree (`wg_sha256.c`, tested against the NIST and
  RFC 4231 vectors); no new library.
- **No personal data on the wire.** No names, no IP addresses, no raw
  GUIDs — players are slot + session id + SHA-256(cl_guid).
- **Verdicts stay validated by the mod.** Session id, tier, ban-id form,
  end time and reason are checked before `host.act_ex`, and the host
  checks again; the agent gets an `act_result` for every verdict. Since
  v0.9.0 all five tiers are carried out (see *Enforcement* below).
- **One connection per map.** The `qagame` library is reloaded on every
  map change, so the bridge reconnects each map; session ids survive
  the map change (host service `session_id`, backed by the per-slot
  state of `wg_players`).

`wg_status` shows the bridge state, the agent's name and reported
status, I/O counters and per-class drop counters; see
[`WG_BRIDGE.md`](WG_BRIDGE.md) §8 for the lines and the log messages.
Unknown server-console commands that start with `wg_` are forwarded to
a connected agent (its answer is printed on the console).

Tests: `tests/wolfguard/run_tests.sh` (run by CI) — crypto vectors, the
wire codec, the player messages and the deny cache file, and the real
bridge code against the test agent: off, agent absent, every event
class, verdict paths of every tier, privacy, serverinfo keys, deny cache
(ban → persisted → refused without agent → expired → allowed, corrupt
file, multi-frame full sync, delta), wrong secret in both directions,
wrong peer uid, handshake timeout, agent restart and queue overflow.

## Enforcement (v0.9.0)

PHASE2 tasks MOD-4 to MOD-7. The mod carries out the agent's verdicts;
the agent only names tier, ban id, public reason and end time. Every
player-visible text is formatted by the mod from fixed templates.

### What each tier does

| Tier | Mod action | Player sees | Chat line (`wg_announce 1`) |
|---|---|---|---|
| `OBSERVED`, `FLAGGED` | one `WolfGuard: act` log line, `wg_players` tier | nothing | – |
| `KICK` | dropped; no ban, may rejoin at once | `Kicked by WolfGuard: <reason>` | only if the agent asks (`announce=1`) or `wg_announce 2` |
| `TEMP_BAN` | dropped + deny-cache entry until the end time | `Banned from this server by WolfGuard until <YYYY-MM-DD HH:MM> UTC. Ban ID <WG-XXXX-XXXX>. Appeal: <URL>` | `<name> was banned by WolfGuard (<id>).` |
| `GLOBAL_BAN` | dropped + deny-cache entry (no end unless given) | `Banned from all VanguardMod servers by WolfGuard. Ban ID <WG-XXXX-XXXX>. Appeal: <URL>` | as above |

A ban without an id (the agent offline, its id pool empty) shows `Ban ID
pending. See https://vanguardmod.com/bans` instead; the bridge itself
requires an id for both ban tiers. The end time is shown rounded **up**
to the full minute, so a player who waits until the shown time is
always let in — the same minute in the player message, the `act` log
line and the `wg_denycache` list (one helper, `WG_Msg_FormatUtcCeil`;
v0.9.0-rc1's list rounded down and could show a minute earlier). The client shows the text as `Server Disconnected -
<text>`; the engine also prints `<name> <text>` to the other players'
consoles (engine behaviour for every kick).

**The wording is not final** (owner decision D21): the templates are the
English proposal of the WolfGuard design and live in one place,
`src/game/wolfguard/wg_messages.c`, so they can be changed in one
commit. Rules every template keeps: English only (the server does not
know the player's language), ASCII only, no colour codes in id or URL,
about 160 characters at most so the ET dialog shows them whole.

**Checks before anything happens** (bridge first, host again): slot
connected and session id current (a verdict for a player who left is
`stale` and ignored), never a bot, tier known, ban id in the canonical
`WG-XXXX-XXXX` form, `TEMP_BAN` with an end time in the future, public
reason reduced to printable ASCII without colour codes, quotes,
backslash, `%` or `;`, at most 48 characters.

Log line per request (`games.log`), the v0.8 format plus end time,
source and outcome — no player name:

```
WolfGuard: act client=3 tier=TEMP_BAN ban=WG-7K2M-Q9XE reason="cheat detection" until=2026-12-04T22:31Z src=agent:local result=done
WolfGuard: act client=0 tier=TEMP_BAN ban=WG-7K2M-Q9XE reason="cheat detection" until=2026-12-04T22:31Z src=denycache result=rejected at connect guid_hash=e64517ce20ff9494
```

The chat line also goes to the server console (`WolfGuard: chat: ...`),
not to `games.log` (it carries the name).

| Cvar | Default | Meaning |
|------|---------|---------|
| `wg_announce` | `1` | chat line for the other players: `0` never, `1` TEMP_BAN/GLOBAL_BAN (the agent may ask for KICK or suppress one), `2` also every KICK. `0` always wins. Archived. |
| `wg_appeal_url` | `https://vanguardmod.com/bans/` | base of the appeal link; the ban id is appended. `CVAR_INIT` (command line / startup config only, like `wg_bridge`), so an rcon user cannot send banned players elsewhere. Must be an `http(s)://` URL of at most 64 characters, else the default is used with a warning. The website's short `/bans/WG-…` route is part of D21 and still pending. |

### Connect-time rejection and the deny cache

The **deny cache** is the bridge's table of who must not join: up to
4096 entries keyed by **SHA-256(cl_guid)** — the key of the WolfGuard
ban list (D23) — each with ban id, tier, end time and reason. It is
filled by the agent's `deny_sync` (full list or delta,
[`WG_BRIDGE.md`](WG_BRIDGE.md) §7.2) and by every TEMP_BAN/GLOBAL_BAN
the mod carries out, and persisted to
`fs_homepath/<fs_game>/wolfguard/denycache` (directory mode 0750):
written at most every 2 s when it changed and at map end, via a
temporary file and an atomic rename; loaded at every map start; expired
entries are dropped. A file that is truncated, edited or otherwise
fails its SHA-256 trailer is ignored as a whole with one warning (the
agent's next full sync rebuilds it).

`ClientConnect` asks WolfGuard after the game's own checks (password,
IP bans, Lua) but before anything visible happens; a client whose GUID
hash is in the cache is refused right there and sees the ban message on
the **connect screen** — no "connected" line, no slot, no map load.
This also works **without the agent** (agent down, restarting, or a
server restart without it): fail-open for gameplay, but a known ban
stays enforced until it expires. With `wg_bridge ""` the cache is not
used at all (the bridge is completely inert). Bots are never checked.

Not implemented on purpose: the design's optional **IP entries** for
local temp bans. The bridge never sends IP addresses to the agent
(privacy), so IP-based local bans would first need a protocol
extension.

`wg_denycache` (rcon / console) lists the entries (GUID hash shortened
to 16 hex digits) and `wg_denycache remove <WG-XXXX-XXXX | hash or a
prefix of >= 8 hex>` lifts a ban locally — logged, and only until the
agent's next full sync brings the entry back (a global ban is lifted on
the website). `wg_status` shows `Deny cache: <n> entries, <k> connects
refused this map, file ok|none yet|pending write|corrupt (ignored)`.

### Serverinfo keys `wg_agent` and `wg_proof`

Two read-only serverinfo keys (`CVAR_SERVERINFO | CVAR_ROM`; `set
wg_agent ...` from the console or rcon fails with "wg_agent is read
only"). Only the host service `serverinfo_set` can write them, and it
refuses every other key and any value that is not a short token
(`[A-Za-z0-9._:+-]`, at most 32 characters).

| Key | Value |
|---|---|
| `wg_agent` | absent with `wg_bridge ""`; `down` while no agent is authenticated; `up` when connected, or the agent's own status word from its `status` frame (e.g. `ok`) |
| `wg_proof` | the agent's address-proof token while connected (the backend compares it with a `getstatus` query to the registered address), otherwise absent |

`wg_status` prints both (`Serverinfo: wg_agent=... wg_proof=...`) next
to `Enforcement: enforcing|deny cache only|no enforcement; wg_announce
<n>; appeal <URL>`.

## Global ban list

Every VanguardMod server downloads the **signed global WolfGuard ban
list** from vanguardmod.com and refuses the players on it — with no
agent, no bridge and no operator setup (it is part of the mod). Code:
`wg_banlist.{c,h}` (parser and verifier, SDK-free, unit-tested),
`wg_banlist_io.{c,h}` (worker thread, HTTP, files),
`wg_banlist_game.{c,h}` (cvars, schedule, enforcement, status),
`wg_rootkeys.h` (trusted root public keys). The format is the contract
`VGBANLIST 1`, documented field by field at the top of `wg_banlist.h`
and shared with the website.

**Trust model.** Two Ed25519 key levels. The **root key** is generated
offline (`tools/wg_keytool genroot`) and never touches the website; only
its public half is compiled into the mod (`wg_rootkeys.h`, an array so
a successor key can ship before a rotation). The website signs lists
with a **banlist key** whose public half travels in every list together
with a root-signed certificate (`keycert`) and an end date
(`keynotafter`). A compromised website key is replaced by certifying a
new one, without a mod release. Ed25519 is RFC 8032 (SHA-512); the mod
uses Monocypher 4.0.2 (`vendor/monocypher/`, CC0-1.0 / BSD-2-Clause,
qagame only), the website libsodium — the unit test pins the RFC 8032
vector so both are known to agree.

**Checks, in order** (any failure keeps the last good list and logs one
line): strict parse (at most 4 MiB and 200000 entries, exact field
order, nothing unknown, sorted entries without duplicates); `keycert`
against the compiled root keys; `keynotafter` in the future; `keyid` =
first 8 bytes of SHA-256(`keypub`); the list signature; `issued` at most
300 s in the future; `expires` in the future; `serial` higher than the
highest serial ever accepted (persisted, so an older list — a replay —
is refused; the same serial again means "unchanged" and is silent);
`count` equals the entry lines.

**Transport.** Plain HTTP/1.1 `GET` (`Host`, `User-Agent:
VanguardMod/<version>`, `Connection: close`, `If-None-Match` with the
last ETag; 304 = unchanged), 15 s timeout, 4 MiB body cap, chunked
transfer encoding supported. **https is not supported and redirects are
not followed**: the mod has no TLS stack, and the signature — not the
transport — guarantees the content; an attacker on the path can only
withhold updates (bounded by the 7-day expiry) or replay an older list
(refused by the serial). A `30x` answer is logged with its `Location`
so the operator (or the website admin) can fix the URL.

**No frame is ever blocked.** DNS lookup, connect, transfer, signature
check and the file write run in a short-lived worker thread (pthreads
on Linux/macOS, Win32 threads on Windows; Winsock is resolved at run
time, so the Windows module imports no new DLL). The game thread only
polls a flag once per frame. Because qagame is unloaded on every map
change, shutdown waits for a running download (socket I/O notices the
abort within 200 ms; a running DNS lookup is waited out).

**Files** (next to the deny cache, `fs_homepath/<fs_game>/wolfguard/`):
`banlist.txt` (the last list that passed every check, byte for byte,
written atomically) and `banlist.serial` (the highest accepted serial).
At every map start the stored list is **re-verified in full**; an
expired list is not enforced (one warning) until a fresh one arrives.

**Enforcement.** `WG_Host_ClientConnect` is the single connect-time
gate with two ban sources: first the global list (host-side), then the
provider's deny cache (bridge). Both refuse through the same host
action, so the player sees the same message as for any WolfGuard ban
(`Banned from all VanguardMod servers by WolfGuard. Ban ID WG-XXXX-XXXX.
Appeal: <wg_appeal_url>WG-XXXX-XXXX`; a `T` entry uses the temporary
ban text with its end time), and the log line reads `src=banlist`. When
a new list arrives, connected players that are now listed are removed
with the same message (and the `wg_announce` chat line). Bots are never
checked. `G` = global ban (end `0` = permanent, or an end time); `T` =
temporary (enforced until `until`). The website currently publishes `G`
entries only (temporary bans are server-local by design); `T` is parsed
and enforced for format compatibility.

**Privacy.** The list holds only SHA-256 hashes of `cl_guid` (the same
key as the deny cache and the website) and public ban ids — no names,
no IP addresses, no reasons. The download request carries no player
data at all.

| Cvar / key | Default | Meaning |
|---|---|---|
| `wg_banlist` | `1` | `0` = do not download and do not enforce the global list (archived; takes effect within a second; re-enabling removes listed players already on the server) |
| `wg_banlist_url` | `http://vanguardmod.com/api/v1/wolfguard/banlist` | download URL, `http://` only. Command line only (`CVAR_INIT`), like `wg_bridge` |
| `wg_banlist_interval` | `300` | seconds between checks, minimum `60` |
| `wg_bl` | read-only | serverinfo: serial of the enforced list, `none` (no valid list yet / expired) or `off` |

| Command (rcon / console) | What it does |
|---|---|
| `wg_banlist_status` | serial, entries, last update, expiry, source URL, next check, last error |
| `wg_banlist_refresh` | download now (the result is logged) |
| `wg_banlist refresh` | the same: the engine resolves the cvar `wg_banlist` before game commands, so a command of that name cannot exist; the mod recognises the value `refresh`, restores the cvar to `1` and refreshes |

`wg_status` prints the same state as `Global ban list: serial N, M
entries, updated X min ago` (or `not loaded` / `expired` / `off`), and
`/wg_status` (client) a `ban list:` line.

Log lines (`games.log`): `global ban list serial N installed (M
entries, key <keyid>, expires <UTC>)`, `removed N listed player(s)`,
and warnings for a rejected list (`downloaded list rejected: <reason>`),
a rollback (`refused serial N - older than the accepted serial M`), a
network problem (`download failed: <reason>` — DNS, timeout, HTTP
status, `HTTP 301 redirect not followed ... -> <Location>`) and an
expired list. Each failure is logged once until it changes.

**Keys and tools.** `tools/wg_keytool/` (`-DBUILD_WG_KEYTOOL=ON`,
POSIX, never installed or shipped): `genroot`, `genkey`, `certify
<root.key> <banlist.pub> <notafter>` (prints the `keyid` / `keypub` /
`keynotafter` / `keycert` lines), `sign` (reference signer) and
`verify <list> <root.pub>` (the mod's own verifier). Private key files
are text (`role`, `seed` = base64 RFC 8032 seed, `pub`) and are never
committed.

**Tests.** `tests/wg_banlist/run_tests.sh` (CI): RFC 8032 vector,
valid list and lookups, bad keycert, bad signature, expired key and
list, keyid mismatch, future `issued`, serial ordering, oversized
input, malformed files, and the committed fixture
`tests/wg_banlist/fixture/` (TEST keys only, reproducible). For a
headless server test, configure with `-DWG_BANLIST_TEST_ROOT=ON`: that
qagame (and only that one) also trusts the root key given as 64 hex
characters in `wg_banlist_testroot` and logs an `[ALERT]` every map.
Release builds never set the option; a production qagame trusts only
`wg_rootkeys.h`.

## Trust boundary

The mod **does not** hand the provider anything beyond the hook
arguments and the host services. In particular:

  - The provider **cannot** act on a player except through
    `wg_host_t.act` / `act_ex(client, tier, ban_id, public_reason,
    until, flags, source)`. The mod validates and formats the action
    (templates in `wg_messages.c`), so the kick/ban message exists in
    one place and a provider can never make the game send arbitrary
    text. Since v0.9.0 KICK and above are carried out (see
    *Enforcement*); before, they were refused.
  - The only game setting a provider can change is the pair of
    serverinfo keys `wg_agent` / `wg_proof` (`serverinfo_set`, every
    other key refused).
  - Log lines written through `wg_host_t.log` are cut at the first
    newline, so a provider cannot forge other log entries.
  - The IP address is available to the provider via `client_info`
    (ban checks may need it) but is never written to telemetry files,
    and the bridge does not forward it (nor names or raw GUIDs) to the
    agent.

The mod remains the single source of truth for "what happens to the
player"; WolfGuard only supplies signals and verdicts.


---

**Copyright Notice**

Copyright (c) 2026 wahke <info@wahke.lu> (https://wahke.lu)  
Copyright (c) 2026 VanguardMod Project Contributors

Licensed under GPL-3.0-or-later. Part of VanguardMod project.
Built on ETLegacy (https://www.etlegacy.com).

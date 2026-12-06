# Installing VanguardMod on a Server

This guide covers installing the VanguardMod server-side files on
an existing ETLegacy server (Linux, Windows or macOS). All platforms
use the same archive: it carries the server modules for every
supported platform, and the engine automatically loads the one that
matches your host. Supported: Linux x86_64, i386, aarch64 (ARM64),
armv7 (32-bit ARM, best effort, no bots), Windows x64 and x86, macOS
(universal, Intel + Apple Silicon).

## Prerequisites

- An ETLegacy server (the dedicated build) installed and working
  with vanilla / `etmain` / `legacy`. VanguardMod is a mod, not a
  full game install; it does not replace the engine.
- Pure-server enabled (`sv_pure 1`), which is the default for
  competitive setups. Pure-server is what makes clients download
  the multi-platform `.pk3` from the server on connect.
- The unpacked archive on hand: `vanguard-vX.Y.Z-server.zip`.

## Quick install (Linux)

```bash
# 1. Unpack the server archive next to your ETLegacy install
cd /path/to/etlegacy-server
unzip /tmp/vanguard-vX.Y.Z-server.zip

# 2. The unzip places a vanguard/ directory containing the server
#    modules (qagame + tvgame) for every platform plus the
#    multi-platform vanguard_vX.Y.Z.pk3 — verify:
ls vanguard/
#   qagame.mp.x86_64.so   tvgame.mp.x86_64.so   (Linux x86_64)
#   qagame.mp.i386.so     tvgame.mp.i386.so     (Linux 32-bit)
#   qagame.mp.aarch64.so  tvgame.mp.aarch64.so  (Linux ARM64)
#   qagame.mp.arm.so      tvgame.mp.arm.so      (Linux 32-bit ARM)
#   qagame_mp_x64.dll     tvgame_mp_x64.dll     (Windows 64-bit)
#   qagame_mp_x86.dll     tvgame_mp_x86.dll     (Windows 32-bit)
#   qagame_mac            tvgame_mac            (macOS universal)
#   vanguard_vX.Y.Z.pk3   description.txt       omni-bot/
#   (You may delete the files of platforms you don't run.)

# 3. Launch the server with +set fs_game vanguard
#    (etlded.x86_64, etlded.i386, etlded.aarch64 ... — whatever your
#    ETLegacy install ships)
./etlded.x86_64 +set fs_game vanguard +exec server.cfg
```

## Quick install (Windows)

Same archive, same `vanguard/` directory. Drop it next to your
`etlded.exe` install:

```
etlegacy-server\
├── etlded.exe
├── etmain\
└── vanguard\
    ├── (qagame/tvgame for every platform)
    └── vanguard_vX.Y.Z.pk3
```

Launch with `etlded.exe +set fs_game vanguard +exec server.cfg`.

The server will load `qagame_mp_x64.dll` (or `qagame_mp_x86.dll`
on 32-bit builds) directly via `dlopen`/`LoadLibrary`. The
`.pk3` is what gets shipped to connecting clients on a pure server.

## Quick install (macOS)

Same archive. Put the `vanguard/` directory next to `etmain/` of your
ETLegacy macOS install and start the dedicated server with
`+set fs_game vanguard`. The server loads `qagame_mac`, a universal
binary that runs natively on Intel and Apple Silicon Macs.

## What's in the archive

| File | Purpose |
|------|---------|
| `vanguard/qagame*`, `vanguard/tvgame*` | Loose server modules for every platform — the server `dlopen`s the one for its platform |
| `vanguard/vanguard_vX.Y.Z.pk3` | Multi-platform client modules (cgame + ui) + assets — clients download this on connect. Since v0.16.0 the numbers are zero-padded (`vanguard_v000.016.000.pk3`) so name order = version order; keep only ONE mod pk3 in `vanguard/` |
| `vanguard/description.txt` | Mod name shown in the ETLegacy mod menu |
| `vanguard/omni-bot/` | Omni-bot runtime (Linux .so, Windows .dll, macOS .so) |
| `LICENSE` | GPL-3.0-or-later license summary |
| `COPYING.txt` | Full text of the GNU GPL version 3 |
| `COPYRIGHT` | Copyright holders |
| `NOTICE` | Third-party attributions (ETLegacy, Wolfenstein:ET, Quake III, cJSON, MDX bone math) |
| `ACKNOWLEDGEMENTS.md` | Credits: projects VanguardMod builds on and ideas that inspired it |
| `INSTALL.md` | This file |
| `manual/vanguardmod-manual-vA.B.C.pdf` | The full VanguardMod manual (cvars, cup setup, WolfGuard, admin commands) as PDF, English. Not game data: keep it out of `vanguard/`. |
| `manual/vanguardmod-manual-vA.B.C-de.pdf` | The same manual in German (Handbuch auf Deutsch). |

The manual is a separate project with its own version numbers
(`vA.B.C`, see <https://github.com/vanguardmod/docs/releases>); the
server archive carries the manual release that matches this mod
version, in English and German (the client archive has none; both
PDFs are also separate downloads on the release page).
(Release-candidate archives may come without `manual/` when the
matching manual was not published yet.)

## Bots (Omni-bot)

The archive ships the Omni-bot runtime under `vanguard/omni-bot/`
for every supported server platform — Linux x86_64
(`omnibot_et.x86_64.so`), 32-bit Linux (`omnibot_et.so`), Linux
ARM64 (`omnibot_et.aarch64.so`), Windows x64 (`omnibot_et_x64.dll`), Windows x86
(`omnibot_et.dll`), and macOS (`omnibot_et_mac.so`). qagame
`dlopen`s the matching binary on map start; nothing else needs
to be downloaded. Exception: there is no Omni-bot build for 32-bit
ARM (armv7), so bots are not available on such servers.

To enable bots, add to your `server.cfg`:

```
set bot_enable     "1"
set omnibot_enable "1"
set omnibot_path   "omni-bot"      // relative to fs_game/
```

Then `rcon bot addbot <axis|allies> <skill>` to spawn one (skills
1=easy through 5=very hard). `bot help` from the server console
lists the rest.

If `bot help` is silent, the server log will say either
`Looking for omni-bot/omnibot_et... found` (working) or
`Failed to load Omni-bot` (typically a mismatched
`omnibot_path` or a missing runtime DLL — verify the
`vanguard/omni-bot/` directory survived the unzip).

## Pure-server requirement

ETLegacy refuses to UDP-download loose `.so`/`.dll` modules to
clients on connect (security feature). On a pure server the client
must get the modules out of a hash-checked `.pk3`. The
`vanguard_vX.Y.Z.pk3` in this archive bundles the client modules
(cgame + ui) for every supported platform plus the matching mod
assets, so a client
joining your pure server can connect even with no prior knowledge
of VanguardMod.

If you run a non-pure server (`sv_pure 0`), connected clients still
need the loose binaries on their end. Most admins should leave
`sv_pure 1` as-is.

## Cup / competitive configuration

VanguardMod ships dev-mode hitbox visualisation, multi-region
damage, and a strict-hitbox toggle. For tournament play:

```
// in your server.cfg, at the bottom

// Lock down dev-mode visualisation (default off, force here).
set vanguard_dev 0

// Multi-region damage pipeline. mode 1 (default) routes through
// the Phase 6 mdx_hit_test. mode 0 falls back to vanilla AABB.
set vanguard_hitbox_mode 1

// Strict hitbox: reject AABB-only hits that don't match a
// human_base.hit capsule. Default 1 — flip to 0 for byte-
// identical legacy behaviour.
set vanguard_hitbox_strict 1
```

`vanguard_hitbox_mode` is `CVAR_LATCH` — it cannot drift mid-match.
The other two are `CVAR_ARCHIVE` — set them in `server.cfg` and
they persist across map changes.

**Client cvar rules (v0.8.1+).** With `set vanguard_netcode_profile cup`
the server also applies 30 client cvar restrictions on every map load
(`configs/vanguard_cvarrules_cup.cfg`, shipped inside the pk3 — nothing
extra to install). Players' out-of-range values are silently set back,
nobody is kicked. To run the cup profile without them, add
`set vanguard_cup_cvarrules 0`. If you use your own `.config`
(`g_customConfig`) with many `sv_cvar` lines, mind the 1024-byte limit
of the rule set — the server warns and drops rules that do not fit.
Since v0.9.0 `set wg_cvarrules <name>` picks a set by name on any
profile (your own file goes into
`<homepath>/vanguard/configs/vanguard_cvarrules_<name>.cfg`),
`set wg_cvarrules off` disables it everywhere, and an empty value (the
default) keeps the behaviour above.
Rule table and details: [`CVAR_RULES.md`](CVAR_RULES.md).

**WolfGuard agent (v0.9.0+, optional).** Without further setup the
server runs WolfGuard's open checks only (log only, nothing is kicked).
To connect a WolfGuard agent running on the same machine, start the
server with its socket path on the **command line** (these cvars cannot
be set over rcon):

```bash
./etlded +set fs_game vanguard +set wg_bridge /run/wolfguard/wg.sock +map oasis
```

Then the mod carries out the agent's verdicts (kick, temp ban, global
ban), and refuses banned players at connect from its deny cache
`<homepath>/vanguard/wolfguard/denycache` — also while the agent is
down. `set wg_announce 0` in `server.cfg` turns off the chat line
announcing bans. `wg_status` shows the state, `wg_denycache` the cached
bans. Protocol and setup details:
[`WG_BRIDGE.md`](WG_BRIDGE.md), [`WOLFGUARD.md`](WOLFGUARD.md).

## Upgrading from a previous VanguardMod version

```bash
# 1. Stop the server.
# 2. Replace the entire vanguard/ directory contents.
rm -rf vanguard/*
unzip /tmp/vanguard-v0.4.4-server.zip
# 3. Restart.
```

Back up any of your own `.cfg` files in `vanguard/` before the `rm`.
If your server's homepath is the install directory (no separate
`fs_homepath`), also keep `vanguard/wolfguard/` — it holds the WolfGuard
deny cache (v0.9.0+) and telemetry.
If you unpack over an existing install instead of replacing it, delete
the previous `vanguard_v*.pk3` yourself (otherwise clients are offered
both), and when coming from v0.7.x also the loose `cgame*` / `ui*`
files: since v0.8.0 the server ZIP no longer ships them (clients take
`cgame`/`ui` from the pk3), so they would only be stale leftovers.

**v0.8.x → v0.9.0:** same ZIP layout, so the steps above are all you
need, and no config change is required: without `wg_bridge` on the
command line there is no WolfGuard enforcement and no deny cache, and
cup servers keep their client cvar rules (`wg_cvarrules` empty = the
v0.8.1 behaviour). New in `games.log` (no names or IPs):
`WolfGuard: cvarrules=<name> rules=<n> bytes=<b>` after every map load
with a rule set, and `WolfGuard: cvar_violation …` for `rate`/`snaps`
outside the rules (log only). Fun servers can opt into throwing knives
(`vg_fun_throwknives 1`). `wg_bridge`, `wg_bridge_secret` and
`wg_appeal_url` are set at server start on the command line, not over
rcon — see "WolfGuard agent" above; the agent itself is not publicly
available yet.

Connected clients will pull the new `.pk3` automatically on next
connect (visible as a brief "Awaiting downloads…" prompt). Old
client caches are addressed by hash, so the new pk3 with its new
filename is downloaded fresh.

## Troubleshooting

**Server logs `failed to load qagame.mp.<arch>.so`:**
You unpacked into the wrong directory or the binaries don't match
the server architecture. Verify with `file vanguard/qagame.mp.x86_64.so`.

**Connecting client logs `Couldn't load default.cfg`:**
The client is connecting before the pk3 finishes downloading. Try
again — if persistent, check that `vanguard_vX.Y.Z.pk3` is readable
on the server.

**Client crashes on connect:**
Likely a version mismatch — make sure both your server's
`vanguard_vX.Y.Z.pk3` and the client's local cache are the same
version. Force a re-download by deleting the client's
`~/.etlegacy/vanguard/vanguard_v*.pk3`.

For deeper issues, see the project's GitHub issues or the
maintainer contact in `COPYRIGHT`.

---

**Copyright Notice**

Copyright (c) 2026 wahke (https://vanguardmod.com)  
Copyright (c) 2026 VanguardMod Project Contributors

Licensed under GPL-3.0-or-later. Part of VanguardMod project.
Built on ETLegacy (https://www.etlegacy.com).

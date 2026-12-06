# Local test server

Reproducible setup for bringing up an `etlded` instance that loads
VanguardMod against an isolated home path, so the WolfGuard layer can be
seen firing in real server logs without touching a production install.

## Prerequisites

  - Original Wolfenstein: Enemy Territory paks at `etmain/pak0.pk3`,
    `etmain/pak1.pk3`, `etmain/pak2.pk3`. These are copyrighted assets,
    are listed in `.gitignore`, and never enter the repo. Copy them in
    from a legitimate WET install.
  - The mod was built into `build/vanguard/` per the bootstrap flags
    (see `BOOTSTRAP.md`). The launcher relies on the `vanguard/`
    symlink pointing at that directory and creates it (gitignored) if it
    is missing.
  - System library: `libminizip-dev` (engine PK3 handling). Install once:
    `sudo apt install -y libminizip-dev`.

## Build the server binary

A separate build directory keeps the engine artefacts away from the
mod-only `build/`:

    cmake -B build-server \
        -DBUILD_CLIENT=OFF -DBUILD_SERVER=ON -DBUILD_MOD=OFF \
        -DBUNDLED_LIBS=OFF -DCROSS_COMPILE32=OFF \
        -DFEATURE_CURL=OFF -DFEATURE_SSL=OFF -DFEATURE_AUTH=OFF \
        -DFEATURE_AUTOUPDATE=OFF -DFEATURE_IRC_SERVER=OFF \
        -DFEATURE_TRACKER=OFF \
        -DFEATURE_LUA=OFF -DFEATURE_OMNIBOT=OFF -DFEATURE_DBMS=OFF \
        -DFEATURE_RATING=OFF -DFEATURE_PRESTIGE=OFF \
        -DINSTALL_EXTRA=OFF
    cmake --build build-server -j

Most optional features are disabled deliberately so the dependency
surface stays small (no curl, ssl, sqlite, lua etc. needed). Output:
`build-server/etlded.x86_64`.

### Upstream patch carried locally

`src/qcommon/common.c` had `#include "q_unicode.h"` inside
`#ifdef FEATURE_DBMS`, but `Q_UTF8_*` is referenced unconditionally in
the same file. With `FEATURE_DBMS=OFF` this fails compile. The
include has been moved outside the DBMS guard. This is a latent
upstream bug — only manifests for builds that turn DBMS off.

## Run the server

    ./scripts/testserver/run.sh

This:

  1. Verifies `etlded.x86_64` and `etmain/pak0.pk3` are present.
  2. Stages `scripts/testserver/server.cfg` into
     `~/.etlegacy-vanguard-test/vanguard/server.cfg` so the engine's
     filesystem search picks it up via `+exec server.cfg`.
  3. Launches `etlded.x86_64` with `dedicated 1`, `fs_game vanguard`,
     `fs_homepath ~/.etlegacy-vanguard-test`, the rig's local rcon
     password `vgtest` (`VG_RCON_PASSWORD`, see
     `scripts/testserver/rig-env.sh`; never use it on a reachable
     server) and `+map oasis` (`run.sh <map> [+set cvar value ...]`
     picks another map and overrides `server.cfg`, e.g.
     `run.sh oasis +set sv_pure 1`).
  4. Redirects all output to `scripts/testserver/server.log`.

Stop with `Ctrl+C` (sends SIGINT — clean shutdown via the engine's
signal handler). Tail the log live from another shell:

    tail -F scripts/testserver/server.log

## What "working" looks like

The server log should contain, in order (colour codes such as `^7`
removed):

    execing server.cfg
    Initializing vanguard game v0.8.x
    ------- Game Initialization -------
    gamename: vanguard
    ========================================================
      VANGUARDMOD v0.8.x
    --------------------------------------------------------
      WolfGuard:    phase 2 bridge (verdicts via agent)
      Provider:     bridge off (no enforcement)
      ...
    Game Initialization completed in 0.<...> seconds
    Omni-Bot Initialization completed in 0.<...> seconds

  - `gamename: vanguard` confirms the `MODNAME` cmake macro propagated
    correctly (i.e. the rename from "legacy" landed).
  - The banner block is `WG_PrintStartupBanner()` from `G_InitGame`
    (`src/game/wolfguard/wg_banner.c`); its two WolfGuard lines prove
    that the WolfGuard layer is compiled in and the bridge provider is
    linked (`docs/WOLFGUARD.md` "Startup banner"; `bridge off` with the
    default `wg_bridge ""`). v0.8.x printed `Provider: null`, v0.8.0
    `WolfGuard: [ NOT INCLUDED ]` there instead. The bridge itself has
    game-free tests: `tests/wolfguard/run_tests.sh` (also run by CI).
    `/vg_link` (account linking) has its own game-free contract test:
    `tests/vg_link/run_tests.sh` (also run by CI), with the SHA-256
    vectors the vanguardmod.com poller tests against.
    The fun-mode map settings ("for mappers") have a game-free test of
    their whitelist and sidecar parser, `tests/funmap/run_tests.sh`
    (also run by CI), and a headless smoke test with its own `etlded`
    on port 27995, `tests/funmap/smoke.sh <etlded> <qagame.so>
    <mod-dir> <etmain>` (sidecar in a pk3, worldspawn keys via the
    stock `maps/<map>.ent` override, cup lock, `vg_fun_mapsettings`,
    operator override, map change; run by hand).
    The translated texts (`vg_Tr`, German catalogue) have game-free
    tests too: `tests/i18n/run_tests.sh` (also run by CI,
    `docs/I18N.md`).
    The key bindings page (Options → Controls → VANGUARDMOD, v0.15.0)
    has a game-free consistency test, `tests/keybinds/run_tests.sh`
    (also run by CI): menu bind lines vs. `g_bindings` in
    `src/ui/ui_shared.c`, the command tables, no default binds, and the
    suggested keys of `docs/INSTALL_CLIENT.md` free in both stock
    layouts. In the game: ESC, then the hotkeys `O` → `C` → `V` open the
    page; arrow keys + ENTER start the "press a key" capture.
    The skeleton math of the multi-region hitbox (renderer-exact bone
    lerp, `src/game/bg_vg_skel.c`) has a game-free test,
    `tests/hitbox/run_tests.sh` (also run by CI). The offline
    measurement against the real WET skeleton (old server formula vs.
    renderer, per animation) is `python3 -I
    tests/hitbox/compare_skeleton.py <path to etmain/pak0.pk3>` (needs
    the non-free assets, run by hand).

If the banner does not appear, the layer is not actually being called
from qagame; double-check that `build/vanguard/qagame.mp.x86_64.so`
contains the symbols (`nm | grep WG_`) and that the `vanguard/`
symlink resolves.

## Full rig: server + bots + client, scripted

`run.sh` alone gives a server. The complete local test rig (dedicated
server with bots plus one real client on a virtual X display, rcon,
regression check, movement smoke test, screenshots) is scripted in
`scripts/testserver/` and documented in
[`scripts/testserver/README.md`](../scripts/testserver/README.md):

    scripts/testserver/rig-up.sh          # server + bots + client
    scripts/testserver/check.sh my-label  # 13 checks, must say 13/13
    scripts/testserver/jump-test.sh       # 3 jumps, fall-deaths=0
    scripts/testserver/rig-down.sh        # always stop it again

## Files & paths

| Where                                 | What                                                |
|---------------------------------------|-----------------------------------------------------|
| `build-server/etlded.x86_64`          | The dedicated server binary (gitignored)            |
| `vanguard/` (symlink → `build/vanguard/`) | Mod modules, found by the engine via fs_game   |
| `scripts/testserver/server.cfg`       | Server configuration source of truth                |
| `scripts/testserver/run.sh`           | Launcher (`run.sh [map [engine args]]`)             |
| `scripts/testserver/*.sh`, `*.py`     | Rig scripts, see `scripts/testserver/README.md`     |
| `scripts/testserver/server.log`       | Run log (gitignored, overwritten each run)          |
| `scripts/testserver/client.log`       | Rig client log (gitignored)                          |
| `~/.etlegacy-vanguard-test/`          | Isolated fs_homepath, outside the repo              |

`build-server/` and `scripts/testserver/server.log` are listed in
`.gitignore` and must stay there. `~/.etlegacy-vanguard-test/` lives
outside the repo and needs no entry.

## Bots (Omni-Bot)

The test server runs Omni-Bot so we can populate it with AI players for
hitbox visualisation and gameplay-feature shakeouts. The qagame mod is
built with `FEATURE_OMNIBOT=ON` (Linux only — Windows cross builds stay
off) and dlopen()s `omnibot_et.x86_64.so` from `vanguard/omni-bot/` at
map load.

### Where the runtime comes from

The Omni-Bot runtime (~26MB tarball) is not in any apt repo. The
bootstrap fetches it from `https://mirror.etlegacy.com/omnibot/` on
first run and caches it under `vendor/omnibot-runtime/`. The cache
survives `rm -rf build`, so subsequent bootstraps skip the download.

After the Linux mod build, `bootstrap.sh` copies the cached tree into
`build/vanguard/omni-bot/`. The engine resolves `omnibot_path` relative
to the **process working directory**, not to `fs_game/`. Its default,
`vanguard/omni-bot`, works because `run.sh` starts `etlded` from the repo
root, where `vanguard/` links to `build/vanguard/`. If you start the
server from anywhere else, pass an absolute path:
`+set omnibot_path /abs/path/to/build/vanguard/omni-bot`.

If `mirror.etlegacy.com` is unreachable, place the tarball manually at
`vendor/omnibot-runtime/omnibot-linux-latest.tar.gz` and re-run
`scripts/bootstrap.sh` — it will pick up the file from the cache
without trying to fetch.

### Server cvars

Already set in `scripts/testserver/server.cfg`:

  - `bot_enable 1`     — engine-side master switch (CVAR_LATCH; must
                         be set before `+map`)
  - `omnibot_enable 1` — qagame-side switch
  - `omnibot_path` is deliberately left at its default
    (`vanguard/omni-bot`, relative to the working directory — see above)

If any of these is missing or set late, qagame logs `Omni-bot library
not loaded` and `bot addbot` will fail silently.

### What "working" looks like

In the server log shortly after `Game Initialization completed`:

    Omni-bot Loaded: <version>
    Loaded mapscript: <map>.gm

If you instead see `Failed to load Omni-bot` or `omnibot_et.so: cannot
open shared object file`, check that `build/vanguard/omni-bot/omnibot_et.x86_64.so`
exists and that `omnibot_path` matches the directory name.

### Bot commands (rcon / server console)

  - `bot addbot <team> <skill> [name] [classnum]`
    - team: `axis` or `allies`
    - skill: `1` (easy) … `5` (very hard)
    - example: `bot addbot allies 3 BotJim`
  - `bot kickbot <name|number>` — remove one
  - `bot kickbots` — clear all
  - `bot maxbots <n>` — cap auto-spawned bots (some mapscripts auto-fill teams)
  - `bot debug 1` — verbose Omni-Bot logging
  - `bot goals` / `bot waypoints` — debug overlays (need cheats and a
    spectating client; useful with `vanguard_dev 1`)

For hitbox screenshots: spawn 1-2 bots, free-cam to them with `noclip`
+ `cg_thirdperson 1` (both unlocked by `sv_cheats 1` which dev mode
sets automatically), and snap with `screenshotJPEG`.

### Updating the runtime

Delete the cache and re-bootstrap to pull a newer Omni-Bot:

    rm -rf vendor/omnibot-runtime/
    ./scripts/bootstrap.sh


---

**Copyright Notice**

Copyright (c) 2026 wahke (https://vanguardmod.com)  
Copyright (c) 2026 VanguardMod Project Contributors

Licensed under GPL-3.0-or-later. Part of VanguardMod project.
Built on ETLegacy (https://www.etlegacy.com).

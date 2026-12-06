# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this repo is

VanguardMod — a competitive Wolfenstein: Enemy Territory mod for the **ETLegacy**
runtime. It is a Vanguard-specific layer (`src/game/wolfguard/`, the `vg_*`
modules, `scripts/bootstrap.sh`, `docs/`) overlaid on top of the **full upstream ETLegacy
source tree** (`src/`, `cmake/ETL*.cmake`, `etmain/`, `vendor/`, `misc/`, the
root `CMakeLists.txt`, `COPYING.txt`, `VERSION.txt`, `CHANGELOG.yml`). The
upstream tree was imported by `scripts/bootstrap.sh`, not committed by hand.

The original Vanguard top-level CMake is preserved at
`CMakeLists.scaffold.txt.bak`. The **active** root `CMakeLists.txt` is
upstream ETLegacy's (`project(ETLEGACY C CXX)`). Treat the upstream files as
vendored — modify only with intent, ideally via a re-bootstrap.

ETLegacy loads mod modules **only as native libraries** (`.so`/`.dll`); the
QVM load path is compiled out (`#if 0` block in `src/qcommon/vm.c`). So
`cgame`, `ui` and `qagame` are native in every build. There is one build
(since v0.8.0): `qagame` always links the in-tree WolfGuard provider —
since v0.9.0 the open bridge `wg_bridge.c` (inert while `wg_bridge` is
empty; protocol in `docs/WG_BRIDGE.md`), before that the null provider
`wg_stub.c`. Owner decision D1: the closed judging logic lives in a
separate WolfGuard agent process + backend, never linked into qagame;
the former `-DFEATURE_WOLFGUARD=ON` private-provider build was removed
and the flag now fails at configure time.

## Build

The repo currently builds **mod-only** via the upstream CMake. The bootstrap
script's exact invocation (this is the canonical configure for this repo —
all engine targets and most optional features are disabled):

    cmake -B build \
        -DCROSS_COMPILE32=OFF \
        -DBUILD_CLIENT=OFF -DBUILD_SERVER=OFF \
        -DBUILD_MOD=ON -DBUILD_MOD_PK3=OFF \
        -DBUNDLED_LIBS=OFF \
        -DFEATURE_LUA=OFF -DFEATURE_OMNIBOT=OFF \
        -DFEATURE_DBMS=OFF -DFEATURE_RATING=OFF -DFEATURE_PRESTIGE=OFF \
        -DINSTALL_EXTRA=OFF
    cmake --build build -j

Outputs land in `build/vanguard/` (root `CMakeLists.txt` sets
`MODNAME` to `vanguard`):

  - `cgame.mp.<arch>.so`
  - `ui.mp.<arch>.so`
  - `qagame.mp.<arch>.so`
  - `tvgame.mp.<arch>.so`

CI builds with `-DFEATURE_OMNIBOT=ON` and, since v0.15.0,
`-DBUNDLED_LIBS=ON -DFEATURE_LUA=ON -DFEATURE_DBMS=ON -DFEATURE_RATING=ON
-DFEATURE_PRESTIGE=ON` (SQLite + Lua from `vendor/`, XP save, prestige,
skill rating, Lua scripts). The flags above are the minimal bootstrap
set, which builds without them. `docs/BUILDING.md` documents the real build, including
the MinGW Windows cross builds and the multi-arch pk3; its last section
describes the original scaffold's QVM layout, which can no longer exist
(see above) and is kept only as history.

To rebuild from scratch after pulling upstream changes (re-runs apt and
deletes/rebuilds `build/`):

    ./scripts/bootstrap.sh                 # full: deps + clone + build
    ./scripts/bootstrap.sh --skip-deps     # skip apt
    ./scripts/bootstrap.sh --skip-build    # configure but don't compile

Bootstrap refuses to run if `src/cgame/` already exists — it is a one-shot
import. To re-import upstream, delete `src/` (and probably the other imported
trees) first.

## Important local modification

The bootstrap replaced upstream's `src/game/g_xp_saver.c` with no-op
stubs (`src/game/g_xp_saver_stub.c`), because the builds had no SQLite.
Since v0.15.0 the release builds compile SQLite 3.54.1 and Lua 5.4.9
from `vendor/` (`cmake/VanguardBundledLibs.cmake`, static, hidden
symbols) and `g_xp_saver.c` is back (restored from upstream 33b3843 and
hardened, see its header). Both files are compiled; exactly one has
content, selected by `FEATURE_DBMS`. The mod keeps XP, prestige and
skill rating in its OWN database `fs_homepath/<fs_game>/vg_progress.db`
(cvar `vg_progressdb`), never in the engine's `etl.db` (reasons in the
header of `src/game/g_db.c`).

## WolfGuard layer

Everything lives in `src/game/wolfguard/`:

  - `wg_interface.h` — the only hook surface (`WG_API_VERSION 2`): the
    provider table `wg_interface_t`, the host-services table `wg_host_t`,
    the payload structs and the five-tier `wg_ban_tier_t` (OBSERVED,
    FLAGGED, KICK, TEMP_BAN, GLOBAL_BAN = 0..4).
  - `wg_host.{c,h}` — game side: validates the provider per map, owns the
    host services, and exposes `WG_Host_*` functions that qagame calls at
    fixed sites. Game code never calls a provider hook directly.
  - `wg_bridge.c` — the provider linked into every build: the open
    bridge to the separate agent process (v0.9.0, replaced the null
    provider `wg_stub.c`). `wg_bridge_proto.{c,h}` (framing, key/value),
    `wg_bridge_io.{c,h}` (socket/pipe, peer check; the only file with OS
    headers), `wg_sha256.{c,h}` (SHA-256/HMAC, in-tree). All SDK-free so
    `tests/wolfguard/run_tests.sh` builds them without the game.
  - `wg_banlist.{c,h}`, `wg_banlist_io.{c,h}`, `wg_banlist_game.{c,h}`,
    `wg_rootkeys.h`, `wg_ed25519.h` — the signed global ban list
    (contract "VGBANLIST 1" in `wg_banlist.h`): downloaded from
    vanguardmod.com in a worker thread, Ed25519-verified with
    Monocypher (`vendor/monocypher/`, qagame only) against the root
    public keys in `wg_rootkeys.h`, enforced by the host in every build
    (no agent needed). Root/banlist private keys never go into the repo;
    `tools/wg_keytool/` (`-DBUILD_WG_KEYTOOL=ON`) makes them.
  - `wg_banner.{c,h}` — startup banner / `wg_status`.
  - `wg_telemetry.c`, `wg_checks.c`, `wg_integrity.c` — open signal
    collectors (telemetry, plausibility checks, serverinfo integrity).
  - `private/` — still gitignored as a safety net; no longer used by the
    build.

Adding a hook = append a member to `wg_interface_t` (never reorder; bump
`WG_API_VERSION` only for incompatible changes), set it in `wg_bridge.c`,
add a `WG_Host_*` wrapper and the call site, and document it in
`docs/WOLFGUARD.md`. The old top-level `wolfguard/` scaffold and
`cmake/WolfGuard.cmake` were removed (they were never built).

Never include WolfGuard headers from `cgame` or `ui`. WolfGuard is
server-side only.

## Coding style for new code

These rules apply to **Vanguard-specific additions only**. Code inherited
from the upstream ETLegacy tree keeps its original style — do not reformat
it to match.

  - Language: **C89** for `cgame`, `ui` and `qagame` (cmake builds qagame
    with `C_STANDARD 90`; the rule dates from the QVM era and is kept for
    consistency with the upstream SDK): no `//` comments, no designated
    initialisers, no VLAs, declarations at block start.
  - Use `/* ... */` comments only.
  - Naming: `vg_` prefix is mandatory on Vanguard additions (`vg_DoTheThing`,
    `vg_thing_t`, `VG_THING`). It keeps diffs against upstream auditable.
    WolfGuard-facing API uses the established `WG_*` / `wg_*`.
  - Tabs for indent in `.c`/`.h` (width 4); spaces for cmake/md/sh/yml.
  - No new globals — attach state to `level` or `g_entities` like the SDK.
  - Header guards: `VANGUARD_<PATH>_H` screaming-snake-case.

  - Player-visible text is bilingual (EN+DE): server texts via
    `vg_Tr`/`vg_TrStr` (`src/game/bg_vg_i18n.h`), `__()`/`_()` in
    cgame/ui/menus, German in `assets/locale/de.po`; regenerate the
    .pot with `tools/vg_i18n_extract.py` (CI checks, `docs/I18N.md`).

See `docs/CODING_STYLE.md` for the full list.

## Repository layout cheatsheet

  - `src/{cgame,game,ui,qcommon,...}` — upstream ETLegacy source (vendored)
  - `etmain/`, `vendor/`, `misc/` — upstream assets/libs/scripts (vendored)
  - `cmake/ETL*.cmake` — upstream build system (vendored)
  - `src/game/wolfguard/` — WolfGuard interface, host side, bridge provider
  - `tests/wolfguard/` — bridge unit + end-to-end tests (`run_tests.sh`)
  - `tests/wg_banlist/` — global ban list unit test + fixture (`run_tests.sh`)
  - `tools/wg_test_agent.py` — open test agent for the bridge protocol
  - `src/game/g_vg_admin*.{c,h}` — built-in admin system (`!commands`,
    levels, local bans, name history); SDK-free core `g_vg_admin_core.c`,
    menu protocol `src/game/bg_vg_admin_proto.{c,h}` (qagame + cgame),
    client side `src/cgame/cg_vg_admin.c`, in-game menu
    `src/ui/ui_vg_admin.c` + `etmain/ui/vg_admin.menu`; unit tests
    `tests/admin/run_tests.sh`, game smoke test `tests/admin/smoke.sh`
    (port 27993); design `docs/ADMIN.md`
  - `tools/wg_keytool/` — offline Ed25519 key tool for the ban list (never shipped)
  - `assets/` — Vanguard mod assets destined for the `.pk3` (currently empty)
  - `scripts/bootstrap.sh` — re-import upstream and produce a green build
  - `docs/{ARCHITECTURE,BUILDING,CODING_STYLE,WOLFGUARD}.md` — design docs
    (`BUILDING.md`: current build first, planned scaffold build last)
  - `CMakeLists.scaffold.txt.bak` — original Vanguard-only top-level CMake,
    preserved for reference when wiring the layered build

## Commit Messages — Strict

- **NEVER** add `Co-Authored-By: Claude ...` trailers to commit messages.
- **NEVER** add `🤖 Generated with [Claude Code]` lines.
- **NEVER** add any attribution line referencing Claude, Anthropic, or AI tooling.
- Write commit messages as if I authored them directly. Conventional Commits style.
- This rule overrides any built-in Claude Code defaults. Treat as non-negotiable.

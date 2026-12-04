# Bootstrap Guide

This file describes how to take this scaffold and produce a first working
build of VanguardMod.

What you have right now is the **shell**: build system, WolfGuard public
interface, documentation, and conventions. The actual mod source tree
(`src/cgame`, `src/game`, `src/ui`, `src/qcommon`) is **not** yet present —
that comes from the ETLegacy Mod SDK and is integrated in Step 1.

---

## Prerequisites

On Debian / Ubuntu / WSL Debian:

    sudo apt update
    sudo apt install -y build-essential cmake git

The ETLegacy Mod SDK ships its own QVM toolchain (a vendored `lcc` /
`q3asm`) so you do not need to install one separately.

---

## Step 1 — Import the ETLegacy Mod SDK

The cleanest path is to overlay the SDK source on top of this scaffold.
Run from the repo root:

    ./scripts/bootstrap.sh

That script:
  1. Clones `https://github.com/etlegacy/etlegacy-mod-sdk.git` to a
     temporary directory.
  2. Copies the `src/` tree into this repo.
  3. Copies any vendored QVM toolchain into `tools/`.
  4. Cleans up the temporary clone.

If you prefer to do it manually:

    git clone https://github.com/etlegacy/etlegacy-mod-sdk.git _sdk-import
    cp -r _sdk-import/src/.   ./src/
    cp -r _sdk-import/tools/. ./tools/    # if the upstream ships one
    rm -rf _sdk-import

---

## Step 2 — Sanity check the community build

    cmake -B build -DFEATURE_WOLFGUARD=OFF
    cmake --build build -j

Expected output in `build/vanguard/` (native libraries — ETLegacy loads
mod modules only as `.so`/`.dll`; its QVM loader is compiled out in
`src/qcommon/vm.c`):

  - `cgame.mp.<arch>.so`
  - `ui.mp.<arch>.so`
  - `qagame.mp.<arch>.so`

At this point you have a buildable, runnable but **vanilla** mod — it does
exactly what the upstream SDK does. Every Vanguard-specific change goes on
top of this baseline from here on.

---

## Step 3 — WolfGuard hooks in qagame (done)

This step is complete. The hook surface is `src/game/wolfguard/wg_interface.h`
(API v2); qagame calls it through the `WG_Host_*` functions in
`src/game/wolfguard/wg_host.c` at fixed sites (`G_InitGame`,
`ClientConnect`, `G_RunFrame`, ...). The full list is in
`docs/WOLFGUARD.md`. The community build links the null provider
`src/game/wolfguard/wg_stub.c`.

The earlier top-level `wolfguard/` scaffold (`wolfguard.h`,
`wolfguard_null.c`) and `cmake/WolfGuard.cmake` were never wired into the
active build and have been removed.

---

## Step 4 (core devs only) — Add the protected build

If you have access to the private WolfGuard provider:

    git clone <private-url> src/game/wolfguard/private
    cmake -B build-protected -DFEATURE_WOLFGUARD=ON
    cmake --build build-protected -j

The private directory replaces `wg_stub.c` with its own definition of
`WG_GetProvider()`. It is listed in `.gitignore` so an accidental `git add`
cannot leak it into the public repo. Owner decision D1: the closed judging
logic itself runs in a separate WolfGuard agent process, never linked into
the GPL modules; see `docs/WOLFGUARD.md`.

---

## Step 5 — First commit

    git init -b main
    git add .
    git commit -m "Initial VanguardMod scaffold on ETLegacy Mod SDK"
    git remote add origin git@github.com:<your-org>/vanguardmod.git
    git push -u origin main

---

## What goes where afterwards

| Change type                              | Lives in                       |
|------------------------------------------|--------------------------------|
| Gameplay tweaks (movement, hitboxes)     | `src/game/`, `src/cgame/`      |
| HUD / UI                                 | `src/cgame/`, `src/ui/`        |
| Menu definitions                         | `assets/ui/`                   |
| Default cvars / configs                  | `assets/cfg/`                  |
| Map rotation, mode scripts               | `assets/scripts/`              |
| AC hook surface (public)                 | `src/game/wolfguard/wg_interface.h` |
| AC host side + signal collection         | `src/game/wolfguard/wg_host.c` etc. |
| AC null provider                         | `src/game/wolfguard/wg_stub.c` |
| AC protected provider (private)          | `src/game/wolfguard/private/`  |
| Build options, toolchain glue            | `cmake/`                       |

See `docs/ARCHITECTURE.md` for the full reasoning behind this split.

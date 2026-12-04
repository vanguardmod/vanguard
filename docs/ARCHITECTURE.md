# Architecture

This document describes how the VanguardMod project is structured across
repositories, build flavours, and trust boundaries.

## Two-repo strategy

VanguardMod lives in two separate Git repositories:

### Public repo: `vanguard`

  - Full mod source (derived from the ETLegacy Mod SDK)
  - `cgame`, `ui`, `qagame` — all gameplay, networking, UI code
  - WolfGuard **hook surface** (`src/game/wolfguard/wg_interface.h`),
    its **host side** (`wg_host.c`: dispatch, host services, the open
    signal collectors) and the **null provider** (`wg_stub.c`)
  - Build system, docs, conventions

  License: GPL-3.0-or-later. Forkable, auditable, contributable.

### Private repo: `wolfguard`

  - Design documents for the anti-cheat (`docs/DESIGN.md`)
  - The closed **WolfGuard agent**: a separate process on the game
    server host that receives the signals qagame collects, judges them
    (rules, statistics), keeps a local ban cache and talks to the
    vanguardmod.com backend (planned, DESIGN.md phase 1, P1.8)

  License: proprietary. Access limited to vetted core developers.

Owner decision D1 (2026-12-04): the mod stays fully open and only
**collects signals and enforces verdicts**. The judging logic is never
linked into the GPL modules; it lives in the agent process and in the
backend. Which rules run on the game server and which only in the
backend is switched per server by the owner via a signed policy
(decision D2, DESIGN.md §6.9).

## Build flavours

ETLegacy loads mod modules **only as native libraries** (`.so` /
`.dll`): the QVM load path in `src/qcommon/vm.c` is compiled out
(`#if 0` after `VMI_NATIVE`). Every module is therefore native in every
build, and a server operator could always replace `qagame` with their
own build.

| Flavour    | qagame form           | WolfGuard provider             | How produced                         |
|------------|-----------------------|--------------------------------|--------------------------------------|
| Community  | native `.so` / `.dll` | null provider (`wg_stub.c`)    | `-DFEATURE_WOLFGUARD=OFF` (default)  |
| Protected  | native `.so` / `.dll` | from `src/game/wolfguard/private/` | `-DFEATURE_WOLFGUARD=ON`          |

Client modules (`cgame`, `ui`) are **identical** between flavours and
live in the same `.pk3`. The open signal collection in the host side
(telemetry, plausibility checks, integrity status) is the same in both
flavours; a provider only adds a consumer for those signals.

Because the server operator controls the machine, integrity cannot be
made technically impossible to break. Instead the planned agent
verifies the loaded mod binaries against the official build hashes and
answers backend challenges; a server that fails loses its "WolfGuard
protected" status, its reports and its access to global bans (server
trust, DESIGN.md §6.9).

## Trust model

| Actor                       | Sees public repo | Sees private repo | Can ship Protected |
|-----------------------------|------------------|-------------------|--------------------|
| Anyone on the internet      | yes              | no                | no                 |
| Public-repo contributors    | yes              | no                | no                 |
| Core developers (vetted)    | yes              | yes               | yes                |
| Server admins (registered)  | binaries         | no                | yes (binary only)  |

Server admins who want to run a protected server **never** build the
protected qagame themselves — they download a signed binary from
vanguardmod.com after registering their server. This keeps the private
code on a small set of build hosts and out of every server admin's
filesystem.

## Update flow

1. Public mod change → public repo PR → review → merge → tag.
2. Tagged build runs in CI on a build host that has the private repo
   cloned in. Both community and protected artefacts are produced.
3. Community `.pk3` is published openly. Protected qagame binaries are
   pushed to vanguardmod.com, signed, and offered to registered servers
   on next check-in.

## Distribution strategy: self-contained `.pk3`

ETLegacy refuses to UDP-download loose `.so` / `.dll` modules from a
server (security feature — a hostile server could otherwise push native
code to every connecting client). Mods therefore have to bundle their
modules inside a `.pk3`, and the engine fetches that `.pk3` over UDP
when the client lacks it locally.

Two strategies were considered:

  - **Lean.** Pack only `cgame` and `ui` (the client-side modules) for
    the host platform actually being built. This is what upstream
    ETLegacy does for its own `legacy_*.pk3`. Smallest archive, but a
    Windows player connecting to a Linux-built mod gets nothing
    runnable; you'd have to publish per-platform `.pk3`s and rely on
    the player picking the right one.

  - **Self-contained (chosen).** Pack every architecture variant of
    every module — `cgame`, `qagame`, `tvgame`, `ui` × Linux x86_64,
    Windows x86_64, Windows x86 — into one multi-arch `.pk3`. Larger
    (~23 MiB plus mod assets), but a single archive serves every
    client and every listen-server / TV-spectator scenario. The engine
    picks the right binary by filename at load time.

The trade-off: ~10 MiB of extra download per first-time connect in
exchange for one canonical artefact and zero per-platform packaging
churn. For a competitive mod with cup spectators (`tvgame`) and
self-hosted scrim servers (listen-server `qagame`), the self-contained
flavour is the only one that "just works" across the user base.

The `.pk3` is produced by upstream's `BUILD_MOD_PK3=ON` target with
Vanguard-specific patches in `cmake/ETLBuildMod.cmake`:

  - Activision pak0/1/2 and `mp_bin.pk3` are filtered out of the
    bundled etmain set, so the genuine WET paydata can sit in your
    local `etmain/` for testing without leaking into a redistributable.
  - Cross-built Windows DLLs from `build-windows/` and
    `build-windows-32/` are staged into the working dir before tar.
  - The tar list is extended with `qagame` and `tvgame` (upstream
    packs only client-side `cgame` + `ui`) and the Windows DLL
    basenames.

See `docs/BUILDING.md` for the build commands.

## Why is the judging logic in a separate process?

Anything shipped inside a mod module (`.pk3` or a server-side `.so`) can
be disassembled by whoever holds it, and linking closed code into the
GPL modules is a licensing problem (D1). A separate agent process keeps
the rules out of the modules, cannot crash the game server, can be
updated without a mod release, and does its network I/O outside the
game thread. The most valuable statistical rules never leave the
backend at all.

## Why not use ETLegacy itself as the host (fork the engine)?

Considered and rejected. Forking the engine means:

  - Players need a custom client to play. Fragments the user base.
  - Every ETLegacy security/portability fix becomes a manual merge.
  - Maintenance cost grows linearly with engine drift.

Staying a mod on the stock engine (open modules + closed agent process
+ backend) gives us the anti-cheat depth we want without dragging the
entire engine along for the ride.


---

**Copyright Notice**

Copyright (c) 2026 wahke <info@wahke.lu> (https://wahke.lu)  
Copyright (c) 2026 VanguardMod Project Contributors

Licensed under GPL-3.0-or-later. Part of VanguardMod project.
Built on ETLegacy (https://www.etlegacy.com).

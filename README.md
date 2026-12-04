# VanguardMod

A competitive Wolfenstein: Enemy Territory mod for the **ETLegacy** runtime,
designed from the ground up for ESL/cup play. VanguardMod is **not** a fork of
NoQuarter, NitMod, Jaymod, Silent or ETPub — it is a clean, opinionated build
on top of the ETLegacy Mod SDK with a strong, military-toned identity.

VanguardMod ships in two flavours that share the same client-side code (`cgame.qvm`,
`ui.qvm`) and differ only in the server-side `qagame` module:

| Build       | `qagame` form    | WolfGuard | Distribution         |
|-------------|------------------|-----------|----------------------|
| Community   | QVM              | null stub | public `.pk3`        |
| Protected   | native `.so`/`.dll` | linked  | server-registered    |

The Protected build is gated by server registration on
[vanguardmod.com](https://vanguardmod.com) and ships with **WolfGuard**, an
exclusive, closed-source anti-cheat with a centralized global ban database.

## Status

Early bootstrap — no gameplay code yet. See `BOOTSTRAP.md` for the next steps
to bring in the ETLegacy Mod SDK source tree and produce the first build.

## Build Modes

VanguardMod exposes a single CMake flag, `FEATURE_WOLFGUARD`, that switches
between the two flavours described above. The community build is the default
and produces a fully functional binary that any server operator can run.

### Community build (default)

    cmake -B build
    cmake --build build

Produces a binary without anti-cheat. Suitable for any server. The startup
banner prints `WolfGuard:    [ NOT INCLUDED ]`. The mod runs identically
to the protected build minus the WolfGuard hook execution.

### Protected build (requires WolfGuard access)

    git clone git@github.com:vanguardmod/wolfguard.git src/game/wolfguard/private
    cmake -B build -DFEATURE_WOLFGUARD=ON
    cmake --build build

Restricted to servers registered at https://vanguardmod.com. The
`src/game/wolfguard/private/` directory is in `.gitignore` and is only
populated on trusted build hosts. Configuring with `FEATURE_WOLFGUARD=ON`
without that directory present fails fast with a helpful error.

The `wg_status` server console command re-prints the WolfGuard banner at
any time so admins can re-check the build mode of a running server.

## Layout

    .
    ├── BOOTSTRAP.md              ← read this first
    ├── CMakeLists.txt            ← top-level build entry
    ├── cmake/                    ← CMake helpers (WolfGuard switch, etc.)
    ├── wolfguard/                ← public AC interface + null provider
    │   ├── wolfguard.h
    │   ├── wolfguard_null.c
    │   └── private/              ← (gitignored) closed-source impl, core devs only
    ├── src/                      ← mod source (populated from ETLegacy Mod SDK)
    │   ├── cgame/
    │   ├── game/
    │   ├── ui/
    │   └── qcommon/
    ├── assets/                   ← UI, cfg, scripts that go into the .pk3
    ├── docs/                     ← architecture, build, style, WolfGuard design
    ├── scripts/                  ← helper scripts
    └── tools/                    ← QVM toolchain (lcc/q3asm) if vendored

## Quick start (community build)

    ./scripts/bootstrap.sh                 # pulls in the ETLegacy Mod SDK
    cmake -B build -DVANGUARD_WITH_WOLFGUARD=OFF
    cmake --build build -j

Outputs land in `build/vanguard/`.

## Supported platforms

Every release (and every PR, as a CI check) is built for all platforms
ET: Legacy ships an engine for:

| Platform | Client (`cgame`/`ui` in the pk3) | Server (`qagame`/`tvgame` in the server ZIP) | Bots (Omni-bot) |
|---|---|---|---|
| Linux x86_64 | yes | yes | yes |
| Linux i386 (32-bit) | yes | yes | yes |
| Linux aarch64 (ARM64) | yes | yes | yes |
| Linux armv7 (32-bit ARM) — best effort, self-compiled engines only | yes | yes | no |
| Windows x64 | yes | yes | yes |
| Windows x86 (32-bit) | yes | yes | yes |
| macOS, universal (Intel + Apple Silicon) | yes | yes | yes |

Not built: Windows ARM64 (no such ET: Legacy engine; Windows-on-ARM runs
the x64 build), Android (not yet), BSDs. Details, file names and the
engine source they are derived from: `docs/BUILDING.md` → "Platform
matrix".

## Documentation

- `docs/ARCHITECTURE.md` — two-repo strategy, build flavours, trust model
- `docs/BUILDING.md`     — full build instructions and CMake options
- `docs/WOLFGUARD.md`    — anti-cheat hook surface and detection tiers
- `docs/CODING_STYLE.md` — naming conventions, C standard, formatting

## License

GPL-2.0-or-later — see `LICENSE`. VanguardMod inherits this from the ETLegacy
Mod SDK lineage. WolfGuard's private implementation is **not** GPL and is
distributed only to trusted core developers under separate terms.

# Building VanguardMod

This describes the build as it works **today** (the same commands
`.github/workflows/ci.yml` and `release.yml` run). The planned
QVM + protected-WolfGuard layout is at the end, under
[Planned build layout](#planned-build-layout-not-wired-yet).

## What gets built

VanguardMod is built with upstream ETLegacy's CMake (root
`CMakeLists.txt`, `MODNAME` = `vanguard`). Only the mod modules are
compiled; the engine targets stay off. All modules are **native
shared libraries** — there is no QVM build at the moment.

| Platform | Build dir | Output in `<build dir>/vanguard/` |
|---|---|---|
| Linux x86_64 | `build/` | `cgame.mp.x86_64.so`, `ui.mp.x86_64.so`, `qagame.mp.x86_64.so`, `tvgame.mp.x86_64.so` |
| Windows x64 (MinGW cross) | `build-windows/` | `cgame_mp_x64.dll`, `ui_mp_x64.dll`, `qagame_mp_x64.dll`, `tvgame_mp_x64.dll` |
| Windows x86 (MinGW cross) | `build-windows-32/` | `cgame_mp_x86.dll`, `ui_mp_x86.dll`, `qagame_mp_x86.dll`, `tvgame_mp_x86.dll` |

The directory names matter: the Linux pk3 step picks up the DLLs from
exactly `build-windows/vanguard/` and `build-windows-32/vanguard/`.

## Prerequisites (Debian / Ubuntu)

    sudo apt-get install -y build-essential cmake pkg-config ninja-build git
    sudo apt-get install -y mingw-w64      # only for the Windows cross builds

cJSON is vendored under `vendor/cjson/` (v1.7.18, MIT) and compiled
into each module, so `libcjson-dev` is not needed (important for the
MinGW targets, which have no system cJSON).

Clone with full history (`git clone` without `--depth`): the version
string comes from `git describe --tags`.

## Linux build

    cmake -B build \
        -DCROSS_COMPILE32=OFF -DBUILD_MOD_PK3=OFF -DFEATURE_OMNIBOT=ON \
        -DBUILD_CLIENT=OFF -DBUILD_SERVER=OFF -DBUILD_MOD=ON \
        -DBUNDLED_LIBS=OFF -DFEATURE_LUA=OFF \
        -DFEATURE_DBMS=OFF -DFEATURE_RATING=OFF -DFEATURE_PRESTIGE=OFF \
        -DINSTALL_EXTRA=OFF
    cmake --build build -j

Add `-G Ninja` if you prefer Ninja. `FEATURE_OMNIBOT=ON` compiles the
Omni-bot glue into qagame; the bot library itself is a runtime
download (see `docs/TESTING.md`).

## Windows builds (cross-compiled on Linux)

    # x64
    cmake -B build-windows \
        -DCMAKE_TOOLCHAIN_FILE=cmake/Toolchain-cross-mingw-x64-linux.cmake \
        -DCROSS_COMPILE32=OFF -DBUILD_MOD_PK3=OFF \
        -DFEATURE_OMNIBOT=ON -DFORCE_OMNIBOT=ON \
        -DBUILD_CLIENT=OFF -DBUILD_SERVER=OFF -DBUILD_MOD=ON \
        -DBUNDLED_LIBS=OFF -DFEATURE_LUA=OFF \
        -DFEATURE_DBMS=OFF -DFEATURE_RATING=OFF -DFEATURE_PRESTIGE=OFF \
        -DINSTALL_EXTRA=OFF
    cmake --build build-windows -j

    # x86: same flags, but
    #   -B build-windows-32
    #   -DCMAKE_TOOLCHAIN_FILE=cmake/Toolchain-cross-mingw-linux.cmake
    #   -DCROSS_COMPILE32=ON

## Mod distribution `.pk3`

ETLegacy refuses to UDP-download loose `.so`/`.dll` modules to clients,
so clients get the mod as one multi-arch `.pk3`. It is built by the
Linux build with `-DBUILD_MOD_PK3=ON` (patched upstream `mod_pk3` target
in `cmake/ETLBuildMod.cmake`):

1. Build both Windows flavours first (above).
2. Configure the Linux build **after** that, with `-DBUILD_MOD_PK3=ON`
   (the DLL list is globbed at configure time), then build.
3. Result: `build/vanguard/vanguard_<version>.pk3` with the Linux `.so`
   files, whichever Windows DLLs were found, and the open-source mod
   assets from `etmain/`.

The genuine Activision paks (`pak0/1/2.pk3`, `mp_bin.pk3`) are never
packed, and they are also removed again from the staged
`build/vanguard/` folder (which doubles as the test server's `fs_game`
directory), even if your local `etmain/` contains them for testing.

### Version string

- Tagged commit: `vX.Y.Z` → `vanguard_vX.Y.Z.pk3`.
- Untagged local commit: `<last tag>_dirty` (CI: the full
  `git describe` string). This is expected for dev builds.
- No `.git/` at all (tarball): the `VANGUARD_VERSION` file is used.
  `scripts/release.sh` keeps it in sync; if you tag by hand, update it.
- Override: `-DCI_ETL_TAG=vX.Y.Z -DCI_ETL_DESCRIBE=vX.Y.Z` (what
  `release.yml` passes).

## Releases

Pushing a `v*` tag runs `.github/workflows/release.yml`: Windows x64 and
x86 in parallel, then Linux + pk3, then a GitHub Release with
`vanguard-<tag>-server.zip` and `vanguard-<tag>-client.zip`. See
`docs/CI.md`.

## Local test server

Engine binaries (`etlded`, `etl`) and the server/client test rig are
covered in `docs/TESTING.md`.

## Cleaning

    rm -rf build build-windows build-windows-32

CMake does not write outside the given build directory, except the
pk3 step, which stages into `build/vanguard/`.

## Planned build layout (not wired yet)

The original scaffold (preserved in `CMakeLists.scaffold.txt.bak` and
`cmake/WolfGuard.cmake`) targets a different layout. **None of this
works with the active root `CMakeLists.txt`** — kept here as the design
target:

- **Community build:** `cgame`/`ui`/`qagame` as QVMs, null WolfGuard
  provider, public pk3.
- **Protected build (core devs only):** private WolfGuard checked out
  into `wolfguard/private/`, configured with
  `-DVANGUARD_WITH_WOLFGUARD=ON`, producing a native server-only
  `qagame` that is distributed to registered servers, never via the
  public pk3.
- Options planned for that layout: `VANGUARD_MOD_NAME` (default
  `vanguard`), `VANGUARD_WITH_WOLFGUARD` (default `OFF`).

Wiring this is BOOTSTRAP.md Step 3/4 (WolfGuard integration).

---

**Copyright Notice**

Copyright (c) 2026 wahke <info@wahke.lu> (https://wahke.lu)  
Copyright (c) 2026 VanguardMod Project Contributors

Licensed under GPL-3.0-or-later. Part of VanguardMod project.
Built on ETLegacy (https://www.etlegacy.com).

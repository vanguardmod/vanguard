# Building VanguardMod

This describes the build as it works **today** (the same commands
`.github/workflows/build-all.yml` runs for CI and releases). The planned
QVM layout of the original scaffold is summarised at the end, under
[Planned build layout](#planned-build-layout-historical).

## What gets built

VanguardMod is built with upstream ETLegacy's CMake (root
`CMakeLists.txt`, `MODNAME` = `vanguard`). Only the mod modules are
compiled; the engine targets stay off. All modules are **native
shared libraries** — there is no QVM build at the moment.

## Platform matrix

Every release ships the mod for every platform ET: Legacy 2.83.2
itself ships an engine for, plus 32-bit ARM Linux as best effort. CI
(`.github/workflows/build-all.yml`, macOS in
`.github/workflows/build-macos.yml`) builds and verifies all of them on
every PR and every release tag.

All platforms are **required** except macOS, which is **optional**: a
release is never published without one of the required platforms, but
it is published without macOS when the macOS runner is late, and macOS
is added to it afterwards (`docs/CI.md` "Timeouts and the macOS runner
queue", `docs/RELEASE_PROCESS.md` "macOS backfill").

| Platform | CI runner / toolchain | Module file names (`<m>` = cgame, ui, qagame, tvgame) | Omni-bot | Status |
|---|---|---|---|---|
| Linux x86_64 | `ubuntu-22.04`, native | `<m>.mp.x86_64.so` | yes | built + verified |
| Linux i386 (32-bit) | `ubuntu-22.04`, gcc-multilib, `CROSS_COMPILE32=ON` | `<m>.mp.i386.so` | yes | built + verified |
| Linux aarch64 (ARM64, e.g. Raspberry Pi 64-bit, ARM servers) | `ubuntu-22.04-arm`, native | `<m>.mp.aarch64.so` | yes | built + verified |
| Linux armv7 (32-bit ARM, armhf) | `ubuntu-22.04`, `arm-linux-gnueabihf` cross (`cmake/Toolchain-cross-armhf-linux.cmake`) | `<m>.mp.arm.so` | **no** (no 32-bit ARM bot library exists) | built + verified, best effort: ET: Legacy publishes no armv7 engine, only self-compiled engines use it |
| Windows x64 | `ubuntu-22.04`, MinGW-w64 cross | `<m>_mp_x64.dll` | yes (`FORCE_OMNIBOT=ON`) | built + verified |
| Windows x86 (32-bit) | `ubuntu-22.04`, MinGW-w64 cross, `CROSS_COMPILE32=ON` | `<m>_mp_x86.dll` | yes (`FORCE_OMNIBOT=ON`) | built + verified |
| macOS (Intel + Apple Silicon) | `macos-latest`, Apple clang, `CMAKE_OSX_ARCHITECTURES="x86_64;arm64"` | `<m>_mac` (one universal Mach-O, **no** extension) | yes (`FORCE_OMNIBOT=ON`, runtime `omnibot_et_mac.so`) | built + verified; **optional** in releases (may come by backfill, see above) |
| Windows ARM64 | — | — | — | **N/A**: ET: Legacy ships no Windows ARM64 engine, and the engine would name the module `cgame_mp_x64.dll` anyway (below). Windows-on-ARM runs the x64 engine under emulation, which loads our x64 DLLs. |
| Android (arm64-v8a) | — | would be `lib<m>.mp.android.arm64-v8a.so` | — | **not built yet** (needs the Android NDK; open item) |
| FreeBSD / OpenBSD / NetBSD | — | `<m>.mp.fbsd.<arch>.so` etc. | — | **N/A**: no official ET: Legacy builds |

"Verified" = `scripts/ci/verify-mod-libs.sh` checked the exact file
name, the architecture via `file` (bitness + instruction set, both
slices for macOS), the exported entry points `dllEntry` and `vmMain`,
and — where Omni-bot is enabled — that the Omni-bot glue is compiled
into qagame. The packaging job then checks with
`scripts/ci/verify-release-layout.sh` that the pk3 and the server ZIP
contain every platform. `scripts/ci/mod-platforms.sh` is the single
list of platforms/names all of this uses.

### Why exactly these file names (engine source references)

The engine never scans the mod directory; it asks for exactly one
name per module and platform. All references are to the ET: Legacy
2.83.2 engine source in this repository:

- `src/qcommon/qcommon.h`, `Sys_GetDLLName()`:
  Windows `x "_mp_" ARCH_STRING DLL_EXT`, macOS `x DLL_EXT`,
  Android `"lib" x ".mp.android." ARCH_STRING DLL_EXT`, BSDs
  `x ".mp.fbsd." ...`, everything else (Linux)
  `x ".mp." ARCH_STRING DLL_EXT`.
- `src/qcommon/q_platform.h`, `ARCH_STRING` / `DLL_EXT`:
  Linux `__i386__` → `i386`, `__x86_64__` → `x86_64`, `__aarch64__` →
  `aarch64`, `__arm__` → `arm` (hence `cgame.mp.arm.so`, not
  `armv7l`; `cmake/ETLPlatform.cmake` carries a VANGUARDMOD patch so
  the build names the file that way), `DLL_EXT ".so"`;
  Windows `_WIN64` → `x64` (for **every** 64-bit Windows, ARM64
  included — the reason Windows ARM64 is N/A), `_WIN32` → `x86`,
  `DLL_EXT ".dll"`; macOS `DLL_EXT "_mac"` and no arch in the name.
- `src/sys/sys_main.c`, `Sys_TryLibraryLoad()` (`__APPLE__` branch):
  for `cgame_mac` the engine tries (1) a zipped `.bundle` (the old
  W:ET layout), (2) an **extension-less dylib/bundle** — what we ship,
  and what upstream's `cmake/ETLPlatform.cmake` produces
  (`LIB_SUFFIX "_mac"`, `CMAKE_SHARED_MODULE_SUFFIX ""`), (3)
  `cgame_mac.dylib`. One universal binary covers Intel and Apple
  Silicon, matching ET: Legacy's own universal macOS engine
  (`cmake/ETLBuildMod.cmake` "Enabling MacOS x86_64 and Arm builds on
  mods").
- `src/sys/sys_main.c`, `Sys_LoadGameDll()`: on clients the module is
  first extracted from the pk3 to `fs_homepath`
  (`FS_CL_ExtractFromPakFile`) — but only when the caller passes
  `extract=qtrue`. `src/client/cl_cgame.c` and `src/client/cl_ui.c`
  do (`VM_Create("cgame"/"ui", qtrue, ...)`), `src/server/sv_game.c`
  does not (`VM_Create("qagame"/"tvgame", qfalse, ...)`). Hence:
  **cgame/ui go into the pk3, qagame/tvgame ship loose** in the server
  ZIP.
- `src/server/sv_client.c` (pure check) looks up
  `Sys_GetDLLName("cgame")` / `("ui")` inside the pk3s — again only
  the client modules.

### Omni-bot per platform

The Omni-bot runtime (`mirror.etlegacy.com/omnibot/omnibot-linux-latest.tar.gz`,
shipped in the server ZIP under `vanguard/omni-bot/`) contains
`omnibot_et.so` (Linux i386), `omnibot_et.x86_64.so`,
`omnibot_et.aarch64.so`, `omnibot_et.dll` (Windows x86),
`omnibot_et_x64.dll` and a universal `omnibot_et_mac.so`. qagame picks
the name in `Omnibot_LoadLibrary()`
(`vendor/Omnibot/Common/BotLoadLibrary.cpp`). There is no 32-bit ARM
library, so the armv7 qagame is built with `FEATURE_OMNIBOT=OFF` (with
it on, it would try to dlopen the i386 library). On MinGW and macOS,
`FEATURE_OMNIBOT` needs `FORCE_OMNIBOT=ON`, because the
`cmake_dependent_option` in `CMakeLists.txt` only enables it by default
for MSVC and Linux.

## Prerequisites (Debian / Ubuntu)

    sudo apt-get install -y build-essential cmake pkg-config ninja-build git
    sudo apt-get install -y mingw-w64      # only for the Windows cross builds
    sudo apt-get install -y gcc-multilib g++-multilib            # Linux i386
    sudo apt-get install -y gcc-arm-linux-gnueabihf g++-arm-linux-gnueabihf   # Linux armv7
    sudo apt-get install -y gcc-aarch64-linux-gnu g++-aarch64-linux-gnu       # Linux aarch64 (cross)

cJSON is vendored under `vendor/cjson/` (v1.7.18, MIT) and compiled
into each module, so `libcjson-dev` is not needed (important for the
MinGW targets, which have no system cJSON).

SQLite and Lua are vendored too (since v0.15.0), so no `libsqlite3-dev`
or `liblua5.4-dev` is needed either:

| Library | Version | Path | Licence | Used by |
|---|---|---|---|---|
| SQLite (amalgamation) | 3.54.1 | `vendor/sqlite3/` | public domain | qagame (XP save, prestige, skill rating, LuaSQL), tvgame (LuaSQL) |
| Lua | 5.4.9 | `vendor/lua/` (library sources only) | MIT | qagame, tvgame (`lua_modules`) |

Why vendored and how:

- Upstream ETLegacy builds its bundled libraries from the
  `etlegacy-libs` submodule (`libs/`), which this repository does not
  import. Before v0.15.0 every build therefore ran with
  `-DBUNDLED_LIBS=OFF -DFEATURE_LUA=OFF -DFEATURE_DBMS=OFF`, and
  `g_xpSaver`, `g_prestige`, `g_skillRating` and `lua_modules` did
  nothing. Now `-DBUNDLED_LIBS=ON` in a mod-only build (no `libs/`)
  makes `cmake/ETLBundledLibs.cmake` include
  `cmake/VanguardBundledLibs.cmake`, which builds the targets the
  upstream CMake expects (`bundled_sqlite3`, `bundled_lua_int`) from
  `vendor/`. Any other `BUNDLED_*` option stops the configure step with
  a clear error, because it would need `libs/`.
- Both are linked **statically** and their symbols stay hidden
  (`-fvisibility=hidden` on Linux/macOS, only `dllEntry`/`vmMain`
  exported from the DLLs): no new runtime dependency for server owners,
  and on Linux the module's `sqlite3_*` calls can never be bound to the
  engine's own SQLite copy. `scripts/ci/verify-mod-libs.sh` checks this
  for every platform (check 5).
- SQLite is compiled with `SQLITE_THREADSAFE=0` (the game uses it from
  the main thread only) and `SQLITE_OMIT_LOAD_EXTENSION` (no dlopen);
  Lua with `LUA_USE_POSIX` but without `LUA_USE_DLOPEN`, and the mod
  removes the C-module searchers at run time on every platform
  (`src/game/g_lua.c`).
- The files are byte-identical to the official release archives.
  `scripts/ci/verify-vendored-libs.sh` (run in `ci.yml`) downloads the
  pinned archives, checks the published checksums and compares every
  file. To update a library, replace the files from the new release,
  then update the table and pins in that script, this table, the
  version strings in `cmake/VanguardBundledLibs.cmake`, `NOTICE` and
  `ACKNOWLEDGEMENTS.md`.

To build without them (for example to bisect), configure with
`-DBUNDLED_LIBS=OFF -DFEATURE_LUA=OFF -DFEATURE_DBMS=OFF
-DFEATURE_RATING=OFF -DFEATURE_PRESTIGE=OFF`; `g_xp_saver_stub.c` then
replaces the XP saver.

Size cost (Linux x86_64, stripped): qagame 1.96 MB -> 3.89 MB, tvgame
0.25 MB -> 2.13 MB; cgame grows by about 15 KB (prestige/rating
display), ui is unchanged. The client pk3 is practically unchanged
because qagame/tvgame are not in it.

Clone with full history (`git clone` without `--depth`): the version
string comes from `git describe --tags`.

## Linux build

    cmake -B build \
        -DCROSS_COMPILE32=OFF -DBUILD_MOD_PK3=OFF -DFEATURE_OMNIBOT=ON \
        -DBUILD_CLIENT=OFF -DBUILD_SERVER=OFF -DBUILD_MOD=ON \
        -DBUNDLED_LIBS=ON -DFEATURE_LUA=ON \
        -DFEATURE_DBMS=ON -DFEATURE_RATING=ON -DFEATURE_PRESTIGE=ON \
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
        -DBUNDLED_LIBS=ON -DFEATURE_LUA=ON \
        -DFEATURE_DBMS=ON -DFEATURE_RATING=ON -DFEATURE_PRESTIGE=ON \
        -DINSTALL_EXTRA=OFF
    cmake --build build-windows -j

    # x86: same flags, but
    #   -B build-windows-32
    #   -DCMAKE_TOOLCHAIN_FILE=cmake/Toolchain-cross-mingw-linux.cmake
    #   -DCROSS_COMPILE32=ON

## Other Linux architectures

Same flags as the Linux build above, with:

    # i386 (32-bit x86): gcc-multilib, -m32 via CROSS_COMPILE32
    cmake -B build-linux-i386 -DCROSS_COMPILE32=ON -DFEATURE_OMNIBOT=ON ...

    # aarch64: CI builds natively on an ARM64 runner; from x86_64 use
    # the upstream cross toolchain file
    cmake -B build-linux-aarch64 \
        -DCMAKE_TOOLCHAIN_FILE=cmake/Toolchain-cross-aarch64-linux.cmake \
        -DCROSS_COMPILE32=OFF -DFEATURE_OMNIBOT=ON ...

    # armv7 (armhf): VanguardMod toolchain file, no Omni-bot
    cmake -B build-linux-armv7 \
        -DCMAKE_TOOLCHAIN_FILE=cmake/Toolchain-cross-armhf-linux.cmake \
        -DCROSS_COMPILE32=OFF -DFEATURE_OMNIBOT=OFF ...

(`...` = `-DBUILD_MOD_PK3=OFF -DBUILD_CLIENT=OFF -DBUILD_SERVER=OFF
-DBUILD_MOD=ON -DBUNDLED_LIBS=ON -DFEATURE_LUA=ON -DFEATURE_DBMS=ON
-DFEATURE_RATING=ON -DFEATURE_PRESTIGE=ON -DINSTALL_EXTRA=OFF`.)
`CROSS_COMPILE32` cannot be used for ARM (`cmake/ETLPlatform.cmake`
refuses `CROSS_COMPILE32 AND ETL_ARM`); a toolchain file is the
upstream-recommended way (`cmake/ETLCrossCompile32.cmake` notice).

## macOS build (on a Mac)

Needs Xcode command-line tools and CMake.

    cmake -B build-macos \
        '-DCMAKE_OSX_ARCHITECTURES=x86_64;arm64' \
        -DFEATURE_OMNIBOT=ON -DFORCE_OMNIBOT=ON \
        -DBUILD_MOD_PK3=OFF -DBUILD_CLIENT=OFF -DBUILD_SERVER=OFF -DBUILD_MOD=ON \
        -DBUNDLED_LIBS=ON -DFEATURE_LUA=ON \
        -DFEATURE_DBMS=ON -DFEATURE_RATING=ON -DFEATURE_PRESTIGE=ON \
        -DINSTALL_EXTRA=OFF
    cmake --build build-macos -j

Result: `build-macos/vanguard/{cgame,ui,qagame,tvgame}_mac`, each a
universal Mach-O (`file` shows `x86_64` and `arm64`). Quote the
architectures — the `;` is a shell command separator otherwise.

## Checking a build

    scripts/ci/verify-mod-libs.sh <platform> <build dir>/vanguard
    # e.g. scripts/ci/verify-mod-libs.sh linux-armv7 build-linux-armv7/vanguard

It also works on stripped modules (CI runs it after
`scripts/ci/strip-mod-libs.sh`, see "Debug info" below).

Platform names: `linux-x86_64`, `linux-i386`, `linux-aarch64`,
`linux-armv7`, `windows-x64`, `windows-x86`, `macos`. Install `llvm`
(for `llvm-nm`/`llvm-objdump`) to check PE and Mach-O files on Linux.

## Global ban list: key tool and test build

Two developer-only CMake switches, both `OFF` by default and never set
by the release workflows (details: `docs/WOLFGUARD.md`, "Global ban
list"):

    -DBUILD_WG_KEYTOOL=ON       # build/tools/wg_keytool (POSIX only, not installed or shipped)
    -DWG_BANLIST_TEST_ROOT=ON   # qagame also trusts a TEST root key from wg_banlist_testroot

`qagame` itself always compiles the vendored Monocypher
(`vendor/monocypher/`, as C99, byte-identical to upstream) and links
the platform threads library on POSIX (`find_package(Threads)`); no
other dependency. Unit test: `tests/wg_banlist/run_tests.sh`.

## Mod distribution `.pk3`

ETLegacy refuses to UDP-download loose `.so`/`.dll` modules to clients,
so clients get the mod as one multi-platform `.pk3`. It is built by the
Linux x86_64 build with `-DBUILD_MOD_PK3=ON` (patched upstream `mod_pk3`
target in `cmake/ETLBuildMod.cmake`):

1. Build the other platforms first (above).
2. Configure the Linux build **after** that, with `-DBUILD_MOD_PK3=ON`
   (the module list is globbed at configure time), then build.
   `VANGUARD_EXTRA_MOD_DIRS` (a `;`-list) says where the other
   platforms' modules are; default
   `build-windows/vanguard;build-windows-32/vanguard`. Example with
   everything built locally:

       cmake -B build -DBUILD_MOD_PK3=ON ... \
         "-DVANGUARD_EXTRA_MOD_DIRS=$PWD/build-windows/vanguard;$PWD/build-windows-32/vanguard;$PWD/build-linux-i386/vanguard;$PWD/build-linux-aarch64/vanguard;$PWD/build-linux-armv7/vanguard"

   Only `cgame`/`ui` files matching the engine's naming patterns are
   picked up; a name that appears in two directories is a configure
   error; a file with this build's own name is skipped (the fresh
   native build wins).
3. Result: `build/vanguard/vanguard_<version>.pk3` with `cgame` + `ui`
   for this Linux build and every platform found, plus the open-source
   mod assets from `etmain/`.

### Release pk3 / ZIP layout

    vanguard_<ver>.pk3
      cgame.mp.x86_64.so   ui.mp.x86_64.so
      cgame.mp.i386.so     ui.mp.i386.so
      cgame.mp.aarch64.so  ui.mp.aarch64.so
      cgame.mp.arm.so      ui.mp.arm.so
      cgame_mp_x64.dll     ui_mp_x64.dll
      cgame_mp_x86.dll     ui_mp_x86.dll
      cgame_mac            ui_mac
      ... etmain/ assets, ui/version_generated.h

    vanguard-<ver>-server.zip
      INSTALL.md  LICENSE  COPYRIGHT  NOTICE
      vanguard/
        qagame.mp.{x86_64,i386,aarch64,arm}.so  tvgame.mp.{x86_64,i386,aarch64,arm}.so
        qagame_mp_{x64,x86}.dll                 tvgame_mp_{x64,x86}.dll
        qagame_mac                              tvgame_mac
        vanguard_<ver>.pk3
        description.txt
        omni-bot/ (runtime for Linux i386/x86_64/aarch64, Windows, macOS)

    vanguard-<ver>-client.zip
      INSTALL.md  LICENSE
      vanguard/vanguard_<ver>.pk3  vanguard/description.txt

Up to v0.7.x the pk3 also contained `qagame`/`tvgame` for Linux x86_64
and Windows. They were never loaded from there (see "Why exactly these
file names"), so since v0.8.0 they are left out: smaller client
download (roughly 2 MB per platform less). The server ZIP no longer contains loose
`cgame`/`ui` either — a server never loads them, clients take them from
the pk3.

**Release completed by the macOS backfill** (macOS missed packaging):
the main pk3 and the server ZIP lack the `_mac` modules at first; the
backfill then adds to both ZIPs

    vanguard/zzz_vanguard_modules_<ver>.pk3   cgame + ui for all 7 platforms
    vanguard/qagame_mac  vanguard/tvgame_mac  (server ZIP only)

and leaves `vanguard_<ver>.pk3` byte-identical. Why a second pk3 with
all platforms instead of a rebuilt main pk3 or a mac-only pk3
(`sv_pure` and re-download reasons): `docs/RELEASE_PROCESS.md` "macOS
backfill".

The genuine Activision paks (`pak0/1/2.pk3`, `mp_bin.pk3`) are never
packed, and they are also removed again from the staged
`build/vanguard/` folder (which doubles as the test server's `fs_game`
directory), even if your local `etmain/` contains them for testing.

### Debug info: stripped in releases (since v0.8.0)

Linux builds compile with `-ggdb` in every build type
(`cmake/ETLPlatform.cmake`), so about 70 % of each Linux `.so` is DWARF
debug info. A local build keeps it (you want it while developing). CI
strips it before packaging, with `scripts/ci/strip-mod-libs.sh`:

| Platform | What CI does | Tool |
|---|---|---|
| Linux x86_64 / i386 / aarch64 | `strip --strip-debug` | the runner's binutils `strip` |
| Linux armv7 | `strip --strip-debug` | `arm-linux-gnueabihf-strip` (comes with the cross gcc) |
| Windows x64 / x86 | `strip --strip-debug` if the DLL has `.debug_*` sections — today it does (15-55 % of each DLL), despite the `-s` link flags in `cmake/ETLPlatform.cmake`; the PE export table stays | `x86_64-w64-mingw32-strip` / `i686-w64-mingw32-strip` |
| macOS | `strip -x` (local symbols only; the Release build has no `-g`, so the gain is small, ~3-10 %), then ad-hoc re-sign (`codesign --force --sign -`): strip invalidates the linker's ad-hoc signature, and arm64 Macs refuse unsigned code | Apple `strip`, `codesign` |

`--strip-debug` removes only the `.debug_*` sections: the dynamic
symbol table (the engine finds `dllEntry`/`vmMain` through it) and the
normal symbol table (function names in crash backtraces) stay, so
`nm -D` still lists both entry points. `verify-mod-libs.sh` runs on the
stripped files, and `verify-release-layout.sh` fails the run if any ELF
or PE module in the pk3/server ZIP still carries `.debug_*` sections.

Measured in CI (v0.8.0 prep): Linux `cgame` 6.8 MB → 1.9 MB, `qagame`
4.5 MB → 1.4 MB (every Linux arch about the same); Windows `cgame`
2.3 MB → 1.9 MB, `qagame` 3.9 MB → 3.3 MB; macOS `cgame` 3.1 MB →
2.9 MB. The pk3 went from 33.5 MB to 21.8 MB, the server ZIP from
76.8 MB to 57.7 MB.

The unstripped originals are kept as the CI artifact **`debug-symbols`**
(`debug-symbols/<platform>/<same file name>`; 7 days for PR/main runs,
90 days for tag runs). They are never put into the release ZIPs. To
debug a crash of a release build, download that artifact from the
release run, then either drop the unstripped file in place of the
shipped one on a test box, or point gdb at it for a core dump:
`gdb <engine binary> <core>` with `set solib-search-path
<dir with the unstripped files>` before loading the core (stripping
keeps the GNU build-id, so gdb can tell it is the same build).

To get the same files as CI locally:

    scripts/ci/strip-mod-libs.sh linux-x86_64 build/vanguard /tmp/vg-debug
    rm -f build/vanguard/vanguard_*.pk3 && cmake --build build --target mod_pk3

### Version string

- Tagged commit: `vX.Y.Z` → `vanguard_vXXX.YYY.ZZZ.pk3` since v0.16.0,
  every number zero-padded to three digits (`v0.16.0` →
  `vanguard_v000.016.000.pk3`); up to v0.15.0 `vanguard_vX.Y.Z.pk3`.
  Why: ETLegacy loads the pk3s of a mod folder sorted by name and the
  last one wins, so with plain numbers an old `vanguard_v0.8.0.pk3` in a
  player's folder sorted after (and shadowed) `vanguard_v0.15.0.pk3`
  outside `sv_pure`. Rule and reasoning: `cmake/VanguardPk3Name.cmake`
  and its shell twin `scripts/ci/pk3-name.sh` (`pk3-name.sh main vX.Y.Z`
  prints the name, `pk3-name.sh tag` undoes the padding); tests in
  `tests/pk3name/run_tests.sh`. The version shown in game is unchanged.
- Untagged local commit: `<last tag>_dirty` (CI: the full
  `git describe` string). This is expected for dev builds.
- No `.git/` at all (tarball): the `VANGUARD_VERSION` file is used.
  `scripts/release.sh` keeps it in sync; if you tag by hand, update it.
- Override: `-DCI_ETL_TAG=vX.Y.Z -DCI_ETL_DESCRIBE=vX.Y.Z` (what
  `release.yml` passes).

## UI logo assets

The VanguardMod logos the menus show (`etmain/ui/assets/vanguardmod/
logo_main.tga`, `logo_small.tga`, `logo_tiny.tga`, `logo_pause.tga`)
are generated from the master `assets-source/branding/logo_master.png`
(2048x2048 RGBA) by

    python3 scripts/branding/make-logos.py           # all four
    python3 scripts/branding/make-logos.py pause     # only one

Python standard library only (no PIL / ImageMagick), like the other
helper scripts. `main`/`small`/`tiny` are the whole master canvas scaled
down; `pause` (ESC menu, drawn at 80x80) is the emblem's tight alpha box
with a 3 % margin, so the "VANGUARDMOD" ribbon stays legible. Never crop
inside the emblem: until v0.13.0 the pause logo kept only the top 80 %
and cut the ribbon in half. Output is uncompressed 32-bit TGA with a
top-left origin, the format the engine loads.

## Releases

Pushing a `v*` tag runs `.github/workflows/release.yml`, which calls
`.github/workflows/build-all.yml` (five required platform builds in
parallel, then Linux x86_64 + debug-info strip + pk3 + ZIPs + layout
verification) next to the optional `.github/workflows/build-macos.yml`,
and then creates a draft GitHub Release with
`vanguard-<tag>-server.zip` and `vanguard-<tag>-client.zip` (macOS
included if it was ready in time, otherwise added later). Every PR runs the same `build-all.yml`
through `ci.yml`. See `docs/CI.md` and `docs/RELEASE_PROCESS.md`.

## Local test server

Engine binaries (`etlded`, `etl`) and the server/client test rig are
covered in `docs/TESTING.md`.

## Cleaning

    rm -rf build build-windows build-windows-32 build-linux-* build-macos

CMake does not write outside the given build directory, except the
pk3 step, which stages into `build/vanguard/`.

## Planned build layout (historical)

The original scaffold (preserved in `CMakeLists.scaffold.txt.bak`)
planned QVM modules for the community build. That layout cannot exist:
ETLegacy loads mod modules only as native libraries (the QVM loader is
compiled out in `src/qcommon/vm.c`). The scaffold's WolfGuard switch
(`cmake/WolfGuard.cmake`, `-DVANGUARD_WITH_WOLFGUARD`) was never wired in
and has been removed.

What exists instead: one build that always links the in-tree provider
(since v0.9.0 the open bridge to the agent, `src/game/wolfguard/wg_bridge.c`,
inert unless `wg_bridge` is set; before that the null provider
`wg_stub.c`). The later `-DFEATURE_WOLFGUARD=ON` switch
to a private provider (v0.6.0–v0.7.x) was removed in v0.8.0 as well
(decision D1: the closed WolfGuard part is a separate agent process);
passing it now stops the configure step. See `docs/WOLFGUARD.md`.

---

**Copyright Notice**

Copyright (c) 2026 wahke (https://vanguardmod.com)  
Copyright (c) 2026 VanguardMod Project Contributors

Licensed under GPL-3.0-or-later. Part of VanguardMod project.
Built on ETLegacy (https://www.etlegacy.com).

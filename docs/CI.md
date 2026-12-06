# CI / CD

VanguardMod has six GitHub Actions workflows:

| File | Trigger | Purpose |
|------|---------|---------|
| `.github/workflows/build-all.yml` | `workflow_call` only (reusable) | builds the 6 required platforms, the multi-platform pk3 and the server/client ZIPs (+ macOS if `build-macos` delivered in time), and verifies them |
| `.github/workflows/build-macos.yml` | `workflow_call` only (reusable) | the optional macOS universal build (`Build macos (optional)`, `continue-on-error`) |
| `.github/workflows/ci.yml` | push to main, PRs targeting main | fast Linux feature gates (`build-linux`) + FastDL script tests (`fastdl`) + `build-all` + `build-macos` |
| `.github/workflows/release.yml` | push of any tag matching `v*`; manual run with an existing tag | `build-all` + `build-macos` with the version pinned to the tag + GitHub Release; manual run = macOS backfill; after a backfill calls `fastdl.yml` |
| `.github/workflows/fastdl.yml` | release published; `workflow_call` from `release.yml`; manual run with a tag | uploads the release's mod pk3s to the FastDL web space and prunes old versions (`docs/FASTDL.md`) |
| `.github/workflows/fastdl-maps.yml` | hourly; manual run | regenerates `etmain/maps.txt` on the FastDL web space (`docs/FASTDL.md`) |

**Required vs optional platforms.** Linux x86_64/i386/aarch64/armv7 and
Windows x64/x86 are required: a missing or broken one fails the run and
blocks the release. macOS is optional (see "Timeouts and the macOS
runner queue" below for why): it never blocks packaging or a release,
and a release without it is completed later (`docs/RELEASE_PROCESS.md`
"macOS backfill"). The split lives in `scripts/ci/mod-platforms.sh`
(`VG_OPTIONAL_PLATFORMS`).

Runners: `ubuntu-22.04` (Linux x86_64/i386/armv7 and the MinGW
Windows cross builds), `ubuntu-22.04-arm` (Linux aarch64, native) and
`macos-latest` (macOS universal). GitHub-hosted ARM and macOS runners
are free for public repositories. There is no native Windows runner —
Windows builds are MinGW cross-compiles with the upstream toolchain
files (`cmake/Toolchain-cross-mingw-x64-linux.cmake`,
`cmake/Toolchain-cross-mingw-linux.cmake`); armv7 uses the VanguardMod
`cmake/Toolchain-cross-armhf-linux.cmake`. The platform list itself
lives in `scripts/ci/mod-platforms.sh` (see `docs/BUILDING.md`
"Platform matrix").

## Releasing

Cutting a release is a two-step manual process:

```bash
# 1. Bump version in the six-spot files + RELEASE_NOTES (per
#    docs/RELEASE_PROCESS.md), commit, push to main.
git push origin main

# 2. Tag the version-bump commit and push the tag.
git tag v0.4.4
git push origin v0.4.4
```

The tag-push triggers `release.yml`. Within ~6–7 minutes (at most ~35
if the macOS runner is slow to start, see below) a draft release will
appear at
`https://github.com/${REPO}/releases/tag/v0.4.4` with two assets:

- `vanguard-v0.4.4-server.zip` — `qagame`/`tvgame` for all 7
  platforms plus the multi-platform `vanguard_v0.4.4.pk3` and the
  Omni-bot runtime.
- `vanguard-v0.4.4-client.zip` — client `.pk3` only.

Since v0.10.0 the server ZIP also carries `manual/`
(the English and German PDF of the manual release pinned in
`docs/MANUAL_VERSION`; PDF only, none in the client ZIP), and
both PDFs are attached as separate assets
(`vanguardmod-manual-<manual tag>.pdf`, `...-de.pdf`). See
`docs/RELEASE_PROCESS.md` "Bundled manual".

Tags with a `-` suffix (`v0.8.0-rc1`) are marked as GitHub
pre-releases; see `docs/RELEASE_PROCESS.md` "Testing the pipeline with
a release candidate".

The release **starts as a draft** (controlled by the `RELEASE_DRAFT`
env at the top of `release.yml`). Review the assets in the GitHub
UI, then publish manually. After a few releases of confidence, flip
the env var to `"false"` to publish straight away.

## Workflow architecture

```
 ci.yml (PR / main)                 release.yml (tag v*)
   ├─ build-linux (feature gates)     ├─ plan
   ├─ all-platforms ─────────┐        ├─ build ─────────────┐ (build-all)
   └─ macos ··········┐      │        ├─ macos ···········┐ │ (build-macos)
                      ·      │        ├─ publish (needs build; changelog
                      ·      │        │   + GitHub Release, macOS note)
                      ·      │        └─ complete (needs publish + macos;
                      ·      │            only if macOS missed packaging:
                      ·      │            scripts/ci/backfill-macos.sh)
                      ·      ▼
                      · build-all.yml (reusable)
   build matrix, parallel, fail-fast off (REQUIRED platforms):
     linux-i386     ubuntu-22.04      gcc-multilib
     linux-aarch64  ubuntu-22.04-arm  native
     linux-armv7    ubuntu-22.04      arm-linux-gnueabihf cross
     windows-x64    ubuntu-22.04      MinGW cross
     windows-x86    ubuntu-22.04      MinGW cross
       each: configure → build → strip-mod-libs.sh → verify-mod-libs.sh
             → artifact mod-<platform> (stripped)
             + artifact debug-<platform> (unstripped originals, 1 day)
                      ·      │
   build-macos.yml    ·      │
     macos  macos-latest  universal x86_64+arm64, continue-on-error,
            same steps → artifact mod-macos / debug-macos
                      ·      ▼
   package (ubuntu-22.04, needs the required legs only):
     download mod-* → prebuilt/mod-<platform>/
     wait ≤ macos_wait_minutes (30) for "Build macos (optional)":
       success → download mod-macos, bundle it   (output macos=included)
       else    → package without macOS, warn     (output macos=missing,
                 verify with VG_SKIP_PLATFORMS=macos)
     fetch Omni-bot runtime (cached)
     cmake -B build -DBUILD_MOD_PK3=ON -DVANGUARD_EXTRA_MOD_DIRS=prebuilt/...
     build linux-x86_64 + pk3
     strip-mod-libs.sh linux-x86_64, regenerate pk3 → verify-mod-libs.sh linux-x86_64
     verify-release-layout.sh pk3
     fetch-manual.sh: gh release download of docs/MANUAL_VERSION from vanguardmod/docs
       (final tag: missing/broken → fail; rc tag / CI: warn, no manual/)
     assemble server ZIP (+ manual/) + client ZIP (no manual) → verify-release-layout.sh server-zip/client-zip
       (VG_EXPECT_MANUAL=<manual tag> when fetched; client-zip rejects manual/)
     artifact release-zips (+ layout listing on the run summary page)
     artifact manual (the EN + DE PDFs, only when fetched; release.yml attaches them)
     download debug-* → artifact debug-symbols (7 days; 90 for tags)
```

`release.yml` run manually (Actions → release → Run workflow, input
`tag`) is the **macOS backfill**: `plan` (tag and release must exist) →
`macos` (built at `refs/tags/<tag>`) → `complete`. Details and the pk3
reasoning: `docs/RELEASE_PROCESS.md` "macOS backfill".

### Debug info stripping and the `debug-symbols` artifact

Since v0.8.0 the shipped modules are stripped of debug info
(`scripts/ci/strip-mod-libs.sh`; per-platform tools and the reasoning
are in its header and in `docs/BUILDING.md` "Debug info"). Each build
leg strips **before** `verify-mod-libs.sh`, so the verified files are
exactly the shipped files, and the export/Omni-bot checks prove that
stripping kept the dynamic symbols. The package job strips its own
linux-x86_64 build and regenerates the pk3 (it was zipped from the
unstripped cgame/ui during the build). `verify-release-layout.sh` then
rejects any ELF/PE module with `.debug_*` sections in the pk3 or the
server ZIP.

The unstripped originals travel separately: every leg uploads
`debug-<platform>` (retention 1 day), the package job merges them with
its own into one **`debug-symbols`** artifact
(`debug-symbols/<platform>/<module>`), kept 7 days for PR/main runs and
90 days for release tags. `release.yml`'s publish job only downloads
`release-zips`, so debug files cannot end up in a GitHub Release.

### Why the package job must come last

`cmake/ETLBuildMod.cmake`'s `mod_pk3` target collects the other
platforms' `cgame`/`ui` with a `file(GLOB)` over
`VANGUARD_EXTRA_MOD_DIRS`, evaluated **at configure time**. So the
artifacts must be on disk before `cmake -B build` runs — hence
`needs: build` (and the macOS wait step before configure). A missing
artifact would not break cmake; it would silently produce a pk3 without
that platform. That is what `scripts/ci/verify-release-layout.sh` exists
for: it fails the run with e.g. `::error::pk3 vanguard_v0.8.1.pk3:
missing cgame.mp.arm.so (linux-armv7)`, and `release.yml`'s publish job
only runs after a fully green build — a release never lacks a required
platform. Only platforms listed in `VG_OPTIONAL_PLATFORMS` (macOS) can
be excused, via `VG_SKIP_PLATFORMS=macos`, which the package job sets
only when the macOS job did not deliver; naming a required platform
there is itself an error.

### Per-platform verification

`scripts/ci/verify-mod-libs.sh <platform> <dir>` runs in every build
leg and again (via `verify-release-layout.sh`) on the files extracted
from the finished pk3/ZIP:

(in the build legs this runs on the already *stripped* modules)

- exact file name the engine loads (`Sys_GetDLLName`),
- `file` architecture (bitness + instruction set; both slices of the
  macOS universal binary),
- exported `dllEntry` and `vmMain` (ELF dynamic symbols, PE export
  table, Mach-O per slice),
- Omni-bot glue in `qagame` (≥ 5 "omni" strings — the v0.5.2-rc1
  regression check, formerly only for Linux/Windows) on every platform
  that has an Omni-bot runtime (all but armv7),
- since v0.15.0, `qagame` and `tvgame`: the vendored SQLite (qagame)
  and Lua 5.4 are compiled in, appear in no dynamic dependency (ELF
  NEEDED, PE imports, Mach-O load commands: they must be static) and
  export no `sqlite3_*` / `lua_*` / `luaL_*` / `luaopen_*` symbol.

`build-linux` also runs `scripts/ci/verify-vendored-libs.sh`: it
downloads the pinned SQLite and Lua release archives, checks the
published checksums and compares every file in `vendor/sqlite3/` and
`vendor/lua/` byte for byte.

The Vanguard feature gates (string/symbol checks for vg_fun, perf
cache, branding, …) stay in `ci.yml`'s `build-linux` job: they test
source-level features, which are identical on every platform.
Its first step, "In-game changelogs match RELEASE_NOTES.md", needs no
build: it runs `tests/changelog/test_gen_changelogs.py` and
`tools/gen_changelogs.py --check`, which fails when `etmain/changelogs/`
(the in-game CHANGELOG menu) is not what `docs/RELEASE_NOTES.md`
produces. Fix: run `python3 tools/gen_changelogs.py` and commit.

### Timeouts and the macOS runner queue

Every job has a `timeout-minutes` (20 for Linux/Windows legs, 30 for
macOS, 75 for package = 30 build + up to 45 macOS wait), so a hung
build fails instead of blocking for the 6-hour GitHub default. Time
spent *waiting* for a runner is not covered by `timeout-minutes`.

That gap is what broke the v0.8.0 tag run: its macOS job was cancelled
while still queued, the package job (which then needed every leg) was
skipped, and so was publishing. Since then:

- macOS runs in its own workflow (`build-macos.yml`), next to
  `build-all`, and nothing `needs` it. The package job polls the run's
  job list (`gh api .../runs/<id>/jobs?filter=latest`, needs
  `actions: read`) for **`Build macos (optional)`** for at most
  `macos_wait_minutes` (default 30, clamped to 45) after the required
  legs are done. Normally macOS has finished by then and is bundled.
- If it has not (queued, failed, cancelled), packaging continues
  without it; the run summary and a `::warning::` say so, and
  `release.yml` publishes with a "macOS: not included yet" note and
  completes the release later (same run or manual backfill).
- `build-macos.yml` has `continue-on-error: true`, so a failed macOS
  build does not turn a PR or release run red. The job itself still
  shows its red result.

**PRs:** `main` has no required status checks. Merge when
`Build Linux x86_64` and `All platforms / …` are green. The `macOS /
Build macos (optional)` check is informational: if it is red because
of a real compile error, fix it before the next release (otherwise
that release ships without macOS until backfilled); if it is only
still queued, it does not block the merge. `ci.yml` cancels superseded
runs of the same PR (`concurrency`), so pushes do not pile up macOS
jobs.

### Omni-bot runtime fetch

The package job downloads the Omni-bot runtime tarball (~20 MB) in CI
and release runs alike, because the server ZIP ships it. It is cached
with `actions/cache@v4` keyed on the `scripts/bootstrap.sh` content
hash, so normally only the first run after a bootstrap.sh change hits
the mirror.

## Pre-flight checklist (before pushing a tag)

- [ ] `docs/RELEASE_NOTES.md` has a `## v0.X.Y — DATE — TITLE`
      section for the version you're tagging. The release workflow
      pulls the section as the GitHub Release body. (Falls back to
      `git log` if the section is missing — works but reads worse.)
- [ ] Six-spot version is consistent: `cmake/CMakeLists.scaffold.txt`,
      `docs/BUILDING.md`, `docs/DEV_MODE.md`, `scripts/bootstrap.sh`
      (4 places in that file). `grep -rn "v0\.X\.Y" --include="*.sh"
      --include="*.md" --include="*.txt"` should show exactly the
      expected six matches.
- [ ] CI (`ci.yml`) has been green for the commit you're about to tag —
      including all seven `All platforms / Build …` jobs and the
      package job.
- [ ] You've actually committed and pushed the version-bump commit
      to main before tagging — `git push origin main` first, then
      `git tag` + `git push origin <tag>`.
- [ ] The tag name matches the `v*` pattern (`v0.4.4`, `v1.0.0-rc1`).
      Tags without the leading `v` will not trigger the workflow.

## Local validation (optional, before tagging)

The release workflow runs the same cmake commands you can run by
hand. To smoke-test the whole sequence locally before pushing a
tag:

```bash
./scripts/bootstrap.sh --skip-deps --skip-build  # idempotent on a re-run
# (or use the manual sequence in docs/RELEASE_PROCESS.md)

VFLAGS=(-DCI_ETL_TAG=v0.4.4 -DCI_ETL_DESCRIBE=v0.4.4)
COMMON_FLAGS=(-DBUILD_CLIENT=OFF -DBUILD_SERVER=OFF -DBUILD_MOD=ON
              -DBUNDLED_LIBS=ON -DFEATURE_LUA=ON
              -DFEATURE_DBMS=ON -DFEATURE_RATING=ON
              -DFEATURE_PRESTIGE=ON -DINSTALL_EXTRA=OFF)

# 1. Win64
rm -rf build-windows
cmake -B build-windows \
    -DCMAKE_TOOLCHAIN_FILE=cmake/Toolchain-cross-mingw-x64-linux.cmake \
    -DCROSS_COMPILE32=OFF -DBUILD_MOD_PK3=OFF -DFEATURE_OMNIBOT=OFF \
    "${VFLAGS[@]}" "${COMMON_FLAGS[@]}"
cmake --build build-windows -j

# 2. Win32
rm -rf build-windows-32
cmake -B build-windows-32 \
    -DCMAKE_TOOLCHAIN_FILE=cmake/Toolchain-cross-mingw-linux.cmake \
    -DCROSS_COMPILE32=ON -DBUILD_MOD_PK3=OFF -DFEATURE_OMNIBOT=OFF \
    "${VFLAGS[@]}" "${COMMON_FLAGS[@]}"
cmake --build build-windows-32 -j

# 3. Linux + pk3
rm -rf build
cmake -B build \
    -DCROSS_COMPILE32=OFF -DBUILD_MOD_PK3=ON -DFEATURE_OMNIBOT=ON \
    "${VFLAGS[@]}" "${COMMON_FLAGS[@]}"
cmake --build build -j

ls -lh build/vanguard/vanguard_v0.4.4.pk3
```

You can also run the full GitHub Actions workflow locally via
[`act`](https://github.com/nektos/act), but it's a heavier setup
than just running the cmake commands — `act` pulls the runner
image, can hit subtle Linux/macOS differences, and takes more
disk than a couple of `build-*` directories. Use it if you're
debugging the workflow YAML itself (not the build).

## Common failures + fixes

### MinGW packages outdated or missing

**Symptom:** `mingw-w64` install step succeeds but `cmake -B
build-windows` fails to find `x86_64-w64-mingw32-gcc` or
`i686-w64-mingw32-gcc`.

**Fix:** the toolchain file expects the standard Debian MinGW
package layout. Make sure the install line in the workflow is
explicit about the metapackage:

```yaml
sudo apt-get install -y --no-install-recommends mingw-w64
```

`mingw-w64` (not `gcc-mingw-w64`) pulls in the `binutils-mingw-w64`
+ `g++-mingw-w64` + `gcc-mingw-w64` chain. If GitHub's runner image
ages out of those packages, pin to a tagged runner like
`ubuntu-22.04` (we already do) and update `apt-get` against
`security.ubuntu.com`.

### Omni-Bot mirror unreachable

**Symptom:** the `Fetch Omni-Bot runtime` step fails with a curl
404/timeout/SSL error.

**Quick fix:** rerun the workflow once — the mirror is occasionally
flaky for a few minutes at a time and the Omni-Bot cache means
subsequent runs after a successful one don't hit the mirror.

**Permanent fallback:** flip `FEATURE_OMNIBOT=ON` to `OFF` in
`build-all.yml` (and teach `vg_has_omnibot` in
`scripts/ci/mod-platforms.sh` the same, or the Omni-bot check fails). The release pk3 will be
produced without the runtime; servers running with bots won't have
botting until the next release. Document the change in the release
notes so admins know to keep their previous omni-bot/ tree.

### Cache miss costs ~20 MB extra fetch

**Symptom:** the very first run after CI was added (or after
`scripts/bootstrap.sh` is edited) fetches the Omni-Bot tarball from
scratch.

**Fix:** that's expected. The cache key is
`omnibot-${{ hashFiles('scripts/bootstrap.sh') }}`, so a single
warm run populates the cache. Subsequent releases reuse it. To
warm the cache deliberately before a release, push any commit to
main that touches `scripts/bootstrap.sh` minimally (e.g. a comment),
let the (CI) workflow primes it, then unset.

Since v0.8.0 the CI workflow fetches it too (the package job builds
the server ZIP on every PR), so the cache is normally warm before a
release.

### Tag already exists / wrong commit tagged

**Symptom:** `git push origin v0.4.4` fails with
`! [rejected]    v0.4.4 -> v0.4.4 (already exists)`.

**Fix (untagged on remote):**
```bash
git tag -d v0.4.4
git tag v0.4.4 <correct-commit-sha>
git push origin v0.4.4
```

**Fix (already on remote, release was a draft, no users yet):**
```bash
# Delete remote tag + local tag, retag, push
git push --delete origin v0.4.4
git tag -d v0.4.4
git tag v0.4.4 <correct-commit-sha>
git push origin v0.4.4
# Optionally delete the prior draft release in the GitHub UI.
```

**Fix (released and people may have downloaded):** don't retag.
Cut a fresh patch version (e.g. v0.4.5) and amend
RELEASE_NOTES.md with a "supersedes v0.4.4 — corrected build"
note.

### Release shows up empty / no assets

**Symptom:** the workflow finishes green but the GitHub Release
page is missing one or both ZIP files.

**Fix:** check the `Create GitHub Release` step's logs — the
`fail_on_unmatched_files: true` setting in `release.yml` should
turn this into a step failure. If the step succeeded but a file is
missing, look at the preceding `Assemble server ZIP` /
`Assemble client ZIP` steps — most likely a `cp` failed silently
because of a typo in the version-suffixed pk3 name or because a
build artifact was never produced.

### CI keeps timing out at apt-get install

**Symptom:** the apt-get step takes >2 minutes consistently.

**Fix:** GitHub's mirror occasionally throttles. There's not much
to do about it from inside the workflow other than retry. If it's
chronic, add `actions/cache` for `/var/cache/apt/archives` keyed on
the runner image version.

## Switching from draft to published releases

After enough successful runs that you trust the workflow:

```diff
 # Single env-level toggle: set to "false" once the workflow is
 # trusted to publish releases without manual review.
 env:
-  RELEASE_DRAFT: "true"
+  RELEASE_DRAFT: "false"
```

That's a one-line edit in `.github/workflows/release.yml`. No code
change downstream — `softprops/action-gh-release` reads the boolean
and either creates a draft or a published release accordingly.

## What's NOT in CI yet

The following are deliberate omissions from this first iteration —
add them as separate tickets when needed:

- **Native Windows builds.** All Windows artefacts come from MinGW
  cross-compile. Native MSVC builds would need a `windows-2022`
  runner and a separate cmake configure path.
- **Android builds.** ET: Legacy's Android client would load
  `libcgame.mp.android.arm64-v8a.so`; building it needs the Android
  NDK toolchain. Not wired yet.
- **Runtime smoke tests on non-x86 platforms.** CI proves the
  ARM/macOS modules are well-formed (name, architecture, exports), not
  that they play; nobody loads them in an engine in CI.
- **WolfGuard agent CI.** Since v0.8.0 there is no protected qagame
  variant (decision D1); the closed WolfGuard agent is a separate
  program built in its own repository, so this repo's CI only ever
  builds the one open qagame.
- **Cgame static analysis.** No `clang-tidy` / `cppcheck` /
  `scan-build` step. Adding one is cheap and catches a class of
  bugs the current CI silently accepts.
- **Code coverage.** No coverage instrumentation — the codebase is
  primarily integration-tested via live play, not unit-tested.
- **Pterodactyl auto-deploy.** Test-server deployment is manual
  via the Pterodactyl panel. A workflow that SCPs the produced
  artefacts onto a staging server would shorten the live-test
  loop, but needs SSH-key secrets.

---

**Copyright Notice**

Copyright (c) 2026 wahke (https://vanguardmod.com)  
Copyright (c) 2026 VanguardMod Project Contributors

Licensed under GPL-3.0-or-later. Part of VanguardMod project.
Built on ETLegacy (https://www.etlegacy.com).

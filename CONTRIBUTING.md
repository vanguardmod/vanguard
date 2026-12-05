# Contributing to VanguardMod

**Deutsch:** [CONTRIBUTING.de.md](CONTRIBUTING.de.md)

The general rules (workflow, Conventional Commits, comment rule,
changelog, English + German, bug reports) are in the
[organisation guide](https://github.com/vanguardmod/.github/blob/main/CONTRIBUTING.md).
This file adds what is special about the mod.

## Reporting bugs

Open an issue with the VanguardMod version (startup banner or `vg_status`
on the server, or the name of the release zip), your platform, the map and the steps. Crash on the
server? Attach the server console output around the crash (without IP
addresses, GUIDs and passwords).

**WolfGuard / anti-cheat bypasses, ways around a ban and anything a
client can do to crash or take over a server are security issues:
report them privately** through *Security → Report a vulnerability* in
this repository, never in a public issue. See
[SECURITY.md](https://github.com/vanguardmod/.github/blob/main/SECURITY.md).

## Build

Linux (Debian/Ubuntu), the quick mod-only build:

    sudo apt-get install -y build-essential cmake pkg-config git
    cmake -B build \
        -DCROSS_COMPILE32=OFF -DBUILD_MOD_PK3=OFF -DFEATURE_OMNIBOT=ON \
        -DBUILD_CLIENT=OFF -DBUILD_SERVER=OFF -DBUILD_MOD=ON \
        -DBUNDLED_LIBS=OFF -DFEATURE_LUA=OFF \
        -DFEATURE_DBMS=OFF -DFEATURE_RATING=OFF -DFEATURE_PRESTIGE=OFF \
        -DINSTALL_EXTRA=OFF
    cmake --build build -j

Clone with full history: the version comes from `git describe`. Other
platforms, the client pk3 and what CI builds:
[docs/BUILDING.md](docs/BUILDING.md), [docs/CI.md](docs/CI.md).

## Test

The unit tests need no game build; CI runs all of them on every pull
request:

    tests/wolfguard/run_tests.sh               # WolfGuard bridge, crypto, enforcement
    tests/vg_link/run_tests.sh                 # vg_link
    tests/admin/run_tests.sh                   # admin system
    tests/wg_banlist/run_tests.sh              # signed ban list
    python3 tests/changelog/test_gen_changelogs.py   # in-game changelog generator

For in-game checks set up a local server, bots and client as described
in [docs/TESTING.md](docs/TESTING.md) (you need the original ET paks
`pak0-2.pk3`; never commit them). Describe what you checked in game in
the pull request. A change to gameplay must be tested on a **cup**
server (`vg_fun 0`) and, if it touches fun mode, on a **fun** server.

## Rules for mod code

- **Style:** [docs/CODING_STYLE.md](docs/CODING_STYLE.md). C89 in
  `cgame`, `ui` and `qagame` (`/* */` comments, declarations at block
  start), `vg_` prefix on everything VanguardMod adds, `VANGUARD`
  markers where upstream files are changed, so the diff against
  ETLegacy stays auditable.
- **Do not reformat upstream ETLegacy code.** The tree under `src/`,
  `etmain/`, `cmake/`, `vendor/` is upstream's; change it only with
  intent, as small as possible, marked and commented.
- **Comment everything you add or change:** why it exists, what it
  interacts with, what breaks if it changes. Public `vg_*` functions
  are documented once, in their header. Update stale comments in the
  same commit.
- **Cup servers stay competitive.** Fun features are gated behind
  `vg_fun` and must not change behaviour on a cup server (`vg_fun 0`).
- **WolfGuard:** the mod only collects neutral signals and enforces
  verdicts; it is server-side only (never include WolfGuard headers
  from `cgame` or `ui`). No detection logic, thresholds or rule lists
  in this repository. Hook surface and rules:
  [docs/WOLFGUARD.md](docs/WOLFGUARD.md), [docs/WG_BRIDGE.md](docs/WG_BRIDGE.md).
- **Clean room:** never copy or paraphrase code from other mods
  (NoQuarter, NitMod, ETPub, Jaymod, silEnT, ...), also not when they
  are open source. Describe ideas in your own words and write fresh
  code.
- **New or changed cvars and commands** also need the manual in
  [docs](https://github.com/vanguardmod/docs) (English and German page)
  and, for server cvars, the
  [config builder](https://github.com/vanguardmod/server-tools)
  (`cvars.yaml`, EN + DE text). Mention the follow-up pull requests in
  yours.
- **No secrets** (keys, bridge secrets, rcon passwords) in code, tests
  or configs; test keys are generated at test time.

## Changelog

The changelog of the mod is [docs/RELEASE_NOTES.md](docs/RELEASE_NOTES.md)
(the root [CHANGELOG.md](CHANGELOG.md) explains why). **Every
user-visible change adds a bullet under `## Unreleased`** in the same
pull request:

- start with a short bold lead-in, name who it affects (players,
  server admins, cup servers) and the cvars or commands;
- say what happens with existing configs (unchanged? new default?);
- link the detailed doc in `docs/` if there is one.

Pure refactors, tests and CI changes need no entry. Do not edit
`etmain/changelogs/` by hand: `tools/gen_changelogs.py` generates the
in-game changelog from the release notes at release time.

## English and German

User-facing text is English and German: the manual (docs repository),
the config builder and the website. In-game strings of the mod are
English for now; German comes through ETLegacy's translation files. If
your change adds user-visible text, say so in the pull request so the
translation is not forgotten.

## Pull requests

Branch from `main`, keep pull requests focused, CI (all platforms) must
be green. Releases are made by maintainers
([docs/RELEASE_PROCESS.md](docs/RELEASE_PROCESS.md)); during a release
freeze, pull requests wait until the tag is out.

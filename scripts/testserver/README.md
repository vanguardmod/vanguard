# Local ET test rig

Scripts for testing the mod for real: a dedicated server with Omni-bots
and **one** ET: Legacy client that renders on a virtual X display, all on
one Linux dev box. Used for regression checks before and after every
change that can affect the game (`check.sh`), for movement smoke tests
(`jump-test.sh`), and for screenshots.

Server-only usage (`run.sh`) and the engine build are described in
[`docs/TESTING.md`](../../docs/TESTING.md); this file covers the full rig.

## Quick start

```bash
scripts/testserver/rig-up.sh                 # server + 6 bots + client, waits until connected
scripts/testserver/check.sh before           # must end with "== 13/13 passed"
scripts/testserver/jump-test.sh before       # deltas=[...] fall-deaths=0
scripts/testserver/shot.sh ingame            # -> scripts/testserver/shots/ingame.png
scripts/testserver/rig-down.sh               # ALWAYS stop the rig when done
```

`rig-up.sh oasis +set sv_pure 1` passes a map and extra server cvars
(they override `server.cfg`).

## Scripts

| Script | What it does |
|---|---|
| `rig-env.sh` | Shared settings (sourced by all others): paths, display, rcon, player name. Every value is an environment variable with a default, see the table below. |
| `run.sh [map [args]]` | Dedicated server in the foreground, log to `server.log`. |
| `rig-up.sh [map [args]]` | Stops any old rig, starts `run.sh` detached, waits for Omni-bot, sets `bot maxbots`, starts the client detached, waits until it is on the server. |
| `start-client.sh [args]` | The one test client (foreground; `rig-up.sh` uses it). Log to `client.log`. |
| `check.sh [label]` | 13 PASS/FAIL checks of the running rig, exit 0 only for 13/13. |
| `jump-test.sh [label]` | Puts the client on Axis, waits for the spawn, jumps 3× and reports the landing deltas and fall deaths. |
| `shot.sh <name>` | Screenshot of the whole display to `shots/<name>.png`. |
| `rig-down.sh` | Stops the client and the rig's own server (PID from `server.pid`). |
| `rcon.py <cmd...>` | One rcon command, prints the reply (e.g. `rcon.py status`, `rcon.py wg_status`). |
| `xwd2png.py` | Stdlib-only XWD → PNG converter used by `shot.sh`. |

`client.log`, `server.log` and `shots/` are gitignored.

### What `check.sh` checks

1. server process, 2. client process, 3. rcon answers, 4. at least 6
bots, 5. the test client is connected, 6. `Initializing vanguard game`
in the server log, 7. `Initializing vanguard ui` in the client log (the
client got the mod ui from the pk3), 8–13. none of `Info string length
exceeded`, `Server fatal crashed`, `Segmentation`, `SIGSEGV`,
`Hunk_Alloc failed`, `ERROR:` in either log.

### What `jump-test.sh` shows

It switches `g_debugMove 1` on for the duration of the test (reset to 0
on exit), which makes `PM_CrashLand` (`src/game/bg_pmove.c`) print
`delta: <n>` for every landing. Note that this includes the bots'
landings, so the list is longer than 3 values. A healthy result is small
values (roughly < 15 for plain jumps on flat ground) and
`fall-deaths=0`; a death from a plain jump means the landing / fall
damage code regressed.

## Settings (environment variables)

| Variable | Default | Meaning |
|---|---|---|
| `VG_REPO` | two levels above this directory | repo root = server and client `fs_basepath` |
| `VG_ENGINE_DIR` | `$VG_REPO/build-server` | directory with `etlded.x86_64` and `etl.x86_64` |
| `VG_DISPLAY` | `:10` | X display the client renders on |
| `VG_SERVER_HOME` | `~/.etlegacy-vanguard-test` | server `fs_homepath` |
| `VG_CLIENT_HOME` | `~/.etlegacy-vanguard-client` | client `fs_homepath` |
| `VG_SERVER_LOG` / `VG_CLIENT_LOG` | `server.log` / `client.log` here | logs |
| `VG_SHOT_DIR` | `shots/` here | screenshots |
| `VG_HOST` / `VG_PORT` | `127.0.0.1` / `27960` | server address |
| `VG_RCON_PASSWORD` | `vgtest` | rcon password of this local rig (not a secret; never use it on a reachable server) |
| `VG_CLIENT_NAME` | `VGTester` | client player name |
| `VG_MAXBOTS` | `7` | `bot maxbots` value; it counts the human, so 7 = 6 bots |
| `VG_SPAWN_WAIT` | `28` | seconds `jump-test.sh` waits for the respawn |

The scripts find everything relative to their own location, so they
work in any checkout or git worktree. A worktree can share the main
checkout's engine with `VG_ENGINE_DIR=/path/to/main/build-server` (or a
gitignored `build-server` symlink).

## One-time setup

1. **Display.** The reference rig is a Debian box with an xrdp/Xvnc
   session on display `:10` and software OpenGL (llvmpipe). Any X
   display works (`VG_DISPLAY`). Tools: `xdotool` (input), `xwd`
   (screenshots), `python3`.
2. **Assets.** Original W:ET `pak0.pk3`, `pak1.pk3`, `pak2.pk3` in
   `etmain/` (gitignored; symlinks to a folder outside the repo are
   fine). They are copyrighted and never committed.
3. **Engine.** `build-server/etlded.x86_64` as in `docs/TESTING.md`
   "Build the server binary", plus the client `etl.x86_64` in the same
   directory: configure that build with `-DBUILD_CLIENT=ON` **and
   `-DFEATURE_DBMS=ON`** (with DBMS off the upstream client does not
   compile).
4. **Mod.** Build with `-DBUILD_MOD_PK3=ON` (`docs/BUILDING.md`; with
   the pk3 off, `ui/version_generated.h` is missing). If the pk3 build
   copied `pak0`–`pak2` into `build/vanguard/`, delete those copies.
   Copy the Omni-bot runtime into `build/vanguard/omni-bot/`
   (`vendor/omnibot-runtime/extracted/omni-bot/`, see `docs/TESTING.md`
   "Bots").
5. `run.sh` creates the `vanguard -> build/vanguard` symlink in the repo
   root on first start. Server and client both use the repo root as
   `fs_basepath`, so they read the **same** `vanguard_<ver>.pk3`
   (matching checksum, no download).

## Rules and gotchas

- **Exactly one client per rig.** `start-client.sh` (and `rig-up.sh`)
  kill this rig's running client first: every `etl.x86_64` whose command
  line has `fs_homepath $VG_CLIENT_HOME` (`vg_client_pids` in
  `rig-env.sh`). The ET: Legacy client ignores SIGTERM, so it is killed
  with SIGKILL by PID and the scripts wait until it is gone. They never
  `pkill -x etl.x86_64`: a second rig (own display, own `VG_CLIENT_HOME`)
  may run its own client on the same machine. To stop a client by hand,
  kill its PID.
- **Client profile.** A fresh client homepath needs
  `vanguard/profiles/defaultprofile.dat` (one line, the quoted profile
  name, e.g. `"VGTester"`) and `vanguard/profiles/VGTester/`; without it
  the main menu opens "CREATE PROFILE" instead of the normal menu.
  `start-client.sh` removes the stale `profile.pid` that every SIGKILL
  leaves behind (otherwise the client resets its video settings and
  connects slowly).
- **Never `pkill -f <pattern>`** to stop the rig: the process command
  line contains paths such as `./build-server ... etl.x86_64`, and a
  `-f` pattern can match your own shell (or another user's process).
  Kill by PID (`vg_client_pids`, `server.pid`) — or use `rig-down.sh`.
- **Only the rig's own server is stopped.** `run.sh` writes its PID to
  `scripts/testserver/server.pid` (it `exec`s etlded, so the PID stays
  the same) and `rig-up.sh`/`rig-down.sh` kill exactly that PID, after
  checking it is still an `etlded.x86_64`. They never `pkill -x
  etlded.x86_64`, because other dedicated servers (other worktrees,
  long-running headless test servers on other ports) may run on the
  same machine. A server started without `run.sh` has no pidfile and is
  left alone — stop it by its PID.
- **Never symlink `.so` files into the client homepath.** On every start
  the client extracts cgame/ui from the mod pk3 into
  `<client homepath>/vanguard/` and writes **through** a symlink,
  overwriting its target (that destroyed a build output once).
  `start-client.sh` deletes stale `*.pk3`/`*.so` there instead. To test
  a different cgame, pack only that file into a separate
  `zzz_cgame_override.pk3` next to the mod pk3 (`zzz_` sorts last, so it
  wins; works on `sv_pure 0`, on `sv_pure 1` the server must have the
  same pk3).
- **No mouse clicks in menus.** The menu cursor only follows relative
  motion, and `xdotool click` lands wherever the real X pointer is —
  possibly in someone's terminal on the shared display. Drive the client
  with the keyboard (`xdotool key`/`keydown`, it works because the
  client runs with `in_nograb 1`) and rcon, and check menus via
  screenshot + client log. In game `xdotool mousedown 1` fires the weapon.
- **Stop everything when done** (`rig-down.sh`): a forgotten client keeps
  rendering on the shared display with software GL and burns a CPU core.
- **A rebuilt `qagame` needs a server restart** (`rig-up.sh`), not just a
  map change: on Linux the engine's `dlclose` does not unload
  `qagame.mp.x86_64.so` (it contains C++ `STB_GNU_UNIQUE` symbols), so
  the next `dlopen` on map change returns the copy already in memory and
  the old code keeps running. The game re-initialises its state in
  `G_InitGame` either way, so this only matters for testing new code.
- `bot maxbots` counts the human player.
- Server and client use separate homepaths and never touch `~/.etlegacy`.

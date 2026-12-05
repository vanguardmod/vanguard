#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 wahke
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
# Built on ETLegacy (https://www.etlegacy.com), licensed under GPL-3.0-or-later.
# Licensed under GPL-3.0-or-later. See LICENSE for details.
#
# VanguardMod local test server launcher.
#
# Brings up etlded with our mod loaded against an isolated fs_homepath so
# the real ~/.etlegacy is not touched. Logs go to scripts/testserver/server.log
# (overwritten each run; tail -F it from another shell).
#
# Stop with Ctrl+C (sends SIGINT to etlded, which shuts down cleanly).
#
# Usage: run.sh [map [engine args...]]      (default map: oasis)
#   e.g. run.sh oasis +set sv_pure 1
# Extra engine args come AFTER `+exec server.cfg`, so they override it
# (handy for one-off tests such as sv_pure 1 without editing the cfg).
#
# Paths, log location and the rcon password come from rig-env.sh (all
# overridable via environment); rig-up.sh starts this script in the
# background for the full server + bots + client rig (README.md).

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=scripts/testserver/rig-env.sh
. "$SCRIPT_DIR/rig-env.sh"
REPO_ROOT="$VG_REPO"
cd "$REPO_ROOT"

ETLDED="$VG_ENGINE_DIR/etlded.x86_64"
LOG="$VG_SERVER_LOG"
HOMEPATH="$VG_SERVER_HOME"
MAP="${1:-oasis}"
[ $# -gt 0 ] && shift

if [ ! -x "$ETLDED" ]; then
    echo "error: $ETLDED not found or not executable" >&2
    echo "Build it first — see docs/TESTING.md." >&2
    exit 1
fi

if [ ! -e "$REPO_ROOT/etmain/pak0.pk3" ]; then
    echo "error: etmain/pak0.pk3 missing — original WET assets required for map load" >&2
    exit 1
fi

# fs_basepath is the repo root, so fs_game "vanguard" is <repo>/vanguard/.
# The build lands in build/vanguard/; link it (gitignored) if not present.
if [ ! -e "$REPO_ROOT/vanguard" ]; then
    if [ ! -f "$REPO_ROOT/build/vanguard/qagame.mp.x86_64.so" ]; then
        echo "error: build/vanguard/qagame.mp.x86_64.so missing — build the mod first (docs/TESTING.md)" >&2
        exit 1
    fi
    ln -s build/vanguard "$REPO_ROOT/vanguard"
    echo ">> created symlink vanguard -> build/vanguard"
fi

mkdir -p "$HOMEPATH/vanguard"

# Stage server.cfg into a path the engine actually searches (fs_homepath/fs_game/).
# Source of truth stays in scripts/testserver/server.cfg; this is just delivery.
cp "$SCRIPT_DIR/server.cfg" "$HOMEPATH/vanguard/server.cfg"

# Stage misc/description.txt into fs_homepath as a safety net so the
# engine's FS_GetModList (qcommon/files.c:3413) finds the brand string
# regardless of how fs_basepath resolves at run-time. The .pk3 build
# also stages it under build/<MODNAME>/, but fs_homepath wins the
# search order and this guarantees a hit during local tests. v0.5.2.3.
cp "$REPO_ROOT/misc/description.txt" "$HOMEPATH/vanguard/description.txt"

echo ">> VanguardMod test server"
echo "   binary       : $ETLDED"
echo "   fs_basepath  : $REPO_ROOT"
echo "   fs_game      : vanguard  (-> $REPO_ROOT/build/vanguard)"
echo "   fs_homepath  : $HOMEPATH"
echo "   log          : $LOG"
echo "   map          : $MAP"
echo

# Record our PID for vg_kill_server (rig-env.sh). `exec` below replaces
# this shell with etlded under the SAME PID, so $$ is the server's PID.
# Lets rig-up.sh/rig-down.sh stop only this server, never other
# etlded.x86_64 processes running on the same machine.
echo "$$" >"$VG_SERVER_PIDFILE"

# rconpassword on the command line, not in server.cfg: it is the rig's
# documented local password (rig-env.sh, VG_RCON_PASSWORD) and keeping
# it out of the cfg means the cfg never looks like a production
# template with a password in it. com_ansiColor 0 keeps the log free of
# terminal escape codes, so check.sh can grep it.
exec "$ETLDED" \
    +set dedicated 1 \
    +set fs_basepath "$REPO_ROOT" \
    +set fs_homepath "$HOMEPATH" \
    +set fs_game vanguard \
    +set com_ansiColor 0 \
    +set rconpassword "$VG_RCON_PASSWORD" \
    +exec server.cfg \
    "$@" \
    +map "$MAP" \
    >"$LOG" 2>&1

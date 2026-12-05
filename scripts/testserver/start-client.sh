#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# start-client.sh [engine args...] — start THE test client (exactly one)
# on the rig display, against the same mod files the server uses.
#
#   scripts/testserver/start-client.sh +set in_nograb 1 +connect 127.0.0.1
#
# Runs in the foreground (exec); rig-up.sh starts it detached. Output:
# $VG_CLIENT_LOG. Settings: rig-env.sh.
#
# Why it looks like this:
#   * One client only: this rig's running client (same VG_CLIENT_HOME,
#     see vg_client_pids in rig-env.sh) is SIGKILLed first (it ignores
#     SIGTERM) and we wait until it is really gone; two clients fight
#     over the homepath and the display. Clients of other rigs (other
#     homepath/display) are left alone.
#   * fs_basepath = the repo root, fs_game vanguard: the client reads the
#     same vanguard/ (-> build/vanguard/) and therefore the SAME pk3 as
#     the server, so the checksums match and nothing is downloaded.
#   * Stale pk3/.so files in the client homepath are removed. The engine
#     extracts cgame/ui from the mod pk3 into <homepath>/vanguard/ on
#     every start, and a leftover pk3 there (another build, another
#     version) would be loaded too on an sv_pure 0 server.
#   * NEVER symlink .so files into the client homepath: the extraction
#     above writes THROUGH a symlink and overwrites its target (that
#     destroyed a build/ output once). To test another cgame, put it into
#     a separate zzz_cgame_override.pk3 instead (sv_pure 0 only).
#   * Window 1280x720, no sound, no intro, no autoupdate: a headless,
#     reproducible client on software GL.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=scripts/testserver/rig-env.sh
. "$SCRIPT_DIR/rig-env.sh"

ETL="$VG_ENGINE_DIR/etl.x86_64"
if [ ! -x "$ETL" ]; then
	echo "error: $ETL not found - build the client engine first (scripts/testserver/README.md)" >&2
	exit 1
fi

vg_kill_client

# Only ever delete inside the rig's own client homepath (VG_CLIENT_HOME
# must be set and non-empty: ${VAR:?} aborts otherwise).
mkdir -p "${VG_CLIENT_HOME:?}/vanguard"
rm -f "${VG_CLIENT_HOME:?}"/vanguard/*.pk3 "${VG_CLIENT_HOME:?}"/vanguard/*.so "${VG_CLIENT_HOME:?}"/vanguard/*.tmp
# Stale profile lock: the client writes profiles/<name>/profile.pid and
# removes it only on a clean quit, but the rig always SIGKILLs it. With
# the file left over, the next start prints "profile.pid found ... system
# settings will revert to defaults", resets the video settings and runs
# several extra renderer restarts, so connecting can take longer than
# rig-up.sh's 60 s wait. Our client is gone at this point
# (vg_kill_client above), so the lock is certainly stale.
rm -f "${VG_CLIENT_HOME:?}"/vanguard/profiles/*/profile.pid

cd "$VG_REPO"
export DISPLAY="$VG_DISPLAY"
exec "$ETL" \
	+set fs_basepath "$VG_REPO" \
	+set fs_homepath "$VG_CLIENT_HOME" \
	+set fs_game vanguard \
	+set r_mode -1 +set r_customwidth 1280 +set r_customheight 720 +set r_fullscreen 0 \
	+set s_initsound 0 +set com_introplayed 1 +set cl_autoupdate 0 \
	+set name "$VG_CLIENT_NAME" \
	"$@" >"$VG_CLIENT_LOG" 2>&1

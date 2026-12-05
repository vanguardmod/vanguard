#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# rig-env.sh — shared settings of the local ET test rig. SOURCED (not
# executed) by every script in scripts/testserver/. See README.md there.
#
# Every value can be overridden from the environment, e.g.
#   VG_DISPLAY=:1 scripts/testserver/rig-up.sh
# Defaults describe the reference rig (one Linux dev box, Xvnc/xrdp
# display :10, software GL). Nothing here is machine-specific: all paths
# are derived from the location of this file or from $HOME.

# Directory of the rig scripts and the repository root (two levels up).
# Derived from this file's own path, so the scripts work from any cwd
# and in any checkout or git worktree.
VG_RIG_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
VG_REPO="${VG_REPO:-$(cd "${VG_RIG_DIR}/../.." && pwd)}"

# Engine binaries (etlded.x86_64 + etl.x86_64). The client needs an
# engine built with FEATURE_DBMS=ON (upstream compile bug otherwise),
# see README.md. A git worktree can point this at the main checkout's
# build-server/ instead of building the engine again.
VG_ENGINE_DIR="${VG_ENGINE_DIR:-${VG_REPO}/build-server}"

# X display of the client. :10 is the xrdp/Xvnc session of the
# reference rig; the client renders there (llvmpipe) so it never touches
# a real desktop.
VG_DISPLAY="${VG_DISPLAY:-:10}"

# Isolated homepaths: server and client never share one, and neither
# touches the real ~/.etlegacy. The engine writes configs, logs,
# downloads and (client) the cgame/ui it extracts from the mod pk3 there.
VG_SERVER_HOME="${VG_SERVER_HOME:-${HOME}/.etlegacy-vanguard-test}"
VG_CLIENT_HOME="${VG_CLIENT_HOME:-${HOME}/.etlegacy-vanguard-client}"

# Logs (gitignored). run.sh overwrites server.log on every start.
VG_SERVER_LOG="${VG_SERVER_LOG:-${VG_RIG_DIR}/server.log}"
VG_CLIENT_LOG="${VG_CLIENT_LOG:-${VG_RIG_DIR}/client.log}"

# PID file of the rig's OWN dedicated server (gitignored). run.sh writes
# its PID here right before it `exec`s etlded (exec keeps the PID), and
# vg_kill_server stops exactly that process. Why: other dedicated servers
# may run on the same box (other worktrees, other agents, long-running
# headless test servers on other ports); a name-based `pkill -x
# etlded.x86_64` would stop all of them.
VG_SERVER_PIDFILE="${VG_SERVER_PIDFILE:-${VG_RIG_DIR}/server.pid}"

# Where shot.sh puts screenshots (gitignored).
VG_SHOT_DIR="${VG_SHOT_DIR:-${VG_RIG_DIR}/shots}"

# Server address + rcon. "vgtest" is the documented throw-away password
# of this LOCAL rig (the server binds to the dev box only for testing);
# it is not a secret and must never be used on a reachable server.
VG_HOST="${VG_HOST:-127.0.0.1}"
VG_PORT="${VG_PORT:-27960}"
VG_RCON_PASSWORD="${VG_RCON_PASSWORD:-vgtest}"

# Player name of the test client; check.sh/jump-test.sh look for it.
VG_CLIENT_NAME="${VG_CLIENT_NAME:-VGTester}"

# Bots: `bot maxbots` counts the human player too, so 7 = 6 bots + client.
VG_MAXBOTS="${VG_MAXBOTS:-7}"

export VG_RIG_DIR VG_REPO VG_ENGINE_DIR VG_DISPLAY VG_SERVER_HOME VG_CLIENT_HOME \
	VG_SERVER_LOG VG_CLIENT_LOG VG_SERVER_PIDFILE VG_SHOT_DIR VG_HOST VG_PORT VG_RCON_PASSWORD \
	VG_CLIENT_NAME VG_MAXBOTS

# vg_rcon <command...> — rcon via rcon.py, prints the reply.
vg_rcon() { python3 "${VG_RIG_DIR}/rcon.py" "$@"; }

# vg_client_pids — print the PIDs of THIS rig's client(s): etl.x86_64
# processes whose command line has `fs_homepath <VG_CLIENT_HOME>` (as
# start-client.sh passes it). Why not every etl.x86_64: a second rig on
# another display (own homepath) may run its own client on the same box,
# and a name-based kill would take it down too. Arguments in
# /proc/<pid>/cmdline are NUL-separated, so the homepath is compared as a
# whole argument (no prefix matches of another homepath).
vg_client_pids() {
	local pid
	for pid in $(pgrep -x etl.x86_64 || true); do
		if tr '\0' '\n' <"/proc/$pid/cmdline" 2>/dev/null | grep -qxF -- "$VG_CLIENT_HOME"; then
			echo "$pid"
		fi
	done
}

# vg_kill_client — stop this rig's test client (see vg_client_pids). The
# ET: Legacy client ignores SIGTERM, so it is SIGKILLed, and we wait until
# it is gone. Never `pkill -f <pattern>` (can match the calling shell) and
# never `pkill -x etl.x86_64` (would also kill other rigs' clients).
vg_kill_client() {
	local pids
	pids="$(vg_client_pids)"
	[ -n "$pids" ] || return 0
	# shellcheck disable=SC2086 # word splitting of the PID list is intended
	kill -9 $pids 2>/dev/null || true
	while [ -n "$(vg_client_pids)" ]; do sleep 0.5; done
}

# vg_server_pid — print the PID of the rig's own server and return 0, or
# return 1 if it is not running. The PID from the pidfile is only trusted
# if that process is still an etlded.x86_64 (comm check): after a crash
# or reboot the PID can have been reused by an unrelated process, which
# must never be signalled.
vg_server_pid() {
	local pid
	[ -r "$VG_SERVER_PIDFILE" ] || return 1
	pid="$(cat "$VG_SERVER_PIDFILE" 2>/dev/null || true)"
	case "$pid" in '' | *[!0-9]*) return 1 ;; esac
	[ "$(cat "/proc/$pid/comm" 2>/dev/null || true)" = "etlded.x86_64" ] || return 1
	echo "$pid"
}

# vg_kill_server — stop the rig's OWN dedicated server, i.e. the PID in
# $VG_SERVER_PIDFILE (SIGTERM = clean shutdown; SIGKILL after 10 s if it
# hangs). Deliberately NOT `pkill -x etlded.x86_64`: that would also stop
# every other dedicated server on the machine (see VG_SERVER_PIDFILE).
# A server started by hand without the pidfile is left alone on purpose.
vg_kill_server() {
	local pid
	if ! pid="$(vg_server_pid)"; then
		rm -f "$VG_SERVER_PIDFILE"
		return 0
	fi
	kill "$pid" 2>/dev/null || true
	for _ in $(seq 1 20); do
		vg_server_pid >/dev/null || break
		sleep 0.5
	done
	if vg_server_pid >/dev/null; then
		kill -9 "$pid" 2>/dev/null || true
		while vg_server_pid >/dev/null; do sleep 0.5; done
	fi
	rm -f "$VG_SERVER_PIDFILE"
}

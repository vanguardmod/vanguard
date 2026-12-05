#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# rig-up.sh [map [server engine args...]] — (re)start the whole rig: dedicated server with bots
# plus exactly one client connected to it. Returns when the client is on
# the server (or fails after 60 s per stage).
#
# Order matters: the server must be up (Omni-bot initialised) before
# `bot maxbots` is sent, and the client connects only after that.
# Everything runs detached (setsid), so the rig survives this shell;
# stop it with rig-down.sh. Previous instances are stopped first.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=scripts/testserver/rig-env.sh
. "$SCRIPT_DIR/rig-env.sh"

vg_kill_client
# Stops only the server this rig started (pidfile, see rig-env.sh), not
# other dedicated servers on the machine.
vg_kill_server

# Truncate the log first so the readiness grep below cannot match a line
# of the previous run (run.sh overwrites it too, but only once it runs).
: >"$VG_SERVER_LOG"
# Map and extra server args are passed through to run.sh, e.g.
#   rig-up.sh oasis +set sv_pure 1
setsid nohup "$SCRIPT_DIR/run.sh" "${@:-oasis}" >/dev/null 2>&1 </dev/null &

ready=0
for _ in $(seq 1 60); do
	if grep -qE "Omni-Bot Initialization|Omni-bot Loaded|fatal|Segmentation" "$VG_SERVER_LOG" 2>/dev/null; then
		ready=1
		break
	fi
	sleep 1
done
# Check OUR server via the pidfile: a name match would also be satisfied
# by some other etlded.x86_64 on the box.
if [ "$ready" -ne 1 ] || ! vg_server_pid >/dev/null; then
	echo "rig-up: server did not come up - see $VG_SERVER_LOG" >&2
	exit 1
fi
vg_rcon bot maxbots "$VG_MAXBOTS" >/dev/null

# in_nograb 1: the client must not grab the X pointer of the shared
# display (input is sent with xdotool, see README.md).
setsid nohup "$SCRIPT_DIR/start-client.sh" +set in_nograb 1 +connect "$VG_HOST:$VG_PORT" >/dev/null 2>&1 </dev/null &

for _ in $(seq 1 60); do
	if vg_rcon status | grep -q "$VG_CLIENT_NAME"; then
		# A few seconds for cgame/ui init and the bots to fill in.
		sleep 6
		echo "rig up: server pid=$(vg_server_pid) clients=$(vg_client_pids | wc -l)"
		exit 0
	fi
	sleep 1
done
echo "rig-up: client did not connect - see $VG_CLIENT_LOG" >&2
exit 1

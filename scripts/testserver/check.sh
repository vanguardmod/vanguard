#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# check.sh [label] — regression check of the running rig (rig-up.sh).
# Prints PASS/FAIL per item and "N/13 passed"; exit 0 only if all pass.
#
# The 13 items:
#   1-2  server and client processes alive
#   3    rcon answers (server reachable, password right)
#   4    >= 6 bots on the server (Omni-bot loaded and spawning)
#   5    the test client is on the server
#   6    qagame initialised ("Initializing vanguard game", server log)
#   7    ui initialised ("Initializing vanguard ui", client log), i.e.
#        the client got the mod's ui out of the pk3
#   8-13 none of six known-bad patterns in either log: info-string
#        overflow (serverinfo grew past the limit), engine crash
#        messages, segfaults, hunk exhaustion, ERROR: lines
#
# Run it after every change that is supposed to keep the rig working,
# e.g. before/after a build:  check.sh before-fix ... check.sh after-fix
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=scripts/testserver/rig-env.sh
. "$SCRIPT_DIR/rig-env.sh"

L="$VG_SERVER_LOG"
C="$VG_CLIENT_LOG"
total=0
passed=0
ok() { echo "  PASS $1"; total=$((total + 1)); passed=$((passed + 1)); }
bad() { echo "  FAIL $1"; total=$((total + 1)); }
# count <pattern> <file> — fixed-string match count, 0 if the file is missing.
count() { if [ -f "$2" ]; then grep -cF -- "$1" "$2"; else echo 0; fi; }

echo "== check: ${1:-}"
# The rig's OWN server (pidfile, rig-env.sh): a name match would also
# pass on any other etlded.x86_64 running on the machine.
if vg_server_pid >/dev/null; then ok "server process"; else bad "server process"; fi
# This rig's client only (vg_client_pids, rig-env.sh), not other rigs'.
if [ -n "$(vg_client_pids)" ]; then ok "client process"; else bad "client process"; fi

st="$(vg_rcon status)"
if [ -n "$st" ]; then ok "rcon responds"; else bad "rcon responds"; fi
b="$(grep -c "\[BOT\]" <<<"$st")"
if [ "$b" -ge 6 ]; then ok "bots=$b"; else bad "bots=$b (want >= 6)"; fi
if grep -qF "$VG_CLIENT_NAME" <<<"$st"; then ok "client connected"; else bad "client connected"; fi

if [ "$(count "Initializing vanguard game" "$L")" -gt 0 ]; then ok "mod init (server)"; else bad "mod init (server)"; fi
if [ "$(count "Initializing vanguard ui" "$C")" -gt 0 ]; then ok "mod ui init (client)"; else bad "mod ui init (client)"; fi

for p in "Info string length exceeded" "Server fatal crashed" "Segmentation" "SIGSEGV" "Hunk_Alloc failed" "ERROR:"; do
	n="$(count "$p" "$L")"
	m="$(count "$p" "$C")"
	if [ $((n + m)) -eq 0 ]; then ok "no '$p'"; else bad "'$p' server=$n client=$m"; fi
done

echo "== ${passed}/${total} passed"
[ "$passed" -eq "$total" ]

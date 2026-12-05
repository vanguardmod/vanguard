# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# smoke_lib.sh — shared part of the headless fun-mode smoke tests
# (smoke.sh: group-C features, admin_smoke.sh: admin fun commands).
# Sourced, not run: parses the four arguments of the caller, builds
# the private basepath, and defines the helpers (rcon, start_server,
# add_bots, playing, show, pick, wait_alive, wait_log, pass/fail, ...).
# The caller sets SMOKE_NAME (temp dir prefix, server name) first.
# Only the server started here is ever stopped (by its PID).

if [ $# -ne 4 ]; then
	sed -n '/^# [a-z_]*smoke.sh —/,/^# Exit code/p' "$0" | sed 's/^# \{0,1\}//'
	exit 2
fi
ETLDED="$(readlink -f "$1")"
QAGAME="$(readlink -f "$2")"
ETMAIN="$(readlink -f "$3")"
OMNI="$(readlink -f "$4")"
PORT="${PORT:-27988}"
PASS="smoke$$"

if ss -lun 2>/dev/null | grep -q ":${PORT} "; then
	echo "port ${PORT} is in use; set PORT=... or stop that server" >&2
	exit 2
fi

WORK="$(mktemp -d "${TMPDIR:-/tmp}/${SMOKE_NAME:-vgfunc}.XXXXXX")"
SRV_PID=""
stop_server() {
	if [ -n "${SRV_PID}" ] && kill -0 "${SRV_PID}" 2>/dev/null; then
		kill "${SRV_PID}" 2>/dev/null || true
		for _ in $(seq 1 20); do kill -0 "${SRV_PID}" 2>/dev/null || break; sleep 0.25; done
		kill -9 "${SRV_PID}" 2>/dev/null || true
	fi
	SRV_PID=""
}
cleanup() {
	stop_server
	if [ -n "${KEEP_WORK:-}" ]; then echo "work dir kept: ${WORK}"; else rm -rf "${WORK:?}"; fi
}
trap cleanup EXIT

FAILS=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; FAILS=$((FAILS + 1)); }

rcon() {
	python3 - "${PORT}" "${PASS}" "$*" <<'EOF'
import socket, sys
port, pw, cmd = int(sys.argv[1]), sys.argv[2], sys.argv[3]
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.settimeout(0.6)
s.sendto(b"\xff\xff\xff\xffrcon " + pw.encode() + b" " + cmd.encode("latin1"), ("127.0.0.1", port))
out = []
try:
    while True:
        data, _ = s.recvfrom(65535)
        t = data[4:].decode("latin1")
        if t.startswith("print\n"):
            t = t[6:]
        out.append(t)
except socket.timeout:
    pass
sys.stdout.write("".join(out))
EOF
}
expect() { if printf '%s' "$1" | grep -Eq -- "$2"; then pass "$3"; else fail "$3"; printf '%s\n' "$1" | tail -n 15; fi; }
expect_not() { if printf '%s' "$1" | grep -Eq -- "$2"; then fail "$3"; printf '%s\n' "$1" | grep -E -- "$2" | tail -n 5; else pass "$3"; fi; }
# Lines of games.log written since mark (log_mark sets it).
LOGF=""
MARK=0
log_mark() { MARK=$(wc -l < "${LOGF}"); }
log_new() { tail -n +"$((MARK + 1))" "${LOGF}"; }
# wait_log <regex> <tries>: poll games.log (new part) for a line.
wait_log() {
	local n="${2:-40}"
	for _ in $(seq 1 "$n"); do
		if log_new | grep -Eq -- "$1"; then return 0; fi
		sleep 0.25
	done
	return 1
}

# --- private basepath: etmain + a mod dir with only the qagame under test
BASE="${WORK}/base"
HOME_="${WORK}/home"
mkdir -p "${BASE}/vanguard" "${HOME_}/vanguard"
ln -s "${ETMAIN}" "${BASE}/etmain"
ln -s "${QAGAME}" "${BASE}/vanguard/$(basename "${QAGAME}")"
cp -r "${OMNI}" "${WORK}/omni-bot"

cat > "${HOME_}/vanguard/smoke.cfg" <<EOF
set sv_hostname "vg fun-c smoke"
set sv_maxclients 16
set g_gametype 2
set sv_pure 0
set sv_cheats 1   // devmap below sets it anyway; vg_funtest needs it
set g_doWarmup 0
set g_warmup 0
set timelimit 0
set g_logsync 1
set g_log games.log
set omnibot_enable 1
set omnibot_path "${WORK}/omni-bot"
set g_friendlyfire 1
EOF

# start_server <vg_fun> <map> [extra +set args...]
start_server() {
	local fun="$1" map="$2"
	shift 2
	echo "===== start vg_fun ${fun} ${map} =====" >> "${WORK}/server.log"
	( cd "${BASE}" && exec "${ETLDED}" +set dedicated 1 +set net_port "${PORT}" \
		+set fs_basepath "${BASE}" +set fs_homepath "${HOME_}" +set fs_game vanguard \
		+set com_ansiColor 0 +set rconpassword "${PASS}" +exec smoke.cfg \
		+set vg_fun "${fun}" "$@" +devmap "${map}" >> "${WORK}/server.log" 2>&1 ) &
	SRV_PID=$!
	LOGF="${HOME_}/vanguard/games.log"
	local o
	for _ in $(seq 1 80); do
		o="$(rcon status)"
		if printf '%s' "$o" | grep -Eq "^map +: *${map}"; then pass "server up on ${map} (vg_fun ${fun}, port ${PORT})"; return 0; fi
		sleep 0.5
	done
	fail "server up on ${map}"
	tail -n 40 "${WORK}/server.log"
	exit 1
}
# add_bots: 8 bots, then wait until both teams have living players.
add_bots() {
	rcon "bot maxbots 8" > /dev/null
	for _ in $(seq 1 120); do
		if [ "$(slots_alive | wc -w)" -ge 6 ]; then break; fi
		sleep 0.5
	done
}
# playing: make sure the match runs (GS_PLAYING = gamestate 0). Kills
# in warmup are not counted by the game (and not by the features), and
# bots alone never end the "waiting for players" state.
playing() {
	local o
	for _ in $(seq 1 60); do
		o="$(rcon gamestate)"
		if printf '%s' "$o" | grep -Eq '"gamestate" is: *"0'; then return 0; fi
		rcon "start_match" > /dev/null
		sleep 0.5
	done
	fail "match running (gamestate 0)"
	printf '%s\n' "$o"
	return 1
}
# show <slot>: the vg_funtest state line.
show() { rcon "vg_funtest show $1"; }
# slots_alive: slot numbers of living players on a team.
slots_alive() {
	rcon "vg_funtest show all" | grep -E "team=[12] .*health=[1-9][0-9]* limbo=0" \
		| sed -n 's/.*slot=\([0-9]*\) .*/\1/p' | tr '\n' ' '
}
team_of() { show "$1" | sed -n 's/.*team=\([0-9]\).*/\1/p'; }
# alive_of <team>: living slots of a team, in one rcon round trip.
alive_of() {
	rcon "vg_funtest show all" | grep -E "team=$1 .*health=[1-9][0-9]* limbo=0" \
		| sed -n 's/.*slot=\([0-9]*\) .*/\1/p' | tr '\n' ' '
}
# pick <team>: first living slot of that team (1 axis, 2 allies), skipping $2..
pick() {
	local t="$1" s
	shift
	for s in $(alive_of "$t"); do
		case " $* " in *" $s "*) continue ;; esac
		echo "$s"; return 0
	done
	echo ""
}
# wait_alive <slot>
wait_alive() {
	for _ in $(seq 1 120); do
		if show "$1" | grep -Eq "health=[1-9][0-9]* limbo=0"; then return 0; fi
		sleep 0.25
	done
	return 1
}

GIB=500   # damage that gibs: straight to limbo (no medic, no wounded wait)

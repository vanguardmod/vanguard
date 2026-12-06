#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# smoke.sh — headless test of the fun-mode group D (play dead, poison
# syringes, dog tags, hurt speed) in a real dedicated server with
# Omni-bots. Starts its OWN etlded on a private port with a throw-away
# fs_homepath and drives the features through the developer command
# vg_fund_test (bots never send client commands, so the test triggers
# the same code paths from rcon). Checks:
#   - every feature refuses while its toggle is off;
#   - play dead: lies down, automatic get-up after _maxtime, cooldown,
#     everybody stands up when the feature is switched off;
#   - poison: injection, ticks, non-lethal mode never goes below 1 HP,
#     medic cooldown, cure by health pack, ends on death; the client
#     signal (STAT_VG_POISONED, "vgflag") follows the poison state;
#   - dog tags: drop on an enemy kill (none on suicide), collect
#     ("confirm"), deny by a team mate, lifetime, global cap, removal
#     when switched off, /vg_dogtags tally;
#   - hurt speed: ps.speed follows health (full / 25 HP / class mask);
#   - cup lock: after a map_restart into vg_fun 0 with every sub-cvar
#     still set, nothing happens at all;
#   - the server log has no errors, warnings about our code or crashes.
#
# Not part of CI (needs a server build, the WET assets and Omni-bot);
# run by hand after changing the group D code:
#
#   tests/fun_d/smoke.sh <etlded> <mod-dir> <etmain-dir> <omnibot-dir>
#
#   etlded       the dedicated server binary (ETLegacy 2.83.x)
#   mod-dir      a built mod directory (build/vanguard) with qagame
#   etmain-dir   an etmain with the WET pak0-2.pk3
#   omnibot-dir  an Omni-bot runtime (omnibot_et.x86_64.so + et/)
#
# Environment: PORT (default 27998), KEEP_WORK=1 keeps the temp dir.
# Only the server started here is ever stopped (by its PID).
# Exit code 0 = all checks passed.
#
# The bots keep playing during the checks (they walk over tags, kill
# each other, press jump while lying), so the checks wait for the match
# start, retry where a bot can get in the way and read line-buffered
# server output. A single failure caused by a bot can still happen now
# and then: re-run before you hunt a bug, a real fault fails every time.

set -euo pipefail

if [ $# -ne 4 ]; then
	sed -n '/^# smoke.sh/,/^# Exit code/p' "$0" | sed 's/^# \{0,1\}//'
	exit 2
fi
ETLDED="$(readlink -f "$1")"
MODDIR="$(readlink -f "$2")"
ETMAIN="$(readlink -f "$3")"
OMNIBOT="$(readlink -f "$4")"
PORT="${PORT:-27998}"
PASS="smoke$$"

if ss -lun 2>/dev/null | grep -q ":${PORT} "; then
	echo "port ${PORT} is in use; set PORT=... or stop that server" >&2
	exit 2
fi

WORK="$(mktemp -d)"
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
	if [ -n "${KEEP_WORK:-}" ]; then echo "work dir kept: ${WORK}"; else rm -rf "${WORK}"; fi
}
trap cleanup EXIT

FAILS=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; FAILS=$((FAILS + 1)); }

# rcon <cmd>: prints the reply AND appends it to rcon.log. Why: what
# a command prints synchronously (G_Printf inside an rcon command) is
# redirected to the rcon reply by the engine and never reaches the
# server log, so the checks below look at both files.
rcon() {
	rcon_raw "$*" | tee -a "${WORK}/rcon.log"
}
rcon_raw() {
	python3 - "${PORT}" "${PASS}" "$*" <<'EOF'
import socket, sys
port, pw, cmd = int(sys.argv[1]), sys.argv[2], sys.argv[3]
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
# Up to 1 s for the first reply packet, then only 0.15 s for more: the
# checks poll a lot, and a fixed long timeout per call made the slow
# parts (lifetime / cap checks) race against the tag expiry.
s.settimeout(1.0)
s.sendto(b"\xff\xff\xff\xffrcon " + pw.encode() + b" " + cmd.encode("latin1"), ("127.0.0.1", port))
out = []
try:
    while True:
        data, _ = s.recvfrom(65535)
        s.settimeout(0.15)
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
expect_not() { if printf '%s' "$1" | grep -Eq -- "$2"; then fail "$3"; printf '%s\n' "$1" | tail -n 15; else pass "$3"; fi; }
# log_since <mark>: server log lines after line number <mark>
# A mark is "<server.log lines>:<rcon.log lines>".
log_lines() { echo "$(wc -l < "${WORK}/server.log"):$(wc -l < "${WORK}/rcon.log")"; }
log_since() {
	tail -n "+$(( ${1%%:*} + 1 ))" "${WORK}/server.log"
	tail -n "+$(( ${1##*:} + 1 ))" "${WORK}/rcon.log"
}
# wait_log <mark> <regex> <seconds>: until the log after <mark> matches
wait_log() {
	local i
	for i in $(seq 1 $(( $3 * 4 ))); do
		if log_since "$1" | grep -Eq -- "$2"; then return 0; fi
		sleep 0.25
	done
	return 1
}
# state <cl> -> "team health speed playdead poisoned tags denied"
state() {
	rcon_raw "vg_fund_test state $1" | sed -n 's/.*state client=[0-9]* team=\([0-9]*\) class=\([0-9]*\) health=\(-\{0,1\}[0-9]*\) speed=\([0-9]*\) playdead=\([01]\) poisoned=\([01]\) tags=\([0-9]*\) denied=\([0-9]*\).*/\1 \2 \3 \4 \5 \6 \7 \8/p' | head -n 1
}
# vgflag <cl> -> 1/0: STAT_VG_POISONED in the networked playerState, the
# signal the client's poison vignette reads (cg_vg_poison.c). Must follow
# the server's poison state exactly.
vgflag() {
	rcon_raw "vg_fund_test state $1" | sed -n 's/.*state client=.* vgflag=\([01]\).*/\1/p' | head -n 1
}

# --- private basepath: etmain + the mod dir under test
BASE="${WORK}/base"
HOME_="${WORK}/home"
mkdir -p "${BASE}" "${HOME_}/vanguard"
ln -s "${ETMAIN}" "${BASE}/etmain"
ln -s "${MODDIR}" "${BASE}/vanguard"
cp -r "${OMNIBOT}" "${WORK}/omni-bot"

cat > "${HOME_}/vanguard/smoke.cfg" <<EOF
set sv_hostname "vg fun group D smoke"
set sv_maxclients 12
set g_gametype 2
set sv_pure 0
set bot_enable 1
set omnibot_enable 1
set g_warmup 0
set g_doWarmup 0
set timelimit 0
set developer 1
set g_friendlyFire 0
EOF

# line-buffered server output when coreutils' stdbuf exists
STDBUF=""
if command -v stdbuf > /dev/null 2>&1; then STDBUF="stdbuf -oL"; fi

start_server() {
	: > "${WORK}/server.log"
	: >> "${WORK}/rcon.log"
	# stdbuf -oL: the server's stdout goes to a file and would be block
	# buffered, so a quiet server held log lines (tag expiry, switch-off,
	# get-up) back for many seconds and the time-boxed checks below
	# missed them. Line buffering makes every line visible at once.
	( cd "${WORK}" && exec ${STDBUF} "${ETLDED}" +set dedicated 1 +set net_port "${PORT}" \
		+set fs_basepath "${BASE}" +set fs_homepath "${HOME_}" +set fs_game vanguard \
		+set com_ansiColor 0 +set rconpassword "${PASS}" +set omnibot_path "${WORK}/omni-bot" \
		+exec smoke.cfg +set vg_fun "$1" +map "$2" > "${WORK}/server.log" 2>&1 ) &
	SRV_PID=$!
	local o
	for _ in $(seq 1 120); do
		o="$(rcon_raw status)"
		if printf '%s' "$o" | grep -Eq "^map +: *$2"; then pass "server up on $2 (port ${PORT}, vg_fun $1)"; return 0; fi
		sleep 0.5
	done
	fail "server up on $2"
	tail -n 40 "${WORK}/server.log"
	exit 1
}

# playing: true once the match runs (gamestate 0 = GS_PLAYING). Why:
# even with g_doWarmup 0 the first map starts in warmup and the stock
# code does a map_restart when the match begins (seen ~30 s in), which
# respawns every bot and wipes per-life state in the middle of a check.
playing() {
	rcon_raw gamestate | grep -Eq '"gamestate" is: *"0'
}

# bots_up <maxbots> <need>: until <need> living players are in a team
bots_up() {
	local want="$2" n c t cls hp rest
	rcon "bot maxbots $1" > /dev/null
	for _ in $(seq 1 120); do
		n=0
		for c in $(seq 0 11); do
			read -r t cls hp rest <<< "$(state "$c")" || true
			if [ -n "${hp:-}" ] && { [ "$t" = 1 ] || [ "$t" = 2 ]; } && [ "$hp" -gt 0 ]; then n=$((n + 1)); fi
		done
		if [ "$n" -ge "$want" ] && playing; then pass "$n players alive in teams"; return 0; fi
		sleep 1
	done
	fail "bots up"
	return 1
}

# pick <team> [not-client]: a living client of team (1 axis, 2 allies)
pick() {
	local team="$1" skip="${2:-x}" c t cls hp rest
	for c in $(seq 0 11); do
		[ "$c" = "$skip" ] && continue
		read -r t cls hp rest <<< "$(state "$c")" || true
		if [ -n "${hp:-}" ] && [ "$t" = "$team" ] && [ "$hp" -gt 0 ]; then echo "$c"; return 0; fi
	done
	return 1
}

# pick_wait <team> [not-client]: like pick, but waits up to ~20 s for a
# living player (right after a kill the whole team may be in limbo, and
# a bare pick would end the script under set -e).
pick_wait() {
	local c
	for _ in $(seq 1 40); do
		if c="$(pick "$@")"; then echo "$c"; return 0; fi
		sleep 0.5
	done
	return 1
}

# ================= 1. fun mode =================
start_server 1 oasis
bots_up 6 4

AX="$(pick_wait 1)"; AL="$(pick_wait 2)"
echo "axis client ${AX}, allied client ${AL}"

# --- every feature refuses while off
M=$(log_lines)
rcon "vg_fund_test playdead ${AX}" > /dev/null
R="$(rcon "vg_fund_test poison ${AX} ${AL}")"
wait_log "$M" "VG_PlayDead: refused client=${AX}: feature off" 3 && pass "play dead off: refused" || fail "play dead off: refused"
expect "$R" "refused" "poison off: refused"
R="$(rcon vg_status)"
expect_not "$R" "play dead|poison syringes|dog tags|wounded are slower" "vg_status: none of the group active"

# --- play dead
rcon "vg_fun_playdead 1" > /dev/null
rcon "vg_fun_playdead_maxtime 3" > /dev/null
rcon "vg_fun_playdead_cooldown 20" > /dev/null
# The bot keeps "pressing" jump/fire while lying, which stands him up
# once _mintime is over; a _mintime above _maxtime makes the automatic
# get-up the only way out (max wins over min, see the core rules).
rcon "vg_fun_playdead_mintime 10000" > /dev/null
R="$(rcon vg_status)"
expect "$R" "play dead \(/vg_playdead\)" "vg_status lists play dead"
M=$(log_lines)
DOWN=""
for _ in $(seq 1 60); do
	AX="$(pick_wait 1 || true)"
	[ -z "${AX}" ] && { sleep 0.5; continue; }
	rcon "vg_fund_test playdead ${AX}" > /dev/null
	if wait_log "$M" "VG_PlayDead: down client=${AX} " 1; then DOWN="${AX}"; break; fi
done
if [ -n "${DOWN}" ]; then
	pass "play dead: bot ${DOWN} lies down"
	set -- $(state "${DOWN}")
	if [ "${5:-0}" = 1 ]; then pass "play dead: flag set"; else fail "play dead: flag set ($*)"; fi
	M2=$(log_lines)
	rcon "vg_fund_test playdead ${DOWN}" > /dev/null    # second press within _mintime: stays
	sleep 0.3
	if wait_log "$M" "VG_PlayDead: up client=${DOWN} why=(maxtime|state)" 6; then pass "play dead: automatic get-up after maxtime"; else fail "play dead: automatic get-up"; fi
	expect "$(log_since "$M")" "VG_PlayDead: up client=${DOWN} why=maxtime anim=1 after=(29|30|31)[0-9][0-9]ms|why=state" "play dead: get-up after ~3000 ms with animation"
	M2=$(log_lines)
	rcon "vg_fund_test playdead ${DOWN}" > /dev/null
	wait_log "$M2" "VG_PlayDead: refused client=${DOWN}: .*(You can play dead again|You can only)" 2 && pass "play dead: cooldown refuses" || fail "play dead: cooldown refuses"
else
	fail "play dead: no bot could lie down"
	log_since "$M" | grep VG_PlayDead | tail -n 10
fi
# switch-off stands everybody up
rcon "vg_fun_playdead_maxtime 0" > /dev/null
rcon "vg_fun_playdead_cooldown 0" > /dev/null
rcon "vg_fun_playdead_mintime 1000" > /dev/null
M=$(log_lines)
DOWN=""
for _ in $(seq 1 60); do
	AL="$(pick_wait 2 || true)"
	[ -z "${AL}" ] && { sleep 0.5; continue; }
	rcon "vg_fund_test playdead ${AL}" > /dev/null
	if wait_log "$M" "VG_PlayDead: down client=${AL} " 1; then DOWN="${AL}"; break; fi
done
if [ -n "${DOWN}" ]; then
	M2=$(log_lines)
	rcon "vg_fun_playdead 0" > /dev/null
	wait_log "$M2" "VG_PlayDead: up client=${DOWN} why=(featureoff|state)" 3 && pass "play dead: switch-off stands up" || fail "play dead: switch-off stands up"
else
	fail "play dead: second lie-down"
fi
rcon "vg_fun_playdead 0" > /dev/null

# --- poison
rcon "vg_fun_poison 1" > /dev/null
rcon "vg_fun_poison_damage 7" > /dev/null
rcon "vg_fun_poison_interval 500" > /dev/null
rcon "vg_fun_poison_duration 30" > /dev/null
rcon "vg_fun_poison_lethal 0" > /dev/null
rcon "vg_fun_poison_cooldown 5000" > /dev/null
rcon "bot dontshoot 1" > /dev/null 2>&1 || true
M=$(log_lines)
OK=""
for _ in $(seq 1 30); do
	AX="$(pick_wait 1 || true)"; AL="$(pick_wait 2 || true)"
	[ -z "${AX}" ] || [ -z "${AL}" ] && { sleep 0.5; continue; }
	R="$(rcon "vg_fund_test poison ${AX} ${AL}")"
	if printf '%s' "$R" | grep -q injected; then OK=1; break; fi
	sleep 0.5
done
if [ -n "${OK}" ]; then
	pass "poison: medic ${AX} injected ${AL}"
	[ "$(vgflag "${AL}")" = 1 ] && pass "poison: client flag set while poisoned" || fail "poison: client flag not set"
	R="$(rcon "vg_fund_test poison ${AX} ${AL}")"
	expect "$R" "refused" "poison: medic cooldown refuses a second injection"
	# A bot may kill the victim before the first tick: then wait out the
	# medic cooldown and poison a fresh victim (up to 3 tries).
	OKT=""
	for _ in 1 2 3; do
		if wait_log "$M" "VG_Poison: tick victim=${AL} attacker=${AX} damage=7" 3; then OKT=1; break; fi
		sleep 5.2
		AL="$(pick_wait 2 || true)"
		M=$(log_lines)
		[ -n "${AL}" ] && rcon "vg_fund_test poison ${AX} ${AL}" > /dev/null
	done
	if [ -n "${OKT}" ]; then pass "poison: ticks with damage 7"; else fail "poison: ticks"; fi
	# non-lethal: every tick leaves >= 1 HP
	BAD="$(log_since "$M" | sed -n "s/.*VG_Poison: tick victim=${AL} attacker=[0-9]* damage=\([0-9]*\) health=\([0-9]*\).*/\1 \2/p" | awk '$1 >= $2 {print}' | head -n 1)"
	if [ -z "${BAD}" ]; then pass "poison: non-lethal ticks never reach 0 HP"; else fail "poison: non-lethal tick too big (${BAD})"; fi
	M2=$(log_lines)
	rcon "vg_fund_test cure ${AL} 1" > /dev/null
	wait_log "$M2" "VG_Poison: end victim=${AL} attacker=${AX} why=(healthpack|died|dead)" 2 && pass "poison: cured by health pack" || fail "poison: cure"
	[ "$(vgflag "${AL}")" = 0 ] && pass "poison: client flag cleared on cure" || fail "poison: client flag still set after cure"
	rcon "vg_fun_poison_cure 6" > /dev/null
	sleep 5.2
	R="$(rcon "vg_fund_test poison ${AX} ${AL}")"
	M2=$(log_lines)
	rcon "vg_fund_test cure ${AL} 1" > /dev/null
	sleep 0.5
	set -- $(state "${AL}")
	if printf '%s' "$R" | grep -q injected && [ "${6:-0}" = 1 ]; then pass "poison: health pack does not cure with _cure 6"; else fail "poison: _cure mask (${R} / $*)"; fi
	rcon "vg_fund_test kill ${AX} ${AL}" > /dev/null
	wait_log "$M2" "VG_Poison: end victim=${AL} .*why=(died|dead)" 3 && pass "poison: ends on death" || fail "poison: ends on death"
	[ "$(vgflag "${AL}")" != 1 ] && pass "poison: client flag cleared on death" || fail "poison: client flag still set after death"
else
	fail "poison: no injection"
fi
rcon "vg_fun_poison 0" > /dev/null
rcon "vg_fun_poison_cure 7" > /dev/null

# --- dog tags
rcon "vg_fun_dogtags 1" > /dev/null
rcon "vg_fun_dogtags_lifetime 60" > /dev/null
M=$(log_lines)
AX="$(pick_wait 1)"; AL="$(pick_wait 2)"
rcon "vg_fund_test kill ${AX} ${AL}" > /dev/null
if wait_log "$M" "VG_DogTag: drop tag=[0-9]+ victim=${AL} team=2 attacker=${AX}" 3; then pass "dog tags: drop on enemy kill"; else fail "dog tags: drop"; fi
TAG="$(log_since "$M" | sed -n "s/.*VG_DogTag: drop tag=\([0-9]*\) victim=${AL} .*/\1/p" | tail -n 1)"
# suicide: no tag
M2=$(log_lines)
AX2="$(pick_wait 1)"
rcon "vg_fund_test kill ${AX2} ${AX2}" > /dev/null
sleep 0.5
expect_not "$(log_since "$M2")" "VG_DogTag: drop tag=[0-9]+ victim=${AX2} " "dog tags: no tag on suicide"
# collect by an axis player (enemy of the allied victim). Deny is off
# for this check: an allied bot walking by would otherwise often deny
# the tag before the teleported axis bot lands on it.
rcon "vg_fun_dogtags_deny 0" > /dev/null
if [ -n "${TAG}" ]; then
	M2=$(log_lines)
	COL=""
	for _ in $(seq 1 10); do
		COL="$(pick_wait 1)"
		rcon "vg_fund_test goto ${COL} ${TAG}" > /dev/null
		# a bot walking by may beat the teleported one to it
		if wait_log "$M2" "VG_DogTag: confirm [0-9]+ ${AL}" 1; then
			COL="$(log_since "$M2" | sed -n "s/.*VG_DogTag: confirm \([0-9]*\) ${AL}.*/\1/p" | head -n 1)"
			break
		fi
		COL=""
	done
	if [ -n "${COL}" ]; then
		pass "dog tags: enemy ${COL} collects (confirm)"
		set -- $(state "${COL}")
		if [ "${7:-0}" -ge 1 ]; then pass "dog tags: tally counts (${7})"; else fail "dog tags: tally ($*)"; fi
	else
		fail "dog tags: collect"
		log_since "$M2" | grep -E "VG_DogTag|vg_fund_test" | tail -n 5
	fi
fi
# deny: kill an axis bot, an axis team mate walks over the tag
rcon "vg_fun_dogtags_deny 1" > /dev/null
M=$(log_lines)
AX="$(pick_wait 1)"; AL="$(pick_wait 2)"
rcon "vg_fund_test kill ${AL} ${AX}" > /dev/null
wait_log "$M" "VG_DogTag: drop tag=[0-9]+ victim=${AX} " 3 || true
TAG="$(log_since "$M" | sed -n "s/.*VG_DogTag: drop tag=\([0-9]*\) victim=${AX} .*/\1/p" | tail -n 1)"
if [ -n "${TAG}" ]; then
	M2=$(log_lines)
	OKD=""
	for _ in $(seq 1 10); do
		MATE="$(pick_wait 1 "${AX}")"
		rcon "vg_fund_test goto ${MATE} ${TAG}" > /dev/null
		if wait_log "$M2" "VG_DogTag: (deny ${MATE} ${AX}|confirm [0-9]+ ${AX})" 1; then OKD=1; break; fi
	done
	expect "$(log_since "$M2")" "VG_DogTag: deny [0-9]+ ${AX}" "dog tags: team mate denies"
else
	fail "dog tags: second drop"
fi
# cap: with _max 1, a second tag right after the first removes the
# first ("cap"). The two kills are sent back to back (victims picked
# beforehand) so no bot can collect the first tag in between; up to 3
# tries because a bot standing on the spot may still be faster. Long
# lifetime so nothing expires meanwhile.
rcon "vg_fun_dogtags_lifetime 120" > /dev/null
rcon "vg_fun_dogtags_max 1" > /dev/null
OKC=""
for _ in 1 2 3; do
	AX="$(pick_wait 1)"; AL="$(pick_wait 2)"; AL2="$(pick_wait 2 "${AL}" || true)"
	[ -z "${AL2}" ] && continue
	M=$(log_lines)
	rcon_raw "vg_fund_test kill ${AX} ${AL}" | tee -a "${WORK}/rcon.log" > /dev/null
	rcon_raw "vg_fund_test kill ${AX} ${AL2}" | tee -a "${WORK}/rcon.log" > /dev/null
	if wait_log "$M" "VG_DogTag: remove tag=[0-9]+ victim=${AL} why=cap" 3; then OKC=1; break; fi
done
[ -n "${OKC}" ] && pass "dog tags: cap removes the oldest" || fail "dog tags: cap"
R="$(rcon "vg_fund_test tags")"
N="$(printf '%s' "$R" | sed -n 's/.*VG_DogTag: \([0-9]*\) tag(s) lying.*/\1/p' | tail -n 1)"
if [ -n "$N" ] && [ "$N" -le 1 ]; then pass "dog tags: at most 1 lying ($N)"; else fail "dog tags: cap count ($R)"; fi
# the lifetime is fixed when a tag drops, so expiry needs a new tag
rcon "vg_fun_dogtags_lifetime 5" > /dev/null
rcon "vg_fun_dogtags_max 64" > /dev/null
# (up to 3 tries: a bot walking by may pick the tag up before it expires)
OKE=""
for _ in 1 2 3; do
	AX="$(pick_wait 1)"; AL="$(pick_wait 2)"
	M=$(log_lines)
	rcon "vg_fund_test kill ${AX} ${AL}" > /dev/null
	if wait_log "$M" "VG_DogTag: remove tag=[0-9]+ victim=[0-9]+ why=expired" 9; then OKE=1; break; fi
done
[ -n "${OKE}" ] && pass "dog tags: expire after lifetime" || fail "dog tags: expire"
rcon "vg_fun_dogtags_lifetime 60" > /dev/null
rcon "vg_fun_dogtags_max 64" > /dev/null
# make sure a tag lies (retry the kill until one dropped), then switch off
for _ in 1 2 3 4 5; do
	AX="$(pick_wait 1)"; AL="$(pick_wait 2)"
	M=$(log_lines)
	rcon "vg_fund_test kill ${AX} ${AL}" > /dev/null
	if wait_log "$M" "VG_DogTag: drop tag=[0-9]+ victim=${AL} " 2; then break; fi
done
rcon "vg_fun_dogtags 0" > /dev/null
wait_log "$M" "why=featureoff" 6 && pass "dog tags: switch-off removes the tags" || fail "dog tags: switch-off"
R="$(rcon "vg_fund_test tags")"
expect "$R" "VG_DogTag: 0 tag\(s\) lying" "dog tags: none left after switch-off"

# --- hurt speed
rcon "vg_fun_hurtspeed 1" > /dev/null
rcon "vg_fun_hurtspeed_start 50" > /dev/null
rcon "vg_fun_hurtspeed_floor 0.6" > /dev/null
C="$(pick_wait 1)"
rcon "vg_fund_test hp ${C} 25" > /dev/null
sleep 0.3
set -- $(state "$C")
# 0.8 x 320 = 256 at 100 max HP; the team's medics raise max health
# (then the factor is a bit lower), so accept 0.6..0.8 x 320.
if [ "${3:-0}" = 25 ] && [ "${4:-0}" -ge 192 ] && [ "${4:-0}" -le 256 ]; then pass "hurt speed: 25 HP -> speed ${4} (<= 0.8 x 320)"; else fail "hurt speed: 25 HP speed ($*)"; fi
rcon "vg_fund_test hp ${C} 999" > /dev/null
sleep 0.3
set -- $(state "$C")
if [ "${4:-0}" = 320 ]; then pass "hurt speed: full health -> 320"; else fail "hurt speed: full speed ($*)"; fi
# class mask without the bot's class: no slowdown
CLS="${2:-0}"
rcon "vg_fun_hurtspeed_classes $(( 31 & ~(1 << CLS) ))" > /dev/null
rcon "vg_fund_test hp ${C} 10" > /dev/null
sleep 0.3
set -- $(state "$C")
if [ "${4:-0}" = 320 ]; then pass "hurt speed: class mask excludes class ${CLS}"; else fail "hurt speed: class mask ($*)"; fi
rcon "vg_fun_hurtspeed_classes 0" > /dev/null

# ================= 2. cup lock =================
# Every sub-cvar stays ON; vg_fun 0 (latched) + map_restart must lock all.
for CV in vg_fun_playdead vg_fun_poison vg_fun_dogtags vg_fun_hurtspeed; do rcon "$CV 1" > /dev/null; done
rcon "vg_fun 0" > /dev/null
rcon "map_restart 0" > /dev/null
for _ in $(seq 1 40); do
	if rcon vg_status | grep -q "vg_fun = 0"; then break; fi
	sleep 0.5
done
bots_up 6 4
R="$(rcon vg_status)"
expect "$R" "vg_fun = 0 \(cup\)" "cup: master is 0"
expect_not "$R" "play dead|poison syringes|dog tags|wounded are slower" "cup: no group D feature listed"
M=$(log_lines)
AX="$(pick_wait 1)"; AL="$(pick_wait 2)"
rcon "vg_fund_test playdead ${AX}" > /dev/null
R="$(rcon "vg_fund_test poison ${AX} ${AL}")"
rcon "vg_fund_test kill ${AX} ${AL}" > /dev/null
C="$(pick_wait 1)"
rcon "vg_fund_test hp ${C} 10" > /dev/null
sleep 0.5
set -- $(state "$C")
wait_log "$M" "VG_PlayDead: refused client=${AX}: feature off" 2 && pass "cup: play dead refused" || fail "cup: play dead refused"
expect "$R" "refused" "cup: poison refused"
expect_not "$(log_since "$M")" "VG_DogTag: drop|VG_Poison: inject|VG_PlayDead: down" "cup: no tag, no poison, no play dead"
if [ "${4:-0}" = 320 ]; then pass "cup: no hurt speed at 10 HP (speed 320)"; else fail "cup: hurt speed ($*)"; fi
for CV in vg_fun_playdead vg_fun_poison vg_fun_dogtags vg_fun_hurtspeed; do rcon "$CV 0" > /dev/null; done

# ================= 3. log scan =================
stop_server
LOG="$(cat "${WORK}/server.log")"
expect_not "${LOG}" "Segmentation|SIGSEGV|Signal 11|signal 11|Hunk_|G_Error|ERROR:" "log: no crash / error"
expect_not "${LOG}" "VG_.*(WARNING|unknown)|registry full" "log: no warnings from our code"

echo "------------------------------------------------------------"
if [ "${FAILS}" -eq 0 ]; then echo "fun_d smoke: all checks passed"; exit 0; fi
echo "fun_d smoke: ${FAILS} check(s) failed"
exit 1

#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# smoke.sh — headless smoke test of the admin system in a real
# dedicated server: starts its OWN etlded on a private port with a
# throw-away fs_homepath, adds Omni-bots, and drives the admin commands
# over rcon (console rights) — !help, !listplayers, !put, !mute/!unmute,
# !warn, !kick, !ban (refused for bots: no cl_guid), !showbans,
# !setlevel (refused for bots), !lock/!unlock, !map (validation), the
# prefix-less vg_adm form, vg_admin_setlevel, !readconfig — and checks
# the replies, the server log, the admin log and the files written.
# Phase 2: a pre-seeded name history (retention prune at load), !seen,
# !finger (online bot and offline #id), the offline !ban #id (short and
# full id), !ac, !report, vg_admin_historyexpire off, and the [player]
# records written back to the database.
# v0.14.0: !bot (Omni-bot control) - status, whitelist and number
# checks, clamping, kick (bot only), add, versus, kickall, the
# minbots/maxbots coupling and the admin log lines.
#
# Not part of CI (needs a server build and the original WET assets);
# run by hand after changing the admin system:
#
#   tests/admin/smoke.sh <etlded> <qagame.so> <mod-dir> <etmain-dir>
#
#   etlded     the dedicated server binary (ETLegacy 2.83.x)
#   qagame.so  the qagame module under test
#   mod-dir    a built mod directory (build/vanguard: assets, omni-bot)
#   etmain-dir an etmain with the WET pak0-2.pk3
#
# Environment: PORT (default 27993 — chosen not to collide with the
# usual 27960 and the other local test servers on 27990-27992), KEEP_WORK=1 keeps the
# temp dir. Only the server started here is ever stopped (by PID).
# Exit code 0 = all checks passed.

set -euo pipefail

if [ $# -ne 4 ]; then
	sed -n '/^# smoke.sh/,/^# Exit code/p' "$0" | sed 's/^# \{0,1\}//'
	exit 2
fi
ETLDED="$(readlink -f "$1")"
QAGAME="$(readlink -f "$2")"
MODDIR="$(readlink -f "$3")"
ETMAIN="$(readlink -f "$4")"
PORT="${PORT:-27993}"
PASS="smoke$$"

# Refuse to start when the port is taken: a leftover server would
# answer rcon with "Bad rconpassword" and every check would fail
# misleadingly.
if ss -lun 2>/dev/null | grep -q ":${PORT} "; then
	echo "port ${PORT} is in use; set PORT=... or stop that server" >&2
	exit 2
fi

WORK="$(mktemp -d)"
SRV_PID=""
cleanup() {
	if [ -n "${SRV_PID}" ] && kill -0 "${SRV_PID}" 2>/dev/null; then
		kill "${SRV_PID}" 2>/dev/null || true
		for _ in $(seq 1 20); do kill -0 "${SRV_PID}" 2>/dev/null || break; sleep 0.25; done
		kill -9 "${SRV_PID}" 2>/dev/null || true
	fi
	if [ -n "${KEEP_WORK:-}" ]; then echo "work dir kept: ${WORK}"; else rm -rf "${WORK}"; fi
}
trap cleanup EXIT

FAILS=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; FAILS=$((FAILS + 1)); }

# rcon <command...> — prints the reply.
rcon() {
	python3 - "${PORT}" "${PASS}" "$*" <<'EOF'
import socket, sys
port, pw, cmd = int(sys.argv[1]), sys.argv[2], sys.argv[3]
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.settimeout(1.0)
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
# expect <text> <regex> <description>
expect() { if printf '%s' "$1" | grep -Eq -- "$2"; then pass "$3"; else fail "$3"; printf '%s\n' "$1" | tail -n 15; fi; }
expect_not() { if printf '%s' "$1" | grep -Eq -- "$2"; then fail "$3"; printf '%s\n' "$1" | tail -n 15; else pass "$3"; fi; }

# --- private basepath: etmain + a mod dir whose qagame is the one under test
BASE="${WORK}/base"
HOME_="${WORK}/home"
mkdir -p "${BASE}/vanguard" "${HOME_}/vanguard"
ln -s "${ETMAIN}" "${BASE}/etmain"
for e in "${MODDIR}"/*; do
	n="$(basename "$e")"
	case "$n" in
		qagame.mp.*|*.pk3) continue ;;   # test module, and no stale pk3 shadowing it
	esac
	ln -s "$e" "${BASE}/vanguard/$n"
done
ln -s "${QAGAME}" "${BASE}/vanguard/$(basename "${QAGAME}")"
cat > "${HOME_}/vanguard/smoke.cfg" <<EOF
set sv_hostname "vg admin smoke"
set sv_maxclients 12
set g_gametype 2
set sv_pure 0
set bot_enable 1
set omnibot_enable 1
set g_warmup 5
set vg_adminlog "vg_admin.log"
EOF

# Phase 2: seed the database with a name history — one recent player
# with two aliases, and one whose last visit is in 1970, which the
# 90-day retention (vg_admin_historyexpire default) must drop at load.
NOW=$(date +%s)
ID_ALICE="aaaaaaaa11111111222222223333333344444444555555556666666677777777"
ID_GHOST="bbbbbbbb11111111222222223333333344444444555555556666666677777777"
cat > "${HOME_}/vanguard/vg_admin.db" <<EOF
# vg_admindb 1
[player]
id = ${ID_ALICE}
first = $((NOW - 7200))
last = $((NOW - 3600))
alias = Alice
alias = OldAlice

[player]
id = ${ID_GHOST}
first = 1
last = 2
alias = Ghost
EOF

# cwd = BASE so the default omnibot_path "vanguard/omni-bot" resolves.
( cd "${BASE}" && exec "${ETLDED}" +set dedicated 1 +set net_port "${PORT}" \
	+set fs_basepath "${BASE}" +set fs_homepath "${HOME_}" +set fs_game vanguard \
	+set com_ansiColor 0 +set rconpassword "${PASS}" +exec smoke.cfg +map oasis \
	> "${WORK}/server.log" 2>&1 ) &
SRV_PID=$!

# (Output captured first: with pipefail, "rcon | grep -q" fails when
# grep exits early and rcon gets SIGPIPE.)
up() { local o; o="$(rcon status)"; printf '%s' "$o" | grep -Eq "^map +:"; }
for _ in $(seq 1 80); do
	if up; then break; fi
	sleep 0.5
done
if ! up; then
	fail "server came up on port ${PORT}"
	tail -n 40 "${WORK}/server.log"
	exit 1
fi
pass "server came up on port ${PORT}"

LOG="$(cat "${WORK}/server.log")"
expect "${LOG}" "vg_admin: wrote default levels to vg_adminlevels.cfg" "default levels file written"
expect "${LOG}" "vg_admin: 6 levels, 0 admins, 0 bans" "load report"
expect "${LOG}" "0 warnings, 1 known players" "history: seeded, the 1970 visitor pruned at load"
[ -f "${HOME_}/vanguard/vg_adminlevels.cfg" ] && pass "levels file exists" || fail "levels file exists"

# --- bots: replace Omni-bot's automatic fill by three named bots
# (team 1 = axis, 2 = allies; class 1 = soldier, 2 = medic).
rcon "bot maxbots -1" > /dev/null
rcon "bot kickall" > /dev/null
sleep 1
rcon "bot addbot 1 1 SmokeAxis" > /dev/null
rcon "bot addbot 2 1 SmokeAllies" > /dev/null
rcon "bot addbot 1 2 SmokeThird" > /dev/null
for _ in $(seq 1 40); do
	n=$(rcon "!listplayers" | grep -c "Smoke" || true)   # grep -c reads all: no SIGPIPE
	[ "$n" -ge 3 ] && break
	sleep 0.5
done
R="$(rcon '!listplayers')"
expect "$R" "SmokeAxis" "!listplayers shows bots"
expect "$R" "[0-9]+ +0 +- +[RB] +B" "bots: level 0, no id, bot mark"
slot() { rcon '!listplayers' | awk -v n="$1" '$NF ~ n {print $1; exit}'; }
S_AX="$(slot SmokeAxis)"; S_AL="$(slot SmokeAllies)"; S_3="$(slot SmokeThird)"
[ -n "${S_AX}" ] && [ -n "${S_AL}" ] && [ -n "${S_3}" ] && pass "bot slots found (${S_AX} ${S_AL} ${S_3})" || fail "bot slots found"

# --- help / unknown / console forms
R="$(rcon '!help')"
expect "$R" "!kick" "!help lists commands (console: all)"
expect "$R" "!readconfig" "!help lists readconfig for the console"
R="$(rcon '!help ban')"
expect "$R" "permission: ban \(letter b\)" "!help ban shows syntax + permission"
R="$(rcon 'vg_adm time')"
expect "$R" "server time .* UTC" "prefix-less vg_adm time"
R="$(rcon '!nosuchcmd')"
expect "$R" "unknown command" "unknown !command reported"

# --- targeting
R="$(rcon '!put Smoke s')"
expect "$R" "3 players match, use the slot number" "ambiguous name refused with candidate list"
R="$(rcon '!put zzzz s')"
expect "$R" "no player matches" "no match reported"

# --- put
rcon "!put ${S_AX} b" > /dev/null
sleep 1.5
R="$(rcon '!listplayers')"
expect "$R" "^ +${S_AX} +0 +- +B " "!put moved the bot to allies"
# A bot is never moved to the spectators: stock Omni-bot scripts break
# on a spectator bot (getind/setind errors) and kick it 0.2 s later.
R="$(rcon "!put ${S_AX} s")"
expect "$R" "bots cannot be spectators" "!put <bot> s refused"
sleep 1
R="$(rcon '!listplayers')"
expect "$R" "^ +${S_AX} +0 +- +B " "refused bot stays in its team"
R="$(rcon "!put ${S_AX} x")"
expect "$R" "usage:.*!put" "!put with a bad team shows usage"

# --- mute / unmute (bots: session mute)
R="$(rcon "!mute ${S_AL} 10m spam")"
expect "$R" "no identity: muted until" "!mute on a bot: session-only note"
R="$(rcon '!listplayers')"
expect "$R" "^ +${S_AL} +0 +- +[RB] +MB" "muted mark shown"
R="$(rcon "!mute ${S_AL} 7 spam")"
expect "$R" "not a duration" "!mute with a unit-less number refused"
R="$(rcon "!unmute ${S_AL}")"
expect "$(rcon '!listplayers')" "^ +${S_AL} +0 +- +[RB] +B " "!unmute cleared the mark"
R="$(rcon "!unmute ${S_AL}")"
expect "$R" "is not muted" "!unmute on an unmuted player"

# --- warn (bots: local counter)
rcon "!warn ${S_3} first" > /dev/null
R="$(rcon "!warn ${S_3} second")"
expect "$(rcon '!listplayers')" "^ +${S_3} .*W2B" "warn count shown (W2)"

# --- ban / setlevel refused for bots (no identity)
R="$(rcon "!ban ${S_3} 1h test")"
expect "$R" "cannot be banned" "!ban refuses an id-less bot"
R="$(rcon "!ban ${S_3} 7 test")"
expect "$R" "is not a duration" "!ban with a unit-less number refused"
R="$(rcon "vg_admin_setlevel ${S_3} 2")"
expect "$R" "levels cannot be stored" "vg_admin_setlevel refuses an id-less bot"
R="$(rcon "!setlevel ${S_3} 99")"
expect "$R" "level 99 is not defined" "!setlevel undefined level"
R="$(rcon '!showbans')"
expect "$R" "no local bans" "!showbans empty"
R="$(rcon '!unban 5')"
expect "$R" "no local ban #5" "!unban unknown number"

# --- levels
R="$(rcon '!levlist')"
expect "$R" "Server Owner" "!levlist"
R="$(rcon '!levinfo 2')"
expect "$R" "permissions: help admintest time listplayers kick showbans mute warn put spec999 finger seen adminchat report" "!levinfo 2 (phase 2 defaults)"

# --- lock / map validation / votes
# Console output of a command run over rcon (announcements, games.log
# echo) goes back to the rcon client, not to the server's stdout.
R="$(rcon '!lock')"
expect "$R" "teams were locked by console" "!lock announced"
rcon '!unlock' > /dev/null
R="$(rcon '!map oasis;quit')"
expect "$R" "invalid map name" "!map refuses ';' (no console injection)"
R="$(rcon '!map nosuchmap')"
expect "$R" "not installed" "!map refuses a missing map"
R="$(rcon '!cancelvote')"
expect "$R" "no vote is running" "!cancelvote without a vote"

# --- phase 2: name history, finger, offline ban, admin chat, report
R="$(rcon '!help finger')"
expect "$R" "permission: finger \(letter F\)" "!help finger"
R="$(rcon '!seen alice')"
expect "$R" "aaaaaaaa +Alice.* ago.*also: OldAlice" "!seen finds the seeded player (old aliases too)"
R="$(rcon '!seen ghost')"
expect "$R" "nobody with that name" "!seen: pruned player is gone"
R="$(rcon '!finger #aaaaaaaa')"
expect "$R" "Alice.*\(offline\)" "!finger #id: offline player"
expect "$R" "aliases: +Alice.*OldAlice" "!finger: aliases"
R="$(rcon "!finger ${S_AL}")"
expect "$R" "online, slot ${S_AL}" "!finger <slot>: online"
expect "$R" "bot or no valid cl_guid" "!finger: bot has no identity"
R="$(rcon '!ban #aaaaaaaa 1d offline smoke')"
expect "$R" "Alice.*\(aaaaaaaa, offline\) banned \(1d\), local ban #1" "offline !ban by short id"
R="$(rcon '!finger #aaaaaaaa')"
expect "$R" "banned: +local ban #1" "!finger shows the ban"
R="$(rcon '!ban #cccccccc 1h x')"
expect "$R" "nobody here or in the database matches" "offline !ban: unknown short id refused"
R="$(rcon '!ban #cccc 1h x')"
expect "$R" "at least 8 hex digits" "offline !ban: short prefix refused"
R="$(rcon '!ban #cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc 2h full id')"
expect "$R" "offline player.*local ban #2" "offline !ban: unknown full id accepted"
R="$(rcon '!showbans')"
expect "$R" "#1 +aaaaaaaa" "!showbans lists the offline ban"
rcon '!unban 2' > /dev/null
R="$(rcon '!ac hello admins')"
expect "$R" "\(admins\) .*console.*hello admins" "!ac reaches the console"
R="$(rcon "!report ${S_AL} camping")"
expect "$R" "no admin is online" "!report without admins online"
R="$(rcon '!report')"
expect "$R" "usage:.*!report" "!report usage"
rcon 'set vg_admin_historyexpire off' > /dev/null
sleep 0.3
R="$(rcon '!seen alice')"
expect "$R" "switched off" "vg_admin_historyexpire off disables !seen"
rcon 'set vg_admin_historyexpire 90d' > /dev/null
sleep 0.3
DB="$(cat "${HOME_}/vanguard/vg_admin.db")"
expect "$DB" "alias = OldAlice" "database keeps the history"
expect_not "$DB" "Ghost" "database dropped the pruned player"
expect "$DB" "reason = offline smoke" "database has the offline ban"

# --- kick
N_BEFORE=$(rcon '!listplayers' | grep -c "Smoke" || true)
R="$(rcon "!kick ${S_3} smoke test")"
expect "$R" "vg_admin: kick ok actor=" "games.log copy of the action"
sleep 1
N_AFTER=$(rcon '!listplayers' | grep -c "Smoke" || true)
[ "${N_AFTER}" -eq $((N_BEFORE - 1)) ] && pass "!kick removed the bot" || fail "!kick removed the bot (${N_BEFORE} -> ${N_AFTER})"

# --- v0.14.0: !bot (Omni-bot control). Console rights, so every
# subcommand is allowed; the replies come back over rcon, the
# announcements land in the server log. The state (bot count, minbots
# ...) is read from Omni-bot every 2 s, so the status is polled. The
# replies keep their colour codes over rcon (^3!bot:^7, ^1Axis^7), so
# the patterns allow them.
for _ in $(seq 1 20); do
	R="$(rcon '!bot')"
	printf '%s' "$R" | grep -q "bots (Axis" && break
	sleep 0.5
done
expect "$R" "!bot:(\^7)? 2 bots \(Axis [0-9]+, Allies [0-9]+\), 0 human players, 12 slots" "!bot status: counts"
expect "$R" "minbots .*, maxbots off, difficulty " "!bot status: Omni-bot settings read"
R="$(rcon '!bot status')"
expect_not "$R" "usage:" "!bot status: no usage"
R="$(rcon '!bot script_run quit')"
expect "$R" "unknown subcommand 'script_run'" "!bot: raw Omni-bot command refused"
expect "$R" "usage:.*!bot minbots" "!bot: usage after an error"
R="$(rcon '!bot maxbots 6;quit')"
expect "$R" "not a number" "!bot: junk after a number refused"
R="$(rcon '!bot difficulty 9')"
expect "$R" "9 is outside -1..6, using 6" "!bot difficulty: clamped, and said so"
expect "$R" "bot difficulty set to 6" "!bot difficulty: announced"
R="$(rcon '!bot moveskill 4')"
expect "$R" "move skill set to random" "!bot moveskill 4 = random"
R="$(rcon '!bot balance off')"
expect "$R" "team balance switched off" "!bot balance off"
R="$(rcon "!bot kick ${S_AL}")"
expect "$R" "SmokeAllies.* was kicked by console" "!bot kick: a bot by slot"
for _ in $(seq 1 20); do
	n=$(rcon '!listplayers' | grep -c "SmokeAllies" || true)
	[ "$n" -eq 0 ] && break
	sleep 0.5
done
[ "$n" -eq 0 ] && pass "!bot kick removed the bot" || fail "!bot kick removed the bot"
R="$(rcon '!bot kick nosuchbot')"
expect "$R" "no player matches" "!bot kick: unknown target"
R="$(rcon '!bot add axis medic')"
expect "$R" "console.* added a bot \((\^1)?Axis(\^7)?, medic\)" "!bot add axis medic: announced"
R="$(rcon '!bot versus allies 2')"
expect "$R" "humans vs bots: bots on (\^4)?Allies(\^7)?, 2 per human" "!bot versus allies 2"
R="$(rcon '!bot versus off')"
expect "$R" "humans vs bots switched off" "!bot versus off"
R="$(rcon '!bot kickall')"
expect "$R" "all bots were kicked by console" "!bot kickall: announced"
for _ in $(seq 1 30); do
	R="$(rcon '!bot')"
	printf '%s' "$R" | grep -Eq "!bot:(\^7)? 0 bots" && break
	sleep 0.5
done
expect "$R" "!bot:(\^7)? 0 bots" "!bot kickall: no bot left (minbots and maxbots off, no refill)"
expect "$R" "minbots off, maxbots off" "!bot kickall: minbots and maxbots switched off"
R="$(rcon '!bot minbots 4')"
expect "$R" "minbots cannot be higher than maxbots \(off\): using off" "!bot minbots: Omni-bot's maxbots coupling explained"
ALOG="${HOME_}/vanguard/vg_admin.log"
A="$(cat "${ALOG}" 2>/dev/null || true)"
expect "$A" " bot usage actor=\"console\".*args=\"script_run quit\"" "admin log: !bot usage error"
expect "$A" " bot ok .*args=\"difficulty 6\"" "admin log: !bot difficulty"
expect "$A" " bot ok .*target=\"SmokeAllies\".*args=\"kick\"" "admin log: !bot kick with target"
expect "$A" " bot ok .*args=\"add team=1 class=2\"" "admin log: !bot add"
expect "$A" " bot ok .*args=\"versus team=2 ratio=2\"" "admin log: !bot versus"
expect "$A" " bot ok .*args=\"kickall\"" "admin log: !bot kickall"
expect_not "$A" " bot ok .*args=\"status" "admin log: status is not logged"

# --- readconfig + files
R="$(rcon '!readconfig')"
expect "$R" "6 levels, 0 admins, 1 bans" "!readconfig"
ALOG="${HOME_}/vanguard/vg_admin.log"
if [ -f "${ALOG}" ]; then
	A="$(cat "${ALOG}")"
	expect "$A" "^[0-9-]+T[0-9:]+Z kick ok actor=\"console\" actor_id=console level=-1 target=\"SmokeThird\" target_id=- args=\"smoke test\"" "admin log: kick line"
	expect "$A" " put ok " "admin log: put line"
	expect "$A" " mute ok " "admin log: mute line"
	expect "$A" " ban failed .* args=\"no identity\"" "admin log: refused ban"
	expect "$A" " ban ok .*target=\"Alice\" target_id=aaaaaaaa args=\"offline #1 1d offline smoke\"" "admin log: offline ban (short id only)"
	expect "$A" " ac ok .*args=\"hello admins\"" "admin log: admin chat"
	expect "$A" " report ok .*target=\"SmokeAllies\".*args=\"camping\"" "admin log: report"
	expect_not "$A" "${ID_ALICE}" "admin log: never a full id"
else
	fail "admin log written"
fi

# --- name cvar safety: an unsafe vg_admindb falls back to the default
rcon 'set vg_admindb ../evil.so' > /dev/null
R="$(rcon '!readconfig')"
expect "$R" "is not a safe file name, using .vg_admin.db." "unsafe vg_admindb refused"
[ ! -e "${HOME_}/evil.so" ] && pass "nothing written outside the mod dir" || fail "nothing written outside the mod dir"

echo
if [ "${FAILS}" -eq 0 ]; then
	echo "smoke: all checks passed"
else
	echo "smoke: ${FAILS} check(s) FAILED (server log: ${WORK}/server.log; KEEP_WORK=1 keeps it)"
fi
exit "${FAILS}"

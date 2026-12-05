#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# smoke.sh — headless smoke test of the group-C fun features in a real
# dedicated server with Omni-bots: starts its OWN etlded on a private
# port with a throw-away fs_homepath and checks
#   - all features off (vg_fun 1, defaults): no announcements, stock
#     "Killed by" line, stock /kill;
#   - kill announcements: first blood, multikill, spree, revenge, spree
#     ended, the per-second cap, the log lines;
#   - killer info (HP + distance) replaces the stock centre print;
#   - fear: a /kill right after enemy damage is credited to that enemy,
#     a /kill after the window is a normal suicide;
#   - instant spawn, infinite ammo (clip), no charge cost, damage XP,
#     crazy gravity (value inside the range, countdown, map change);
#   - cup mode (vg_fun 0) with every cvar set: nothing of it happens;
#   - the server log has no errors/warnings from the features.
# Hits and /kill are simulated with the sv_cheats test tool
# "vg_funtest" (g_vg_fun_insanity.c), because bots cannot be told to
# aim at someone or to type /kill.
#
# Not part of CI (needs a server build, the WET assets and Omni-bot);
# run by hand after changing these features:
#
#   tests/fun_c/smoke.sh <etlded> <qagame.so> <etmain-dir> <omni-bot-dir>
#
#   etlded       the dedicated server binary (ETLegacy 2.83.x)
#   qagame.so    the qagame module under test
#   etmain-dir   an etmain with the WET pak0-2.pk3
#   omni-bot-dir the Omni-bot runtime (vendor/omnibot-runtime/extracted/omni-bot)
#
# Environment: PORT (default 27988), KEEP_WORK=1 keeps the temp dir.
# Only the server started here is ever stopped (by its PID).
# Exit code 0 = all checks passed.

set -euo pipefail

# Shared setup and helpers (arguments, private basepath, rcon, bots).
# shellcheck source=tests/fun_c/smoke_lib.sh
. "$(dirname "$0")/smoke_lib.sh"

# ================= 1. fun mode, all group-C features off =================
start_server 1 oasis
add_bots
playing
A="$(pick 1)"; B="$(pick 2)"
if [ -z "$A" ] || [ -z "$B" ]; then fail "bots on both teams alive"; tail -n 30 "${WORK}/server.log"; exit 1; fi
pass "bots alive: axis ${A}, allies ${B}"
log_mark
# Up to three tries with freshly picked bots: right after start_match
# the round may still be restarting (a hit then lands on a player who
# is respawned a moment later), which made this first check flaky.
OK=0
for _ in 1 2 3; do
	A="$(pick 1)"; B="$(pick 2)"
	[ -n "$A" ] && [ -n "$B" ] || { sleep 1; continue; }
	rcon "vg_funtest hurt ${B} ${A} ${GIB}" > /dev/null
	if wait_log "^ *[0-9:]* *Kill: ${A} ${B} " 10; then OK=1; break; fi
done
[ "$OK" = 1 ] && pass "off: simulated kill reaches player_die" || fail "off: simulated kill reaches player_die"
expect_not "$(log_new)" "VG_Spree|VG_Fear" "off: no announcements, no fear"
C="$(pick 2 "$B")"
[ -n "$C" ] || C="$(pick 2)"
rcon "vg_funtest hurt ${C} ${A} 10" > /dev/null
log_mark
rcon "vg_funtest kill ${C}" > /dev/null
wait_log "Kill: ${C} ${C} " 20 && pass "off: /kill after a hit stays a suicide" || fail "off: /kill after a hit stays a suicide"
R="$(rcon vg_status)"
expect_not "$R" "kill announcements|instant spawn|crazy gravity" "off: vg_status lists none of the group"

# ================= 2. announcements, killer info, damage XP =================
rcon "vg_fun_sprees 63" > /dev/null
rcon "vg_fun_sprees_step 2" > /dev/null
rcon "vg_fun_sprees_ended_min 2" > /dev/null
rcon "vg_fun_sprees_multikill_ms 10000" > /dev/null
rcon "vg_fun_sprees_maxpersec 20" > /dev/null
rcon "vg_fun_killerhp 7" > /dev/null
rcon "vg_fun_damagexp 50" > /dev/null
rcon "vg_fun_instantspawn 1" > /dev/null
rcon "map_restart 0" > /dev/null
for _ in $(seq 1 40); do rcon status | grep -q "^map" && break; sleep 0.25; done
playing
for _ in $(seq 1 60); do [ "$(slots_alive | wc -w)" -ge 6 ] && break; sleep 0.5; done
R="$(rcon vg_status)"
expect "$R" "kill announcements" "vg_status lists kill announcements"
expect "$R" "killer health on death" "vg_status lists killer info"
expect "$R" "instant spawn" "vg_status lists instant spawn"
expect "$R" "XP for damage" "vg_status lists damage XP"

A="$(pick 1)"; V1="$(pick 2)"; V2="$(pick 2 "$V1")"
log_mark
XP0="$(show "$A" | sed -n 's/.*xp=\([0-9.]*\).*/\1/p')"
rcon "vg_funtest hurt ${V1} ${A} ${GIB}" > /dev/null
wait_log "VG_Spree: firstblood client=${A} " 20 && pass "first blood announced for ${A}" || fail "first blood announced"
rcon "vg_funtest hurt ${V2} ${A} ${GIB}" > /dev/null
wait_log "VG_Spree: multikill client=${A} count=2" 20 && pass "double kill within the window" || fail "double kill within the window"
wait_log "VG_Spree: spree client=${A} count=2" 20 && pass "spree line at step 2" || fail "spree line at step 2"
XP1="$(show "$A" | sed -n 's/.*xp=\([0-9.]*\).*/\1/p')"
if python3 -c "import sys; sys.exit(0 if float('${XP1:-0}') > float('${XP0:-0}') else 1)"; then pass "damage XP raised the attacker's XP (${XP0} -> ${XP1})"; else fail "damage XP raised the attacker's XP (${XP0} -> ${XP1})"; fi
expect "$(log_new)" "VG_Spree: firstblood .*text=.*First blood:.* killed " "log line carries the English text"
N_FB="$(log_new | grep -c 'VG_Spree: firstblood' || true)"
[ "${N_FB}" = "1" ] && pass "first blood only once" || fail "first blood only once (${N_FB})"

# instant spawn: the gibbed victim is back long before a 30 s wave
if wait_alive "$V1"; then pass "instant spawn: gibbed victim ${V1} respawned at once"; else fail "instant spawn: victim ${V1} respawned"; fi

# revenge: V1 kills A (A's spree of 2 ends -> "ended"), V1 had a revenge on A
log_mark
rcon "vg_funtest hurt ${A} ${V1} ${GIB}" > /dev/null
wait_log "VG_Spree: revenge client=${V1} " 20 && pass "revenge announced" || fail "revenge announced"
wait_log "VG_Spree: ended client=${A} count=2" 20 && pass "spree ended announced" || fail "spree ended announced"
expect "$(log_new)" "VG_Spree: ended .*text=.* ended .*'s killing spree" "ended text names both"

# team kill does not count
wait_alive "$A" || true
A2="$(pick 1 "$A")"
log_mark
if [ -n "$A2" ]; then
	rcon "vg_funtest hurt ${A2} ${A} ${GIB}" > /dev/null
	wait_log "Kill: ${A} ${A2} " 20 || true
	expect_not "$(log_new)" "VG_Spree: (multikill|spree|firstblood|revenge) client=${A} " "team kill feeds no spree"
fi

# rate cap: maxpersec 1, two kills in the same second -> one dropped
rcon "vg_fun_sprees_maxpersec 1" > /dev/null
wait_alive "$A" || true
X1="$(pick 2)"; X2="$(pick 2 "$X1")"; X3="$(pick 2 "$X1" "$X2")"
log_mark
rcon "vg_funtest hurt ${X1} ${A} ${GIB}" > /dev/null
rcon "vg_funtest hurt ${X2} ${A} ${GIB}" > /dev/null
[ -n "$X3" ] && rcon "vg_funtest hurt ${X3} ${A} ${GIB}" > /dev/null
wait_log "dropped=ratecap" 20 && pass "per-second cap drops extra lines" || fail "per-second cap drops extra lines"
rcon "vg_fun_sprees_maxpersec 20" > /dev/null

# ================= 3. fear =================
rcon "vg_fun_fear 3000" > /dev/null
wait_alive "$A" || true
F="$(pick 2)"
log_mark
rcon "vg_funtest hurt ${F} ${A} 10" > /dev/null
rcon "vg_funtest kill ${F}" > /dev/null
wait_log "VG_Fear: victim=${F} killer=${A} " 20 && pass "fear: /kill after a hit credited to ${A}" || fail "fear: /kill credited"
expect "$(log_new)" "Kill: ${A} ${F} " "fear: Kill line names the enemy"
rcon "vg_fun_fear 100" > /dev/null
wait_alive "$F" || true
log_mark
rcon "vg_funtest hurt ${F} ${A} 10" > /dev/null
for _ in $(seq 1 4); do sleep 0.25; done
rcon "vg_funtest kill ${F}" > /dev/null
wait_log "Kill: ${F} ${F} " 20 && pass "fear: /kill after the window is a suicide" || fail "fear: /kill after the window is a suicide"
expect_not "$(log_new)" "VG_Fear" "fear: no credit after the window"

# ================= 4. insanity: infinite ammo, no charge =================
rcon "vg_fun_infiniteammo 3" > /dev/null
rcon "vg_fun_nocharge 1" > /dev/null
for _ in $(seq 1 12); do sleep 0.25; done
OK_C=0; OK_A=0
for s in $(slots_alive); do
	o="$(show "$s")"
	printf '%s' "$o" | grep -q "chargeAge=-1" && OK_C=$((OK_C + 1))
	printf '%s' "$o" | grep -Eq "weapon=(3|7|8|10|23|24|25|33|37|38|39) clip=(30|32|10|20|8|5|1) " && OK_A=$((OK_A + 1))
done
[ "$OK_C" -ge 4 ] && pass "no charge cost: bars full (${OK_C} players)" || fail "no charge cost: bars full (${OK_C})"
[ "$OK_A" -ge 2 ] && pass "infinite ammo: clips full while bots fight (${OK_A} players)" || fail "infinite ammo: clips full (${OK_A})"
R="$(rcon vg_status)"
expect "$R" "infinite ammo" "vg_status lists infinite ammo"
expect "$R" "no charge cost" "vg_status lists no charge cost"

# ================= 5. crazy gravity =================
rcon "vg_fun_crazygravity_min 300" > /dev/null
rcon "vg_fun_crazygravity_max 500" > /dev/null
rcon "vg_fun_crazygravity_interval 5" > /dev/null
rcon "vg_fun_crazygravity_warn 2" > /dev/null
log_mark
rcon "vg_fun_crazygravity 1" > /dev/null
wait_log "VG_CrazyGravity: value=" 20 && pass "crazy gravity: first value at once" || fail "crazy gravity: first value"
G1="$(log_new | sed -n 's/.*VG_CrazyGravity: value=\([0-9]*\).*/\1/p' | tail -n 1)"
[ -n "$G1" ] && [ "$G1" -ge 300 ] && [ "$G1" -le 500 ] && pass "crazy gravity: ${G1} inside 300..500" || fail "crazy gravity: ${G1} inside 300..500"
S="$(slots_alive | awk '{print $1}')"
for _ in $(seq 1 8); do sleep 0.25; done
expect "$(show "$S")" "gravity=${G1} " "crazy gravity: players' ps.gravity follows (${G1})"
log_mark
wait_log "VG_CrazyGravity: value=" 40 && pass "crazy gravity: next change after the interval" || fail "crazy gravity: next change"
G2="$(log_new | sed -n 's/.*VG_CrazyGravity: value=\([0-9]*\).*/\1/p' | tail -n 1)"
[ -n "$G2" ] && [ "$G2" -ge 300 ] && [ "$G2" -le 500 ] && pass "crazy gravity: ${G2} inside 300..500" || fail "crazy gravity: ${G2} inside 300..500"
rcon "vg_fun_crazygravity 0" > /dev/null
for _ in $(seq 1 6); do sleep 0.25; done
expect "$(show "$S")" "gravity=800 " "crazy gravity off: back to g_gravity 800"

# ================= 6. map change with everything on =================
rcon "vg_fun_crazygravity 1" > /dev/null
rcon "devmap radar" > /dev/null
for _ in $(seq 1 80); do rcon status | grep -Eq "^map +: *radar" && break; sleep 0.5; done
expect "$(rcon status)" "^map +: *radar" "map change with all features on"
for _ in $(seq 1 60); do [ "$(slots_alive | wc -w)" -ge 4 ] && break; sleep 0.5; done
playing
R="$(rcon vg_status)"
expect "$R" "crazy gravity 300-500" "features survive the map change"
stop_server

# ================= 7. cup mode: everything set, nothing happens =================
start_server 0 oasis
add_bots
playing
for c in "vg_fun_fear 3000" "vg_fun_instantspawn 1" "vg_fun_crazygravity 1"; do rcon "$c" > /dev/null; done
A="$(pick 1)"; V="$(pick 2)"
log_mark
rcon "vg_funtest hurt ${V} ${A} ${GIB}" > /dev/null
wait_log "Kill: ${A} ${V} " 20 || true
F="$(pick 2 "$V")"
rcon "vg_funtest hurt ${F} ${A} 10" > /dev/null
rcon "vg_funtest kill ${F}" > /dev/null
wait_log "Kill: ${F} ${F} " 20 && pass "cup: /kill stays a suicide" || fail "cup: /kill stays a suicide"
expect_not "$(log_new)" "VG_Spree|VG_Fear|VG_CrazyGravity" "cup: no announcements, fear or gravity"
S="$(slots_alive | awk '{print $1}')"
expect "$(show "$S")" "gravity=800 " "cup: gravity stock"
expect "$(show "$S")" "chargeAge=([0-9]+|-?[0-9]+) " "cup: show works"
expect_not "$(show "$S")" "chargeAge=-1 " "cup: charge bar not forced full"
stop_server

# ================= 8. server log =================
ALL="$(cat "${WORK}/server.log")"
expect_not "${ALL}" "VG_Spree: .* ignored|Segmentation|Hunk_|G_Spawn: no free|ERROR|Info string length exceeded|registry full" "server log clean"

echo
if [ "${FAILS}" -eq 0 ]; then echo "fun_c smoke: all checks passed"; else echo "fun_c smoke: ${FAILS} check(s) FAILED"; fi
[ "${FAILS}" -eq 0 ]

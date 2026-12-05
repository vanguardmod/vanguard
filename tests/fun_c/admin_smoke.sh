#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# admin_smoke.sh — headless smoke test of the admin fun commands
# (g_vg_fun_admin.c, v0.13.0) in a real dedicated server with
# Omni-bots. Commands are given from the server console (rcon
# "vg_adm <command>"), which is above every admin level, so it checks
# what the commands DO and when they are refused:
#   - vg_fun 1 but vg_fun_tyranny 0: every command refused;
#   - vg_fun_tyranny 1: !slap (damage, never lethal without
#     _slap_kill), !fling/!throw/!launch, !pip, !pop (twice: the second
#     finds no helmet), !burn (health drops), !lol (grenades explode),
#     "all" refused without vg_fun_tyranny_all and accepted with it,
#     !help lists the commands, the admin log has one line per target;
#   - cup mode (vg_fun 0) with vg_fun_tyranny 1: still refused;
#   - the server log has no errors.
# Not covered here (needs a real player): the per-admin cooldown and
# the protection rule against higher levels (the console has no level
# below anybody); both are plain code paths in vg_FA_Ready /
# vg_FA_Targets and the protection rule is the admin system's own
# (tests/admin).
#
# Not part of CI (needs a server build, the WET assets and Omni-bot):
#
#   tests/fun_c/admin_smoke.sh <etlded> <qagame.so> <etmain-dir> <omni-bot-dir>
#
# Environment: PORT (default 27988), KEEP_WORK=1 keeps the temp dir.
# Exit code 0 = all checks passed.

set -euo pipefail

SMOKE_NAME=vgfunadm
# shellcheck source=tests/fun_c/smoke_lib.sh
. "$(dirname "$0")/smoke_lib.sh"

ALOG="${HOME_}/vanguard/vg_admin.log"
alog_count() { [ -f "${ALOG}" ] && grep -c -- "$1" "${ALOG}" || echo 0; }
hp_of() { show "$1" | sed -n 's/.* health=\(-\{0,1\}[0-9]*\).*/\1/p'; }

# ================= 1. fun mode, tyranny off =================
start_server 1 oasis
add_bots
playing
V="$(pick 2)"
[ -n "$V" ] || { fail "a living allied bot"; exit 1; }
for c in slap fling throw launch pip pop burn lol; do
	R="$(rcon "vg_adm ${c} ${V}")"
	expect "$R" "fun commands are off" "tyranny off: !${c} refused"
done

# ================= 2. tyranny on =================
rcon "vg_fun_tyranny 1" > /dev/null
expect "$(rcon vg_status)" "admin fun commands" "vg_status lists the admin fun commands"
R="$(rcon "vg_adm help")"
expect "$R" "slap" "!help lists the fun commands"

# slap: 30 damage, never lethal by default
rcon "vg_fun_tyranny_slap_damage 30" > /dev/null
wait_alive "$V" || true
V="$(pick 2)"
H0="$(hp_of "$V")"
log_mark
R="$(rcon "vg_adm slap ${V}")"
H1="$(hp_of "$V")"
if [ -n "$H0" ] && [ -n "$H1" ] && [ "$H1" -lt "$H0" ]; then pass "slap hurts (${H0} -> ${H1})"; else fail "slap hurts (${H0} -> ${H1})"; printf '%s\n' "$R"; fi
expect "$R" "was slapped by" "slap announced"
rcon "vg_fun_tyranny_slap_damage 100" > /dev/null
rcon "vg_adm slap ${V}" > /dev/null
H2="$(hp_of "$V")"
SL="$V"
if [ -n "$H2" ] && [ "$H2" -ge 1 ]; then pass "slap never kills without _slap_kill (${H2})"; else fail "slap never kills (${H2})"; fi

# fling / throw / launch: no crash, announced, target still there
for c in fling throw launch; do
	wait_alive "$V" || V="$(pick 2)"
	R="$(rcon "vg_adm ${c} ${V}")"
	expect "$R" "by console|by ." "${c} announced"
done

# pip on anybody; pop twice
V="$(pick 2)"
expect "$(rcon "vg_adm pip ${V}")" "pipped by" "pip announced"
# A fresh target that was not slapped down to 1 HP and flung around
# (it may have died in the meantime; pop needs a living player).
SL="$V"
V="$(pick 2 "$SL")"; [ -n "$V" ] || V="$(pick 2)"
R="$(rcon "vg_adm pop ${V}")"
expect "$R" "lost the helmet" "pop announced"
expect "$(rcon "vg_adm pop ${V}")" "no helmet left" "second pop finds no helmet"

# burn: health drops over time. Bots keep fighting, so a target may die
# or respawn (full health) by itself: up to three targets, and a drop
# counts only while the same life goes on (health > 0 and lower).
DROP=0
for _ in 1 2 3 4 5 6; do
	V="$(pick 2 "$SL")"; [ -n "$V" ] || V="$(pick 2)"
	H0=""; [ -n "$V" ] && H0="$(hp_of "$V")"
	# Nobody alive right now (all allies in limbo after the flings):
	# wait for the next wave instead of burning nobody.
	if [ -z "$H0" ] || [ "$H0" -le 0 ]; then sleep 1; continue; fi
	rcon "vg_adm burn ${V}" > /dev/null
	for _ in $(seq 1 12); do
		H1="$(hp_of "$V")"
		if [ -n "$H1" ] && [ "$H1" -lt "$H0" ]; then DROP=1; break; fi
		sleep 0.25
	done
	[ "$DROP" = 1 ] && break
done
[ "$DROP" = 1 ] && pass "burn hurts (${H0} -> ${H1})" || fail "burn hurts (${H0:-?} -> ${H1:-?})"

# lol: grenades around the target explode (the target dies or is hurt)
V="$(pick 1)"
H0="$(hp_of "$V")"
log_mark
R="$(rcon "vg_adm lol ${V}")"
expect "$R" "dropped a few grenades" "lol announced"
HIT=0
for _ in $(seq 1 30); do
	H1="$(hp_of "$V")"
	if [ -z "$H1" ] || [ "$H1" -lt "${H0:-100}" ] || log_new | grep -Eq "Kill: ${V} "; then HIT=1; break; fi
	sleep 0.25
done
[ "$HIT" = 1 ] && pass "lol grenades explode" || fail "lol grenades explode"

# all: refused, then allowed
expect "$(rcon "vg_adm slap all")" "'all' is off" "all refused without vg_fun_tyranny_all"
rcon "vg_fun_tyranny_all 1" > /dev/null
rcon "vg_fun_tyranny_slap_damage 1" > /dev/null
expect "$(rcon "vg_adm slap all")" "slapped everybody" "slap all"
expect "$(rcon "vg_adm pip all")" "pipped everybody" "pip all"

# admin log: one ok line per target
N="$(alog_count "slap")"
if [ "${N}" -ge 3 ]; then pass "admin log has the slaps (${N})"; else fail "admin log has the slaps (${N})"; [ -f "${ALOG}" ] && tail -n 5 "${ALOG}"; fi

# map change: the cooldown table resets, commands still work
rcon "devmap radar" > /dev/null
for _ in $(seq 1 80); do rcon status | grep -Eq "^map +: *radar" && break; sleep 0.5; done
add_bots
playing
V="$(pick 2)"
expect "$(rcon "vg_adm pip ${V}")" "pipped by" "after a map change"
stop_server

# ================= 3. cup mode =================
start_server 0 oasis +set vg_fun_tyranny 1 +set vg_fun_tyranny_all 1
add_bots
playing
V="$(pick 2)"
expect "$(rcon "vg_adm slap ${V}")" "fun commands are off" "cup: refused despite vg_fun_tyranny 1"
expect "$(rcon "vg_adm lol all")" "fun commands are off" "cup: all refused"
stop_server

# ================= 4. server log =================
ALL="$(cat "${WORK}/server.log")"
expect_not "${ALL}" "Segmentation|Hunk_|G_Spawn: no free|ERROR|Info string length exceeded|registry full" "server log clean"

echo
if [ "${FAILS}" -eq 0 ]; then echo "fun_c admin smoke: all checks passed"; else echo "fun_c admin smoke: ${FAILS} check(s) FAILED"; fi
[ "${FAILS}" -eq 0 ]

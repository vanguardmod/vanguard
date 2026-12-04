#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# jump-test.sh [label] — movement smoke test on the running rig: put the
# test client on Axis, wait for the spawn, do 3 plain jumps on flat
# ground and report the landing deltas and any fall deaths.
#
# Expected on oasis spawn (flat): three small deltas (single digits) and
# fall-deaths=0. A large delta or a death on a plain jump means the
# fall-damage / landing code (bg_pmove.c PM_CrashLand, g_vanguard.c)
# regressed — the bug this test was written for.
#
# How: g_debugMove 1 makes PM_CrashLand print "delta: <n>" for every
# landing into the server log (pm->debugLevel); it is switched off again
# at the end. Input goes to the client window with xdotool (keyboard
# works with in_nograb 1; never click in menus, see README.md).
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=scripts/testserver/rig-env.sh
. "$SCRIPT_DIR/rig-env.sh"
export DISPLAY="$VG_DISPLAY"
L="$VG_SERVER_LOG"

# Seconds to wait for the respawn after the team switch (the reinforcement
# timer on oasis is up to ~30 s).
SPAWN_WAIT="${VG_SPAWN_WAIT:-28}"

# Client slot from `status`: the line with our name, first column. Slot
# numbers depend on join order (bots can take 0), so never hardcode it.
slot="$(vg_rcon status | awk -v n="$VG_CLIENT_NAME" 'index($0, n) { print $1; exit }')"
if [ -z "$slot" ]; then
	echo "jump-test: $VG_CLIENT_NAME is not on the server (run rig-up.sh)" >&2
	exit 1
fi

vg_rcon g_debugMove 1 >/dev/null
trap 'vg_rcon g_debugMove 0 >/dev/null' EXIT

# Spectator first, then Axis: forces a fresh spawn even if already Axis.
vg_rcon forceteam "$slot" s >/dev/null
sleep 1
vg_rcon forceteam "$slot" r >/dev/null
sleep "$SPAWN_WAIT"

W="$(xdotool search --name "ET Legacy" | tail -1)"
xdotool windowactivate --sync "$W"
sleep 0.5

M="$(wc -l <"$L")"
for _ in 1 2 3; do
	xdotool keydown space
	sleep 0.08
	xdotool keyup space
	sleep 2.5
done

NEW="$(tail -n +$((M + 1)) "$L")"
D="$(grep -oE "delta: +[0-9.]+" <<<"$NEW" | awk '{printf "%s ", $2}' || true)"
K="$(grep -cE "^ *[0-9]+ Kill: .*MOD_FALLING|${VG_CLIENT_NAME}.* (fell|died|was killed)" <<<"$NEW" || true)"
echo "${1:-jump}: deltas=[${D}] fall-deaths=${K}"
grep -E "Kill:|${VG_CLIENT_NAME}" <<<"$NEW" | grep -v Userinfo | head -3 || true

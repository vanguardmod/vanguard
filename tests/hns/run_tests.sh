#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# run_tests.sh — unit test of the SDK-free Hide 'n Seek rules
# (src/game/bg_vg_hns.c): settings table and clamping, loadout words,
# the round state machine (phases, timers, both winners, abort, max
# rounds), team assignment (team mode, pick mode, rotation, bots),
# infection / spectate respawn rules, the damage rule, interval ticks
# (survive XP, taunts), the map winner and the configstring packer
# that cgame decodes.
#
# Built as C90 with -pedantic -Werror like the other core tests, because
# qagame and cgame compile the same files as C90. Needs only cc.
# bg_vg_funwar.c is linked for the weapon-war mode words.

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
CC="${CC:-cc}"
WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT

"${CC}" -std=c90 -Wall -Wextra -pedantic -Werror -I"${ROOT}/src/game" \
	"${ROOT}/tests/hns/test_vg_hns.c" "${ROOT}/src/game/bg_vg_hns.c" \
	"${ROOT}/src/game/bg_vg_funwar.c" \
	-o "${WORK}/test_vg_hns" -lm
"${WORK}/test_vg_hns"

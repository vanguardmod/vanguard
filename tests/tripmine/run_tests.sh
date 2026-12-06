#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# run_tests.sh — unit test of the SDK-free rules of the fun-mode trip
# mine (src/game/bg_vg_tripmine.c): settings table and clamping, the
# carry gate, wall / wire / limit verdicts of a placement, the wire-vs-
# body test, who triggers and who may defuse, defuse progress, the
# charge cost and the per-piece asset contract.
#
# Built as C90 with -pedantic -Werror like the other core tests,
# because qagame and cgame compile the same file as C90. Needs only cc.
# Run from anywhere; CI runs it in the build-linux job.

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
CC="${CC:-cc}"
WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT

# -lm: the orientation helpers (vg_TM_AxisFromNormal & co., v0.16.0)
# normalise vectors with sqrt; libm is part of every C toolchain.
"${CC}" -std=c90 -Wall -Wextra -pedantic -Werror -I"${ROOT}/src/game" \
	"${ROOT}/tests/tripmine/test_vg_tripmine.c" "${ROOT}/src/game/bg_vg_tripmine.c" \
	-lm -o "${WORK}/test_vg_tripmine"
"${WORK}/test_vg_tripmine"

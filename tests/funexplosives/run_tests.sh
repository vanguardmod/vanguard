#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# run_tests.sh — unit test of the SDK-free maths of the fun-mode
# "explosives & projectiles" group (src/game/g_vg_fun_explosives_core.c):
# party-panzer pattern parser, rocket steering, bullet-vs-projectile
# hit test, grenade-kick view cone and splash fall-off.
#
# Built as C90 with -pedantic -Werror, like the other core tests,
# because qagame compiles the same file as C90. Needs only cc (+ libm).
# Run from anywhere; CI runs it in the build-linux job.

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
CC="${CC:-cc}"
WORK="$(mktemp -d)"
trap 'rm -rf "${WORK:?}"' EXIT

"${CC}" -std=c90 -Wall -Wextra -pedantic -Werror -I"${ROOT}/src/game" \
	"${ROOT}/tests/funexplosives/test_vg_fun_explosives.c" \
	"${ROOT}/src/game/g_vg_fun_explosives_core.c" \
	-lm -o "${WORK}/test_vg_fun_explosives"
"${WORK}/test_vg_fun_explosives"

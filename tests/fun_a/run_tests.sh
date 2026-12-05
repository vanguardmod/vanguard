#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# run_tests.sh — unit test of the SDK-free core of fun-mode group A
# ("items & classes", src/game/g_vg_fun_a_core.c): class bitmasks, the
# "behind the victim" cone of the live uniform steal, the pack throw
# velocity, the charge-bar rule the adrenaline command spends and the
# hold-to-steal progress.
#
# Built as C90 with -pedantic -Werror, like the other core tests,
# because qagame compiles the same file as C90. Needs cc and libm.
# Run from anywhere; CI runs it in the build-linux job.

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
CC="${CC:-cc}"
WORK="$(mktemp -d)"
trap 'rm -rf "${WORK:?}"' EXIT

"${CC}" -std=c90 -Wall -Wextra -pedantic -Werror -I"${ROOT}/src/game" \
	"${ROOT}/tests/fun_a/test_vg_fun_a.c" "${ROOT}/src/game/g_vg_fun_a_core.c" \
	-lm -o "${WORK}/test_vg_fun_a"
"${WORK}/test_vg_fun_a"

#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# run_tests.sh — unit test of the SDK-free weapon-war / !insanity /
# camera rules (src/game/bg_vg_funwar.c): mode table and parser, refill
# and charge maths, the !insanity whitelist and switch logic, the
# killer-cam window and chase-camera placement.
#
# Built as C90 with -pedantic -Werror, like the other core tests,
# because qagame and cgame compile the same file as C90. Needs only cc
# (+ libm). Run from anywhere; CI runs it in the build-linux job.

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
CC="${CC:-cc}"
WORK="$(mktemp -d)"
trap 'rm -rf "${WORK:?}"' EXIT

"${CC}" -std=c90 -Wall -Wextra -pedantic -Werror -I"${ROOT}/src/game" \
	"${ROOT}/tests/funwar/test_vg_funwar.c" "${ROOT}/src/game/bg_vg_funwar.c" \
	-lm -o "${WORK}/test_vg_funwar"
"${WORK}/test_vg_funwar"

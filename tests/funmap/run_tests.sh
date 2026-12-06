#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# run_tests.sh — unit test of the SDK-free core of the fun-mode map
# settings (src/game/g_vg_funmap_core.c): the whitelist of keys a map
# may set, the value check and the parser of maps/<mapname>.vgfun.
#
# Built as C90 with -pedantic -Werror, like the other core tests,
# because qagame compiles the same file as C90. Needs only cc.
# Run from anywhere; CI runs it in the build-linux job.

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
CC="${CC:-cc}"
WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT

"${CC}" -std=c90 -Wall -Wextra -pedantic -Werror -I"${ROOT}/src/game" \
	"${ROOT}/tests/funmap/test_vg_funmap.c" "${ROOT}/src/game/g_vg_funmap_core.c" \
	"${ROOT}/src/game/bg_vg_hns.c" "${ROOT}/src/game/bg_vg_funwar.c" \
	-o "${WORK}/test_vg_funmap" -lm
"${WORK}/test_vg_funmap"

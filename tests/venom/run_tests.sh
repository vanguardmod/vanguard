#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# run_tests.sh — unit test of the SDK-free rules of the fun-mode Venom
# (src/game/bg_vg_venom.c): the barrel spin state machine, the sound
# states, the cvar clamping and packing, the asset contract and the
# availability gating.
#
# Built as C90 with -pedantic -Werror, like the other core tests,
# because qagame and cgame compile the same file as C90. Needs only cc.
# Run from anywhere; CI runs it in the build-linux job.

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
CC="${CC:-cc}"
WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT

"${CC}" -std=c90 -Wall -Wextra -pedantic -Werror -I"${ROOT}/src/game" \
	"${ROOT}/tests/venom/test_vg_venom.c" "${ROOT}/src/game/bg_vg_venom.c" \
	-o "${WORK}/test_vg_venom"
"${WORK}/test_vg_venom"

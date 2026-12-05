#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# run_tests.sh — unit test of the renderer-exact skeleton helpers behind
# the multi-region hitbox (src/game/bg_vg_skel.c, v0.11.1): shortest-route
# bone angle lerp, legs/torso angle blend, bone direction and the
# renormalising direction lerp. These decide where every capsule sits, so
# a regression would silently move the hitbox off the visible model.
#
# Built as C90 with -pedantic -Werror like the other core tests (qagame
# and cgame compile the same file). Needs only cc and libm.
# Run from anywhere; CI runs it in the build-linux job.
#
# The offline measurement against the real WET skeleton (not in CI, the
# assets are not free) is tests/hitbox/compare_skeleton.py.

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
CC="${CC:-cc}"
WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT

"${CC}" -std=c90 -Wall -Wextra -pedantic -Werror -I"${ROOT}/src/game" \
	"${ROOT}/tests/hitbox/test_bg_vg_skel.c" "${ROOT}/src/game/bg_vg_skel.c" \
	-o "${WORK}/test_bg_vg_skel" -lm
"${WORK}/test_bg_vg_skel"

#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# run_tests.sh — unit test of the SDK-free rules of the fun-mode group D
# (src/game/g_vg_fun_d_core.c): hurt-speed formula, poison tick damage
# and expiry, play-dead get-up timing, dog tag outcome and ranking,
# class bitmask; the dog tag stats wire/log formats
# (src/game/bg_vg_dogtags.c). Also the client-side poison vignette rules
# (src/cgame/cg_vg_poison_core.c: gate, fade timing, alpha), because they
# belong to the same feature and need nothing but cc either. The game smoke test (tests/fun_d/smoke.sh) needs a
# server build and the WET assets and is run by hand.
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
	"${ROOT}/tests/fun_d/test_vg_fun_d.c" "${ROOT}/src/game/g_vg_fun_d_core.c" \
	-o "${WORK}/test_vg_fun_d" -lm
"${WORK}/test_vg_fun_d"

# Poison screen vignette (cgame side of the poison syringes): same flags,
# compiled against src/cgame only (the core includes no SDK header).
"${CC}" -std=c90 -Wall -Wextra -pedantic -Werror -I"${ROOT}/src/cgame" \
	"${ROOT}/tests/fun_d/test_cg_vg_poison.c" "${ROOT}/src/cgame/cg_vg_poison_core.c" \
	-o "${WORK}/test_cg_vg_poison" -lm
"${WORK}/test_cg_vg_poison"

# Dog tag stats (v0.15.0, src/game/bg_vg_dogtags.c): award pick, the
# vgdt scoreboard command, the weapon-stats tail and the games.log line
# the website parses. A bg_ file (compiled into cgame and qagame), so it
# is tested against src/game only, same flags.
"${CC}" -std=c90 -Wall -Wextra -pedantic -Werror -I"${ROOT}/src/game" \
	"${ROOT}/tests/fun_d/test_bg_vg_dogtags.c" "${ROOT}/src/game/bg_vg_dogtags.c" \
	-o "${WORK}/test_bg_vg_dogtags" -lm
"${WORK}/test_bg_vg_dogtags"

#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# run_tests.sh - unit tests of the server banners core (v0.16.0,
# src/game/g_vg_banner_core.c, design in docs/ADMIN.md "Server
# banners"): names and aliases, text cleaning, placeholder expansion,
# the nextmap rotation walk, conditions, sequential and random rotation,
# editing (add/replace/delete/move) and the file format round trip;
# plus the bilingual vg_Tr segment the banners travel in
# (vg_TrEncodeLang / vg_TrSetLanguage in src/game/bg_vg_i18n.c).
#
# Built as C90 with -pedantic -Werror like tests/admin, because qagame
# compiles the core as C90 (the i18n file is gnu90 in the game, so it is
# built here with -std=gnu90). Needs only cc. CI runs it in the
# build-linux job.

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
CC="${CC:-cc}"
WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT

"${CC}" -std=c90 -Wall -Wextra -pedantic -Werror -I"${ROOT}/src/game" -c \
	"${ROOT}/src/game/g_vg_banner_core.c" -o "${WORK}/core.o"
"${CC}" -std=gnu90 -Wall -Wextra -Werror -I"${ROOT}/src/game" -c \
	"${ROOT}/src/game/bg_vg_i18n.c" -o "${WORK}/i18n.o"
"${CC}" -std=gnu90 -Wall -Wextra -Werror -I"${ROOT}/src/game" -c \
	"${ROOT}/tests/banners/test_vg_banner.c" -o "${WORK}/test.o"
"${CC}" "${WORK}/test.o" "${WORK}/core.o" "${WORK}/i18n.o" -o "${WORK}/test_vg_banner"
if "${WORK}/test_vg_banner" > "${WORK}/out.txt"; then
	tail -n 1 "${WORK}/out.txt"
else
	grep -v '^ok' "${WORK}/out.txt"
	exit 1
fi

#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 wahke
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# run_tests.sh — i18n tests that need no game build (docs/I18N.md):
#
#   1. test_vg_i18n (C): the vg_Tr segment encoder/decoder of
#      src/game/bg_vg_i18n.c — msgid rule, English/German round trips,
#      placeholder order, nesting, cut and malformed input.
#   2. test_i18n.py (Python): the extractor's msgid rule against the
#      same case table, the catalogue check (.pot up to date, every
#      msgid translated into German, placeholders intact) and the size
#      limits of the merged in-game catalogue.
#
# Built as gnu90 with -pedantic -Werror (qagame/cgame build C90 with
# GNU extensions; the file uses snprintf). Needs cc and python3. Run
# from anywhere; CI runs it in the build-linux job.

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
CC="${CC:-cc}"
WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT

"${CC}" -std=gnu90 -Wall -Wextra -pedantic -Werror -I"${ROOT}/src/game" \
	"${ROOT}/tests/i18n/test_vg_i18n.c" "${ROOT}/src/game/bg_vg_i18n.c" \
	-o "${WORK}/test_vg_i18n"
# Print only failures and the summary; the full list is noise in CI.
if "${WORK}/test_vg_i18n" "${ROOT}/tests/i18n/msgid_cases.tsv" > "${WORK}/out.txt"; then
	tail -n 1 "${WORK}/out.txt"
else
	grep -v '^ok' "${WORK}/out.txt"
	exit 1
fi

python3 "${ROOT}/tests/i18n/test_i18n.py"

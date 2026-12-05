#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# run_tests.sh — unit test of the SDK-free /vg_link core
# (src/game/g_vg_link_core.c): code normalisation, the contract hashes
# c and g against fixed vectors shared with the vanguardmod.com poller,
# and the serverinfo table (replace, cap, expiry, re-adoption).
#
# Built as C90 with -pedantic -Werror, like the WolfGuard unit tests,
# because qagame compiles the same file as C90. Needs only cc.
# Run from anywhere; CI runs it in the build-linux job.

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
CC="${CC:-cc}"
WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT

"${CC}" -std=c90 -Wall -Wextra -pedantic -Werror -I"${ROOT}/src/game" \
	"${ROOT}/tests/vg_link/test_vg_link.c" "${ROOT}/src/game/g_vg_link_core.c" \
	"${ROOT}/src/game/wolfguard/wg_sha256.c" -o "${WORK}/test_vg_link"
"${WORK}/test_vg_link"

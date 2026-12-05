#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# run_tests.sh — unit test of the signed global WolfGuard ban list core
# (src/game/wolfguard/wg_banlist.c): RFC 8032 Ed25519 vector, base64 /
# keyid / certificate message, a valid list with lookups, bad keycert,
# bad signature, key past keynotafter, keyid mismatch, issued in the
# future, expired list, serial (rollback) ordering, oversized input and
# a series of malformed files, plus the committed fixture in
# tests/wg_banlist/fixture/ (TEST keys only, reproducible: Ed25519 is
# deterministic). Regenerate the fixture after a deliberate format
# change with:  WG_BL_WRITE_FIXTURE=1 tests/wg_banlist/run_tests.sh
#
# The core and the game files it uses are built as C90 with -pedantic
# -Werror, like the other WolfGuard unit tests, because qagame compiles
# them as C90. Monocypher (vendor/monocypher, C99, byte-identical to
# upstream) is compiled separately as C99, exactly as cmake does for
# qagame. Needs only cc. CI runs it in the build-linux job.

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
CC="${CC:-cc}"
WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT

MC="${ROOT}/vendor/monocypher"
"${CC}" -std=c99 -O2 -c "${MC}/monocypher.c" -o "${WORK}/monocypher.o"
"${CC}" -std=c99 -O2 -I"${MC}" -c "${MC}/optional/monocypher-ed25519.c" -o "${WORK}/monocypher-ed25519.o"

W="${ROOT}/src/game/wolfguard"
"${CC}" -std=c90 -Wall -Wextra -pedantic -Werror -I"${ROOT}/src/game" \
	"${ROOT}/tests/wg_banlist/test_wg_banlist.c" "${W}/wg_banlist.c" "${W}/wg_sha256.c" \
	"${W}/wg_messages.c" "${WORK}/monocypher.o" "${WORK}/monocypher-ed25519.o" \
	-o "${WORK}/test_wg_banlist"

# The I/O half (worker thread, HTTP, files) has OS headers and is only
# compile-checked here (C90, -pedantic -Werror); its behaviour is
# covered by the headless server test described in docs/WOLFGUARD.md.
"${CC}" -std=c90 -Wall -Wextra -pedantic -Werror -c "${W}/wg_banlist_io.c" -o "${WORK}/io.o"

"${WORK}/test_wg_banlist" "${ROOT}/tests/wg_banlist/fixture"

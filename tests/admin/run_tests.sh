#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# run_tests.sh — unit tests of the SDK-free admin core
# (src/game/g_vg_admin_core.c, design in docs/ADMIN.md): permissions and
# flag syntax, protection and !setlevel rules, durations, sanitising,
# targeting, file/map name checks, tokenizer, rate limiter and the
# database text format; phase 2: name history, offline id lookup,
# name search and the admin menu wire protocol (bg_vg_admin_proto.c);
# v0.14.0: !bot (Omni-bot control) - subcommand whitelist, number
# clamping, the exact console text, the bot-only kick rule, the Omni-bot
# state line and the vgadm_bot message.
#
# Built as C90 with -pedantic -Werror, like tests/vg_link, because
# qagame compiles the same file as C90. Needs only cc. Run from
# anywhere; CI runs it in the build-linux job. The headless game smoke
# test is a separate script (tests/admin/smoke.sh), because it needs a
# built server.

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
CC="${CC:-cc}"
WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT

"${CC}" -std=c90 -Wall -Wextra -pedantic -Werror -I"${ROOT}/src/game" \
	"${ROOT}/tests/admin/test_vg_admin.c" "${ROOT}/src/game/g_vg_admin_core.c" \
	"${ROOT}/src/game/bg_vg_admin_proto.c" \
	-o "${WORK}/test_vg_admin"
# Print only failures and the summary; the full list is noise in CI.
if "${WORK}/test_vg_admin" > "${WORK}/out.txt"; then
	tail -n 1 "${WORK}/out.txt"
else
	grep -v '^ok' "${WORK}/out.txt"
	exit 1
fi
# v0.16.0: the LEVELS page's copy of the permission table must match the
# server's (names, letters, order) - see test_permtable.py.
python3 "${ROOT}/tests/admin/test_permtable.py"

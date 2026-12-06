#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 wahke
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# run_tests.sh — consistency checks of the key bindings page
# (Options -> Controls -> VANGUARDMOD, v0.15.0): the menu's BIND lines,
# the g_bindings table in src/ui/ui_shared.c, the command tables, "no
# default binds" and the suggested keys in docs/INSTALL_CLIENT.md (see
# test_keybinds.py for the why). The camera switch logic behind
# /vg_killercam and /vg_missilecam (vg_CAM_ToggleValue) is tested in
# tests/funwar/. Needs only python3; CI runs it in the build-linux job.

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
python3 "${ROOT}/tests/keybinds/test_keybinds.py"

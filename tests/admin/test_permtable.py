#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# test_permtable.py - the LEVELS page of the admin menu (v0.16.0) keeps
# its own copy of the permission table (src/ui/ui_vg_admin_pages.c
# uiVgPerms: name, letter, label), because the ui module cannot link the
# server's admin core. The server sends permission LETTERS
# (vg_Admin_PermLetters) and the page sends them back ("!level perms"),
# so a mismatch would silently grant or drop the wrong permission. This
# checks that both tables list the same names with the same letters in
# the same order. Standard library only; run by tests/admin/run_tests.sh.

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
CORE = ROOT / "src/game/g_vg_admin_core.c"
UI = ROOT / "src/ui/ui_vg_admin_pages.c"


def table(path, start_marker):
    text = path.read_text(encoding="utf-8")
    start = text.index(start_marker)
    end = text.index("};", start)
    return re.findall(r'\{\s*"([a-z0-9]+)",\s*\'(.)\'', text[start:end])


core = table(CORE, "vg_admin_perms[VG_PERM_COUNT] =")
ui = table(UI, "uiVgPerms[] =")
if not core:
    print("FAIL: core permission table not found")
    sys.exit(1)
if core != ui:
    print("FAIL: permission tables differ")
    print("core:", core)
    print("ui:  ", ui)
    sys.exit(1)
print("ok   permission tables agree (%d permissions)" % len(core))

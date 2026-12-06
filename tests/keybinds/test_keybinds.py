#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 wahke
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# test_keybinds.py - consistency checks for the key bindings page
# Options -> Controls -> VANGUARDMOD (v0.15.0).
#
# The page is pure data spread over several files, and every mistake in
# it fails SILENTLY in the game, which is why it is pinned here:
#
#   * etmain/ui/options_controls_vanguard.menu - the BIND lines;
#   * src/ui/ui_shared.c g_bindings - an ITEM_TYPE_BIND item only works
#     for a command listed there (Binding_IDFromName returns -1 and the
#     line never shows or takes a key otherwise);
#   * the command tables that must know each command (server
#     g_cmds_ext.c, cgame cg_consolecmds.c, ui ui_atoms.c), including the
#     argument words (vg_drop clip, vg_adminmenu fun, ...);
#   * "no default binds": VanguardMod never takes a key from a player,
#     so every VanguardMod g_bindings entry has -1 defaults;
#   * the suggested keys in docs/INSTALL_CLIENT.md must be free in BOTH
#     stock layouts (etmain/default.cfg, default_left.cfg) and in the
#     g_bindings defaults, and must not repeat;
#   * the page is reachable: menus.txt loads it and the Controls menu
#     has the button that opens it; ESC/BACK lead back there.
#
# Standard library only. Run: python3 tests/keybinds/test_keybinds.py

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
MENU = ROOT / "etmain/ui/options_controls_vanguard.menu"
CONTROLS = ROOT / "etmain/ui/options_controls.menu"
MENUS_TXT = ROOT / "etmain/ui/menus.txt"
UI_SHARED = ROOT / "src/ui/ui_shared.c"
SV_CMDS = ROOT / "src/game/g_cmds_ext.c"
CG_CMDS = ROOT / "src/cgame/cg_consolecmds.c"
UI_ATOMS = ROOT / "src/ui/ui_atoms.c"
UI_ADMIN = ROOT / "src/ui/ui_vg_admin.c"
DOC = ROOT / "docs/INSTALL_CLIENT.md"
DEFAULT_CFGS = [ROOT / "etmain/default.cfg", ROOT / "etmain/default_left.cfg"]

# Marker of the VanguardMod block in g_bindings (ui_shared.c). Everything
# after it up to the end of the table is ours.
VG_MARKER = "VanguardMod v0.15.0: the mod's own bindable commands"

# Stock commands the page may repeat on purpose (they keep their stock
# defaults). Only +activate: fun mode's shove/kick/drag/steal use it.
STOCK_REPEATED = {"+activate"}

# Engine names (src/client/cl_keys.c keynames) for the K_* constants
# used as defaults in g_bindings, so they can be compared with the
# names in the .cfg files and the docs. Only those that occur matter.
K_NAMES = {
    "K_TAB": "TAB", "K_ENTER": "ENTER", "K_ESCAPE": "ESCAPE", "K_SPACE": "SPACE",
    "K_BACKSPACE": "BACKSPACE", "K_UPARROW": "UPARROW", "K_DOWNARROW": "DOWNARROW",
    "K_LEFTARROW": "LEFTARROW", "K_RIGHTARROW": "RIGHTARROW", "K_LALT": "ALT",
    "K_LCTRL": "CTRL", "K_LSHIFT": "SHIFT", "K_CAPSLOCK": "CAPSLOCK",
    "K_INS": "INS", "K_DEL": "DEL", "K_PGDN": "PGDN", "K_PGUP": "PGUP",
    "K_HOME": "HOME", "K_END": "END", "K_MOUSE1": "MOUSE1", "K_MOUSE2": "MOUSE2",
    "K_MOUSE3": "MOUSE3", "K_MOUSE4": "MOUSE4", "K_MOUSE5": "MOUSE5",
    "K_MWHEELDOWN": "MWHEELDOWN", "K_MWHEELUP": "MWHEELUP",
    "K_KP_HOME": "KP_HOME", "K_KP_UPARROW": "KP_UPARROW", "K_KP_PGUP": "KP_PGUP",
    "K_KP_LEFTARROW": "KP_LEFTARROW", "K_KP_5": "KP_5", "K_KP_RIGHTARROW": "KP_RIGHTARROW",
    "K_KP_END": "KP_END", "K_KP_DOWNARROW": "KP_DOWNARROW", "K_KP_PGDN": "KP_PGDN",
    "K_KP_ENTER": "KP_ENTER", "K_KP_INS": "KP_INS", "K_KP_DEL": "KP_DEL",
    "K_KP_SLASH": "KP_SLASH", "K_KP_MINUS": "KP_MINUS", "K_KP_PLUS": "KP_PLUS",
    "K_KP_STAR": "KP_STAR",
}
for _n in range(1, 16):
    K_NAMES["K_F%d" % _n] = "F%d" % _n


def read(path):
    return path.read_text(encoding="utf-8", errors="replace")


def plain_strings(line):
    """String literals of a menu line that are NOT wrapped in _(...)
    (i.e. not translated): commands, cvar names."""
    return [m.group(2) for m in re.finditer(r'(_\()?"((?:[^"\\]|\\.)*)"', line) if not m.group(1)]


def menu_binds():
    """Commands of the BIND(...) lines of the page, in order."""
    out = []
    for line in read(MENU).splitlines():
        line = line.strip()
        if line.startswith("BIND("):
            # The command is the first plain "..." string after the label
            # (labels and tooltips are _("...")).
            out.append(plain_strings(line)[0])
    return out


def g_bindings():
    """[(command, [4 default keys], is_vanguard)] from ui_shared.c."""
    src = read(UI_SHARED)
    start = src.index("static bind_t g_bindings[] =")
    end = src.index("};", start)
    table = src[start:end]
    vg_at = table.index(VG_MARKER)
    out = []
    for m in re.finditer(r'\{\s*"([^"]+)"\s*,\s*([^,]+),\s*([^,]+),\s*([^,]+),\s*([^,]+),', table):
        keys = [k.strip() for k in m.groups()[1:]]
        out.append((m.group(1), keys, m.start() > vg_at))
    return out


def key_name(token):
    """g_bindings default token -> engine key name, None for -1."""
    if token == "-1":
        return None
    if token.startswith("'") and token.endswith("'"):
        ch = token[1:-1].replace("\\\\", "\\")
        return ch.upper()
    return K_NAMES.get(token, token)


def cfg_bound_keys():
    keys = set()
    for cfg in DEFAULT_CFGS:
        for line in read(cfg).splitlines():
            m = re.match(r'\s*bind\s+"?([^"\s]+)"?\s', line, re.I)
            if m:
                keys.add(m.group(1).upper())
    return keys


def doc_table():
    """[(command, suggested key or None)] from the docs table."""
    rows = []
    for line in read(DOC).splitlines():
        cells = [c.strip() for c in line.strip().strip("|").split("|")]
        if len(cells) == 4 and cells[1].startswith("`"):
            cmd = cells[1].strip("`")
            sug = re.match(r"`([^`]+)`$", cells[2])
            rows.append((cmd, sug.group(1) if sug else None, cells[2]))
    return rows


class TestKeyBindings(unittest.TestCase):

    def test_menu_has_binds(self):
        binds = menu_binds()
        self.assertGreaterEqual(len(binds), 10, binds)
        self.assertEqual(len(binds), len(set(binds)), "a command appears twice on the page")

    def test_every_bind_is_in_g_bindings(self):
        # Without a g_bindings entry the bind item is dead in the game.
        known = {c.lower() for c, _, _ in g_bindings()}
        for cmd in menu_binds():
            self.assertIn(cmd.lower(), known, "%s: missing in g_bindings (ui_shared.c)" % cmd)

    def test_every_vanguard_binding_is_on_the_page(self):
        page = {c.lower() for c in menu_binds()}
        for cmd, _, vg in g_bindings():
            if vg:
                self.assertIn(cmd.lower(), page, "%s: in g_bindings but not on the page" % cmd)

    def test_lowercase(self):
        # ui_shared.c: "These MUST be all lowercase now".
        for cmd, _, vg in g_bindings():
            if vg:
                self.assertEqual(cmd, cmd.lower(), cmd)
        for cmd in menu_binds():
            self.assertEqual(cmd, cmd.lower(), cmd)

    def test_no_default_binds(self):
        # VanguardMod never takes a key from a player.
        for cmd, keys, vg in g_bindings():
            if vg:
                self.assertEqual(keys, ["-1"] * 4, "%s has a default key" % cmd)
        for cmd in menu_binds():
            if cmd not in STOCK_REPEATED:
                for cfg in DEFAULT_CFGS:
                    self.assertNotIn(cmd, read(cfg), "%s bound in %s" % (cmd, cfg.name))

    def test_only_vanguard_commands_or_whitelisted_stock(self):
        vg = {c for c, _, v in g_bindings() if v}
        for cmd in menu_binds():
            self.assertTrue(cmd in vg or cmd in STOCK_REPEATED, cmd)

    def test_commands_exist_with_their_arguments(self):
        sv = read(SV_CMDS)
        cg = read(CG_CMDS)
        ui = read(UI_ATOMS)
        uiadm = read(UI_ADMIN)
        for cmd in menu_binds():
            if cmd in STOCK_REPEATED:
                continue
            name, _, arg = cmd.partition(" ")
            sv_row = re.search(r'\{\s*"%s"\s*,[^\n]*' % re.escape(name), sv)
            cg_row = re.search(r'\{\s*"%s"\s*,\s*CG_' % re.escape(name), cg)
            ui_row = re.search(r'\{\s*"%s"\s*,\s*UI_' % re.escape(name), ui)
            self.assertTrue(sv_row or cg_row or ui_row, "%s: no server, cgame or ui command" % name)
            if not arg:
                continue
            if sv_row:
                # The argument must be one of the words in the usage text.
                usage = re.search(r'"\s*\[([^\]]+)\]', sv_row.group(0))
                self.assertTrue(usage, "%s: no [a|b] usage in g_cmds_ext.c" % name)
                self.assertIn(arg, usage.group(1).split("|"), cmd)
            else:
                # ui commands compare their argument with Q_stricmp.
                self.assertIn('"%s"' % arg, uiadm, "%s: argument not handled" % cmd)

    def test_menu_is_loaded_and_reachable(self):
        self.assertIn('loadMenu { "ui/options_controls_vanguard.menu" }', read(MENUS_TXT))
        self.assertIn("open options_controls_vanguard", read(CONTROLS))
        page = read(MENU)
        self.assertIn('name        "options_controls_vanguard"', page)
        # ESC and BACK return to the Controls menu.
        self.assertEqual(page.count("open  options_controls\n") + page.count("open options_controls)"), 2)

    def test_menu_strings_are_marked_for_translation(self):
        # Every label/tooltip goes through the catalogue: no bare "..."
        # text argument besides the command on a BIND line.
        for line in read(MENU).splitlines():
            line = line.strip()
            if line.startswith(("BIND(", "LABEL(", "SUBWINDOW(", "WINDOW(", "BUTTON(")):
                plain = plain_strings(line)
                allowed = 1 if line.startswith("BIND(") else 0
                self.assertLessEqual(len(plain), allowed, line)

    def test_docs_table_matches_the_page(self):
        rows = doc_table()
        self.assertEqual([r[0] for r in rows], menu_binds(),
                         "docs/INSTALL_CLIENT.md table and the menu differ (order or commands)")

    def test_suggested_keys_are_free_in_stock(self):
        taken = cfg_bound_keys()
        for _, keys, _ in g_bindings():
            for k in keys:
                name = key_name(k)
                if name:
                    taken.add(name.upper())
        seen = set()
        for cmd, sug, raw in doc_table():
            if cmd in STOCK_REPEATED or sug is None:
                continue
            self.assertNotIn(sug.upper(), taken, "%s: suggested key %s is used by stock ETL" % (cmd, sug))
            self.assertNotIn(sug.upper(), seen, "%s: suggested key %s repeats" % (cmd, sug))
            seen.add(sug.upper())


if __name__ == "__main__":
    unittest.main(verbosity=1)

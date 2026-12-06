#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# test_gen_changelogs.py - unit tests for tools/gen_changelogs.py, the
# generator of the in-game CHANGELOG files (etmain/changelogs/).
#
# What is pinned here and why:
#   * which RELEASE_NOTES sections become files (released versions only:
#     no "Unreleased", no release candidates) - a wrong rule would ship
#     unreleased features or rc noise in the menu;
#   * the assumptions about the UI loader (src/ui/ui_main_changelog.c):
#     ASCII only, at most WIDTH visible characters per row, colours
#     re-opened on wrapped rows because each row is drawn on its own, and
#     literal "^X" from the notes printed instead of recolouring the line;
#   * --check reports stale and foreign files, which is what CI relies on.
#
# Standard library only. Run: python3 tests/changelog/test_gen_changelogs.py

import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
# no __pycache__ litter in tools/ when run locally
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / "tools"))

import gen_changelogs as gc  # noqa: E402  (path set up above)

SAMPLE = """# VanguardMod release notes

## Unreleased

- **Not yet released** feature.

## v0.10.0 — Big one (2027-01-01)

> Summary line one
> and two.

### For players

- `vg_foo` does **bold `code` inside** things → better.
  Continued line.
  - nested item
- [link text](docs/X.md) and *italic*.

| Cvar | Default | What it does |
|------|---------|--------------|
| `vg_a` | `1` | turns A on |

```
raw ^1code line
```

Branding is `^8Vanguard^7Mod`.

## v0.10.0-rc1 — candidate

- rc only

## v0.3.8a — letter suffix

- old
"""


class ParseTests(unittest.TestCase):
    def test_released_sections_only(self):
        versions = [v for v, _, _ in gc.parse_notes(SAMPLE)]
        # Unreleased and the -rc1 section are skipped, the letter suffix kept.
        self.assertEqual(versions, ["v0.10.0", "v0.3.8a"])

    def test_file_names_and_base_file(self):
        files = gc.build(SAMPLE)
        self.assertEqual(sorted(files), sorted([
            "VanguardMod_v0.10.0.changelog",
            "VanguardMod_v0.3.8a.changelog",
            gc.BASE_FILE,
        ]))
        self.assertIn("https://github.com/etlegacy/etlegacy/releases", files[gc.BASE_FILE])


class ConvertTests(unittest.TestCase):
    def setUp(self):
        self.text = gc.build(SAMPLE)["VanguardMod_v0.10.0.changelog"]
        self.lines = self.text.split("\n")

    def test_ascii_and_width(self):
        self.text.encode("ascii")  # raises if a Unicode char slipped through
        for line in self.lines:
            self.assertLessEqual(gc.visible_len(line), gc.WIDTH, line)

    def test_title_heading_and_markup(self):
        self.assertTrue(self.lines[0].startswith("^7VanguardMod v0.10.0^9 - Big one"))
        self.assertIn("Summary line one and two.", self.text)      # quote joined
        self.assertIn("^3For players", self.lines)                  # ### heading (yellow since v0.11.1)
        self.assertIn("^8vg_foo^9", self.text)                      # inline code
        self.assertIn("->", self.text)                              # arrow transliterated
        self.assertIn("  * nested item", self.lines)                # nesting kept
        self.assertIn("* link text and italic.", self.lines)        # markers dropped
        # bold with code inside: code returns to bold white, not body grey
        self.assertIn("^7bold ^8code^7 inside^9", self.text)

    def test_german_transliteration(self):
        # v0.14.0 notes carry a German summary: umlauts, sharp s and the
        # German low quote must read as German ASCII, not "fur"/"?", and
        # an upper-case umlaut inside an all-caps word stays all caps.
        self.assertEqual(gc.to_ascii("f\u00fcr gr\u00fcne Stra\u00dfe"), "fuer gruene Strasse")
        self.assertEqual(gc.to_ascii("N\u00c4CHSTE \u00d6l"), "NAECHSTE Oel")
        self.assertEqual(gc.to_ascii("\u201eDeny\u201c"), '"Deny"')

    def test_blank_row_between_top_level_bullets(self):
        # v0.11.1: one empty row between top-level bullets (readability),
        # none between a bullet and its nested item.
        i = self.lines.index("* link text and italic.")
        self.assertEqual(self.lines[i - 1], "")
        j = self.lines.index("  * nested item")
        self.assertNotEqual(self.lines[j - 1], "")
        # never two empty rows in a row
        for a, b in zip(self.lines, self.lines[1:]):
            self.assertFalse(a == "" and b == "", "double empty row")

    def test_table_becomes_bullet(self):
        self.assertIn("* ^8vg_a^9 - Default: ^81^9; What it does: turns A on", self.lines)

    def test_code_block_rows(self):
        row = [l for l in self.lines if "raw" in l][0]
        self.assertTrue(row.startswith("  ^8raw "), row)

    def test_literal_colour_codes_are_printed(self):
        # "^8" from the notes must show as "^8", i.e. be emitted as "^^88".
        self.assertIn("^^88", self.text)
        self.assertNotIn("^8Vanguard^7Mod", self.text.replace("^^88", "").replace("^^77", ""))


class WrapTests(unittest.TestCase):
    def test_colour_reopened_on_next_row(self):
        text = "^8" + " ".join(["word"] * 30) + "^9 tail"
        rows = gc.wrap(text, "* ", "  ", gc.COL_BODY, width=40)
        self.assertGreater(len(rows), 1)
        # every continuation row still inside the code span starts with ^8
        self.assertTrue(rows[1].startswith("  ^8"), rows[1])

    def test_long_word_is_split(self):
        rows = gc.wrap("x" * 100, "", "", gc.COL_BODY, width=40)
        self.assertEqual([gc.visible_len(r) for r in rows], [40, 40, 20])

    def test_visible_len_and_escape(self):
        self.assertEqual(gc.visible_len("^8ab^9c"), 3)
        esc = gc.escape_colour_codes("^8x", gc.COL_CODE)
        self.assertEqual(esc, "^^88^8x")
        self.assertEqual(gc.visible_len(esc), 3)    # "^8x" drawn


class CheckModeTests(unittest.TestCase):
    def test_check_detects_stale_and_foreign_files(self):
        with tempfile.TemporaryDirectory() as tmp:
            notes = Path(tmp) / "notes.md"
            out = Path(tmp) / "changelogs"
            notes.write_text(SAMPLE, encoding="utf-8")
            args = ["--notes", str(notes), "--outdir", str(out)]

            self.assertEqual(gc.main(args + ["--check"]), 1)   # empty dir
            self.assertEqual(gc.main(args), 0)                 # generate
            self.assertEqual(gc.main(args + ["--check"]), 0)   # now clean

            (out / "2.84.changelog").write_text("upstream\n")  # foreign file
            self.assertEqual(gc.main(args + ["--check"]), 1)
            self.assertEqual(gc.main(args), 0)                 # removes it
            self.assertFalse((out / "2.84.changelog").exists())

            notes.write_text(SAMPLE.replace("Big one", "Bigger one"), encoding="utf-8")
            self.assertEqual(gc.main(args + ["--check"]), 1)   # content changed


class RepositoryTests(unittest.TestCase):
    def test_real_notes_build_within_loader_limits(self):
        # build() runs validate(): sizes, row widths, names, file count.
        files = gc.build(gc.NOTES.read_text(encoding="utf-8"))
        self.assertIn("VanguardMod_v0.9.0.changelog", files)
        self.assertIn("VanguardMod_v0.1.0.changelog", files)
        self.assertFalse(any("-rc" in n for n in files))


if __name__ == "__main__":
    unittest.main(verbosity=1)

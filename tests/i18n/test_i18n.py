#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 wahke
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
"""test_i18n.py - catalogue tests for VanguardMod's own strings.

  * the extractor's msgid rule == the C encoder's (shared case table
    tests/i18n/msgid_cases.tsv; the C side is test_vg_i18n.c),
  * assets/locale/vanguard.pot is up to date and every msgid has a
    German msgstr with intact placeholders (tools/vg_i18n_extract.py
    --check) - CI fails on a missing translation,
  * the check really fails for a missing / empty / fuzzy / broken
    translation (negative tests on a temp copy),
  * the merged in-game catalogue (ETLegacy's locale/mod/<lang>.po + our
    file, as the pk3 ships it) stays inside the limits of
    src/qcommon/i18n.c (I18N_MAX_ENTRIES, I18N_MAX_CATALOG_BYTES).

Standard library only. Run: python3 tests/i18n/test_i18n.py
"""

import io
import os
import re
import shutil
import sys
import tempfile
import unittest
from contextlib import redirect_stdout

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
# No tools/__pycache__ litter in the working tree.
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(ROOT, "tools"))
import vg_i18n_extract as ex  # noqa: E402


def i18n_limit(name):
    """Read a #define from src/qcommon/i18n.c so the test follows it."""
    with open(os.path.join(ROOT, "src", "qcommon", "i18n.c"), encoding="utf-8") as f:
        return int(re.search(r"#define\s+%s\s+(\d+)" % name, f.read()).group(1))


class MsgidRule(unittest.TestCase):
    def test_case_table(self):
        n = 0
        with open(os.path.join(ROOT, "tests", "i18n", "msgid_cases.tsv"), encoding="utf-8") as f:
            for line in f:
                line = line.rstrip("\n")
                if not line or line.startswith("#"):
                    continue
                fmt, sent, want = line.split("\t")
                n += 1
                self.assertEqual(ex.is_sentence(fmt), sent == "1", fmt)
                got = ex.msgid_rule(fmt)
                if want == "-":
                    self.assertIsNone(got, fmt)
                else:
                    self.assertEqual(got, want, fmt)
        self.assertGreaterEqual(n, 10)

    def test_macro_and_concatenation(self):
        text = '#define PFX "^3!%s:^7 "\nvg_Admin_Reply(ctx, PFX "no %s" " here", "x", y);\n'
        macros = ex.collect_macros([text])
        pos = ex.skip_first_arg(text, text.index("(") + 1)
        self.assertEqual(ex.read_string_arg(text, pos, macros), "^3!%s:^7 no %s here")

    def test_non_literal_skipped(self):
        self.assertIsNone(ex.read_string_arg("(fmt, a)", 1, {}))
        self.assertIsNone(ex.read_string_arg('("a" + b)', 1, {}))

    def test_trstr_literal_extracted(self):
        # vg_TrStr("literal") sends the literal as a segment, so the
        # extractor must pick it up like VG_N_("literal"); a bare
        # vg_TrStr("none") once had no msgid and stayed English in
        # German clients (QA 2026-12-06). A non-literal argument (a
        # variable or a VG_N_ marker) yields nothing from this rule.
        def strs(text):
            out = []
            for pat, mode, skip in ex.SERVER_CALLS:
                if mode != "str":
                    continue
                for m in pat.finditer(text):
                    s = ex.read_string_arg(text, m.end(), {})
                    if s is not None:
                        out.append(s)
            return out

        self.assertEqual(strs('x = vg_TrStr("none");'), ["none"])
        self.assertEqual(strs('x = vg_TrStr(name);'), [])
        # the VG_N_ rule finds the marked literal, the vg_TrStr rule not
        self.assertEqual(strs('x = vg_TrStr(VG_N_("off"));'), ["off"])
        # ... and the repository catalogue carries the /vg_funinfo word.
        self.assertIn("none", ex.extract([]))

    def test_comments_ignored(self):
        text = '/* vg_Tr("in a comment") */ x; // vg_Tr("also")\nvg_Tr("real")'
        stripped = ex.strip_comments(text)
        self.assertNotIn("comment", stripped)
        self.assertIn('vg_Tr("real")', stripped)
        self.assertEqual(stripped.count("\n"), text.count("\n"))


class Catalogue(unittest.TestCase):
    def run_check(self):
        buf = io.StringIO()
        with redirect_stdout(buf):
            rc = ex.main_check()
        return rc, buf.getvalue()

    def test_repository_catalogue_complete(self):
        rc, out = self.run_check()
        self.assertEqual(rc, 0, out)

    def test_check_detects_problems(self):
        tmp = tempfile.mkdtemp()
        try:
            de = os.path.join(tmp, "de.po")
            shutil.copy(os.path.join(ex.PO_DIR, "de.po"), de)
            entries = ex.extract([])
            with open(de, encoding="utf-8") as f:
                good = f.read()
            server = next(k for k, v in entries.items() if v["kind"] == "server" and "{1}" in k)
            client = next(k for k, v in entries.items() if v["kind"] == "client" and "%s" in k)

            def problems_for(text):
                with open(de, "w", encoding="utf-8") as f:
                    f.write(text)
                probs = []
                ex.check_language(de, entries, probs)
                return probs

            self.assertEqual(problems_for(good), [])
            # empty msgstr
            bad = re.sub(r'(msgid "%s"\nmsgstr )".*"' % re.escape(server), r'\1""', good)
            self.assertTrue(any("empty msgstr" in p for p in problems_for(bad)))
            # missing entry
            bad = re.sub(r'\nmsgid "%s"\nmsgstr ".*"\n' % re.escape(server), "\n", good)
            self.assertTrue(any("missing msgid" in p for p in problems_for(bad)))
            # lost placeholder
            bad = re.sub(r'(msgid "%s"\nmsgstr ".*?)\{1\}' % re.escape(server), r"\1", good)
            self.assertTrue(any("placeholders differ" in p for p in problems_for(bad)))
            # broken printf conversion
            bad = re.sub(r'(msgid "%s"\nmsgstr ".*?)%%s' % re.escape(client), r"\1%d", good)
            self.assertTrue(any("printf conversions differ" in p for p in problems_for(bad)))
            # fuzzy
            bad = good.replace('msgid "%s"' % server, '#, fuzzy\nmsgid "%s"' % server, 1)
            self.assertTrue(any("fuzzy" in p for p in problems_for(bad)))
            # obsolete
            bad = good + '\nmsgid "no longer in the source"\nmsgstr "weg"\n'
            self.assertTrue(any("obsolete" in p for p in problems_for(bad)))
        finally:
            shutil.rmtree(tmp)

    def test_merged_catalogue_limits(self):
        max_entries = i18n_limit("I18N_MAX_ENTRIES")
        max_bytes = i18n_limit("I18N_MAX_CATALOG_BYTES")
        for path in ex.glob.glob(os.path.join(ex.PO_DIR, "*.po")):
            lang = os.path.basename(path)
            upstream = os.path.join(ROOT, "etmain", "locale", "mod", lang)
            size = os.path.getsize(path) + (os.path.getsize(upstream) if os.path.exists(upstream) else 0)
            count = len(ex.parse_po(path)) + (len(ex.parse_po(upstream)) if os.path.exists(upstream) else 0)
            # The engine loads the file into a fixed buffer and refuses
            # the whole catalogue when it overflows: keep a margin.
            self.assertLess(size, max_bytes * 0.9, lang)
            self.assertLess(count, max_entries * 0.9, lang)


if __name__ == "__main__":
    unittest.main(verbosity=1)

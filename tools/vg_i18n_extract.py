#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 wahke
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
"""vg_i18n_extract.py - message catalogue of VanguardMod's own strings.

Writes assets/locale/vanguard.pot from the source and checks the
translations in assets/locale/<lang>.po (docs/I18N.md). Python 3
standard library only: no gettext tools are needed (no new dependency),
and the C-side msgid rule is reimplemented here and pinned to the C
encoder by tests/i18n/msgid_cases.tsv.

What is extracted
  Server side (qagame, src/game/**, translated in the client through
  vg_Tr segments, src/game/bg_vg_i18n.h):
    vg_Tr("fmt", ...)            fmt -> msgid rule ({1}.., sentences only)
    vg_Admin_Reply(ctx, "fmt"..) same rule (the reply encodes its fmt)
    vg_Admin_Announce("fmt", ..) same rule
    VG_N_("text")                text as is (sent with vg_TrStr)
    vg_TrStr("text")             same (a literal sent directly)
  String macros (#define NAME "...") are expanded, so
  VG_ADMIN_PFX "text" yields the full msgid.
  Client side (cgame, ui, menus: translated by ETLegacy's own
  CG_TranslateString / UI_TranslateString / menu parser):
    __("text") and _("text") in src/cgame, src/ui and etmain/ui,
    minus every msgid the upstream ETLegacy catalogues already have
    and minus tests/i18n/upstream_baseline.txt (upstream strings that
    upstream never translated - they are not VanguardMod's to own).

Usage
  tools/vg_i18n_extract.py            rewrite assets/locale/vanguard.pot
  tools/vg_i18n_extract.py --check    fail (exit 1) if the .pot is out
                                      of date or a language file lacks
                                      a msgid / a translation / has a
                                      broken placeholder
  tools/vg_i18n_extract.py --write-baseline
                                      regenerate the upstream baseline
                                      (only after a re-bootstrap of the
                                      upstream tree; review the diff!)
"""

import argparse
import glob
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
POT = os.path.join(ROOT, "assets", "locale", "vanguard.pot")
PO_DIR = os.path.join(ROOT, "assets", "locale")
BASELINE = os.path.join(ROOT, "tests", "i18n", "upstream_baseline.txt")
UPSTREAM_CATALOGUES = [
    os.path.join(ROOT, "etmain", "locale", "etlegacy_mod.pot"),
    os.path.join(ROOT, "etmain", "locale", "mod", "en.po"),
    os.path.join(ROOT, "etmain", "locale", "mod", "de.po"),
]

# Same limit as VG_TR_MAX_ARGS in bg_vg_i18n.h.
MAX_ARGS = 9

# ---------------------------------------------------------------------
# C string handling
# ---------------------------------------------------------------------

_ESC = {"n": "\n", "t": "\t", "r": "\r", "\\": "\\", '"': '"', "'": "'", "?": "?", "0": "\0"}


def c_unescape(s):
    """C literal body -> text (the escapes the sources actually use)."""
    out = []
    i = 0
    while i < len(s):
        c = s[i]
        if c == "\\" and i + 1 < len(s):
            n = s[i + 1]
            if n == "x":
                m = re.match(r"[0-9a-fA-F]{1,2}", s[i + 2:])
                out.append(chr(int(m.group(0), 16)))
                i += 2 + len(m.group(0))
                continue
            out.append(_ESC.get(n, n))
            i += 2
            continue
        out.append(c)
        i += 1
    return "".join(out)


def po_escape(s):
    """Text -> body of a .po string (the escapes I18N_AppendQuoted reads)."""
    return (s.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n")
            .replace("\t", "\\t").replace("\r", "\\r"))


def strip_comments(text):
    """Blank out /* */ and // comments, keep string literals and line
    numbers (every comment character becomes a space, newlines stay)."""
    out = []
    i = 0
    n = len(text)
    while i < n:
        c = text[i]
        if c == '"' or c == "'":
            j = i + 1
            while j < n and text[j] != c and text[j] != "\n":
                j += 2 if text[j] == "\\" else 1
            out.append(text[i:j + 1])
            i = j + 1
        elif text.startswith("/*", i):
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append(re.sub(r"[^\n]", " ", text[i:j]))
            i = j
        elif text.startswith("//", i):
            j = text.find("\n", i)
            j = n if j < 0 else j
            out.append(" " * (j - i))
            i = j
        else:
            out.append(c)
            i += 1
    return "".join(out)


_LIT = re.compile(r'"((?:[^"\\\n]|\\.)*)"')
_IDENT = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")


def read_string_arg(text, pos, macros):
    """Parse a string argument starting at pos: adjacent literals and
    string macros, concatenated like the C compiler does. Returns the
    unescaped text, or None if the argument is not a constant string."""
    parts = []
    while True:
        while pos < len(text) and text[pos] in " \t\r\n":
            pos += 1
        m = _LIT.match(text, pos)
        if m:
            parts.append(c_unescape(m.group(1)))
            pos = m.end()
            continue
        m = _IDENT.match(text, pos)
        if m and m.group(0) in macros:
            parts.append(macros[m.group(0)])
            pos = m.end()
            continue
        break
    if not parts:
        return None
    nxt = text[pos:pos + 1]
    # A constant argument ends at ',' or ')'; anything else (an
    # expression like "a" + b) is not a literal msgid.
    if nxt not in (",", ")"):
        return None
    return "".join(parts)


def skip_first_arg(text, pos):
    """Position right after the first top-level ',' from pos, or None."""
    depth = 0
    while pos < len(text):
        c = text[pos]
        if c in "([{":
            depth += 1
        elif c in ")]}":
            if depth == 0:
                return None
            depth -= 1
        elif c == "," and depth == 0:
            return pos + 1
        elif c == '"':
            m = _LIT.match(text, pos)
            if m:
                pos = m.end()
                continue
        pos += 1
    return None


# ---------------------------------------------------------------------
# The msgid rule - mirror of bg_vg_i18n.c (vg_TrParseSpec,
# vg_TrIsSentence, vg_TrMsgid). tests/i18n/msgid_cases.tsv pins both.
# ---------------------------------------------------------------------

_SPEC = re.compile(r"[-+ #0]*(?:\*|[0-9]+)?(?:\.(?:\*|[0-9]*))?[hl]?[diuoxXcseEfFgGp]")


def is_sentence(fmt):
    i = 0
    while i < len(fmt):
        c = fmt[i]
        if c == "%":
            if fmt[i + 1:i + 2] == "%":
                i += 2
                continue
            m = _SPEC.match(fmt, i + 1)
            i += 1 + (len(m.group(0)) if m else 0)
            continue
        if c == "^" and i + 1 < len(fmt) and fmt[i + 1] != "^":
            i += 2
            continue
        if ("a" <= c <= "z") or ("A" <= c <= "Z"):
            return True
        i += 1
    return False


def msgid_rule(fmt):
    """printf format -> msgid, or None when the C encoder would send
    the text plain (more than MAX_ARGS or an unsupported conversion)."""
    out = []
    count = 0
    i = 0
    while i < len(fmt):
        c = fmt[i]
        if c == "%" and fmt[i + 1:i + 2] == "%":
            out.append("{pct}")
            i += 2
            continue
        if c == "%":
            m = _SPEC.match(fmt, i + 1)
            if not m or count >= MAX_ARGS:
                return None
            count += 1
            out.append("{%d}" % count)
            i += 1 + len(m.group(0))
            continue
        out.append(c)
        i += 1
    return "".join(out)


# ---------------------------------------------------------------------
# .po parsing
# ---------------------------------------------------------------------

def parse_po(path):
    """Minimal .po reader: list of dicts {msgid, msgstr, flags, line}.
    Strings are kept in .po-escaped form (exactly as in the file)."""
    entries = []
    cur = None
    field = None
    with open(path, encoding="utf-8") as f:
        for lineno, raw in enumerate(f, 1):
            line = raw.strip()
            if not line:
                if cur is not None:
                    entries.append(cur)
                cur, field = None, None
                continue
            if line.startswith("#,"):
                cur = cur or {"msgid": None, "msgstr": "", "flags": set(), "line": lineno}
                cur["flags"].update(x.strip() for x in line[2:].split(","))
                continue
            if line.startswith("#"):
                continue
            if line.startswith("msgid "):
                if cur is not None and cur.get("msgid") is not None:
                    entries.append(cur)
                    cur = None
                cur = cur or {"msgid": None, "msgstr": "", "flags": set(), "line": lineno}
                cur["msgid"] = line[6:].strip()[1:-1]
                field = "msgid"
                continue
            if line.startswith("msgstr "):
                cur["msgstr"] = line[7:].strip()[1:-1]
                field = "msgstr"
                continue
            if line.startswith('"') and cur is not None and field:
                cur[field] += line[1:-1]
    if cur is not None and cur.get("msgid") is not None:
        entries.append(cur)
    return entries


def upstream_msgids():
    ids = set()
    for path in UPSTREAM_CATALOGUES:
        if os.path.exists(path):
            ids.update(e["msgid"] for e in parse_po(path) if e["msgid"])
    return ids


def read_baseline():
    if not os.path.exists(BASELINE):
        return set()
    with open(BASELINE, encoding="utf-8") as f:
        return {l.rstrip("\n") for l in f if l.strip() and not l.startswith("#")}


# ---------------------------------------------------------------------
# Extraction
# ---------------------------------------------------------------------

def rel(path):
    return os.path.relpath(path, ROOT).replace(os.sep, "/")


def collect_macros(texts):
    macros = {}
    pat = re.compile(r"^[ \t]*#[ \t]*define[ \t]+([A-Za-z_][A-Za-z0-9_]*)[ \t]+((?:\"(?:[^\"\\\n]|\\.)*\"[ \t]*)+)$", re.M)
    for text in texts:
        for m in pat.finditer(text):
            macros[m.group(1)] = "".join(c_unescape(x) for x in _LIT.findall(m.group(2)))
    return macros


def server_files():
    files = glob.glob(os.path.join(ROOT, "src", "game", "**", "*.c"), recursive=True)
    files += glob.glob(os.path.join(ROOT, "src", "game", "**", "*.h"), recursive=True)
    # The i18n module itself documents the API with examples; the
    # gitignored private/ tree is never part of a build.
    return sorted(f for f in files if not os.path.basename(f).startswith("bg_vg_i18n.")
                  and "/private/" not in f.replace(os.sep, "/"))


def client_files():
    files = glob.glob(os.path.join(ROOT, "src", "cgame", "*.c"))
    files += glob.glob(os.path.join(ROOT, "src", "ui", "*.c"))
    for ext in ("*.menu", "*.h", "*.txt"):
        files += glob.glob(os.path.join(ROOT, "etmain", "ui", ext))
    return sorted(files)


# Server-side calls whose string literal becomes a msgid: (pattern,
# mode, skip-first-argument). "fmt" = printf format (msgid rule), "str"
# = text as is.
# vg_TrStr("literal") is listed as well (QA 2026-12-06): it sends the
# literal as a segment, so it needs a catalogue entry exactly like
# VG_N_("literal"). Without this rule a bare vg_TrStr("none") in
# /vg_funinfo had no msgid and stayed English for German players. A
# non-literal argument (vg_TrStr(name), vg_TrStr(VG_N_("x"))) is
# skipped here by read_string_arg; VG_N_ covers the marked tables.
SERVER_CALLS = [
    (re.compile(r"\bvg_Tr\s*\("), "fmt", False),
    (re.compile(r"\bvg_Admin_Announce\s*\("), "fmt", False),
    (re.compile(r"\bvg_Admin_Reply\s*\("), "fmt", True),
    (re.compile(r"\bVG_N_\s*\("), "str", False),
    (re.compile(r"\bvg_TrStr\s*\("), "str", False),
]


def extract(errors):
    """Returns an ordered dict msgid(.po-escaped) -> {"refs", "kind"}.
    kind "server" = vg_Tr placeholders, "client" = printf/plain."""
    entries = {}

    def add(msgid_text, path, kind):
        key = po_escape(msgid_text)
        e = entries.setdefault(key, {"refs": [], "kind": kind})
        r = rel(path)
        if r not in e["refs"]:
            e["refs"].append(r)

    stexts = {}
    for path in server_files():
        with open(path, encoding="utf-8", errors="replace") as f:
            stexts[path] = strip_comments(f.read())
    macros = collect_macros(stexts.values())

    calls = SERVER_CALLS
    for path, text in stexts.items():
        found = []
        for pat, mode, skip in calls:
            for m in pat.finditer(text):
                pos = m.end()
                if skip:
                    pos = skip_first_arg(text, pos)
                    if pos is None:
                        continue
                s = read_string_arg(text, pos, macros)
                if s is None:
                    continue
                found.append((m.start(), s, mode))
        for start, s, mode in sorted(found):
            if mode == "str":
                add(s, path, "server")
                continue
            if not is_sentence(s):
                continue
            mid = msgid_rule(s)
            if mid is None:
                line = text.count("\n", 0, start) + 1
                errors.append("%s:%d: format %r cannot become a msgid (more than %d "
                              "conversions or an unsupported one); split the sentence"
                              % (rel(path), line, s, MAX_ARGS))
                continue
            add(mid, path, "server")

    known = upstream_msgids() | read_baseline()
    cl = re.compile(r"\b__?\s*\(")
    for path in client_files():
        with open(path, encoding="utf-8", errors="replace") as f:
            text = strip_comments(f.read())
        for m in cl.finditer(text):
            s = read_string_arg(text, m.end(), {})
            # _("") (an empty menu title) is not a msgid: the catalogue
            # header uses the empty msgid.
            if not s or po_escape(s) in known:
                continue
            add(s, path, "client")
    return entries


def client_candidates():
    """Every client-side marked msgid not in the upstream catalogues
    (for --write-baseline)."""
    up = upstream_msgids()
    out = []
    cl = re.compile(r"\b__?\s*\(")
    for path in client_files():
        with open(path, encoding="utf-8", errors="replace") as f:
            text = strip_comments(f.read())
        for m in cl.finditer(text):
            s = read_string_arg(text, m.end(), {})
            if s and po_escape(s) not in up:
                out.append((rel(path), po_escape(s)))
    return out


# ---------------------------------------------------------------------
# Output
# ---------------------------------------------------------------------

POT_HEADER = """# VanguardMod - catalogue template of the mod's own strings.
# GENERATED by tools/vg_i18n_extract.py - do not edit by hand; run the
# tool after changing a translatable string (docs/I18N.md).
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Server texts (#. vg_Tr): {1}..{9} are the values the server fills in;
# keep every placeholder, the order may change. {pct} is a percent sign.
# Client texts with printf conversions (%s, %d, ...): keep them
# unchanged and in the same order.
msgid ""
msgstr ""
"Project-Id-Version: VanguardMod\\n"
"MIME-Version: 1.0\\n"
"Content-Type: text/plain; charset=UTF-8\\n"
"Content-Transfer-Encoding: 8bit\\n"
"""


def render_pot(entries):
    out = [POT_HEADER]
    for msgid, e in entries.items():
        out.append("")
        if e["kind"] == "server":
            out.append("#. vg_Tr")
        elif "%" in msgid:
            out.append("#, c-format")
        out.append("#: " + " ".join(e["refs"]))
        out.append('msgid "%s"' % msgid)
        out.append('msgstr ""')
    return "\n".join(out) + "\n"


_PH = re.compile(r"\{[1-9]\}|\{pct\}")
_CSPEC = re.compile(r"%(?:%|" + _SPEC.pattern + ")")


def check_language(path, entries, problems):
    po = parse_po(path)
    name = rel(path)
    have = {}
    for e in po:
        if not e["msgid"]:
            continue  # header
        if e["msgid"] in have:
            problems.append("%s:%d: duplicate msgid %r" % (name, e["line"], e["msgid"]))
        have[e["msgid"]] = e
    for msgid, meta in entries.items():
        e = have.get(msgid)
        if e is None:
            problems.append("%s: missing msgid %r" % (name, msgid))
            continue
        if not e["msgstr"]:
            problems.append("%s:%d: empty msgstr for %r" % (name, e["line"], msgid))
            continue
        if "fuzzy" in e["flags"]:
            problems.append("%s:%d: fuzzy entry %r (review it, then drop the flag)" % (name, e["line"], msgid))
        if meta["kind"] == "server":
            if sorted(_PH.findall(msgid)) != sorted(_PH.findall(e["msgstr"])):
                problems.append("%s:%d: placeholders differ: %r -> %r" % (name, e["line"], msgid, e["msgstr"]))
        else:
            if _CSPEC.findall(msgid) != _CSPEC.findall(e["msgstr"]):
                problems.append("%s:%d: printf conversions differ: %r -> %r" % (name, e["line"], msgid, e["msgstr"]))
        if re.search(r"[\x00-\x08\x0b-\x1f]", e["msgstr"]):
            problems.append("%s:%d: control character in msgstr of %r" % (name, e["line"], msgid))
    for msgid, e in have.items():
        if msgid not in entries:
            problems.append("%s:%d: obsolete msgid %r (not in the .pot any more; remove it)" % (name, e["line"], msgid))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--check", action="store_true", help="verify instead of writing")
    ap.add_argument("--write-baseline", action="store_true", help="regenerate the upstream baseline")
    args = ap.parse_args()

    if args.write_baseline:
        # Our own client strings must not end up in the baseline: keep
        # every msgid the current .pot already lists as a client string.
        ours = set()
        if os.path.exists(POT):
            ours = {e["msgid"] for e in parse_po(POT) if e["msgid"]}
        cands = sorted({m for _, m in client_candidates() if m not in ours})
        with open(BASELINE, "w", encoding="utf-8") as f:
            f.write("# Upstream ETLegacy strings marked _()/__() that the upstream\n"
                    "# catalogues do not contain. Not VanguardMod's: excluded from\n"
                    "# assets/locale/vanguard.pot. Regenerate only after a\n"
                    "# re-bootstrap: tools/vg_i18n_extract.py --write-baseline\n")
            for m in cands:
                f.write(m + "\n")
        print("wrote %s (%d msgids)" % (rel(BASELINE), len(cands)))
        return 0

    if args.check:
        return main_check()

    errors = []
    entries = extract(errors)
    for e in errors:
        print("ERROR: " + e)
    os.makedirs(os.path.dirname(POT), exist_ok=True)
    with open(POT, "w", encoding="utf-8") as f:
        f.write(render_pot(entries))
    print("wrote %s (%d msgids)" % (rel(POT), len(entries)))
    return 1 if errors else 0


def main_check():
    """--check as a function (tests/i18n/test_i18n.py calls it)."""
    errors = []
    entries = extract(errors)
    for e in errors:
        print("ERROR: " + e)
    return report_check(errors, entries, render_pot(entries))


def report_check(errors, entries, pot):
    """Collect every problem, print them, 0 = all good."""
    problems = list(errors)
    old = ""
    if os.path.exists(POT):
        with open(POT, encoding="utf-8") as f:
            old = f.read()
    if old != pot:
        problems.append("%s is out of date: run tools/vg_i18n_extract.py and commit the result" % rel(POT))
    langs = sorted(glob.glob(os.path.join(PO_DIR, "*.po")))
    if not langs:
        problems.append("no translations in %s" % rel(PO_DIR))
    for path in langs:
        check_language(path, entries, problems)
    for p in problems:
        print("FAIL: " + p)
    if problems:
        return 1
    print("ok: %d msgids, languages: %s" % (len(entries), ", ".join(os.path.basename(p)[:-3] for p in langs)))
    return 0


if __name__ == "__main__":
    sys.exit(main())

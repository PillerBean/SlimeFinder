#!/usr/bin/env python3
"""Audit helper: list CJK string literals in GUI/app sources that are NOT comments.

This is a developer aid for the v3.15.4 i18n audit; it is intentionally
heuristic (the release gate remains check_ui_text.py).

Usage:  py -3 scripts/qa/scan_cjk_literals.py [--all]
        --all  also prints literals in MainWindowSelfTest315.inc (default: skipped,
               the GUI self-test is zh-only by design and keeps Chinese assertions).
"""
import io
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CJK = re.compile(r"[\u3400-\u4dbf\u4e00-\u9fff\uf900-\ufaff]")
SELFTEST = "MainWindowSelfTest315.inc"


def strip_comments(src):
    """Remove // and /* */ comments while keeping string literals intact."""
    out = []
    i = 0
    n = len(src)
    state = None  # None, 'line', 'block', 'str', 'chr', 'raw'
    while i < n:
        c = src[i]
        nxt = src[i + 1] if i + 1 < n else ""
        if state is None:
            if c == "/" and nxt == "/":
                state = "line"
                i += 2
                continue
            if c == "/" and nxt == "*":
                state = "block"
                i += 2
                continue
            if c == '"':
                state = "str"
                out.append(c)
                i += 1
                continue
            out.append(c)
            i += 1
        elif state == "line":
            if c == "\n":
                state = None
                out.append(c)
            i += 1
        elif state == "block":
            if c == "*" and nxt == "/":
                state = None
                i += 2
                continue
            if c == "\n":
                out.append(c)
            i += 1
        elif state == "str":
            out.append(c)
            if c == "\\":
                if i + 1 < n:
                    out.append(src[i + 1])
                i += 2
                continue
            if c == '"':
                state = None
            i += 1
    return "".join(out)


STR_RE = re.compile(r'"((?:[^"\\]|\\.)*)"')


def main():
    show_selftest = "--all" in sys.argv
    roots = [os.path.join(ROOT, "src", "gui"), os.path.join(ROOT, "src", "app")]
    hits = []
    for base in roots:
        for dirpath, _dirnames, filenames in os.walk(base):
            for name in filenames:
                if not name.endswith((".cpp", ".h", ".inc")):
                    continue
                path = os.path.join(dirpath, name)
                rel = os.path.relpath(path, ROOT)
                if not show_selftest and SELFTEST in rel:
                    continue
                src = io.open(path, encoding="utf-8", errors="replace").read()
                clean = strip_comments(src)
                # keep line numbers aligned: comments replaced by nothing already keeps newlines
                for m in STR_RE.finditer(clean):
                    lit = m.group(1)
                    if not CJK.search(lit):
                        continue
                    line = clean.count("\n", 0, m.start()) + 1
                    hits.append((rel, line, lit))
    for rel, line, lit in hits:
        print("%s:%d: %s" % (rel, line, lit))
    print("total CJK string literals: %d" % len(hits))
    return 0


if __name__ == "__main__":
    sys.exit(main())

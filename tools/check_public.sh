#!/usr/bin/env bash
#
# Public-repository check. Fails (exit 1) when the working tree contains:
#
#   (a) a relative Markdown link or image path that does not resolve inside
#       the repository, including its #anchor;
#   (b) a forbidden string (private host names and paths) in a text file;
#   (c) a Czech letter (a-z with a diacritic) outside the allowed proper
#       names. Everything in this repository is written in English.
#
# Checked files: everything git tracks plus new files that are not ignored
# (so it can run before the first commit of a file). Binary files are
# skipped for (b) and (c).
#
# Usage:
#   tools/check_public.sh            # run from anywhere inside the repo
#
# Needs bash, git and python3 (standard library only).

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
cd "${REPO_ROOT}"

exec python3 - <<'PY'
import os
import re
import subprocess
import sys
import urllib.parse

# This script and its workflow name the forbidden strings themselves.
SELF = {"tools/check_public.sh", ".github/workflows/check.yml"}

FORBIDDEN = ["dev-vaslo", "vaslo-kit", "claude/", "YAW_project", "/home/", "/Users/"]

# Proper names that may keep their diacritics.
ALLOWED_NAMES = ["Mára", "Vasilčo"]
CZECH = "áčďéěíňóřšťúůýžÁČĎÉĚÍŇÓŘŠŤÚŮÝŽ"


def git_files():
    out = subprocess.run(
        ["git", "ls-files", "-co", "--exclude-standard", "-z"],
        check=True, stdout=subprocess.PIPE).stdout
    files = [f for f in out.decode("utf-8").split("\0") if f]
    return sorted(f for f in set(files) if os.path.isfile(f))   # drops deleted


def read_text(path):
    """Text of a file, or None when it is binary."""
    with open(path, "rb") as f:
        data = f.read()
    if b"\0" in data:
        return None
    try:
        return data.decode("utf-8")
    except UnicodeDecodeError:
        return None


# ---------------------------------------------------------------- Markdown
FENCE = re.compile(r"^\s*(```|~~~)")
INLINE_CODE = re.compile(r"`[^`\n]*`")
HEADING = re.compile(r"^ {0,3}(#{1,6})\s+(.*?)\s*#*\s*$")
MD_LINK = re.compile(r"!?\[(?:[^\]\[]|\[[^\]]*\])*\]\(\s*(<[^>]*>|[^)\s]+)(?:\s+\"[^\"]*\")?\s*\)")
REF_DEF = re.compile(r"^ {0,3}\[[^\]]+\]:\s*(<[^>]*>|\S+)")
HTML_REF = re.compile(r"""(?:src|href)\s*=\s*["']([^"']+)["']""", re.I)
HTML_ID = re.compile(r"""<[^>]*\b(?:id|name)\s*=\s*["']([^"']+)["']""", re.I)


def md_lines(text):
    """Yield (line number, line) outside fenced code blocks."""
    fence = None
    for no, line in enumerate(text.splitlines(), 1):
        m = FENCE.match(line)
        if m:
            if fence is None:
                fence = m.group(1)
            elif m.group(1) == fence:
                fence = None
            continue
        if fence is None:
            yield no, line


def slug(heading):
    """GitHub's anchor for a heading text."""
    t = re.sub(r"!?\[([^\]]*)\]\([^)]*\)", r"\1", heading)   # links -> text
    t = t.replace("`", "").replace("*", "")
    t = re.sub(r"<[^>]+>", "", t).strip().lower()
    t = "".join(c for c in t if c.isalnum() or c in " -_")
    return t.replace(" ", "-")


_anchor_cache = {}


def anchors(path):
    if path not in _anchor_cache:
        found, seen = set(), {}
        text = read_text(path) or ""
        for _, line in md_lines(text):
            m = HEADING.match(line)
            if m:
                s = slug(m.group(2))
                n = seen.get(s, 0)
                seen[s] = n + 1
                found.add(s if n == 0 else "%s-%d" % (s, n))
            for i in HTML_ID.findall(line):
                found.add(i.lower())
        _anchor_cache[path] = found
    return _anchor_cache[path]


def check_links(path, text, errors):
    base = os.path.dirname(path)
    for no, line in md_lines(text):
        targets = []
        m = REF_DEF.match(line)
        if m:
            targets.append(m.group(1))
        stripped = INLINE_CODE.sub("", line)
        targets += MD_LINK.findall(stripped)
        targets += HTML_REF.findall(stripped)
        for raw in targets:
            t = raw.strip("<>").strip()
            if not t or re.match(r"^[a-zA-Z][a-zA-Z0-9+.-]*:", t) or t.startswith("//"):
                continue                                   # URL, mailto: ...
            file_part, _, frag = t.partition("#")
            file_part = urllib.parse.unquote(file_part.split("?")[0])
            frag = urllib.parse.unquote(frag)
            if file_part.startswith("/"):
                dest = os.path.normpath(file_part.lstrip("/"))
            elif file_part:
                dest = os.path.normpath(os.path.join(base, file_part))
            else:
                dest = path
            if dest.startswith(".."):
                errors.append("%s:%d: link leaves the repository: %s" % (path, no, raw))
                continue
            if not os.path.exists(dest):
                errors.append("%s:%d: broken link: %s" % (path, no, raw))
                continue
            if frag and dest.lower().endswith(".md") and os.path.isfile(dest):
                if frag.lower() not in anchors(dest):
                    errors.append("%s:%d: no such anchor: %s" % (path, no, raw))


# ---------------------------------------------------------------- strings
def check_forbidden(path, text, errors):
    for no, line in enumerate(text.splitlines(), 1):
        for s in FORBIDDEN:
            if s in line:
                errors.append("%s:%d: forbidden string '%s'" % (path, no, s))


def check_czech(path, text, errors):
    for no, line in enumerate(text.splitlines(), 1):
        rest = line
        for name in ALLOWED_NAMES:
            rest = rest.replace(name, "")
        bad = sorted(set(c for c in rest if c in CZECH))
        if bad:
            errors.append("%s:%d: Czech letter(s) %s" % (path, no, " ".join(bad)))


def main():
    links, strings, czech = [], [], []
    files = git_files()
    for path in files:
        text = read_text(path)
        if text is None:
            continue
        if path.lower().endswith(".md"):
            check_links(path, text, links)
        if path not in SELF:
            check_forbidden(path, text, strings)
            check_czech(path, text, czech)

    for title, errs in (("(a) links and anchors", links),
                        ("(b) forbidden strings", strings),
                        ("(c) Czech letters", czech)):
        print("== %s: %s" % (title, "ok" if not errs else "%d problem(s)" % len(errs)))
        for e in errs:
            print("   " + e)
    total = len(links) + len(strings) + len(czech)
    print("== %d file(s) checked, %d problem(s)" % (len(files), total))
    sys.exit(1 if total else 0)


main()
PY

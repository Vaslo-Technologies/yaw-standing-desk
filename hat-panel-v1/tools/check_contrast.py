#!/usr/bin/env python3
"""Check that every accent colour is readable as text in both themes.

Parses ui/theme/theme_tokens.h and computes the WCAG contrast ratio of each
THEME_ACCENT_*_{DARK,LIGHT} against the
three backgrounds text can sit on (BG_BASE, BG_SURFACE, BG_RAISED).
Exits non-zero if anything is below 4.5:1.
"""
import os, re, sys

path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "ui", "theme", "theme_tokens.h")
tok = dict(re.findall(r"#define\s+(THEME_\w+)\s+0x([0-9A-Fa-f]{6})", open(path).read()))

def lum(h):
    def f(c):
        c /= 255
        return c / 12.92 if c <= 0.03928 else ((c + 0.055) / 1.055) ** 2.4
    r, g, b = (int(h[i:i + 2], 16) for i in (0, 2, 4))
    return 0.2126 * f(r) + 0.7152 * f(g) + 0.0722 * f(b)

def ratio(a, b):
    la, lb = lum(a), lum(b)
    return (max(la, lb) + 0.05) / (min(la, lb) + 0.05)

bad = 0
for mode in ("DARK", "LIGHT"):
    bgs = [tok[f"THEME_{mode}_BG_{k}"] for k in ("BASE", "SURFACE", "RAISED")]
    names = sorted(k for k in tok if re.fullmatch(rf"THEME_ACCENT_\w+_{mode}", k))
    for n in names:
        worst = min(ratio(tok[n], bg) for bg in bgs)
        flag = "" if worst >= 4.5 else "   <-- below 4.5"
        bad += worst < 4.5
        print(f"{n:32s} #{tok[n]}  {worst:5.2f}{flag}")

# Text on fills: TEXT_ON_ACCENT on every accent and status colour used as a
# button / segment / key background. Large bold text (buttons) only needs
# 3:1 under WCAG, so that is the bar here.
print()
for mode in ("DARK", "LIGHT"):
    on = tok[f"THEME_{mode}_TEXT_ON_ACCENT"]
    fills = sorted(k for k in tok if re.fullmatch(rf"THEME_ACCENT_\w+_{mode}", k))
    fills += [f"THEME_{mode}_ACCENT_{k}" for k in ("SUCCESS", "DANGER")]
    for n in fills:
        r = ratio(on, tok[n])
        flag = "" if r >= 3.0 else "   <-- below 3.0"
        bad += r < 3.0
        print(f"on-accent on {n:28s} #{tok[n]}  {r:5.2f}{flag}")
sys.exit(1 if bad else 0)

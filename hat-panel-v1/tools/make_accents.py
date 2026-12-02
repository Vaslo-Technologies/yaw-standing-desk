#!/usr/bin/env python3
"""Derive the accent palette so all colours share one tone.

Every accent is defined only by its hue. Lightness is the same for the whole
dark-theme set and the same for the whole light-theme set, and every hue
aims at the same chroma (OKLCH, a perceptually uniform space), so no colour
reads as pastel next to a neon one. A hue that cannot reach the target
chroma inside sRGB (teal) gets the most it can. The script prints the hex
values for ui/theme/theme_tokens.h and the worst contrast against the theme
backgrounds.

    tools/make_accents.py            # print the palette
"""
import math

HUES = [("BLUE", 255), ("TEAL", 190), ("VIOLET", 300), ("PINK", 355),
        ("ORANGE", 55), ("AMBER", 90)]
L_DARK, L_LIGHT = 0.74, 0.50          # OKLCH lightness per theme
C_DARK, C_LIGHT = 0.15, 0.15          # target chroma per theme

DARK_BG  = ["0E1116", "161B22", "1F2630"]
LIGHT_BG = ["F5F7FA", "FFFFFF", "E8ECF2"]

def oklch_to_linear(L, C, h):
    a, b = C * math.cos(math.radians(h)), C * math.sin(math.radians(h))
    l_ = (L + 0.3963377774 * a + 0.2158037573 * b) ** 3
    m_ = (L - 0.1055613458 * a - 0.0638541728 * b) ** 3
    s_ = (L - 0.0894841775 * a - 1.2914855480 * b) ** 3
    return (4.0767416621 * l_ - 3.3077115913 * m_ + 0.2309699292 * s_,
            -1.2684380046 * l_ + 2.6097574011 * m_ - 0.3413193965 * s_,
            -0.0041960863 * l_ - 0.7034186147 * m_ + 1.7076147010 * s_)

def in_gamut(rgb):
    return all(-1e-4 <= c <= 1 + 1e-4 for c in rgb)

def to_hex(rgb):
    def enc(c):
        c = min(1.0, max(0.0, c))
        c = 12.92 * c if c <= 0.0031308 else 1.055 * c ** (1 / 2.4) - 0.055
        return round(c * 255)
    return "%02X%02X%02X" % tuple(enc(c) for c in rgb)

def lum(h):
    def f(c):
        c /= 255
        return c / 12.92 if c <= 0.03928 else ((c + 0.055) / 1.055) ** 2.4
    r, g, b = (int(h[i:i + 2], 16) for i in (0, 2, 4))
    return 0.2126 * f(r) + 0.7152 * f(g) + 0.0722 * f(b)

def contrast(a, b):
    la, lb = lum(a), lum(b)
    return (max(la, lb) + 0.05) / (min(la, lb) + 0.05)

def reachable_chroma(L, target, h):
    c = target
    while c > 0 and not in_gamut(oklch_to_linear(L, c, h)):
        c -= 0.002
    return round(c, 3)

for mode, L, target, bgs in (("DARK", L_DARK, C_DARK, DARK_BG),
                             ("LIGHT", L_LIGHT, C_LIGHT, LIGHT_BG)):
    print(f"// {mode}: OKLCH L={L}, target C={target}")
    for name, h in HUES:
        c = reachable_chroma(L, target, h)
        hx = to_hex(oklch_to_linear(L, c, h))
        worst = min(contrast(hx, bg) for bg in bgs)
        print(f"#define THEME_ACCENT_{name + '_' + mode:13s} 0x{hx}   // hue {h:3d}, C {c:.3f}, contrast {worst:.2f}")

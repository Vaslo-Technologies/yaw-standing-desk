# Panel UI tools

Scripts that produce or check what is in [`../ui/theme/`](../ui/theme). None of them runs
during a firmware build; their output is committed.

| Script | What it does | Needs |
|---|---|---|
| `gen_fonts.sh` | regenerates all custom fonts in `ui/theme/fonts/` | python3, Pillow, LVGL checkout (for Font Awesome) |
| `gen_font.py` | converts one font file to an LVGL 9 bitmap font (`.c`), called by `gen_fonts.sh` | python3, Pillow |
| `check_contrast.py` | checks text contrast of every accent colour in both themes | python3 |
| `make_accents.py` | derives the accent palette from hues | python3 |

Pillow: `python3 -m pip install pillow`.

## Fonts: `gen_fonts.sh`, `gen_font.py`

```sh
hat-panel-v1/tools/gen_fonts.sh          # write into ui/theme/fonts/
hat-panel-v1/tools/gen_fonts.sh DIR      # write into DIR, to compare first
```

Writes the six `font_hat_*.c` files (4 bpp, uncompressed): Montserrat SemiBold for the height
readout, numbers and preset names, Font Awesome 5 Free for the icons that LVGL's built-in
symbols lack. Which glyphs go into which font is listed at the top of the script; a new icon is
a new code point in that list plus a `THEME_SYMBOL_*` define in `ui/theme/theme_tokens.h`.

Source fonts:

- `fonts/Montserrat-SemiBold.ttf` is in the repository with its licence
  (`fonts/Montserrat-OFL.txt`). `fonts/Montserrat-Medium.ttf` is the weight of LVGL's built-in
  Montserrat, kept for generating a Medium face with glyphs the built-in one lacks; no font is
  generated from it today.
- Font Awesome is **not** in the repository. The script takes
  `FontAwesome5-Solid+Brands+Regular.woff` from the LVGL checkout of the simulator
  (`sim/third_party/lvgl/scripts/built_in_font/`; run [`../sim/build.sh`](../sim/build.sh) once)
  or from the file named in `FA_FONT`.

`gen_font.py` is a stand-in for `lv_font_conv` that needs no Node.js: it renders glyphs with
Pillow and writes the same C structures. Usage for a single font:

```sh
hat-panel-v1/tools/gen_font.py <font file> <px> <name> <out.c> [wght=600] [glyphs]
```

`glyphs` is a list of hex code points and ranges (`20,25,2d-3a`); without it the font holds
digits and `- . / :` only, with line metrics that hug the digits.

The output depends on the FreeType version behind Pillow. With Pillow 12.2 the script
reproduces the committed files byte for byte; with another version check the diff (and the
screenshots from the simulator) before committing.

## Colours: `check_contrast.py`, `make_accents.py`

```sh
hat-panel-v1/tools/check_contrast.py     # exit code 1 if anything is too low
hat-panel-v1/tools/make_accents.py       # print the palette
```

`check_contrast.py` reads `ui/theme/theme_tokens.h` and prints the WCAG contrast of every
`THEME_ACCENT_*` colour against the three backgrounds text can sit on (minimum 4.5 : 1) and of
the on-accent text colour on every fill (minimum 3 : 1, large bold text). Run it after
changing any colour token.

`make_accents.py` computes the accent pairs (dark theme / light theme) from a list of hues, with
the same lightness and target chroma for all of them (OKLCH), and prints `#define` lines for
`theme_tokens.h`. To add or change an accent, edit `HUES` in the script, run it and paste the
output. The theme backgrounds are repeated in the script (`DARK_BG`, `LIGHT_BG`); keep them in
step with `theme_tokens.h`.

#!/usr/bin/env bash
#
# Regenerate the custom LVGL fonts of the panel UI (needs python3 + Pillow).
#
#   font_hat_hero_96     Montserrat SemiBold, digits only: height readout
#   font_hat_num_28      Montserrat SemiBold, digits % - . / : (tiles, ring)
#   font_hat_num_22      same glyphs: preset card values
#   font_hat_text_sb_16  Montserrat SemiBold, ASCII + degree: preset names
#   font_hat_icons_22    Font Awesome 5: light bulb, lock, eye / eye-slash
#   font_hat_icons_28    Font Awesome 5: settings tiles
#
# Usage:
#   tools/gen_fonts.sh            # write into ui/theme/fonts/
#   tools/gen_fonts.sh DIR        # write into DIR (to compare first)
#
# Montserrat is in tools/fonts/ (SIL OFL, licence next to it). The Font
# Awesome 5 Free file is the one LVGL ships as
# scripts/built_in_font/FontAwesome5-Solid+Brands+Regular.woff; it is taken
# from the LVGL checkout of the simulator (run sim/build.sh once) or from
# the file named in FA_FONT.

set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
F="${ROOT}/tools/fonts"
O="${1:-${ROOT}/ui/theme/fonts}"
G="${ROOT}/tools/gen_font.py"
mkdir -p "${O}"

NUM_SRC="${F}/Montserrat-SemiBold.ttf"
NUM_GLYPHS="20,25,2d-3a"          # space % - . / 0-9 :

FA="${FA_FONT:-${ROOT}/sim/third_party/lvgl/scripts/built_in_font/FontAwesome5-Solid+Brands+Regular.woff}"
if [[ ! -f "${FA}" ]]; then
    echo "ERROR: Font Awesome file not found: ${FA}" >&2
    echo "Run sim/build.sh once (it fetches LVGL, which ships the file) or set FA_FONT." >&2
    exit 1
fi

python3 "${G}" "${NUM_SRC}" 96 font_hat_hero_96 "${O}/font_hat_hero_96.c"
python3 "${G}" "${NUM_SRC}" 28 font_hat_num_28  "${O}/font_hat_num_28.c"  "${NUM_GLYPHS}"
python3 "${G}" "${NUM_SRC}" 22 font_hat_num_22  "${O}/font_hat_num_22.c"  "${NUM_GLYPHS}"
python3 "${G}" "${F}/Montserrat-SemiBold.ttf" 16 font_hat_text_sb_16 \
    "${O}/font_hat_text_sb_16.c" 20-7e,b0

# f023 lock, f06e eye, f070 eye-slash, f0eb lightbulb
python3 "${G}" "${FA}" 22 font_hat_icons_22 "${O}/font_hat_icons_22.c" f023,f06e,f070,f0eb
# f013 cog, f0eb lightbulb, f1de sliders, f1eb wifi, f338 arrows-alt-v, f53f palette
python3 "${G}" "${FA}" 28 font_hat_icons_28 "${O}/font_hat_icons_28.c" \
    f013,f0eb,f1de,f1eb,f338,f53f

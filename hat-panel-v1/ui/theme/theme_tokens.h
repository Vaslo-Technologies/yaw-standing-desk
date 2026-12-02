// Design tokens — 1:1 reflection of `docs/ui-design-tokens.md`.
//
// RULE: any value here MUST exist in the markdown spec. Change the MD first,
// then mirror here. Do not invent tokens locally.
//
// Color access at runtime: prefer `theme_color(THEME_COLOR_BG_BASE)` over
// `THEME_COLOR_BG_BASE_DARK` directly. The macro returns the value matching
// the currently active theme mode, so theme switching works without recreate.

#pragma once

#include "lvgl.h"

// ---------------------------------------------------------------------------
// Platform constants
// ---------------------------------------------------------------------------

#define SCREEN_W                480
#define SCREEN_H                320
#define MIN_TOUCH_TARGET        60
#define COMFORT_TOUCH_TARGET    80

// ---------------------------------------------------------------------------
// Theme mode
// ---------------------------------------------------------------------------

typedef enum {
    THEME_DARK = 0,
    THEME_LIGHT = 1,
} theme_mode_t;

// Color slot identifiers (consumer code uses these via theme_color()).
typedef enum {
    THEME_COLOR_BG_BASE = 0,
    THEME_COLOR_BG_SURFACE,
    THEME_COLOR_BG_RAISED,
    THEME_COLOR_BORDER_SUBTLE,
    THEME_COLOR_BORDER_STRONG,
    THEME_COLOR_TEXT_PRIMARY,
    THEME_COLOR_TEXT_SECONDARY,
    THEME_COLOR_TEXT_MUTED,
    THEME_COLOR_ACCENT_PRIMARY,
    THEME_COLOR_ACCENT_PRIMARY_PRESS,
    THEME_COLOR_ACCENT_SUCCESS,
    THEME_COLOR_ACCENT_WARNING,
    THEME_COLOR_ACCENT_DANGER,
    THEME_COLOR_ACCENT_DANGER_PRESS,
    THEME_COLOR_ACCENT_STAND,       // secondary accent (user-selectable)
    THEME_COLOR_TEXT_ON_ACCENT,     // text / glyphs on any accent or status fill
    THEME_COLOR__COUNT,
} theme_color_id_t;

// ---------------------------------------------------------------------------
// Color hex values (literal). Use only inside theme.c for the palette table.
// Consumer code should use theme_color(THEME_COLOR_*) instead.
// ---------------------------------------------------------------------------

// Dark theme
#define THEME_DARK_BG_BASE                  0x0E1116
#define THEME_DARK_BG_SURFACE               0x161B22
#define THEME_DARK_BG_RAISED                0x1F2630
#define THEME_DARK_BORDER_SUBTLE            0x2A323D
#define THEME_DARK_BORDER_STRONG            0x3D4754
#define THEME_DARK_TEXT_PRIMARY             0xF0F4F8
#define THEME_DARK_TEXT_SECONDARY           0xA9B4C0
#define THEME_DARK_TEXT_MUTED               0x6A7484
#define THEME_DARK_ACCENT_PRIMARY           0x4A9EFF
#define THEME_DARK_ACCENT_PRIMARY_PRESS     0x3A7FCC
#define THEME_DARK_ACCENT_SUCCESS           0x34D399
#define THEME_DARK_ACCENT_WARNING           0xFBBF24
#define THEME_DARK_ACCENT_DANGER            0xF87171
#define THEME_DARK_ACCENT_DANGER_PRESS      0xD54848
#define THEME_DARK_ACCENT_STAND             0xF28E42
#define THEME_DARK_TEXT_ON_ACCENT           0x0E1116   // = BG_BASE: dark on bright fills

// Light theme
#define THEME_LIGHT_BG_BASE                 0xF5F7FA
#define THEME_LIGHT_BG_SURFACE              0xFFFFFF
#define THEME_LIGHT_BG_RAISED               0xE8ECF2
#define THEME_LIGHT_BORDER_SUBTLE           0xD5DCE5
#define THEME_LIGHT_BORDER_STRONG           0xA8B3C2
#define THEME_LIGHT_TEXT_PRIMARY            0x0E1116
#define THEME_LIGHT_TEXT_SECONDARY          0x4A5563
#define THEME_LIGHT_TEXT_MUTED              0x8794A4
#define THEME_LIGHT_ACCENT_PRIMARY          0x2563EB
#define THEME_LIGHT_ACCENT_PRIMARY_PRESS    0x1D4ED8
#define THEME_LIGHT_ACCENT_SUCCESS          0x059669
#define THEME_LIGHT_ACCENT_WARNING          0xD97706
#define THEME_LIGHT_ACCENT_DANGER           0xDC2626
#define THEME_LIGHT_ACCENT_DANGER_PRESS     0xB91C1C
#define THEME_LIGHT_ACCENT_STAND            0x964C04
#define THEME_LIGHT_TEXT_ON_ACCENT          0xFFFFFF   // white on deep fills

// ---------------------------------------------------------------------------
// Selectable accents
// ---------------------------------------------------------------------------
// The user picks a primary and a secondary accent in Settings > Display.
// theme_color(THEME_COLOR_ACCENT_PRIMARY) and (..._ACCENT_STAND) resolve to
// the chosen entry; the *_PRESS shade is derived (20 % darker).
//
// Every accent is a pair: one shade for the dark theme, one for the light
// theme, both >= 4.5:1 against BG_BASE / BG_SURFACE / BG_RAISED so they work
// as text. tools/check_contrast.py verifies that.
//
// The values come from tools/make_accents.py: one lightness per theme and
// one target chroma for every hue (OKLCH), so the set is tonally even —
// no pastel next to a neon. Change hues there, then paste the output here.

typedef enum {
    THEME_ACCENT_BLUE = 0,
    THEME_ACCENT_TEAL,
    THEME_ACCENT_VIOLET,
    THEME_ACCENT_PINK,
    THEME_ACCENT_ORANGE,
    THEME_ACCENT_AMBER,
    THEME_ACCENT__COUNT,
} theme_accent_t;

#define THEME_ACCENT_DEFAULT_PRIMARY    THEME_ACCENT_BLUE
#define THEME_ACCENT_DEFAULT_SECONDARY  THEME_ACCENT_ORANGE

#define THEME_ACCENT_BLUE_DARK      0x6DADFF
#define THEME_ACCENT_BLUE_LIGHT     0x1762B6
#define THEME_ACCENT_TEAL_DARK      0x10C4BC
#define THEME_ACCENT_TEAL_LIGHT     0x02736E
#define THEME_ACCENT_VIOLET_DARK    0xBA93FB
#define THEME_ACCENT_VIOLET_LIGHT   0x724AAB
#define THEME_ACCENT_PINK_DARK      0xF37FB0
#define THEME_ACCENT_PINK_LIGHT     0xA13567
#define THEME_ACCENT_ORANGE_DARK    0xF28E42
#define THEME_ACCENT_ORANGE_LIGHT   0x964C04
#define THEME_ACCENT_AMBER_DARK     0xCFA508
#define THEME_ACCENT_AMBER_LIGHT    0x7A6001

// ---------------------------------------------------------------------------
// Typography
// ---------------------------------------------------------------------------
// Font handles are provided by theme.c (theme_font()): custom faces from
// ui/theme/fonts/ for the first four and the icons, LVGL's built-in
// Montserrat for the rest.

typedef enum {
    THEME_FONT_HERO = 0,     // digits only - the big height readout
    THEME_FONT_NUM_LG,       // digits % - . / :  - tiles, ring
    THEME_FONT_NUM_MD,       // digits % - . / :  - preset card values
    THEME_FONT_LABEL_STRONG, // semibold text - preset names
    THEME_FONT_DISPLAY,
    THEME_FONT_TITLE,
    THEME_FONT_HEADING,
    THEME_FONT_BODY,
    THEME_FONT_LABEL,
    THEME_FONT_TINY,
    THEME_FONT_ICON,         // custom symbols, see THEME_SYMBOL_*
    THEME_FONT_ICON_LG,      // same symbols, settings tiles
    THEME_FONT__COUNT,
} theme_font_id_t;

// Pixel sizes (mirror from MD spec; the actual font may not match exactly,
// these are the design intent, not necessarily the rendered metric).
#define THEME_FONT_SIZE_HERO        96
#define THEME_FONT_SIZE_NUM_LG      28
#define THEME_FONT_SIZE_NUM_MD      22
#define THEME_FONT_SIZE_LABEL_STRONG 16
#define THEME_FONT_SIZE_DISPLAY     64
#define THEME_FONT_SIZE_TITLE       28
#define THEME_FONT_SIZE_HEADING     20
#define THEME_FONT_SIZE_BODY        16
#define THEME_FONT_SIZE_LABEL       14
#define THEME_FONT_SIZE_TINY        12
#define THEME_FONT_SIZE_ICON        22
#define THEME_FONT_SIZE_ICON_LG     28

// Symbols missing from LVGL's built-in set (FontAwesome 5 code points,
// UTF-8 encoded). THEME_FONT_ICON carries BULB, LOCK, EYE, EYE_SLASH;
// THEME_FONT_ICON_LG carries BULB and the settings-tile icons.
#define THEME_SYMBOL_BULB           "\xEF\x83\xAB"   // U+F0EB lightbulb
#define THEME_SYMBOL_COG            "\xEF\x80\x93"   // U+F013 cog
#define THEME_SYMBOL_SLIDERS        "\xEF\x87\x9E"   // U+F1DE sliders
#define THEME_SYMBOL_WIFI           "\xEF\x87\xAB"   // U+F1EB wifi
#define THEME_SYMBOL_UPDOWN         "\xEF\x8C\xB8"   // U+F338 arrows up/down
#define THEME_SYMBOL_PALETTE        "\xEF\x94\xBF"   // U+F53F palette
#define THEME_SYMBOL_LOCK           "\xEF\x80\xA3"   // U+F023 lock (secured network)
#define THEME_SYMBOL_EYE            "\xEF\x81\xAE"   // U+F06E eye (show password)
#define THEME_SYMBOL_EYE_SLASH      "\xEF\x81\xB0"   // U+F070 eye-slash (hide password)

// ---------------------------------------------------------------------------
// Light bar — colour temperature track. Physical colours (2700 K .. 6500 K),
// identical in both themes.
// ---------------------------------------------------------------------------

#define LIGHT_CCT_WARM              0xFFB25E
#define LIGHT_CCT_COOL              0xC9DCFF

// ---------------------------------------------------------------------------
// Spacing scale (8-pt grid)
// ---------------------------------------------------------------------------

#define SPACE_XS    4
#define SPACE_SM    8
#define SPACE_MD    16
#define SPACE_LG    24
#define SPACE_XL    32
#define SPACE_2XL   48

// ---------------------------------------------------------------------------
// Radius
// ---------------------------------------------------------------------------

#define RADIUS_SM       6
#define RADIUS_MD       10
#define RADIUS_LG       16
#define RADIUS_PILL     999

// ---------------------------------------------------------------------------
// Elevation (shadow). Tuple of (width, spread, offset_y, opacity).
// Apply via theme helper to avoid setting 4 props at every call site.
// ---------------------------------------------------------------------------

#define ELEVATION_NONE_W       0
#define ELEVATION_NONE_SPREAD  0
#define ELEVATION_NONE_OFFY    0
#define ELEVATION_NONE_OPA     0

#define ELEVATION_SM_W         8
#define ELEVATION_SM_SPREAD    0
#define ELEVATION_SM_OFFY      2
#define ELEVATION_SM_OPA       60

#define ELEVATION_MD_W         16
#define ELEVATION_MD_SPREAD    0
#define ELEVATION_MD_OFFY      4
#define ELEVATION_MD_OPA       80

// ---------------------------------------------------------------------------
// Motion
// ---------------------------------------------------------------------------

#define ANIM_FAST_MS    120
#define ANIM_NORMAL_MS  220
#define ANIM_SLOW_MS    400

// Theme public API. Components and screens read colors and fonts through this
// header, not through token macros directly. That makes runtime theme switching
// (light/dark) trivial — flip the mode, re-style the active screen.

#pragma once

#include "lvgl.h"
#include "theme_tokens.h"

// Initialize theme module with a starting mode. Call once before creating
// any UI objects.
void theme_init(theme_mode_t initial);

// Switch theme mode at runtime. Triggers a re-style of the active screen
// via theme_apply_to(lv_screen_active()).
void theme_set_mode(theme_mode_t mode);
theme_mode_t theme_get_mode(void);

// Toggle helper. Returns the new mode.
theme_mode_t theme_toggle(void);

// Selectable accents. theme_set_accents() restyles the active screen when
// something changed. theme_accent_labels() is a THEME_ACCENT__COUNT-long
// array of display names in enum order (for pickers).
void theme_set_accents(theme_accent_t primary, theme_accent_t secondary);
const char *const *theme_accent_labels(void);
// Shade of one accent for the active theme mode (for swatches and for
// per-item colours such as preset names).
lv_color_t theme_accent_color(theme_accent_t accent);

// Look up a color from the active palette. Always call this from component
// code — do NOT cache the result, as theme switching invalidates it.
lv_color_t theme_color(theme_color_id_t id);

// Look up a font handle. Tokens without a custom face map to LVGL's
// built-in Montserrat.
const lv_font_t *theme_font(theme_font_id_t id);

// Apply elevation preset to an object (handles shadow_width/spread/ofs_y/opa
// at once, plus picks the right shadow color for the active theme).
typedef enum {
    THEME_ELEVATION_NONE = 0,
    THEME_ELEVATION_SM,
    THEME_ELEVATION_MD,
} theme_elevation_t;
void theme_apply_elevation(lv_obj_t *obj, theme_elevation_t level);

// Recursively restyle a subtree. Components register a style refresh callback
// on themselves via theme_attach_refresh(); when the theme changes,
// theme_apply_to() walks the tree and invokes each.
typedef void (*theme_refresh_fn)(lv_obj_t *obj);
void theme_attach_refresh(lv_obj_t *obj, theme_refresh_fn fn);
void theme_apply_to(lv_obj_t *root);

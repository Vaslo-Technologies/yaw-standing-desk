// Single entry point for sim and firmware. Call after lvgl_init() + display
// + indev are set up. ui_init creates the initial screen on lv_screen_active().

#pragma once

#include "lvgl.h"
#include "state/ui_state.h"
#include "state/ui_events.h"
#include "theme/theme.h"

// Build the initial UI on the active screen. Idempotent: calling twice is a no-op
// (second call just refreshes the screen).
void ui_init(theme_mode_t initial_theme);

// Force a full rebuild of the active screen — useful for sim hotkeys that
// want to bounce to a known state.
void ui_rebuild_active_screen(void);

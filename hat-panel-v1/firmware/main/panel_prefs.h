// Panel-local settings in NVS.
//
// The UI keeps its look-and-feel and layout choices in ui_state (theme,
// home layout, accents, preset order and colours, units, control mode,
// gesture bindings, setup guide progress, light preferences). None of that
// is known to the driver, so the panel persists it here.
//
// Saving is observer-driven: any ui_state change that touches one of the
// persisted fields marks the snapshot dirty, and a low-priority task
// writes it a moment later. The UI does not have to remember to emit
// UI_EVENT_UI_PREFS_CHANGED for a field to be saved, and no flash write
// ever runs on the LVGL task.

#pragma once

#include <stdint.h>

#include "ui/theme/theme.h"

// Read the stored settings (or first-boot defaults) from NVS. Call once
// after nvs_flash_init(), before ui_init().
void panel_prefs_load(void);

// Palette for ui_init(), so the first frame already has the stored theme.
theme_mode_t panel_prefs_initial_theme(void);

// Push the loaded settings into ui_state and start watching for changes.
// Call after ui_init(), with the LVGL lock held.
void panel_prefs_apply_and_watch(void);

// Start the background writer task.
void panel_prefs_start_writer(void);

// HATBUS_LIGHT_PREF_* bits of the current light preferences.
uint8_t panel_prefs_light_flags(void);

// Deferred small-blob writes for other modules (standing tracker). The
// callback runs on the writer task roughly every half second and may
// write to NVS namespace "panel".
typedef void (*panel_prefs_flush_fn)(void);
void panel_prefs_set_extra_flush(panel_prefs_flush_fn fn);

#pragma once
#include "lvgl.h"

// Placeholder Settings screen — just a back button + title and a few rows
// for upcoming options. Real settings (control mode, theme, limits, calibration)
// go here once we have the design for them.
void scr_settings_create(lv_obj_t *parent);

// Reset to the category tiles. Call before scr_settings_create() when the
// user enters Settings from Home.
void scr_settings_show_root(void);

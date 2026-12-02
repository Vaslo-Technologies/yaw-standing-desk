// App bar for secondary screens: back arrow on the left, centred title.
//
// Same look as the Settings app bar. The back arrow calls nav_back().
// Returns the bar container so the caller can park one extra widget on the
// right side (e.g. a switch) with lv_obj_align(w, LV_ALIGN_RIGHT_MID, ...).

#pragma once

#include "lvgl.h"

#define CMP_APP_BAR_H   44

lv_obj_t *cmp_app_bar_create(lv_obj_t *parent, const char *title);

// Replace what the back arrow does (default: nav_back()). For screens with
// inner views where "back" first returns to the previous view.
void cmp_app_bar_set_back(lv_obj_t *bar, lv_event_cb_t cb);

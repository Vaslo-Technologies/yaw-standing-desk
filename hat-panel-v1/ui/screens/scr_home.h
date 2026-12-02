#pragma once
#include "lvgl.h"

// Builds the Home screen on `parent` (typically lv_screen_active()).
// `parent` is cleaned of existing children first.
void scr_home_create(lv_obj_t *parent);

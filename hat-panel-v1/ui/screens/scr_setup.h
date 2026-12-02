// Setup guide — walks the user through what a freshly installed desk still
// needs: endstop calibration, Wi-Fi pairing, soft limits. Every step can be
// done now or skipped.

#pragma once

#include <stdbool.h>
#include "lvgl.h"

// Choose which steps this run of the guide covers. Call right before
// nav_goto(NAV_SCREEN_SETUP).
//   include_skipped = false  only steps the user has not skipped before
//                            (automatic offer from Home)
//   include_skipped = true   every step that is still open
//                            (user asked for the guide: Home "Calibrate"
//                            button, Settings > System > Setup guide)
void scr_setup_begin(bool include_skipped);

// Run the guide for one step only (e.g. phone pairing from the Wi-Fi list).
void scr_setup_begin_step(uint8_t step);

void scr_setup_create(lv_obj_t *parent);

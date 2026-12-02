// Four-corner diagnostic / calibration screen.
//
// Renders four numbered tiles in each corner of the LCD. main.c's
// custom_touch_read feeds each raw chip press into
// scr_calib_feed_raw_press(); after the user taps 1 -> 2 -> 3 -> 4 in
// order we hand the four captured raw points to the done callback so
// main.c can compute axis flags and switch to the real UI.
//
// Press capture is deliberately routed through the read callback
// instead of LVGL events, because indev-level LVGL events (a) require
// a target-object change to fire and (b) return (-1,-1) for the
// pointer location — both confirmed empirically.

#pragma once

#include <stdint.h>

#include "lvgl.h"

typedef void (*scr_calib_done_cb)(const uint16_t corners[4][2], void *user);

void scr_calib_show(scr_calib_done_cb cb, void *user);

// Call once per detected press onset. Silently ignored when the
// calibration screen is not currently active.
void scr_calib_feed_raw_press(uint16_t raw_x, uint16_t raw_y);

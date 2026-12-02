// Real height: tell the desk its true height in one or two measurements.
//
//   ┌ <  Real height                                1 / 2 ┐
//   │ ▲ │ Desk shows                                      │
//   │   │ 720 mm                                          │
//   │   │ Measure from the floor to the desk top          │
//   │ ▼ │ and enter it.          [ Enter measured height ]│
//
// Step 1 shifts the zero (one point is enough for that). Step 2 asks to move
// the desk at least 200 mm and measure again, which corrects the scale; it
// can be skipped with Finish. The left rail drives the desk (hold).
//
// The driver answers a point by re-syncing heights: success = the reported
// height lands on the entered value. Point count lives only while the screen
// is open; the driver keeps the newest two points.

#pragma once

#include "lvgl.h"

void scr_real_height_create(lv_obj_t *parent);

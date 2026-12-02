// Gestures screen (Settings > Controls > Gestures).
//
// App bar: back, title, segment [Ladder | Fixed].
//
// Ladder:
//   On the ladder            Not on the ladder
//   │ ● Stand   1100          [ Walk  1200 ]
//   │ - Desk now 900          [ Meeting 950 ]
//   │ ● Sit      780
// Rungs are always sorted by height (otherwise "up" could drive down); hold a
// preset ~500 ms and drag it to the other column to add / remove it.
// 2 fingers up / down = next ladder preset above / below.
//
// Fixed:
//   2 fingers up      [ Stand          ]   tap -> action sheet
//   2 fingers down    [ Sit            ]
//   [Sit] [Stand] [Walk] ...                hold + drag a preset onto a row
//
// Only gestures the platform reports (gestures_supported) are listed.

#pragma once

#include "lvgl.h"

void scr_gestures_create(lv_obj_t *parent);

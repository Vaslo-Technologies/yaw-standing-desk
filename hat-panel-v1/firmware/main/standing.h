// Standing-time tracker for the home ring and the Today screen.
//
// Counts the minutes the desk spends at or above ui_state.stand_threshold_mm
// (and, when a presence sensor reports, only while somebody is there).
// The count restarts at local midnight, which the panel learns from the
// driver's clock frames; today's total survives a restart through NVS.
// Without a clock it simply counts since power-up.

#pragma once

#include <stdbool.h>
#include <stdint.h>

// Read the stored total and start the sampling timer. Call after ui_init()
// with the LVGL lock held.
void standing_start(void);

// Feed the driver's clock. `day` is the local day number from
// hatbus_clock_t. Call with the LVGL lock held.
void standing_on_clock(bool valid, uint16_t day);

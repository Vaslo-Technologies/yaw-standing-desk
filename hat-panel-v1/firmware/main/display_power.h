// Backlight brightness and screen-off.
//
//   ON  --idle for disp_timeout_s-->  DIM  --10 s more-->  OFF
//
// Any touch, and anything the user has to see (desk moving, a warning, a
// firmware update, pairing, the setup guide), brings the display back and
// restarts the countdown. While the backlight is OFF the first touch only
// wakes the display: it is withheld from LVGL until every finger has
// lifted, so a tap into the dark cannot trigger whatever happens to be
// under it. The two-finger swipe is detected outside LVGL and keeps
// working on a dark screen.

#pragma once

#include <stdbool.h>
#include <stdint.h>

// Take over the backlight pin (LEDC PWM) and switch it on at the default
// brightness. Call instead of a plain GPIO setup, before the LCD comes up.
void display_power_init(void);

// Start the idle state machine. Call after ui_init() with the LVGL lock held.
void display_power_start(void);

// Something happened that the user should see. Call with the LVGL lock held.
void display_power_wake(void);

// Touch filter, called from the indev read callback with the number of
// fingers currently down. Returns true when this touch must be hidden
// from LVGL (it only woke the display).
bool display_power_filter_touch(uint8_t fingers);

// Hold the display on while the firmware-update overlay is up.
void display_power_set_hold(bool hold);

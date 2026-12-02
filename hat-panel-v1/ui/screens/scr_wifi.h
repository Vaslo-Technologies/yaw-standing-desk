// Wi-Fi set-up on the display: network list, password, result.
//
// Opened from Settings > Network > Wi-Fi and from the setup guide's network
// step ("Choose network"). Back / success returns to whichever opened it.

#pragma once

#include "lvgl.h"
#include "../navigation.h"

// Remember where to return, ask the driver for a fresh list and show the
// screen. Call from an event callback (navigation is deferred by nav_goto's
// screen animation, the scan is just an event).
void scr_wifi_open(nav_screen_t return_to);

// Screen nav_back() returns to.
nav_screen_t scr_wifi_return_screen(void);

void scr_wifi_create(lv_obj_t *parent);

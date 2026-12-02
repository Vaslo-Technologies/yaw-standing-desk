// Tiny navigation helper — push/pop between named screens.
//
// The UI has a flat list of screens. nav_goto() destroys the current
// screen and builds the target. nav_back() returns to the "home" screen.
// More elaborate back stacks can come later.

#pragma once

#include "lvgl.h"

typedef enum {
    NAV_SCREEN_HOME = 0,
    NAV_SCREEN_SETTINGS,
    NAV_SCREEN_SOFT_LIMITS,
    NAV_SCREEN_LIGHT,
    NAV_SCREEN_TODAY,
    NAV_SCREEN_SETUP,
    NAV_SCREEN_WIFI,          // Wi-Fi list / password (from Settings or the guide)
    NAV_SCREEN_REAL_HEIGHT,   // two-step real height (Settings > Desk)
    NAV_SCREEN_GESTURES,      // Ladder / Fixed gestures (Settings > Controls)
    NAV_SCREEN__COUNT,
} nav_screen_t;

void nav_init(void);
void nav_goto(nav_screen_t target);
void nav_back(void);          // returns to NAV_SCREEN_HOME for now
nav_screen_t nav_current(void);

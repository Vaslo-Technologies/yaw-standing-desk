// Keyboard helpers shared by every dialog that uses lv_keyboard.

#pragma once

#include "lvgl.h"

// Make the two keys that end the dialog stand out on an lv_keyboard:
// OK (confirm / save) is filled with the success colour, the close-keyboard
// key (cancel) with the danger colour. Works for every keyboard mode; the
// colours follow the active theme at draw time.
void cmp_keyboard_highlight_actions(lv_obj_t *kb);

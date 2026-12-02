// Gesture actions: what a detected gesture does, and the ladder logic.
//
// The platform detects gestures (touch driver) and calls ui_gesture_fire();
// everything about what that means lives here so the simulator and the
// firmware behave the same.

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "ui_state.h"

// Ladder step, pure: the preset on the ladder nearest above (up) or below
// (down) `ref_mm`. A preset within LADDER_ON_TOL_MM of ref_mm counts as
// "standing on it", so it is skipped. Returns the slot, or -1 when nothing
// is further in that direction.
#define LADDER_ON_TOL_MM  10
int ui_ladder_pick(const uint16_t heights[UI_PRESET_COUNT],
                   const bool valid[UI_PRESET_COUNT], uint8_t ladder_mask,
                   uint16_t ref_mm, bool up);

// The action a gesture has right now (Ladder mode overrides 2 fingers).
uint8_t ui_gesture_action(ui_gesture_t g);

// Run a gesture's action. Call on the LVGL task (it emits UI events).
// A ladder swipe in the direction the desk is already travelling to a ladder
// preset moves the target one more step, like a lift.
void ui_gesture_fire(ui_gesture_t g);

// Short names for UI rows ("2 fingers up").
const char *ui_gesture_name(ui_gesture_t g);

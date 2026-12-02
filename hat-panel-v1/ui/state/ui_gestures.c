#include "ui_gestures.h"

#include <stddef.h>

#include "lvgl.h"
#include "ui_events.h"

int ui_ladder_pick(const uint16_t heights[UI_PRESET_COUNT],
                   const bool valid[UI_PRESET_COUNT], uint8_t ladder_mask,
                   uint16_t ref_mm, bool up)
{
    int best = -1;
    for (int i = 0; i < UI_PRESET_COUNT; i++) {
        if (!valid[i] || !(ladder_mask & (1u << i))) continue;
        const int h = heights[i];
        if (up) {
            if (h <= (int)ref_mm + LADDER_ON_TOL_MM) continue;
            if (best < 0 || h < heights[best]) best = i;
        } else {
            if (h >= (int)ref_mm - LADDER_ON_TOL_MM) continue;
            if (best < 0 || h > heights[best]) best = i;
        }
    }
    return best;
}

uint8_t ui_gesture_action(ui_gesture_t g)
{
    const ui_state_t *s = ui_state_get();
    if ((unsigned)g >= UI_GESTURE_MAX) return UI_GACT_NONE;
    if (s->gesture_mode == UI_GESTURE_MODE_LADDER) {
        if (g == UI_GESTURE_2F_UP)   return UI_GACT_LADDER_UP;
        if (g == UI_GESTURE_2F_DOWN) return UI_GACT_LADDER_DOWN;
    }
    return s->gesture_action[g];
}

// Target of the last ladder step, so a second swipe while the desk is still
// on its way continues from there instead of from the current height.
static int  s_ladder_slot = -1;
static bool s_ladder_up;

static void ladder_step(bool up)
{
    const ui_state_t *s = ui_state_get();
    uint16_t heights[UI_PRESET_COUNT];
    bool     valid[UI_PRESET_COUNT];
    for (int i = 0; i < UI_PRESET_COUNT; i++) {
        heights[i] = s->presets[i].height_mm;
        valid[i]   = s->presets[i].valid;
    }
    const bool moving = s->motor != UI_MOTOR_IDLE;
    uint16_t ref = s->height_mm;
    if (moving && s_ladder_slot >= 0 && s_ladder_up == up && valid[s_ladder_slot]) {
        ref = heights[s_ladder_slot];
    }
    const int slot = ui_ladder_pick(heights, valid, s->ladder_mask, ref, up);
    if (slot < 0) {
        // While moving, the current target already is the last rung.
        if (!moving) ui_state_publish_notice(up ? "Top of the ladder" : "Bottom of the ladder");
        return;
    }
    s_ladder_slot = slot;
    s_ladder_up   = up;
    ui_event_goto_preset((uint8_t)slot);
}

void ui_gesture_fire(ui_gesture_t g)
{
    const ui_state_t *s = ui_state_get();
    // Moves need a synced, calibrated desk (same rule as preset taps).
    const bool live = s->driver_synced && s->calibrated;
    const uint8_t a = ui_gesture_action(g);
    if (a == UI_GACT_LADDER_UP || a == UI_GACT_LADDER_DOWN) {
        if (live) ladder_step(a == UI_GACT_LADDER_UP);
    } else if (UI_GACT_IS_PRESET(a)) {
        const uint8_t slot = UI_GACT_SLOT(a);
        if (live && slot < UI_PRESET_COUNT && s->presets[slot].valid) {
            s_ladder_slot = -1;
            ui_event_goto_preset(slot);
        }
    } else if (a == UI_GACT_LIGHT_TOGGLE) {
        ui_event_light_toggle();
    }
}

const char *ui_gesture_name(ui_gesture_t g)
{
    switch (g) {
        case UI_GESTURE_2F_UP:      return "2 fingers up";
        case UI_GESTURE_2F_DOWN:    return "2 fingers down";
        case UI_GESTURE_3F_UP:      return "3 fingers up";
        case UI_GESTURE_3F_DOWN:    return "3 fingers down";
        case UI_GESTURE_DOUBLE_TAP: return "Double tap";
    }
    return "";
}

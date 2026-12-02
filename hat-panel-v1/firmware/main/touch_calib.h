// Runtime touch axis transform derived from a four-corner tap during boot.
// Each boot we recalibrate (no NVS) so the diagnostic stays visible and
// any wiring/mounting change shows up immediately.

#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool swap_xy;
    bool mirror_x;
    bool mirror_y;
} touch_calib_t;

// Apply the transform in-place. x_max / y_max are the LCD logical bounds
// in landscape (480 / 320).
void touch_calib_apply(uint16_t *x, uint16_t *y,
                       const touch_calib_t *c,
                       uint16_t x_max, uint16_t y_max);

// Derive flags from four raw chip taps captured in order
//   corners[0] = TL  corners[1] = TR  corners[2] = BR  corners[3] = BL
void touch_calib_compute(const uint16_t corners[4][2],
                         uint16_t lcd_w, uint16_t lcd_h,
                         touch_calib_t *out);

// NVS persistence. The first boot of a fresh chip has no saved calibration
// and the caller must run the four-corner screen. Subsequent boots load
// the saved flags and skip straight to the UI. Settings -> Calibration
// clears the stored value and triggers an esp_restart.
bool touch_calib_load(touch_calib_t *out);
void touch_calib_save(const touch_calib_t *c);
void touch_calib_clear(void);

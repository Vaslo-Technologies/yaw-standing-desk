// Full-screen "firmware update in progress" overlay.
//
// Lives on LVGL's top layer, above whatever screen the UI is showing, and
// swallows all touch input while visible: the desk must not be operated
// during an update of either board. Firmware-side on purpose (like
// scr_calib) - it is driven by transport state, not by ui_state.

#pragma once

#include <stdint.h>

// device: HATBUS_OTA_DEV_*, state: hatbus_ota_state_t, pct: 0..100.
// IDLE hides the overlay; OK and FAILED show a short result and then hide.
// Call with the LVGL lock held.
void scr_ota_update(uint8_t device, uint8_t state, uint8_t pct);

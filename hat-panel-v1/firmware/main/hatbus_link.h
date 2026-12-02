// HAT Bus link — panel side (ESP32-S3, UART to the driver's CTRL RJ45).
//
// RX task (CPU 0) decodes driver frames and publishes them into ui_state
// under lvgl_port_lock; TX side maps ui_events onto command frames and
// re-sends the MOVE keepalive every HATBUS_MOVE_KEEPALIVE_MS while a
// direction is held (the driver stops on its own if the keepalive dies —
// the protocol's dead-man rule).

#pragma once

#include "esp_err.h"
#include "ui/state/ui_events.h"

// Install the UART driver and start the link task. Call after ui_init().
esp_err_t hatbus_link_start(void);

// Transport half of the ui_event handler. Panel-local events
// (THEME_CHANGED, START_CALIBRATION) are ignored here — handle them in
// the caller before delegating.
void hatbus_link_send_event(const ui_event_t *evt);

// Panel log lines over HAT Bus, on request.
//
// The panel has no network of its own; its console is a UART that nobody
// watches once the desk is assembled. When the driver asks for it
// (HATBUS_LOG_CTRL), log lines at or above the requested severity are
// copied into a small buffer and sent to the driver as HATBUS_CMD_LOG
// frames, which the driver can publish on MQTT.
//
// Off by default and switched off again whenever the link drops. The
// local UART console is never affected.

#pragma once

#include <stddef.h>
#include <stdint.h>

// Install the log hook. Call once, early.
void panel_log_init(void);

// 0 = forwarding off; otherwise an esp_log_level_t (1 error .. 5 verbose):
// the least severe level that is still forwarded.
void panel_log_set_level(uint8_t level);

// Fetch one buffered line (no trailing newline, not NUL-terminated).
// Returns its length, 0 when nothing is waiting. Link task only.
size_t panel_log_pop(char *out, size_t max);

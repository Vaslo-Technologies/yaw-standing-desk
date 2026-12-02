// Panel firmware update over HAT Bus (receiver side).
//
// The driver downloads the panel image, checks it, and pushes it down the
// UART in HATBUS_OTA_DATA chunks. This module writes the chunks into the
// inactive OTA slot, verifies the SHA-256 announced in HATBUS_OTA_BEGIN,
// switches the boot slot and restarts.
//
// Rollback: a freshly updated image boots in "pending verify". It is only
// confirmed once the driver has answered HELLO, because a panel image that
// cannot talk to the driver can never receive another update. Without that
// answer the panel reboots into the previous image.
//
// Everything here runs on the HAT Bus link task.

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "hatbus_proto.h"

// Log the boot slot / image state and arm the rollback timer if this boot
// is a first boot after an update. Call once at startup.
void panel_ota_init(void);

// Driver answered HELLO: confirm a pending image.
// Returns true if it confirmed the image just now. That writes otadata to
// flash, and while flash is busy the UART ISR (not in IRAM) cannot run, so
// frames arriving meanwhile are lost: the caller must re-request the state.
bool panel_ota_link_up(void);

// Periodic housekeeping: stalled transfer, delayed restart, rollback
// deadline. Call from the link task loop.
void panel_ota_tick(int64_t now_ms);

// Handle HATBUS_OTA_BEGIN / DATA / END / ABORT. Fills *ack with the answer
// to send; always returns true for those four types, false otherwise.
bool panel_ota_handle_frame(const hatbus_frame_t *f, int64_t now_ms,
                            hatbus_ota_ack_t *ack);

// True while an image transfer is in progress or the panel is about to
// restart into the new image.
bool panel_ota_busy(void);

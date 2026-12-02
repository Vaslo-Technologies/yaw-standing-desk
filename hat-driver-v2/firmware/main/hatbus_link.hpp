// HAT Bus link — driver side (ESP32-P4, UART1 on the CTRL RJ45).
//
// Transport only: framing, virtual-button state with the MOVE dead-man,
// and a small FIFO of decoded "action" frames. All command *semantics*
// (goto, presets, limits) live in main.cpp, which polls this module from
// the 10 ms control loop — no extra task, no cross-task locking. Every TX
// helper must be called from the control loop task only; network tasks
// hand their data to the loop through hat::net (hat_net.hpp).

#pragma once

#include <cstddef>
#include <cstdint>
#include "esp_err.h"
#include "hatbus_proto.h"

namespace hatlink {

esp_err_t init(int uart_num, int tx_gpio, int rx_gpio);

// Drain the UART RX FIFO into the decoder. MOVE frames update the internal
// virtual-button state and are consumed here; every other frame is queued
// for fetch_command(). After >= 20 ms of line silence a half-received
// frame is dropped (hatbus_decoder_idle). Call once per control-loop
// iteration.
void poll(int64_t now_ms);

// Pop one pending action frame (HELLO, GOTO, SAVE, ... — never MOVE).
// UART frames first, then remote ones injected by hat_net (MQTT
// goto_preset / stop), so they pass the very same switch and safety
// checks. Returns false when both queues are empty.
bool fetch_command(hatbus_frame_t *out);

// True while the frame last returned by fetch_command() is a remote
// (MQTT) one. Its send_ack() goes back to hat_net, not to the UART.
bool command_is_remote(void);

// Virtual buttons. True while the panel holds the control AND the MOVE
// keepalive is fresh (dead-man not expired).
bool up_held(int64_t now_ms);
bool down_held(int64_t now_ms);

// Force-release the virtual buttons (used on STOP and on fault).
void clear_move(void);

// Milliseconds since the last valid frame of any type; large when the
// panel is gone. Returns INT64_MAX before the first frame.
int64_t ms_since_rx(int64_t now_ms);

// ---- TX helpers (each sends one frame; control loop only) ----
// send_status / send_limits / send_preset / send_light also copy the values into
// hat_net's MQTT state mirror (spinlock + event bit, never blocks).
void send_hello_rsp(uint16_t mech_min_mm, uint16_t mech_max_mm,
                    uint8_t fw_major, uint8_t fw_minor, const char *fw_version);
void send_status(const hatbus_status_t &st);
void send_limits(uint16_t soft_min_mm, uint16_t soft_max_mm);
void send_preset(uint8_t slot, bool valid, uint16_t height_mm, const char *label);
void send_light(const hatbus_light_t &l);   // EVT_LIGHT; also mirrored to MQTT
void send_limit_hit(uint8_t which);
void send_ack(uint8_t cmd_type, uint8_t cmd_seq, uint8_t status);
void send_net(const hatbus_net_t &n);
void send_clock(const hatbus_clock_t &c);
void send_pairing(bool active, const char *text);
void send_ota_status(const hatbus_ota_status_t &s);
// Pre-built frame (panel OTA BEGIN / DATA / END / ABORT).
void send_raw(uint8_t type, const void *payload, uint8_t len);

// Free bytes in the UART TX ring. Streaming senders check this so a
// uart_write_bytes() call never has to wait for the wire.
size_t tx_free(void);

// Line-quality counters (from the shared decoder).
uint32_t crc_errors(void);
uint32_t resyncs(void);   // half frames dropped after line silence

} // namespace hatlink

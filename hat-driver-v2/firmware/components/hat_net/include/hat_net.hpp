// hat_net — network side of the HAT driver: Wi-Fi through the on-module
// ESP32-C6 (esp_wifi_remote / ESP-Hosted), SoftAP pairing portal, SNTP
// clock, MQTT, OTA of the driver itself, and relay of panel firmware
// images over HAT Bus.
//
// Threading contract
// ------------------
// Everything network-related runs in hat_net's own tasks, pinned to CPU1.
// The motor control loop (app_main on CPU0) talks to hat_net ONLY through
// the functions declared below. None of them blocks: each is an atomic
// access, a copy of a few bytes under a spinlock, an event-group bit set,
// or a FreeRTOS queue operation with zero timeout. HAT Bus TX stays on the
// control loop: hat_net hands over data, the loop sends the frames.
//
// With nothing configured (empty NVS) the desk is fully usable: Wi-Fi
// stays idle, MQTT reports HATBUS_LINK_UNUSED, the clock reports invalid.

#pragma once

#include <cstddef>
#include <cstdint>
#include "hatbus_proto.h"

namespace hat::net {

// Spawn the network tasks and return immediately. Requires nvs_flash_init()
// to have run. Safe to call once; everything below is safe to call before
// start() (returns "nothing to do").
void start();

// ---------------------------------------------------------------------
// Control loop -> hat_net
// ---------------------------------------------------------------------

// Once per control-loop tick. `desk_moving` = any motor output non-zero,
// a goto running, leveling running or a direction held. `panel_link` =
// HAT Bus link alive. Feeds the health check that confirms a freshly
// OTA'd image, the reboot interlock and the panel update.
void control_tick(bool desk_moving, bool panel_link);

// Safety-halt hook: every bridge is off for good (the loop keeps ticking
// only to talk to the panel and MQTT). Lets a pending-verify image roll
// back without waiting for an interlock grant that can never come.
void notify_outputs_disabled();

// A fault stopped the desk: reason = hatbus_fault_reason_t, legs = bit i
// = leg i+1, detail = short text ("L3: TSD"). The last record is kept in
// NVS (survives the power-cycle a halt needs) and shown by the console
// `status` command and MQTT diag `last_fault`.
// EXCEPTION to the non-blocking rule: this commits NVS (tens of ms). Call
// it only on the fault paths, with the motors already stopped.
void record_fault(uint8_t reason, uint8_t legs, const char *detail);

// Panel HELLO arrived; fw_version is "" for a v1 HELLO.
void on_panel_hello(const char *fw_version);

// CMD_PAIRING from the panel (1 = open the provisioning AP, 0 = close).
void on_pairing_cmd(bool start);

// CMD_WIFI_SCAN from the panel: scan for networks (result via
// take_wifi_scan_page()).
void on_wifi_scan_cmd();

// CMD_WIFI_JOIN from the panel, already validated (NUL-terminated SSID of
// 1..32 bytes, password "" or 8..64 chars). Copied; never logged.
void on_wifi_join_cmd(const hatbus_wifi_join_t &req);

// CMD_OTA_ACK from the panel (panel firmware transfer).
void on_panel_ota_ack(const hatbus_ota_ack_t &ack);

// CMD_LOG from the panel: one log line (raw text). Copied into the remote
// log queue (spinlock-protected slot claim + memcpy), dropped when full or
// when MQTT is down.
void on_panel_log(const uint8_t *text, size_t len);

// CMD_SET_NAME: true when `name` is NUL-terminated within `cap` bytes, at
// most 32 bytes long and well-formed UTF-8 without control characters.
// Pure function, no locks.
bool valid_device_name(const char *name, size_t cap);
// CMD_SET_NAME from the panel, already validated. Copied; hat_net's MQTT
// task stores it (setting `name`), republishes meta / discovery and
// re-sends EVT_NET with the new name.
void on_set_name(const char *name);

// ---------------------------------------------------------------------
// Desk state mirror for MQTT (state topic). Copies under a spinlock plus
// an event-group bit; called from hatlink's TX helpers, so whatever the
// panel is told, MQTT sees too — also with no panel connected.
// ---------------------------------------------------------------------
void desk_status(const hatbus_status_t &st, uint32_t hatbus_crc_errors);
void desk_limits(uint16_t min_mm, uint16_t max_mm);
void desk_preset(uint8_t slot, bool valid, uint16_t height_mm, const char *label);
// Light type and state, as sent in EVT_LIGHT.
void desk_light(const hatbus_light_t &light);

// ---------------------------------------------------------------------
// Light type (setting `light_type`)
// ---------------------------------------------------------------------
// The stored setting as HATBUS_LIGHT_TYPE_* (atomic read). It changes from
// the USB console, MQTT or the panel; the control loop polls it and
// switches the light over when it differs from what it runs.
uint8_t light_type();
// CMD_SET_LIGHT_TYPE from the panel, already validated. hat_net's MQTT
// task stores the setting; light_type() then reports the new value.
void on_set_light_type(uint8_t type);

// ---------------------------------------------------------------------
// Remote (MQTT) motion commands
// ---------------------------------------------------------------------
// MQTT `goto_preset` / `stop` arrive as ordinary HAT Bus command frames
// (GOTO_PRESET / STOP), so the control loop applies them with exactly the
// panel's safety checks. hatlink::fetch_command() takes them after the
// UART ones (zero-timeout queue receive).
bool take_remote_command(hatbus_frame_t *out);
// The control loop's answer to a remote command (hatlink::send_ack routes
// it here instead of the UART). Zero-timeout queue send.
void remote_command_done(uint8_t cmd_type, uint8_t cmd_seq, uint8_t status);

// ---------------------------------------------------------------------
// Firmware-update motion interlock
// ---------------------------------------------------------------------
// An update (driver or panel) first REQUESTS the interlock and waits. The
// control loop GRANTS it only at a moment the desk is idle; from then on
// the loop refuses every motion command until the update releases it.
bool motion_lock_requested();
void set_motion_lock_granted(bool granted);
// True from the request until the update has finished (also before the
// grant): new motion-related requests such as PAIRING are refused.
bool update_in_progress();

// ---------------------------------------------------------------------
// hat_net -> panel (polled by the control loop, which sends the frames)
// ---------------------------------------------------------------------
// Each take_* returns true and fills *out when the value changed since the
// last call that returned true; with `force` (full sync) it always does.
bool take_net(hatbus_net_t *out, bool force);
bool take_clock(hatbus_clock_t *out, bool force);
// With `force` it reports only while the AP is up (the QR must survive a
// panel reconnect); a closed AP was already announced once.
bool take_pairing(bool *active, char *text, size_t text_len, bool force);
// Wi-Fi scan result for the panel, one EVT_WIFI_SCAN page per call (the
// loop sends at most one per tick). `len` = bytes to put on the wire.
// A new scan result restarts at page 0.
bool take_wifi_scan_page(hatbus_wifi_scan_t *out, uint8_t *len);
// Wi-Fi join state (EVT_WIFI_JOIN). `force` (full sync) always reports.
bool take_wifi_join(hatbus_wifi_join_state_t *out, bool force);
// OTA progress events in order (queue). One per call.
bool take_ota_status(hatbus_ota_status_t *out);
// Latest OTA status while an update is running (for full sync).
bool current_ota_status(hatbus_ota_status_t *out);

// HATBUS_LOG_CTRL value for the panel: the remote log level (1..4, as
// esp_log_level_t; MQTT action `log_level`) while MQTT is connected, 0
// (forwarding off) when logs are off (the default) or MQTT is down.
// True when it changed since the last call that returned true; `force`
// (full sync after every HELLO) always reports it.
bool take_log_ctrl(uint8_t *level, bool force);

// Next panel-firmware frame to put on the wire (OTA_BEGIN/DATA/END/ABORT).
struct BusFrame {
    uint8_t type;
    uint8_t len;
    uint8_t payload[HATBUS_MAX_PAYLOAD];
};
bool take_panel_frame(BusFrame *out);

} // namespace hat::net

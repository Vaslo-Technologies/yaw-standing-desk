// HAT Bus wire protocol — shared between the driver (ESP32-P4) and the
// panel (ESP32-S3). Single source of truth: both firmwares compile this
// component from shared/components/hatbus_proto.
//
// Physical layer: UART 115200 8N1 over the CTRL RJ45.
//   RJ45 pin 5 = driver TX (TX1, P4 GPIO4)  -> panel RX
//   RJ45 pin 4 = driver RX (RX1, P4 GPIO5)  <- panel TX
//
// Frame layout (all multi-byte fields little-endian):
//
//   [0]        SOF   = 0xAA
//   [1]        LEN   = payload length, 0..HATBUS_MAX_PAYLOAD
//   [2]        TYPE  = hatbus_type_t
//   [3]        SEQ   = sender-side wrapping counter (echoed in ACK)
//   [4..4+LEN) payload
//   [4+LEN]    CRC16 low byte  \  CRC16-CCITT-FALSE (poly 0x1021, init
//   [5+LEN]    CRC16 high byte /  0xFFFF) over bytes 1..3+LEN (LEN..payload)
//
// No EOF byte: the decoder re-syncs by scanning for SOF and the CRC
// rejects mid-stream garbage.
//
// Safety-critical rule — MOVE dead-man:
//   A manual MOVE(up/down) is only valid for HATBUS_MOVE_DEADMAN_MS.
//   The panel MUST re-send MOVE every HATBUS_MOVE_KEEPALIVE_MS while the
//   control is held. If the driver sees no refresh in time (panel crash,
//   cable pulled) it stops as if the button was released.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// v2 (2026-11): payload limit raised 32 -> 200 B, HELLO / RSP_HELLO carry
// firmware version strings, new network / clock / pairing / light / OTA
// messages. v1 frames are still valid v2 frames; the reverse is not true
// (a v1 decoder drops every frame with LEN > 32).
// 2026-12, still v2: EVT_LIGHT / CMD_SET_LIGHT grew (light type, second
// channel, field mask; the short form is still accepted) and
// CMD_SET_LIGHT_TYPE was added. A driver without them answers
// ERR_UNSUPPORTED and never sends EVT_LIGHT.
#define HATBUS_PROTO_VERSION      2

#define HATBUS_SOF                0xAA
#define HATBUS_MAX_PAYLOAD        200
#define HATBUS_FRAME_OVERHEAD     6                     // SOF,LEN,TYPE,SEQ,CRC16
#define HATBUS_MAX_FRAME          (HATBUS_MAX_PAYLOAD + HATBUS_FRAME_OVERHEAD)

#define HATBUS_BAUD               115200

// Timing contract (ms).
#define HATBUS_MOVE_KEEPALIVE_MS  100   // panel: re-send MOVE while held
#define HATBUS_MOVE_DEADMAN_MS    300   // driver: auto-stop without refresh
#define HATBUS_STATUS_MOVING_MS   100   // driver: status cadence in motion
#define HATBUS_STATUS_IDLE_MS     500   // driver: status cadence at rest (heartbeat)
#define HATBUS_LINK_TIMEOUT_MS    1500  // both: no frame for this long = link lost
#define HATBUS_HELLO_RETRY_MS     1000  // panel: HELLO retry while disconnected
#define HATBUS_PANEL_PING_MS      500   // panel: idle heartbeat cadence

#define HATBUS_PRESET_COUNT       8
#define HATBUS_LABEL_MAX          24    // includes NUL; mirrors YAW_LABEL_MAX_LEN
#define HATBUS_VERSION_MAX        32    // includes NUL; `git describe` string
#define HATBUS_PAIRING_MAX        96    // includes NUL; text for the pairing QR

// Device identity. The id is fixed:
// "hat-" + the last 3 MAC bytes in lowercase hex ("hat-3fa2c1"); it is also
// the DHCP hostname and the mDNS name (hat-3fa2c1.local). The name is the
// user's label for the desk (setting `name`); "" = unnamed, show the id.
#define HATBUS_DEV_ID_MAX         16    // includes NUL
#define HATBUS_DEV_NAME_MAX       33    // includes NUL; up to 32 bytes UTF-8

// Wi-Fi set-up from the panel (scan list + password typed on the display).
#define HATBUS_WIFI_SSID_MAX      33    // includes NUL (802.11: 32 bytes)
#define HATBUS_WIFI_PASS_MAX      65    // includes NUL (WPA2: 8..63 chars or 64 hex)
#define HATBUS_WIFI_SCAN_MAX      15    // networks reported per scan, strongest first
#define HATBUS_WIFI_AP_PER_PAGE   5     // networks per EVT_WIFI_SCAN frame

// Panel firmware update over the bus (driver -> panel).
#define HATBUS_OTA_CHUNK_MAX      192   // image bytes per OTA_DATA frame
#define HATBUS_OTA_ACK_TIMEOUT_MS 1000  // driver: re-send from the last ACKed
                                        // offset when no ACK arrives in time
#define HATBUS_OTA_IDLE_ABORT_MS  15000 // panel: abort a transfer that went quiet

// ---- Message types ----
typedef enum {
    // panel -> driver
    HATBUS_CMD_HELLO         = 0x01,  // hatbus_hello_t
    HATBUS_CMD_MOVE          = 0x02,  // hatbus_move_t (keepalive-refreshed)
    HATBUS_CMD_STOP          = 0x03,  // no payload; aborts manual + goto
    HATBUS_CMD_GOTO_PRESET   = 0x04,  // hatbus_slot_t
    HATBUS_CMD_SAVE_PRESET   = 0x05,  // hatbus_preset_t
    HATBUS_CMD_DELETE_PRESET = 0x06,  // hatbus_slot_t
    HATBUS_CMD_SET_LIMITS    = 0x07,  // hatbus_limits_t
    HATBUS_CMD_LIMITS_CONFIG = 0x08,  // hatbus_flag_t (1 enter, 0 exit)
    HATBUS_CMD_BYPASS_GRANT  = 0x09,  // hatbus_flag_t (1 upper, 0 lower)
    HATBUS_CMD_CALIBRATE     = 0x0A,  // no payload (driver homing; may NAK)
    HATBUS_CMD_GET_STATE     = 0x0B,  // no payload; driver re-sends full sync
    HATBUS_CMD_PING          = 0x0C,  // no payload; panel idle heartbeat —
                                      // feeds the driver's link watchdog
                                      // while no control is held (a silent
                                      // panel would otherwise read as
                                      // disconnected and abort a running
                                      // goto). Never ACKed.
    HATBUS_CMD_SET_REAL_HEIGHT = 0x0D, // hatbus_real_height_t — the user
                                      // measured the desk with a tape at the
                                      // CURRENT position; driver records
                                      // (encoder, mm) as a height reference
                                      // point. Two points at different
                                      // heights define the real offset AND
                                      // scale of the mm mapping. Requires
                                      // full endstop calibration + no motion.
    HATBUS_CMD_SET_LIGHT     = 0x0E,  // hatbus_light_t — requested light
                                      // state (the fields named in `set`);
                                      // driver applies it, ACKs and answers
                                      // with EVT_LIGHT (the authoritative
                                      // echo). ERR_UNSUPPORTED while the
                                      // light type is none.
    HATBUS_CMD_LIGHT_PREFS   = 0x0F,  // hatbus_flag_t, HATBUS_LIGHT_PREF_* bits.
                                      // Panel persists them and re-sends after
                                      // every RSP_HELLO.
    HATBUS_CMD_PAIRING       = 0x10,  // hatbus_flag_t (1 start, 0 stop) — open /
                                      // close the Wi-Fi provisioning access
                                      // point; driver answers with EVT_PAIRING
    HATBUS_CMD_OTA_ACK       = 0x11,  // hatbus_ota_ack_t — panel's answer to
                                      // OTA_BEGIN / OTA_DATA / OTA_END / OTA_ABORT.
                                      // Never ACKed itself.
    HATBUS_CMD_LOG           = 0x12,  // raw text, one log line, no NUL needed.
                                      // Only sent while enabled by LOG_CTRL.
                                      // Never ACKed.
    HATBUS_CMD_WIFI_SCAN     = 0x13,  // no payload — scan for networks; driver
                                      // ACKs, then answers with EVT_WIFI_SCAN
                                      // pages (a few seconds later)
    HATBUS_CMD_WIFI_JOIN     = 0x14,  // hatbus_wifi_join_t — join this network.
                                      // Driver ACKs, reports progress with
                                      // EVT_WIFI_JOIN and stores the credentials
                                      // only once the join succeeded. The
                                      // password is never logged or echoed.
    HATBUS_CMD_SET_NAME      = 0x15,  // hatbus_set_name_t — set the device's
                                      // human name (setting `name`; "" =
                                      // clear, the id is shown instead).
                                      // Driver ACKs OK (then re-sends EVT_NET
                                      // with the new name), ERR_BAD_ARG for an
                                      // unterminated / invalid name, ERR_BUSY
                                      // if it cannot store it right now.
                                      // Old drivers answer ERR_UNSUPPORTED.
    HATBUS_CMD_SET_LIGHT_TYPE = 0x16, // hatbus_flag_t (HATBUS_LIGHT_TYPE_*) —
                                      // what is wired to the light output
                                      // (setting `light_type`). Driver ACKs
                                      // OK, stores it, switches the light off
                                      // and sends EVT_LIGHT with the new type;
                                      // ERR_BAD_ARG for an unknown type.

    // driver -> panel
    HATBUS_RSP_HELLO         = 0x40,  // hatbus_hello_rsp_t (followed by full sync)
    HATBUS_EVT_STATUS        = 0x41,  // hatbus_status_t
    HATBUS_EVT_LIMITS        = 0x42,  // hatbus_limits_t
    HATBUS_EVT_PRESET        = 0x43,  // hatbus_preset_t (one per slot)
    HATBUS_EVT_LIMIT_HIT     = 0x44,  // hatbus_flag_t (HATBUS_LIMIT_HIT_*)
    HATBUS_RSP_ACK           = 0x45,  // hatbus_ack_t (also carries NAK errors)
    HATBUS_EVT_NET           = 0x46,  // hatbus_net_t — Wi-Fi / BT / MQTT state,
                                      // IP address, device id and name
    HATBUS_EVT_CLOCK         = 0x47,  // hatbus_clock_t — local wall-clock time
    HATBUS_EVT_PAIRING       = 0x48,  // hatbus_pairing_t (variable length)
    HATBUS_EVT_ENV           = 0x49,  // hatbus_env_t — temperature / CO2
    HATBUS_EVT_PRESENCE      = 0x4A,  // hatbus_presence_t — radar
    HATBUS_EVT_LIGHT         = 0x4B,  // hatbus_light_t — light type and actual
                                      // state; after SET_LIGHT, on every
                                      // change and in every full sync
    HATBUS_EVT_OTA_STATUS    = 0x4C,  // hatbus_ota_status_t — progress of a
                                      // firmware update of either board, for
                                      // the panel's progress display
    HATBUS_EVT_WIFI_SCAN     = 0x4D,  // hatbus_wifi_scan_t (variable length) —
                                      // one page of the scan result
    HATBUS_EVT_WIFI_JOIN     = 0x4E,  // hatbus_wifi_join_state_t — join progress;
                                      // also sent in every full sync (state
                                      // IDLE + the stored SSID)

    // driver -> panel: panel firmware image transfer. Each of these is
    // answered by CMD_OTA_ACK (not by RSP_ACK).
    HATBUS_OTA_BEGIN         = 0x50,  // hatbus_ota_begin_t
    HATBUS_OTA_DATA          = 0x51,  // hatbus_ota_data_hdr_t + image bytes
    HATBUS_OTA_END           = 0x52,  // no payload; panel verifies SHA-256,
                                      // switches the boot slot, ACKs, reboots
    HATBUS_OTA_ABORT         = 0x53,  // no payload; panel drops the transfer
    HATBUS_LOG_CTRL          = 0x54,  // hatbus_flag_t — 0 = panel log forwarding
                                      // off (default), else esp_log_level_t of
                                      // the least severe line to forward
} hatbus_type_t;

// Motor state on the wire. Values intentionally match the panel's
// ui_motor_state_t so the transport can pass them through 1:1.
typedef enum {
    HATBUS_MOTOR_IDLE        = 0,
    HATBUS_MOTOR_MOVING_UP   = 1,
    HATBUS_MOTOR_MOVING_DOWN = 2,
    HATBUS_MOTOR_FAULT       = 3,
    HATBUS_MOTOR_CALIBRATING = 4,
} hatbus_motor_state_t;

// hatbus_status_t.flags bits.
#define HATBUS_FLAG_CALIBRATED     (1u << 0)  // every leg has both endpoints
#define HATBUS_FLAG_LIMITS_SESSION (1u << 1)  // limits-config session active
#define HATBUS_FLAG_BYPASS_UP      (1u << 2)  // upper soft limit bypassed
#define HATBUS_FLAG_BYPASS_DOWN    (1u << 3)  // lower soft limit bypassed
#define HATBUS_FLAG_GOTO_ACTIVE    (1u << 4)  // preset motion in progress
#define HATBUS_FLAG_HREF_SET       (1u << 5)  // >=1 real-height reference point
#define HATBUS_FLAG_HREF_FULL      (1u << 6)  // 2 points — scale is corrected

// EVT_NET link states (match the panel's ui_link_t).
#define HATBUS_LINK_UNUSED  0   // transport not present in this build
#define HATBUS_LINK_DOWN    1
#define HATBUS_LINK_UP      2

// CMD_LIGHT_PREFS bits.
#define HATBUS_LIGHT_PREF_FADE      (1u << 0)  // ramp brightness on/off
#define HATBUS_LIGHT_PREF_SWAP_CCT  (1u << 1)  // warm / cool channels swapped
#define HATBUS_LIGHT_PREF_ZERO_OFF  (1u << 2)  // 0 % turns the light off

// hatbus_light_t.mode (match the panel's ui_light_mode_t). The driver
// lists the modes it can run in hatbus_light_t.modes; today only manual.
#define HATBUS_LIGHT_MODE_MANUAL    0
#define HATBUS_LIGHT_MODE_PRESENCE  1
#define HATBUS_LIGHT_MODE_CIRCADIAN 2

// hatbus_light_t.type / CMD_SET_LIGHT_TYPE: what is wired to the two light
// outputs (match the panel's ui_light_type_t).
#define HATBUS_LIGHT_TYPE_NONE      0   // nothing; the panel hides the light
#define HATBUS_LIGHT_TYPE_CCT       1   // tunable white: channel 1 cold, 2 warm
#define HATBUS_LIGHT_TYPE_DUAL      2   // two independent single-colour strips

// hatbus_light_t.set (CMD_SET_LIGHT): the fields to apply.
#define HATBUS_LIGHT_SET_ON          (1u << 0)  // on        (dual: channel 1)
#define HATBUS_LIGHT_SET_BRIGHTNESS  (1u << 1)  // brightness (dual: channel 1)
#define HATBUS_LIGHT_SET_CCT         (1u << 2)  // cct_k     (cct only)
#define HATBUS_LIGHT_SET_MODE        (1u << 3)  // mode
#define HATBUS_LIGHT_SET_ON2         (1u << 4)  // on2        (dual only)
#define HATBUS_LIGHT_SET_BRIGHTNESS2 (1u << 5)  // brightness2 (dual only)

// Colour temperature range of the tunable-white mix (K).
#define HATBUS_LIGHT_CCT_MIN_K      2700
#define HATBUS_LIGHT_CCT_MAX_K      6500

// hatbus_wifi_ap_t.auth.
#define HATBUS_WIFI_AUTH_OPEN        0  // no password
#define HATBUS_WIFI_AUTH_PSK         1  // WPA/WPA2/WPA3 personal: password
#define HATBUS_WIFI_AUTH_ENTERPRISE  2  // 802.1X — cannot be joined from the panel

// hatbus_wifi_scan_t.status.
#define HATBUS_WIFI_SCAN_OK      0
#define HATBUS_WIFI_SCAN_FAILED  1      // radio not up, pairing AP open, ...

// hatbus_wifi_join_state_t.state.
#define HATBUS_WIFI_JOIN_IDLE        0  // no join running; `ssid` = stored network
#define HATBUS_WIFI_JOIN_CONNECTING  1
#define HATBUS_WIFI_JOIN_OK          2  // got an IP; credentials saved
#define HATBUS_WIFI_JOIN_FAILED      3  // previous network restored; see `reason`

// hatbus_wifi_join_state_t.reason (FAILED only).
#define HATBUS_WIFI_FAIL_NONE        0
#define HATBUS_WIFI_FAIL_PASSWORD    1  // authentication / 4-way handshake failed
#define HATBUS_WIFI_FAIL_NOT_FOUND   2  // no access point with that SSID in range
#define HATBUS_WIFI_FAIL_TIMEOUT     3  // no association / no DHCP lease in time
#define HATBUS_WIFI_FAIL_OTHER       4  // unsupported security, radio error, ...

// hatbus_ota_status_t.device.
#define HATBUS_OTA_DEV_DRIVER  0
#define HATBUS_OTA_DEV_PANEL   1

// hatbus_ota_status_t.state — same set as the MQTT `ota/status` contract.
typedef enum {
    HATBUS_OTA_IDLE        = 0,
    HATBUS_OTA_DOWNLOADING = 1,
    HATBUS_OTA_VERIFYING   = 2,
    HATBUS_OTA_FLASHING    = 3,
    HATBUS_OTA_REBOOTING   = 4,
    HATBUS_OTA_OK          = 5,
    HATBUS_OTA_FAILED      = 6,
    HATBUS_OTA_ROLLED_BACK = 7,
} hatbus_ota_state_t;

// hatbus_ota_ack_t.status.
typedef enum {
    HATBUS_OTA_ACK_OK        = 0,  // accepted; continue at next_offset
    HATBUS_OTA_ACK_BAD_STATE = 1,  // DATA / END without a running transfer
    HATBUS_OTA_ACK_BAD_SIZE  = 2,  // image does not fit the update slot
    HATBUS_OTA_ACK_FLASH     = 3,  // flash erase / write failed
    HATBUS_OTA_ACK_SHA       = 4,  // SHA-256 of the received image is wrong
    HATBUS_OTA_ACK_IMAGE     = 5,  // image rejected by the bootloader checks
    HATBUS_OTA_ACK_SHORT     = 6,  // END before `size` bytes arrived
} hatbus_ota_ack_status_t;

// hatbus_move_t.dir values.
#define HATBUS_MOVE_STOP  0
#define HATBUS_MOVE_UP    1
#define HATBUS_MOVE_DOWN  2

// EVT_LIMIT_HIT payload values (match panel ui_limit_hit_t).
#define HATBUS_LIMIT_HIT_UPPER  1
#define HATBUS_LIMIT_HIT_LOWER  2

// RSP_ACK status codes. 0 = OK, anything else = command rejected.
typedef enum {
    HATBUS_OK                 = 0,
    HATBUS_ERR_BAD_SLOT       = 1,  // slot index out of range
    HATBUS_ERR_EMPTY_SLOT     = 2,  // goto/delete on an invalid slot
    HATBUS_ERR_NOT_CALIBRATED = 3,  // goto needs full calibration first
    HATBUS_ERR_OUT_OF_LIMITS  = 4,  // preset height outside soft limits
    HATBUS_ERR_BUSY           = 5,  // another motion is in progress
    HATBUS_ERR_UNSUPPORTED    = 6,  // command not implemented on this FW
    HATBUS_ERR_FAULT          = 7,  // driver is in a fault/halt state
    HATBUS_ERR_BAD_ARG        = 8,  // malformed payload / invalid values
} hatbus_status_code_t;

// ---- Payload structs (packed; memcpy directly to/from frame payload) ----

// HELLO and RSP_HELLO grew a version string in v2. Receivers must accept
// the short v1 form too: check `len` against the *_V1_LEN constants and
// treat a missing fw_version as "".
typedef struct __attribute__((packed)) {
    uint8_t proto_version;            // HATBUS_PROTO_VERSION
    char    fw_version[HATBUS_VERSION_MAX];  // panel firmware, NUL-terminated
} hatbus_hello_t;
#define HATBUS_HELLO_V1_LEN      1

typedef struct __attribute__((packed)) {
    uint8_t  proto_version;           // driver's protocol version
    uint8_t  fw_major;
    uint8_t  fw_minor;
    uint16_t mech_min_mm;             // mechanical travel envelope
    uint16_t mech_max_mm;
    char     fw_version[HATBUS_VERSION_MAX]; // driver firmware, NUL-terminated
} hatbus_hello_rsp_t;
#define HATBUS_HELLO_RSP_V1_LEN  7

typedef struct __attribute__((packed)) {
    uint8_t dir;                      // HATBUS_MOVE_*
} hatbus_move_t;

typedef struct __attribute__((packed)) {
    uint8_t slot;                     // 0..HATBUS_PRESET_COUNT-1
} hatbus_slot_t;

typedef struct __attribute__((packed)) {
    uint8_t value;                    // generic single-flag payload
} hatbus_flag_t;

typedef struct __attribute__((packed)) {
    uint16_t min_mm;
    uint16_t max_mm;
} hatbus_limits_t;

typedef struct __attribute__((packed)) {
    uint16_t measured_mm;             // tape-measured desk height right now
} hatbus_real_height_t;

typedef struct __attribute__((packed)) {
    uint8_t  slot;
    uint8_t  valid;                   // 0 = slot empty (delete/sync of empty)
    uint16_t height_mm;
    char     label[HATBUS_LABEL_MAX]; // UTF-8, NUL-terminated
} hatbus_preset_t;

// Why the desk refuses to move (hatbus_status_t.fault_reason, v2).
// Codes below HATBUS_FAULT_FIRST_HALT clear on their own (the driver
// resumes by itself); codes from HATBUS_FAULT_FIRST_HALT on keep every
// output off until the driver is power-cycled. Unknown codes: treat as a
// halt.
typedef enum {
    HATBUS_FAULT_NONE          = 0,
    HATBUS_FAULT_DUTY_REST     = 1,   // duty-cycle budget used up, motors resting
                                      // (cooldown_s = time until motion is allowed)
    HATBUS_FAULT_OVERHEAT      = 2,   // a motor driver chip reported OTW / TSD,
                                      // holding until it has cooled down
    HATBUS_FAULT_SUPPLY        = 3,   // supply sagged (UVLO / CPUV), holding
    HATBUS_FAULT_FIRST_HALT    = 4,
    HATBUS_FAULT_OVERCURRENT   = 4,   // OCP, possible short
    HATBUS_FAULT_RECURRING     = 5,   // supply faults kept coming back
    HATBUS_FAULT_CHIP_LOST     = 6,   // a motor driver chip stopped answering
    HATBUS_FAULT_LEGS_MISSING  = 7,   // not every leg came up at boot
} hatbus_fault_reason_t;

// EVT_STATUS grew in v2 (2026-11): fault_reason + cooldown_s appended.
// Receivers must accept the short v1 form (len == HATBUS_STATUS_V1_LEN):
// fault_reason = HATBUS_FAULT_NONE, cooldown_s = 0.
typedef struct __attribute__((packed)) {
    uint16_t height_mm;               // 0 while uncalibrated
    uint8_t  motor_state;             // hatbus_motor_state_t
    uint8_t  flags;                   // HATBUS_FLAG_*
    uint8_t  leg_mask;                // bit i = leg i+1 present and driven
    uint8_t  fault_mask;              // bit i = leg i+1 reporting a fault
    // --- v2 ---
    uint8_t  fault_reason;            // hatbus_fault_reason_t
    uint16_t cooldown_s;              // DUTY_REST / OVERHEAT: estimated seconds
                                      // until motion is allowed, 0 = unknown
} hatbus_status_t;
#define HATBUS_STATUS_V1_LEN     6

typedef struct __attribute__((packed)) {
    uint8_t cmd_type;                 // echoed hatbus_type_t of the command
    uint8_t cmd_seq;                  // echoed SEQ of the command frame
    uint8_t status;                   // hatbus_status_code_t
} hatbus_ack_t;

// EVT_NET grew in v2 (2026-11): the IP address and the device identity are
// appended after the v1 fields. Receivers must accept the short v1 form
// (len == HATBUS_NET_V1_LEN): ip4 = 0.0.0.0, dev_id = name = "". Senders
// always send the full struct. Sent on every change and in every full sync.
typedef struct __attribute__((packed)) {
    uint8_t wifi;                     // HATBUS_LINK_*
    uint8_t bt;                       // HATBUS_LINK_*
    uint8_t mqtt;                     // HATBUS_LINK_*
    int8_t  rssi_dbm;                 // Wi-Fi RSSI, 0 = unknown
    // --- v2 ---
    uint8_t ip4[4];                   // station IPv4, network order
                                      // (192.168.1.23 = {192,168,1,23});
                                      // 0.0.0.0 = no address
    char    dev_id[HATBUS_DEV_ID_MAX];    // "hat-3fa2c1", NUL-terminated;
                                          // also DHCP hostname + mDNS name
    char    name[HATBUS_DEV_NAME_MAX];    // UTF-8, NUL-terminated; "" = unnamed
} hatbus_net_t;
#define HATBUS_NET_V1_LEN        4

// CMD_SET_NAME payload. Always the full struct on the wire.
typedef struct __attribute__((packed)) {
    char name[HATBUS_DEV_NAME_MAX];   // UTF-8, NUL-terminated, 0..32 bytes;
                                      // "" = clear (unnamed, show the id)
} hatbus_set_name_t;

typedef struct __attribute__((packed)) {
    uint8_t  valid;                   // 0 = driver has no time (no SNTP yet)
    uint8_t  hour;                    // local time, 0..23
    uint8_t  minute;                  // 0..59
    uint16_t day;                     // local days since 1970-01-01; changes
                                      // at local midnight (daily counters)
} hatbus_clock_t;

typedef struct __attribute__((packed)) {
    char    ssid[HATBUS_WIFI_SSID_MAX];  // NUL-terminated; hidden networks omitted
    int8_t  rssi_dbm;
    uint8_t auth;                     // HATBUS_WIFI_AUTH_*
} hatbus_wifi_ap_t;

// Variable length on the wire: 4 + count * sizeof(hatbus_wifi_ap_t).
// Pages come in order 0..pages-1; page 0 starts a new result. pages = 0
// (with count = 0) is an empty result.
typedef struct __attribute__((packed)) {
    uint8_t          status;          // HATBUS_WIFI_SCAN_*
    uint8_t          page;
    uint8_t          pages;
    uint8_t          count;           // entries in this page
    hatbus_wifi_ap_t ap[HATBUS_WIFI_AP_PER_PAGE];
} hatbus_wifi_scan_t;
#define HATBUS_WIFI_SCAN_HDR_LEN  4

typedef struct __attribute__((packed)) {
    char ssid[HATBUS_WIFI_SSID_MAX];  // NUL-terminated, 1..32 bytes
    char pass[HATBUS_WIFI_PASS_MAX];  // NUL-terminated; "" for an open network
} hatbus_wifi_join_t;

typedef struct __attribute__((packed)) {
    uint8_t state;                    // HATBUS_WIFI_JOIN_*
    uint8_t reason;                   // HATBUS_WIFI_FAIL_*
    char    ssid[HATBUS_WIFI_SSID_MAX];  // network being joined / stored ("" = none)
} hatbus_wifi_join_state_t;

// Variable length on the wire: 1 + strlen(payload) + 1 bytes.
typedef struct __attribute__((packed)) {
    uint8_t active;                   // 1 = provisioning access point is up
    char    payload[HATBUS_PAIRING_MAX]; // QR text ("WIFI:T:...;S:...;;"), NUL-terminated
} hatbus_pairing_t;

typedef struct __attribute__((packed)) {
    uint8_t  valid;                   // 0 = no sensor
    int16_t  temp_c10;                // 0.1 degC
    uint16_t co2_ppm;
} hatbus_env_t;

typedef struct __attribute__((packed)) {
    uint8_t valid;                    // 0 = no sensor
    uint8_t present;
} hatbus_presence_t;

// EVT_LIGHT / CMD_SET_LIGHT. Grew in 2026-12: everything after `mode`.
//
// EVT_LIGHT (driver -> panel) always carries the full struct. A panel
// that never receives one (older driver) has no light: treat it as type
// none.
//
// CMD_SET_LIGHT (panel -> driver): the long form applies only the fields
// named in `set`, so one control never overwrites another. The driver
// still accepts the short form (len == HATBUS_LIGHT_V2_LEN) from an older
// panel: on, brightness and cct_k all apply, and with type dual on /
// brightness go to both channels.
//
// Brightness 0 in a command: off (LIGHT_PREF_ZERO_OFF) or the dimmest
// level; EVT_LIGHT always reports 1..100.
typedef struct __attribute__((packed)) {
    uint8_t  on;                      // cct: the light; dual: channel 1
    uint8_t  brightness;              // 0..100 %; cct: the light; dual: channel 1
    uint16_t cct_k;                   // HATBUS_LIGHT_CCT_MIN_K..MAX_K (cct only)
    uint8_t  mode;                    // HATBUS_LIGHT_MODE_*
    // --- 2026-12 ---
    uint8_t  type;                    // EVT: HATBUS_LIGHT_TYPE_*; CMD: ignored
    uint8_t  on2;                     // dual: channel 2
    uint8_t  brightness2;             // dual: channel 2, 0..100 %
    uint8_t  modes;                   // EVT: bit n = mode n is available
                                      // (bit 0, manual, always); CMD: ignored
    uint8_t  set;                     // CMD: HATBUS_LIGHT_SET_* bits; EVT: 0
} hatbus_light_t;
#define HATBUS_LIGHT_V2_LEN      5

typedef struct __attribute__((packed)) {
    uint8_t device;                   // HATBUS_OTA_DEV_*
    uint8_t state;                    // hatbus_ota_state_t
    uint8_t progress;                 // 0..100 %
} hatbus_ota_status_t;

typedef struct __attribute__((packed)) {
    uint32_t size;                    // image size in bytes
    uint8_t  sha256[32];              // of the whole image
    char     version[HATBUS_VERSION_MAX]; // NUL-terminated, for display / log
} hatbus_ota_begin_t;

// Followed by 1..HATBUS_OTA_CHUNK_MAX image bytes (frame LEN - 4).
typedef struct __attribute__((packed)) {
    uint32_t offset;                  // position of the first data byte
} hatbus_ota_data_hdr_t;

typedef struct __attribute__((packed)) {
    uint8_t  phase;                   // type of the frame being answered
                                      // (HATBUS_OTA_BEGIN / DATA / END / ABORT)
    uint8_t  status;                  // hatbus_ota_ack_status_t
    uint32_t next_offset;             // next image byte the panel expects
} hatbus_ota_ack_t;

// ---- Decoded frame ----
typedef struct {
    uint8_t type;
    uint8_t seq;
    uint8_t len;
    uint8_t payload[HATBUS_MAX_PAYLOAD];
} hatbus_frame_t;

// ---- Encoder ----
// Serializes one frame into buf. Returns the number of bytes written, or 0
// if bufsz is too small / len exceeds HATBUS_MAX_PAYLOAD. payload may be
// NULL when len == 0.
size_t hatbus_encode(uint8_t *buf, size_t bufsz,
                     uint8_t type, uint8_t seq,
                     const void *payload, uint8_t len);

// ---- Streaming decoder ----
// Feed received bytes one at a time; returns true when a complete frame
// with a valid CRC has been assembled into *out. Garbage and CRC failures
// are skipped silently (the decoder re-syncs on the next SOF); the
// crc_errors counter increments so the link layer can report line quality.
typedef struct {
    uint8_t  state;
    uint8_t  idx;
    uint8_t  len;
    uint8_t  raw[HATBUS_MAX_FRAME];
    uint32_t crc_errors;
    uint32_t frames_ok;
    uint32_t resyncs;                 // half frames dropped by decoder_idle()
} hatbus_decoder_t;

void hatbus_decoder_init(hatbus_decoder_t *d);
bool hatbus_decoder_feed(hatbus_decoder_t *d, uint8_t byte, hatbus_frame_t *out);

// Tell the decoder the line has been silent for a while (>= ~20 ms, i.e.
// far longer than any gap inside a frame — senders write a frame in one
// burst). A half-received frame is dropped and the decoder hunts for SOF
// again. Without this, a noise byte that looks like SOF followed by a
// large LEN would swallow up to HATBUS_MAX_FRAME bytes of real traffic —
// with 200-byte payloads that is seconds of MOVE keepalives.
void hatbus_decoder_idle(hatbus_decoder_t *d);

// CRC16-CCITT-FALSE (poly 0x1021, init 0xFFFF), exposed for tests.
uint16_t hatbus_crc16(const uint8_t *data, size_t len);

// Variable / large payloads must fit one frame.
#ifdef __cplusplus
static_assert(sizeof(hatbus_wifi_scan_t) <= HATBUS_MAX_PAYLOAD, "scan page too big");
static_assert(sizeof(hatbus_wifi_join_t) <= HATBUS_MAX_PAYLOAD, "join too big");
static_assert(sizeof(hatbus_net_t) <= HATBUS_MAX_PAYLOAD, "net too big");
static_assert(sizeof(hatbus_set_name_t) <= HATBUS_MAX_PAYLOAD, "set_name too big");
#else
_Static_assert(sizeof(hatbus_wifi_scan_t) <= HATBUS_MAX_PAYLOAD, "scan page too big");
_Static_assert(sizeof(hatbus_wifi_join_t) <= HATBUS_MAX_PAYLOAD, "join too big");
_Static_assert(sizeof(hatbus_net_t) <= HATBUS_MAX_PAYLOAD, "net too big");
_Static_assert(sizeof(hatbus_set_name_t) <= HATBUS_MAX_PAYLOAD, "set_name too big");
#endif

#ifdef __cplusplus
}
#endif

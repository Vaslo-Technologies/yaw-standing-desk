// Outbound events from UI to the transport layer.
//
// Components NEVER call HAT Bus UART / USB CDC directly. Instead they call
// ui_event_*() functions, which the platform layer wires up at startup via
// ui_event_set_handler(). In sim, the handler logs to stderr; on firmware,
// it builds and sends a command frame to the driver.

#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    UI_EVENT_BUTTON_UP_PRESSED = 1,
    UI_EVENT_BUTTON_UP_RELEASED,
    UI_EVENT_BUTTON_DOWN_PRESSED,
    UI_EVENT_BUTTON_DOWN_RELEASED,
    UI_EVENT_STOP,
    UI_EVENT_GOTO_PRESET,        // slot in payload.u8
    UI_EVENT_SAVE_PRESET,        // slot in payload.preset.slot, label/height filled
    UI_EVENT_DELETE_PRESET,      // slot in payload.u8
    UI_EVENT_SET_LIMITS,         // payload.limits
    UI_EVENT_START_CALIBRATION,
    UI_EVENT_THEME_CHANGED,      // payload.u8 = new mode (0=dark, 1=light)
    UI_EVENT_LIMITS_CONFIG_ENTER, // soft limits screen opened
    UI_EVENT_LIMITS_CONFIG_EXIT,  // soft limits screen closed
    UI_EVENT_BYPASS_GRANTED,      // user confirmed override; payload.u8 = 1 upper, 0 lower
    UI_EVENT_SET_REAL_HEIGHT,     // tape-measured height at current position;
                                  // payload.u16 = mm
    UI_EVENT_START_DESK_CALIBRATION, // driver forgets travel ends; user must
                                  // drive to both stops to recapture them
    UI_EVENT_SET_LIGHT,           // payload.light = requested light state
                                  // (the fields named in payload.light.set)
    UI_EVENT_SET_LIGHT_TYPE,      // payload.u8 = ui_light_type_t: what is wired
                                  // to the driver's light outputs (a driver
                                  // setting; it answers with the light state)
    UI_EVENT_PAIRING_START,       // open the Wi-Fi pairing access point
    UI_EVENT_PAIRING_STOP,        // close it again
    UI_EVENT_UI_PREFS_CHANGED,    // theme pref / home layout changed; platform
                                  // persists ui_state_get()->theme_pref etc.
    UI_EVENT_WIFI_SCAN,           // ask the driver for a network list
    UI_EVENT_WIFI_JOIN,           // payload.wifi = network + password to join
    UI_EVENT_SET_DEVICE_NAME,     // payload.name = new device name; "" = clear
                                  // (the driver stores it and echoes it back
                                  // in its net info)
} ui_event_id_t;

typedef struct {
    uint8_t  slot;
    uint16_t height_mm;
    char     label[24];
} ui_event_preset_t;

typedef struct {
    uint16_t min_mm;
    uint16_t max_mm;
} ui_event_limits_t;

// ui_event_light_t.set: the fields of the request that apply. The values
// are the HAT Bus ones (HATBUS_LIGHT_SET_*), so the transport passes them on.
#define UI_LIGHT_SET_ON           (1u << 0)   // on          (dual: light 1)
#define UI_LIGHT_SET_BRIGHTNESS   (1u << 1)   // brightness  (dual: light 1)
#define UI_LIGHT_SET_CCT          (1u << 2)   // cct_k
#define UI_LIGHT_SET_MODE         (1u << 3)   // mode
#define UI_LIGHT_SET_ON2          (1u << 4)   // on2         (dual: light 2)
#define UI_LIGHT_SET_BRIGHTNESS2  (1u << 5)   // brightness2 (dual: light 2)

typedef struct {
    uint8_t  set;          // UI_LIGHT_SET_* bits
    bool     on;
    uint8_t  brightness;   // 0..100 %
    uint16_t cct_k;        // 2700..6500 K
    uint8_t  mode;         // ui_light_mode_t
    bool     on2;
    uint8_t  brightness2;  // 0..100 %
} ui_event_light_t;

// Carries the Wi-Fi password from the keyboard to the transport and nowhere
// else: the handler sends it and the helper wipes the struct afterwards.
// Never log it.
typedef struct {
    char ssid[33];       // UI_WIFI_SSID_MAX
    char pass[65];       // UI_WIFI_PASS_MAX; "" for an open network
} ui_event_wifi_t;

typedef struct {
    ui_event_id_t id;
    union {
        uint8_t            u8;
        uint16_t           u16;
        ui_event_preset_t  preset;
        ui_event_limits_t  limits;
        ui_event_light_t   light;
        ui_event_wifi_t    wifi;
        char               name[33];   // UI_DEV_NAME_MAX, NUL-terminated
    } payload;
} ui_event_t;

typedef void (*ui_event_handler_fn)(const ui_event_t *evt, void *user);

void ui_event_set_handler(ui_event_handler_fn fn, void *user);
void ui_event_emit(const ui_event_t *evt);

// Convenience helpers — components call these instead of building event structs.
void ui_event_button_up(bool pressed);
void ui_event_button_down(bool pressed);
void ui_event_stop(void);
void ui_event_set_limits(uint16_t min_mm, uint16_t max_mm);
void ui_event_set_real_height(uint16_t measured_mm);
void ui_event_goto_preset(uint8_t slot);
void ui_event_save_preset(uint8_t slot, uint16_t height_mm, const char *label);
void ui_event_delete_preset(uint8_t slot);
void ui_event_start_calibration(void);
void ui_event_start_desk_calibration(void);
void ui_event_limits_config(bool entering);
void ui_event_bypass_granted(bool upper);
// Light. Requests only: the driver applies them and reports the result
// (ui_state_publish_light).
// One tunable-white light: on, brightness, colour temperature and mode.
void ui_event_set_light(bool on, uint8_t brightness, uint16_t cct_k, uint8_t mode);
// One of two separate strips (channel 0 or 1): on and brightness.
void ui_event_set_light_channel(uint8_t channel, bool on, uint8_t brightness);
// The bulb button / gesture: switch the light. With two strips: both off
// when either is on, else both on. Nothing without a light.
void ui_event_light_toggle(void);
// What is wired to the driver's light outputs (ui_light_type_t).
void ui_event_set_light_type(uint8_t type);
void ui_event_ui_prefs_changed(void);
void ui_event_pairing(bool start);
// Wi-Fi set-up from the display. ui_event_wifi_join() copies ssid/pass into
// the event, emits it and wipes the copy; the caller should clear its own
// text area (lv_textarea_set_text(ta, "")) right after.
void ui_event_wifi_scan(void);
void ui_event_wifi_join(const char *ssid, const char *pass);
// Device name (the driver's `name` setting), max 32 bytes; "" = unnamed.
void ui_event_set_device_name(const char *name);

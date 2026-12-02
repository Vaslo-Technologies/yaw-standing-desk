// Read-only mirror of YAW driver state, as seen by the panel UI.
//
// The panel does NOT own this data. The driver is authoritative. The panel's
// transport layer (HAT Bus UART, USB CDC, or sim stub) writes into this
// struct; UI components only read.
//
// All updates must come through ui_state_publish_*() so we can fan out
// invalidation events to interested screens.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define UI_PRESET_COUNT     8

// Touch gestures. The table is fixed-size so new gestures (3 fingers, double
// tap ...) need no UI change: the platform reports which ones it can detect
// (gestures_supported) and the Gestures screen lists only those.
#define UI_GESTURE_MAX      6
typedef enum {
    UI_GESTURE_2F_UP = 0,
    UI_GESTURE_2F_DOWN,
    UI_GESTURE_3F_UP,
    UI_GESTURE_3F_DOWN,
    UI_GESTURE_DOUBLE_TAP,
} ui_gesture_t;

// What a gesture does, one byte (stored as-is in panel NVS).
#define UI_GACT_NONE          0x00
#define UI_GACT_LADDER_UP     0x01   // next ladder preset above
#define UI_GACT_LADDER_DOWN   0x02   // next ladder preset below
#define UI_GACT_LIGHT_TOGGLE  0x03
#define UI_GACT_PRESET        0x10   // | slot: drive to that preset
#define UI_GACT_IS_PRESET(a)  (((a) & 0xF0) == UI_GACT_PRESET)
#define UI_GACT_SLOT(a)       ((uint8_t)((a) & 0x0F))

typedef enum {
    UI_GESTURE_MODE_LADDER = 0,   // 2 fingers up / down = next preset on the ladder
    UI_GESTURE_MODE_FIXED,        // every gesture = its own action
} ui_gesture_mode_t;
#define UI_PRESET_LABEL_MAX 24

// Mirror of a preset slot in the driver's NVS config store (the driver
// owns the data; the panel only mirrors it over HAT Bus).
typedef struct {
    bool     valid;
    uint16_t height_mm;
    char     label[UI_PRESET_LABEL_MAX];
} ui_preset_t;

typedef enum {
    UI_MOTOR_IDLE = 0,
    UI_MOTOR_MOVING_UP,
    UI_MOTOR_MOVING_DOWN,
    UI_MOTOR_FAULT,
    UI_MOTOR_CALIBRATING,
} ui_motor_state_t;

// Why the driver refuses to move. Values match hatbus_fault_reason_t 1:1
// (the transport passes them through). Below UI_FAULT_FIRST_HALT the
// driver resumes by itself; from it on it needs a power-cycle.
typedef enum {
    UI_FAULT_NONE = 0,
    UI_FAULT_DUTY_REST,       // duty-cycle budget used up, motors resting
    UI_FAULT_OVERHEAT,        // motor driver chip too hot, cooling down
    UI_FAULT_SUPPLY,          // supply sagged, waiting for it to recover
    UI_FAULT_OVERCURRENT,     // halt: possible short
    UI_FAULT_RECURRING,       // halt: supply faults kept coming back
    UI_FAULT_CHIP_LOST,       // halt: a motor driver chip stopped answering
    UI_FAULT_LEGS_MISSING,    // halt: not every leg came up at boot
} ui_fault_t;
#define UI_FAULT_FIRST_HALT UI_FAULT_OVERCURRENT

// Panel-local UI preferences. These are NOT mirrored from the driver — they
// live in panel's own NVS. Listed here so screens can read them via the same
// state API.
typedef enum {
    UI_CONTROL_SHIFTER = 0,  // Tesla-style spring-back drag rail (default)
    UI_CONTROL_BUTTONS = 1,  // Classic Up/Down hold-to-move buttons
} ui_control_mode_t;

// Display units. Internal storage is always millimetres; this is purely a
// presentation toggle. Conversion + rounding lives in ui_units_format_value.
typedef enum {
    UI_UNITS_MM = 0,   // default — drivers, NVS, and the wire protocol all use mm
    UI_UNITS_CM = 1,
    UI_UNITS_IN = 2,
    UI_UNITS_FT = 3,
} ui_units_t;

// Connectivity indicators in the home top bar. UNUSED hides the icon
// entirely, so the bar only shows the transports this build really uses.
typedef enum {
    UI_LINK_UNUSED = 0,
    UI_LINK_DOWN   = 1,
    UI_LINK_UP     = 2,
} ui_link_t;

// Theme preference (panel-local). AUTO follows `ambient_dark`, which the
// platform publishes from the ambient light sensor or a day/night schedule.
typedef enum {
    UI_THEME_PREF_DARK  = 0,
    UI_THEME_PREF_LIGHT = 1,
    UI_THEME_PREF_AUTO  = 2,
} ui_theme_pref_t;

// Home screen layout variant (panel-local).
typedef enum {
    UI_HOME_LAYOUT_RING  = 0,   // standing-goal ring next to the height
    UI_HOME_LAYOUT_TILES = 1,   // two info tiles next to the height
} ui_home_layout_t;

// Preset card text alignment (panel-local). Still an open design question —
// kept switchable so both can be compared on the real display.
typedef enum {
    UI_CARD_ALIGN_LEFT   = 0,
    UI_CARD_ALIGN_CENTER = 1,
} ui_card_align_t;

// Colour of a preset's name on its card (panel-local, picked by the user in
// the rename dialog). 0 = default (plain text colour); 1..N = theme_accent_t
// + 1, i.e. one of the contrast-checked accent pairs.
#define UI_PRESET_COLOR_DEFAULT  0
#define UI_PRESET_COLOR_COUNT    7    // default + THEME_ACCENT__COUNT

typedef enum {
    UI_LIGHT_MODE_MANUAL    = 0,
    UI_LIGHT_MODE_PRESENCE  = 1,
    UI_LIGHT_MODE_CIRCADIAN = 2,
} ui_light_mode_t;

// What is wired to the driver's two light outputs (a driver setting).
typedef enum {
    UI_LIGHT_TYPE_NONE = 0,   // nothing: the light controls are hidden
    UI_LIGHT_TYPE_CCT  = 1,   // one tunable-white strip (brightness + colour temperature)
    UI_LIGHT_TYPE_DUAL = 2,   // two separate strips, each with its own brightness
} ui_light_type_t;

// Light state as the driver reports it (ui_state_publish_light).
typedef struct {
    ui_light_type_t type;
    bool            on;            // cct: the light; dual: light 1
    uint8_t         brightness;    // 1..100 %; cct: the light; dual: light 1
    uint16_t        cct_k;         // 2700..6500 K (cct)
    ui_light_mode_t mode;
    bool            on2;           // dual: light 2
    uint8_t         brightness2;   // dual: light 2
    uint8_t         modes;         // bit n = ui_light_mode_t n is available
} ui_light_t;

// Setup guide steps — bits for ui_state.setup_todo / setup_skipped.
#define UI_SETUP_CALIBRATION  (1u << 0)  // open while !calibrated (never in setup_todo)
#define UI_SETUP_NETWORK      (1u << 1)
#define UI_SETUP_LIMITS       (1u << 2)

#define UI_PAIRING_PAYLOAD_MAX 96
#define UI_FW_VERSION_MAX      32

// Wi-Fi set-up from the display. Sizes mirror the
// HAT Bus limits (hatbus_proto.h) so the transport copies 1:1.
#define UI_WIFI_SSID_MAX       33      // includes NUL
#define UI_WIFI_PASS_MAX       65      // includes NUL; only ever in a ui_event
#define UI_WIFI_SCAN_MAX       15

// Device identity. The id ("hat-3fa2c1") is fixed and is
// also the mDNS name (hat-3fa2c1.local); the name is the user's label, ""
// = unnamed (show the id). Sizes mirror HATBUS_DEV_ID_MAX / _NAME_MAX.
#define UI_DEV_ID_MAX          16      // includes NUL
#define UI_DEV_NAME_MAX        33      // includes NUL; 32 bytes UTF-8

typedef enum {
    UI_WIFI_SCAN_IDLE = 0,     // never scanned / list cleared
    UI_WIFI_SCAN_BUSY,         // scan requested, waiting for the list
    UI_WIFI_SCAN_DONE,         // wifi_aps / wifi_ap_count valid (may be 0)
    UI_WIFI_SCAN_FAILED,       // driver could not scan (radio down, busy, timeout)
} ui_wifi_scan_t;

typedef enum {
    UI_WIFI_SEC_OPEN = 0,      // no password
    UI_WIFI_SEC_PSK,           // password
    UI_WIFI_SEC_ENTERPRISE,    // 802.1X — cannot be joined from the panel
} ui_wifi_sec_t;

typedef struct {
    char          ssid[UI_WIFI_SSID_MAX];
    int8_t        rssi_dbm;    // e.g. -45 strong, -80 weak
    ui_wifi_sec_t sec;
} ui_wifi_ap_t;

typedef enum {
    UI_WIFI_JOIN_IDLE = 0,     // nothing running; wifi_ssid = stored network
    UI_WIFI_JOIN_CONNECTING,
    UI_WIFI_JOIN_OK,           // connected, credentials saved by the driver
    UI_WIFI_JOIN_FAILED,       // see wifi_join_fail; previous network restored
} ui_wifi_join_t;

typedef enum {
    UI_WIFI_FAIL_NONE = 0,
    UI_WIFI_FAIL_PASSWORD,     // "Wrong password"
    UI_WIFI_FAIL_NOT_FOUND,    // network not in range
    UI_WIFI_FAIL_TIMEOUT,      // no answer / no IP address in time
    UI_WIFI_FAIL_OTHER,
} ui_wifi_fail_t;

typedef struct {
    uint16_t         height_mm;          // current actual height
    uint16_t         soft_min_mm;        // soft limit lower
    uint16_t         soft_max_mm;        // soft limit upper
    ui_motor_state_t motor;
    ui_preset_t      presets[UI_PRESET_COUNT];
    bool             driver_connected;   // false = no recent status frame
    // First complete state from the driver (height, calibration, presets,
    // limits) has arrived since boot / since the link came back. Until then
    // nothing derived from driver data is trustworthy: Home shows calm
    // placeholders, never "Not calibrated".
    bool             driver_synced;
    bool             driver_ever_synced; // values on screen are real (last known)
    uint32_t         driver_unsynced_ms; // lv_tick when driver_synced last went false
    // Driver reports full endstop calibration (every leg knows both its
    // travel ends). Until true the driver can't run preset moves and the
    // reported height is an estimate.
    bool             calibrated;
    // Driver fault / rest state (UI_STATE_FIELD_MOTOR). fault_legs: bit i
    // = leg i+1 involved. cooldown_s: estimated wait, 0 = unknown.
    ui_fault_t       fault;
    uint8_t          fault_legs;
    uint16_t         cooldown_s;
    ui_control_mode_t control_mode;      // panel-local pref, see above
    ui_units_t        units;             // panel-local display unit
    // Panel-local display order. preset_order[i] = slot id rendered at row
    // position i. Always a permutation of 0..UI_PRESET_COUNT-1. Invalid
    // slots stay in the permutation but are skipped during render. Driver
    // never sees this — reordering is purely a panel-side mapping.
    uint8_t           preset_order[UI_PRESET_COUNT];
    // Panel-local name colour per slot, see UI_PRESET_COLOR_*. Reset to
    // default when the slot's preset is deleted.
    uint8_t           preset_color[UI_PRESET_COUNT];
    // Gestures (UI_STATE_FIELD_GESTURES). In LADDER mode 2 fingers up /
    // down always mean ladder up / down; gesture_action[] keeps the Fixed
    // table (and serves the other gestures in both modes).
    ui_gesture_mode_t gesture_mode;
    uint8_t           ladder_mask;                     // bit = preset slot
    uint8_t           gesture_action[UI_GESTURE_MAX];  // UI_GACT_*
    uint8_t           gestures_supported;              // bit = ui_gesture_t
    // Short transient message on Home ("Top of the ladder"), STATUS field.
    char              notice[32];
    uint32_t          notice_tick;                     // lv_tick when set
    // Mechanical envelope — the hard stops the desk can never pass.
    // Sandbox seeds these with placeholder values; once the HAT Bus
    // driver protocol is wired in the driver will publish the real
    // travel range and overwrite these on first status frame.
    uint16_t          mech_min_mm;
    uint16_t          mech_max_mm;
    // Sticky flag raised by the firmware motion model when an arrow
    // drive gets stuck at a soft limit during limits-config mode and
    // the bypass for that direction hasn't been granted yet.
    // scr_soft_limits clears it back to NONE after the user dismisses
    // the prompt either way.
    enum {
        UI_LIMIT_HIT_NONE  = 0,
        UI_LIMIT_HIT_UPPER = 1,
        UI_LIMIT_HIT_LOWER = 2,
    }                 limits_hit;

    // --- Status bar (UI_STATE_FIELD_STATUS) ---------------------------
    ui_link_t         net_wifi;
    ui_link_t         net_bt;
    ui_link_t         net_mqtt;
    uint8_t           net_ip4[4];        // station IPv4; 0.0.0.0 = none / unknown
    char              dev_id[UI_DEV_ID_MAX];     // "hat-3fa2c1"; "" = unknown
    char              dev_name[UI_DEV_NAME_MAX]; // user's name; "" = unnamed
    bool              presence_valid;    // false = no presence sensor, dot hidden
    bool              presence;          // radar: somebody is at the desk
    bool              env_valid;         // false hides the env readout
    int16_t           temp_c10;          // temperature in 0.1 degC
    uint16_t          co2_ppm;
    bool              clock_valid;       // false hides the clock
    uint8_t           clock_h;
    uint8_t           clock_m;

    // --- Standing tracker (UI_STATE_FIELD_STANDING) -------------------
    uint16_t          stand_today_min;   // minutes spent standing today
    uint16_t          stand_goal_min;    // daily goal; 0 hides the ring
    uint16_t          stand_threshold_mm;// height >= this counts as standing

    // --- Panel-local look & feel (UI_STATE_FIELD_UI_PREFS) ------------
    ui_theme_pref_t   theme_pref;
    bool              ambient_dark;      // input for UI_THEME_PREF_AUTO
    ui_home_layout_t  home_layout;
    uint8_t           accent_primary;    // theme_accent_t
    uint8_t           accent_secondary;  // theme_accent_t
    ui_card_align_t   card_align;

    // --- Setup guide (UI_STATE_FIELD_SETUP) --------------------------
    uint8_t           setup_todo;        // NETWORK / LIMITS never configured (panel-local)
    uint8_t           setup_skipped;     // steps the user skipped: not offered again
    bool              pairing_active;    // platform runs its Wi-Fi pairing access point
    char              pairing_payload[UI_PAIRING_PAYLOAD_MAX];  // text for the QR code

    // --- Wi-Fi set-up from the display (UI_STATE_FIELD_SETUP) ----------
    // The password is NOT here: it goes straight from the keyboard into
    // ui_event_wifi_join() and is stored only by the driver.
    ui_wifi_scan_t    wifi_scan;
    uint8_t           wifi_ap_count;
    ui_wifi_ap_t      wifi_aps[UI_WIFI_SCAN_MAX];   // strongest first
    ui_wifi_join_t    wifi_join;
    ui_wifi_fail_t    wifi_join_fail;
    char              wifi_ssid[UI_WIFI_SSID_MAX];  // stored network, or the one
                                                    // being joined; "" = none

    // --- Light (UI_STATE_FIELD_LIGHT) ----------------------------------
    // UI_LIGHT_TYPE_NONE until the driver reports a light (a driver without
    // the light output never does).
    ui_light_type_t   light_type;
    bool              light_on;          // cct: the light; dual: light 1
    uint8_t           light_brightness;  // 0..100 %
    uint16_t          light_cct_k;       // 2700..6500 K
    ui_light_mode_t   light_mode;
    bool              light2_on;         // dual: light 2
    uint8_t           light2_brightness; // 0..100 %
    uint8_t           light_modes;       // bit n = mode n is available (bit 0 = manual)
    // Light preferences (panel settings, persisted by the platform):
    bool              light_fade;      // ramp brightness on/off instead of switching
    bool              light_swap_cct;  // warm and cool channels wired the other way round
    bool              light_zero_off;  // slider at 0 % turns the light off (else holds minimum)

    // --- Display backlight (UI_STATE_FIELD_UI_PREFS) -------------------
    uint8_t           disp_brightness;   // 10..100 %, panel setting
    uint16_t          disp_timeout_s;    // screen off after this idle time; 0 = never
    bool              disp_auto;         // follow the ambient light sensor
    bool              ambient_sensor;    // platform has an ambient light sensor
    bool              disp_awake;        // backlight is on (platform publishes, UI reads)

    // --- Firmware versions (System -> About) ---------------------------
    // Empty until the platform publishes them. No change event: the About
    // rows are built when the page opens.
    char              fw_panel[UI_FW_VERSION_MAX];
    char              fw_driver[UI_FW_VERSION_MAX];
} ui_state_t;

typedef uint8_t ui_limit_hit_t;

// Snapshot accessor. Returns pointer to module-internal storage; valid until
// next publish call. UI code may dereference fields directly.
const ui_state_t *ui_state_get(void);

// Initialize with zeroed/defaults. Call once at boot.
void ui_state_init(void);

// Bulk replace (e.g. on first sync after boot, or after config import).
void ui_state_publish_full(const ui_state_t *s);

// Granular updates from transport. Each call may fire change events.
void ui_state_publish_height(uint16_t height_mm);
void ui_state_publish_motor(ui_motor_state_t state);
void ui_state_publish_limits(uint16_t min_mm, uint16_t max_mm);
// Mechanical travel envelope reported by the driver (HELLO response).
void ui_state_publish_mech(uint16_t min_mm, uint16_t max_mm);
void ui_state_publish_preset(uint8_t slot, const ui_preset_t *p);
void ui_state_publish_connected(bool connected);   // false also clears driver_synced
// Platform: the first full snapshot after (re)connect has been applied.
// Fires UI_STATE_FIELD_CONN.
void ui_state_publish_driver_synced(bool synced);
// Milliseconds since the link has been without a synced driver; 0 when synced.
uint32_t ui_state_unsynced_for_ms(void);
void ui_state_publish_calibrated(bool calibrated);
// Driver fault / rest state; notifies UI_STATE_FIELD_MOTOR on change.
void ui_state_publish_fault(ui_fault_t fault, uint8_t legs, uint16_t cooldown_s);
void ui_state_publish_control_mode(ui_control_mode_t mode);
void ui_state_publish_units(ui_units_t units);
// Bulk overwrite of the display-order permutation. Caller is responsible for
// passing a valid permutation; the function memcmp-dedupes so harmless
// no-ops don't spam observers.
void ui_state_publish_preset_order(const uint8_t order[UI_PRESET_COUNT]);
// Panel-local gesture settings (UI_STATE_FIELD_GESTURES).
void ui_state_publish_gestures(ui_gesture_mode_t mode, uint8_t ladder_mask,
                               const uint8_t actions[UI_GESTURE_MAX]);
// Platform: which gestures the touch hardware can detect (bit = ui_gesture_t).
void ui_state_publish_gestures_supported(uint8_t mask);
// Transient Home message; shown for a couple of seconds (UI_STATE_FIELD_STATUS).
void ui_state_publish_notice(const char *text);
// Firmware -> UI signal: an arrow drive got stuck at a soft limit while
// limits-config mode is active and the bypass for that direction hasn't
// been granted. Pass UI_LIMIT_HIT_NONE to clear.
void ui_state_publish_limits_hit(ui_limit_hit_t which);

// Status bar inputs. Each publisher dedupes, so calling them on every
// transport frame is fine.
void ui_state_publish_net(ui_link_t wifi, ui_link_t bt, ui_link_t mqtt);
// IP address and identity from the driver (UI_STATE_FIELD_STATUS). ip4 NULL
// = 0.0.0.0, id / name NULL = "". Pass all-empty when the driver is gone.
void ui_state_publish_net_info(const uint8_t ip4[4], const char *id, const char *name);
void ui_state_publish_presence(bool valid, bool present);
void ui_state_publish_env(bool valid, int16_t temp_c10, uint16_t co2_ppm);
void ui_state_publish_clock(bool valid, uint8_t h, uint8_t m);
void ui_state_publish_standing(uint16_t today_min, uint16_t goal_min);
void ui_state_publish_theme_pref(ui_theme_pref_t pref);
void ui_state_publish_ambient_dark(bool dark);
void ui_state_publish_home_layout(ui_home_layout_t layout);
void ui_state_publish_accents(uint8_t primary, uint8_t secondary);
void ui_state_publish_card_align(ui_card_align_t align);
void ui_state_publish_light_prefs(bool fade, bool swap_cct, bool zero_off);
// Fires UI_STATE_FIELD_PRESETS so the card row restyles in place.
void ui_state_publish_preset_color(uint8_t slot, uint8_t color);
// Setup guide. `todo` / `skipped` are panel-local and persisted by the
// platform; pairing is reported by the platform while its access point runs.
void ui_state_publish_setup(uint8_t todo, uint8_t skipped);
void ui_state_publish_pairing(bool active, const char *payload);
// Wi-Fi set-up from the display. All fire UI_STATE_FIELD_SETUP.
void ui_state_publish_wifi_scan(ui_wifi_scan_t st, const ui_wifi_ap_t *aps, uint8_t count);
void ui_state_publish_wifi_join(ui_wifi_join_t st, ui_wifi_fail_t fail, const char *ssid);
// Steps that are still open (drives the badges), and the subset the guide
// may offer on its own (open, not skipped, and possible right now).
uint8_t ui_state_setup_open(void);
uint8_t ui_state_setup_to_offer(void);
void ui_state_publish_light(const ui_light_t *light);
// True while any light is on (dual: either strip).
bool ui_state_light_any_on(void);

// Display backlight. The first is the user's setting (persisted by the
// platform, applied at once so a slider previews live); the other two are
// platform facts.
void ui_state_publish_display_prefs(uint8_t brightness, uint16_t timeout_s,
                                    bool auto_brightness);
void ui_state_publish_ambient_sensor(bool present);
void ui_state_publish_disp_awake(bool awake);

// Firmware version strings for the About rows. NULL or "" = unknown.
void ui_state_publish_versions(const char *panel, const char *driver);

// Display formatting. Internal heights are mm; these convert + render.
//
//   ui_units_suffix       — "mm", "cm", "in", "ft" (always non-NULL)
//   ui_units_format_value — write the numeric value as text into `buf`,
//                           rounded per unit (cm: 1 decimal, in: 1, ft: 2, mm: 0)
//
// Integer math throughout so this is safe on ESP-IDF builds that ship with
// newlib-nano (which omits %f from printf).
const char *ui_units_suffix(ui_units_t units);
void        ui_units_format_value(char *buf, size_t bufsz,
                                  uint16_t mm, ui_units_t units);

// Convert between internal mm and the smallest displayable step of the
// current unit. "minor" is:
//   mm -> mm           (1 minor = 1 mm)
//   cm -> tenths of cm (1 minor = 1 mm)
//   in -> tenths of in (1 minor = 2.54 mm, rounded)
//   ft -> hundredths of ft (1 minor = 3.048 mm, rounded)
// Used by step-button UI so a "+0.1 in" tap moves by exactly one
// display-digit, regardless of the mm rounding.
int      ui_units_to_minor(uint16_t mm, ui_units_t units);
uint16_t ui_units_from_minor(int minor, ui_units_t units);

// Change subscription. Components register interest in a field; the
// callback fires when that field changes.
typedef enum {
    UI_STATE_FIELD_HEIGHT = 1 << 0,
    UI_STATE_FIELD_MOTOR  = 1 << 1,
    UI_STATE_FIELD_LIMITS = 1 << 2,
    UI_STATE_FIELD_PRESETS = 1 << 3,
    UI_STATE_FIELD_CONN   = 1 << 4,
    UI_STATE_FIELD_CONTROL_MODE = 1 << 5,
    UI_STATE_FIELD_UNITS  = 1 << 6,
    UI_STATE_FIELD_PRESET_ORDER = 1 << 7,
    UI_STATE_FIELD_GESTURES = 1 << 8,
    UI_STATE_FIELD_LIMITS_HIT = 1 << 9,
    UI_STATE_FIELD_CALIB  = 1 << 10,
    UI_STATE_FIELD_STATUS   = 1 << 11,  // net (+ IP / id / name) / presence / env / clock
    UI_STATE_FIELD_STANDING = 1 << 12,
    UI_STATE_FIELD_UI_PREFS = 1 << 13,  // theme pref, ambient, home layout, accents
    UI_STATE_FIELD_LIGHT    = 1 << 14,
    UI_STATE_FIELD_SETUP    = 1 << 15,  // setup guide flags, pairing
    UI_STATE_FIELD_ANY    = 0xFFFF,
} ui_state_field_t;

typedef void (*ui_state_observer_fn)(ui_state_field_t changed, void *user);
void ui_state_subscribe(ui_state_field_t mask, ui_state_observer_fn fn, void *user);
void ui_state_unsubscribe(ui_state_observer_fn fn, void *user);

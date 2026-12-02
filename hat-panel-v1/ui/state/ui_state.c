#include "ui_state.h"
#include <stdio.h>
#include <string.h>
#include "lvgl.h"   // for lv_malloc/free

#define MAX_OBSERVERS 16

typedef struct {
    ui_state_field_t      mask;
    ui_state_observer_fn  fn;
    void                 *user;
} observer_t;

static ui_state_t  s_state;
static observer_t  s_obs[MAX_OBSERVERS];

void ui_state_init(void)
{
    memset(&s_state, 0, sizeof(s_state));
    memset(s_obs, 0, sizeof(s_obs));
    s_state.height_mm = 720;
    s_state.soft_min_mm = 600;
    s_state.soft_max_mm = 1250;
    s_state.motor = UI_MOTOR_IDLE;
    s_state.driver_connected = false;
    s_state.control_mode = UI_CONTROL_SHIFTER;  // default — Tesla shifter style
    s_state.units = UI_UNITS_MM;                // default — driver/wire format
    // Identity permutation: display position == slot id.
    for (uint8_t i = 0; i < UI_PRESET_COUNT; i++) s_state.preset_order[i] = i;
    // Gestures: Ladder over Stand (slot 0) + Sit (slot 1); the Fixed table
    // starts with the old bindings (up = Stand, down = Sit).
    s_state.gesture_mode = UI_GESTURE_MODE_LADDER;
    s_state.ladder_mask  = (1u << 0) | (1u << 1);
    s_state.gesture_action[UI_GESTURE_2F_UP]   = UI_GACT_PRESET | 0;
    s_state.gesture_action[UI_GESTURE_2F_DOWN] = UI_GACT_PRESET | 1;
    s_state.gestures_supported = (1u << UI_GESTURE_2F_UP) | (1u << UI_GESTURE_2F_DOWN);
    // Mechanical envelope placeholder — driver will replace.
    s_state.mech_min_mm = 400;
    s_state.mech_max_mm = 1400;
    // Standing tracker + look & feel defaults. Status-bar inputs stay
    // zeroed (= every icon hidden) until the platform publishes them.
    s_state.stand_goal_min     = 180;
    s_state.stand_threshold_mm = 950;
    s_state.accent_primary     = 0;   // THEME_ACCENT_BLUE
    s_state.accent_secondary   = 4;   // THEME_ACCENT_ORANGE
    s_state.theme_pref         = UI_THEME_PREF_DARK;
    s_state.home_layout        = UI_HOME_LAYOUT_RING;
    s_state.light_type         = UI_LIGHT_TYPE_NONE;
    s_state.light_brightness   = 70;
    s_state.light2_brightness  = 70;
    s_state.light_modes        = 1u << UI_LIGHT_MODE_MANUAL;
    s_state.light_cct_k        = 4000;
    s_state.light_mode         = UI_LIGHT_MODE_MANUAL;
    s_state.light_fade         = true;
    s_state.light_zero_off     = true;
    s_state.disp_brightness    = 80;
    s_state.disp_timeout_s     = 300;
    s_state.disp_awake         = true;
}

const ui_state_t *ui_state_get(void)
{
    return &s_state;
}

static void notify(ui_state_field_t changed)
{
    for (int i = 0; i < MAX_OBSERVERS; i++) {
        if (s_obs[i].fn && (s_obs[i].mask & changed)) {
            s_obs[i].fn(changed, s_obs[i].user);
        }
    }
}

void ui_state_publish_full(const ui_state_t *s)
{
    if (!s) return;
    s_state = *s;
    notify(UI_STATE_FIELD_ANY);
}

void ui_state_publish_height(uint16_t height_mm)
{
    if (s_state.height_mm == height_mm) return;
    s_state.height_mm = height_mm;
    notify(UI_STATE_FIELD_HEIGHT);
}

void ui_state_publish_motor(ui_motor_state_t state)
{
    if (s_state.motor == state) return;
    s_state.motor = state;
    notify(UI_STATE_FIELD_MOTOR);
}

void ui_state_publish_limits(uint16_t min_mm, uint16_t max_mm)
{
    if (s_state.soft_min_mm == min_mm && s_state.soft_max_mm == max_mm) return;
    s_state.soft_min_mm = min_mm;
    s_state.soft_max_mm = max_mm;
    notify(UI_STATE_FIELD_LIMITS);
}

void ui_state_publish_mech(uint16_t min_mm, uint16_t max_mm)
{
    if (s_state.mech_min_mm == min_mm && s_state.mech_max_mm == max_mm) return;
    s_state.mech_min_mm = min_mm;
    s_state.mech_max_mm = max_mm;
    notify(UI_STATE_FIELD_LIMITS);
}

void ui_state_publish_preset(uint8_t slot, const ui_preset_t *p)
{
    if (slot >= UI_PRESET_COUNT || !p) return;
    s_state.presets[slot] = *p;
    // A deleted preset takes its colour with it.
    if (!p->valid) s_state.preset_color[slot] = UI_PRESET_COLOR_DEFAULT;
    notify(UI_STATE_FIELD_PRESETS);
}

void ui_state_publish_connected(bool connected)
{
    if (s_state.driver_connected == connected) return;
    s_state.driver_connected = connected;
    if (!connected && s_state.driver_synced) {
        s_state.driver_synced      = false;
        s_state.driver_unsynced_ms = lv_tick_get();
    }
    notify(UI_STATE_FIELD_CONN);
}

void ui_state_publish_driver_synced(bool synced)
{
    if (s_state.driver_synced == synced) return;
    s_state.driver_synced = synced;
    if (synced) s_state.driver_ever_synced = true;
    else        s_state.driver_unsynced_ms = lv_tick_get();
    notify(UI_STATE_FIELD_CONN);
}

uint32_t ui_state_unsynced_for_ms(void)
{
    return s_state.driver_synced ? 0 : lv_tick_elaps(s_state.driver_unsynced_ms);
}

void ui_state_publish_calibrated(bool calibrated)
{
    if (s_state.calibrated == calibrated) return;
    s_state.calibrated = calibrated;
    // Once calibrated, a skipped calibration is history: if the calibration
    // is ever lost again (firmware update), the guide may offer it again.
    if (calibrated) s_state.setup_skipped &= (uint8_t)~UI_SETUP_CALIBRATION;
    notify(UI_STATE_FIELD_CALIB);
}

void ui_state_publish_fault(ui_fault_t fault, uint8_t legs, uint16_t cooldown_s)
{
    if (s_state.fault == fault && s_state.fault_legs == legs &&
        s_state.cooldown_s == cooldown_s) return;
    s_state.fault      = fault;
    s_state.fault_legs = legs;
    s_state.cooldown_s = cooldown_s;
    notify(UI_STATE_FIELD_MOTOR);
}

void ui_state_publish_control_mode(ui_control_mode_t mode)
{
    if (s_state.control_mode == mode) return;
    s_state.control_mode = mode;
    notify(UI_STATE_FIELD_CONTROL_MODE);
}

void ui_state_publish_units(ui_units_t units)
{
    if (s_state.units == units) return;
    s_state.units = units;
    notify(UI_STATE_FIELD_UNITS);
}

void ui_state_publish_preset_order(const uint8_t order[UI_PRESET_COUNT])
{
    if (!order) return;
    if (memcmp(s_state.preset_order, order, UI_PRESET_COUNT) == 0) return;
    memcpy(s_state.preset_order, order, UI_PRESET_COUNT);
    notify(UI_STATE_FIELD_PRESET_ORDER);
}

void ui_state_publish_gestures(ui_gesture_mode_t mode, uint8_t ladder_mask,
                               const uint8_t actions[UI_GESTURE_MAX])
{
    if (s_state.gesture_mode == mode && s_state.ladder_mask == ladder_mask &&
        memcmp(s_state.gesture_action, actions, UI_GESTURE_MAX) == 0) return;
    s_state.gesture_mode = mode;
    s_state.ladder_mask  = ladder_mask;
    memcpy(s_state.gesture_action, actions, UI_GESTURE_MAX);
    notify(UI_STATE_FIELD_GESTURES);
}

void ui_state_publish_gestures_supported(uint8_t mask)
{
    if (s_state.gestures_supported == mask) return;
    s_state.gestures_supported = mask;
    notify(UI_STATE_FIELD_GESTURES);
}

void ui_state_publish_notice(const char *text)
{
    snprintf(s_state.notice, sizeof(s_state.notice), "%s", text ? text : "");
    s_state.notice_tick = lv_tick_get();
    notify(UI_STATE_FIELD_STATUS);
}

void ui_state_publish_limits_hit(ui_limit_hit_t which)
{
    if (s_state.limits_hit == which) return;
    s_state.limits_hit = which;
    notify(UI_STATE_FIELD_LIMITS_HIT);
}

void ui_state_publish_net(ui_link_t wifi, ui_link_t bt, ui_link_t mqtt)
{
    if (s_state.net_wifi == wifi && s_state.net_bt == bt &&
        s_state.net_mqtt == mqtt) return;
    s_state.net_wifi = wifi;
    s_state.net_bt   = bt;
    s_state.net_mqtt = mqtt;
    // Wi-Fi up = the network step is done, however it got there.
    ui_state_field_t changed = UI_STATE_FIELD_STATUS;
    if (wifi == UI_LINK_UP && (s_state.setup_todo & UI_SETUP_NETWORK)) {
        s_state.setup_todo &= (uint8_t)~UI_SETUP_NETWORK;
        changed |= UI_STATE_FIELD_SETUP;
    }
    notify(changed);
}

void ui_state_publish_net_info(const uint8_t ip4[4], const char *id, const char *name)
{
    static const uint8_t none[4] = { 0, 0, 0, 0 };
    if (!ip4)  ip4  = none;
    if (!id)   id   = "";
    if (!name) name = "";
    if (memcmp(s_state.net_ip4, ip4, sizeof(s_state.net_ip4)) == 0 &&
        strncmp(s_state.dev_id, id, sizeof(s_state.dev_id) - 1) == 0 &&
        strncmp(s_state.dev_name, name, sizeof(s_state.dev_name) - 1) == 0) return;
    memcpy(s_state.net_ip4, ip4, sizeof(s_state.net_ip4));
    snprintf(s_state.dev_id, sizeof(s_state.dev_id), "%s", id);
    snprintf(s_state.dev_name, sizeof(s_state.dev_name), "%s", name);
    notify(UI_STATE_FIELD_STATUS);
}

void ui_state_publish_presence(bool valid, bool present)
{
    if (s_state.presence_valid == valid && s_state.presence == present) return;
    s_state.presence_valid = valid;
    s_state.presence       = present;
    notify(UI_STATE_FIELD_STATUS);
}

void ui_state_publish_env(bool valid, int16_t temp_c10, uint16_t co2_ppm)
{
    if (s_state.env_valid == valid && s_state.temp_c10 == temp_c10 &&
        s_state.co2_ppm == co2_ppm) return;
    s_state.env_valid = valid;
    s_state.temp_c10  = temp_c10;
    s_state.co2_ppm   = co2_ppm;
    notify(UI_STATE_FIELD_STATUS);
}

void ui_state_publish_clock(bool valid, uint8_t h, uint8_t m)
{
    if (s_state.clock_valid == valid && s_state.clock_h == h &&
        s_state.clock_m == m) return;
    s_state.clock_valid = valid;
    s_state.clock_h     = h;
    s_state.clock_m     = m;
    notify(UI_STATE_FIELD_STATUS);
}

void ui_state_publish_standing(uint16_t today_min, uint16_t goal_min)
{
    if (s_state.stand_today_min == today_min &&
        s_state.stand_goal_min == goal_min) return;
    s_state.stand_today_min = today_min;
    s_state.stand_goal_min  = goal_min;
    notify(UI_STATE_FIELD_STANDING);
}

void ui_state_publish_theme_pref(ui_theme_pref_t pref)
{
    if (s_state.theme_pref == pref) return;
    s_state.theme_pref = pref;
    notify(UI_STATE_FIELD_UI_PREFS);
}

void ui_state_publish_ambient_dark(bool dark)
{
    if (s_state.ambient_dark == dark) return;
    s_state.ambient_dark = dark;
    notify(UI_STATE_FIELD_UI_PREFS);
}

void ui_state_publish_home_layout(ui_home_layout_t layout)
{
    if (s_state.home_layout == layout) return;
    s_state.home_layout = layout;
    notify(UI_STATE_FIELD_UI_PREFS);
}

void ui_state_publish_accents(uint8_t primary, uint8_t secondary)
{
    if (s_state.accent_primary == primary &&
        s_state.accent_secondary == secondary) return;
    s_state.accent_primary   = primary;
    s_state.accent_secondary = secondary;
    notify(UI_STATE_FIELD_UI_PREFS);
}

void ui_state_publish_light_prefs(bool fade, bool swap_cct, bool zero_off)
{
    if (s_state.light_fade == fade && s_state.light_swap_cct == swap_cct &&
        s_state.light_zero_off == zero_off) return;
    s_state.light_fade     = fade;
    s_state.light_swap_cct = swap_cct;
    s_state.light_zero_off = zero_off;
    notify(UI_STATE_FIELD_UI_PREFS);
}

void ui_state_publish_card_align(ui_card_align_t align)
{
    if (s_state.card_align == align) return;
    s_state.card_align = align;
    notify(UI_STATE_FIELD_UI_PREFS);
}

void ui_state_publish_preset_color(uint8_t slot, uint8_t color)
{
    if (slot >= UI_PRESET_COUNT) return;
    if (color >= UI_PRESET_COLOR_COUNT) color = UI_PRESET_COLOR_DEFAULT;
    if (s_state.preset_color[slot] == color) return;
    s_state.preset_color[slot] = color;
    notify(UI_STATE_FIELD_PRESETS);
}

void ui_state_publish_setup(uint8_t todo, uint8_t skipped)
{
    todo &= (uint8_t)(UI_SETUP_NETWORK | UI_SETUP_LIMITS);
    if (s_state.setup_todo == todo && s_state.setup_skipped == skipped) return;
    s_state.setup_todo    = todo;
    s_state.setup_skipped = skipped;
    notify(UI_STATE_FIELD_SETUP);
}

void ui_state_publish_pairing(bool active, const char *payload)
{
    if (!payload) payload = "";
    if (s_state.pairing_active == active &&
        strcmp(s_state.pairing_payload, payload) == 0) return;
    s_state.pairing_active = active;
    snprintf(s_state.pairing_payload, sizeof(s_state.pairing_payload), "%s", payload);
    notify(UI_STATE_FIELD_SETUP);
}

void ui_state_publish_wifi_scan(ui_wifi_scan_t st, const ui_wifi_ap_t *aps, uint8_t count)
{
    if (count > UI_WIFI_SCAN_MAX) count = UI_WIFI_SCAN_MAX;
    if (!aps) count = 0;
    s_state.wifi_scan     = st;
    s_state.wifi_ap_count = count;
    if (count) memcpy(s_state.wifi_aps, aps, count * sizeof(ui_wifi_ap_t));
    notify(UI_STATE_FIELD_SETUP);
}

void ui_state_publish_wifi_join(ui_wifi_join_t st, ui_wifi_fail_t fail, const char *ssid)
{
    if (!ssid) ssid = "";
    if (s_state.wifi_join == st && s_state.wifi_join_fail == fail &&
        strcmp(s_state.wifi_ssid, ssid) == 0) return;
    s_state.wifi_join      = st;
    s_state.wifi_join_fail = fail;
    snprintf(s_state.wifi_ssid, sizeof(s_state.wifi_ssid), "%s", ssid);
    notify(UI_STATE_FIELD_SETUP);
}

void ui_state_publish_display_prefs(uint8_t brightness, uint16_t timeout_s,
                                    bool auto_brightness)
{
    if (brightness < 10)  brightness = 10;
    if (brightness > 100) brightness = 100;
    if (s_state.disp_brightness == brightness &&
        s_state.disp_timeout_s == timeout_s &&
        s_state.disp_auto == auto_brightness) return;
    s_state.disp_brightness = brightness;
    s_state.disp_timeout_s  = timeout_s;
    s_state.disp_auto       = auto_brightness;
    notify(UI_STATE_FIELD_UI_PREFS);
}

void ui_state_publish_ambient_sensor(bool present)
{
    if (s_state.ambient_sensor == present) return;
    s_state.ambient_sensor = present;
    notify(UI_STATE_FIELD_UI_PREFS);
}

void ui_state_publish_disp_awake(bool awake)
{
    if (s_state.disp_awake == awake) return;
    s_state.disp_awake = awake;
    notify(UI_STATE_FIELD_UI_PREFS);
}

void ui_state_publish_versions(const char *panel, const char *driver)
{
    snprintf(s_state.fw_panel, sizeof(s_state.fw_panel), "%s", panel ? panel : "");
    snprintf(s_state.fw_driver, sizeof(s_state.fw_driver), "%s", driver ? driver : "");
}

uint8_t ui_state_setup_open(void)
{
    uint8_t open = s_state.setup_todo;
    if (!s_state.calibrated) open |= UI_SETUP_CALIBRATION;
    return open;
}

uint8_t ui_state_setup_to_offer(void)
{
    uint8_t offer = (uint8_t)(ui_state_setup_open() & ~s_state.setup_skipped);
    // Soft limits are mm values: no point offering them before calibration.
    if (!s_state.calibrated) offer &= (uint8_t)~UI_SETUP_LIMITS;
    return offer;
}

void ui_state_publish_light(const ui_light_t *light)
{
    if (!light) return;
    ui_light_t l = *light;
    if (l.type > UI_LIGHT_TYPE_DUAL) l.type = UI_LIGHT_TYPE_NONE;
    if (l.brightness > 100)  l.brightness = 100;
    if (l.brightness2 > 100) l.brightness2 = 100;
    if (l.mode > UI_LIGHT_MODE_CIRCADIAN) l.mode = UI_LIGHT_MODE_MANUAL;
    // Fields the type does not have never read as "on".
    if (l.type == UI_LIGHT_TYPE_NONE) l.on = false;
    if (l.type != UI_LIGHT_TYPE_DUAL) l.on2 = false;
    l.modes |= 1u << UI_LIGHT_MODE_MANUAL;
    if (s_state.light_type == l.type && s_state.light_on == l.on &&
        s_state.light_brightness == l.brightness && s_state.light_cct_k == l.cct_k &&
        s_state.light_mode == l.mode && s_state.light2_on == l.on2 &&
        s_state.light2_brightness == l.brightness2 && s_state.light_modes == l.modes) return;
    s_state.light_type        = l.type;
    s_state.light_on          = l.on;
    s_state.light_brightness  = l.brightness;
    s_state.light_cct_k       = l.cct_k;
    s_state.light_mode        = l.mode;
    s_state.light2_on         = l.on2;
    s_state.light2_brightness = l.brightness2;
    s_state.light_modes       = l.modes;
    notify(UI_STATE_FIELD_LIGHT);
}

bool ui_state_light_any_on(void)
{
    switch (s_state.light_type) {
        case UI_LIGHT_TYPE_CCT:  return s_state.light_on;
        case UI_LIGHT_TYPE_DUAL: return s_state.light_on || s_state.light2_on;
        default:                 return false;
    }
}

// ---------------------------------------------------------------------------
// Display formatting
// ---------------------------------------------------------------------------

const char *ui_units_suffix(ui_units_t units)
{
    switch (units) {
        case UI_UNITS_MM: return "mm";
        case UI_UNITS_CM: return "cm";
        case UI_UNITS_IN: return "in";
        case UI_UNITS_FT: return "ft";
    }
    return "mm";
}

// All conversions use integer math with half-divisor rounding so we don't
// need %f support (newlib-nano on ESP-IDF strips it by default). The fixed
// constants are:
//   1 in = 25.4 mm  →  100 in = 2540 mm  →  tenths_of_in = (mm*100)/254
//   1 ft = 304.8 mm →  1000 ft = 3048 mm →  hundredths_of_ft = (mm*1000)/3048
// Add half the divisor before dividing to round to nearest.
void ui_units_format_value(char *buf, size_t bufsz, uint16_t mm, ui_units_t units)
{
    if (!buf || bufsz == 0) return;
    switch (units) {
        case UI_UNITS_MM:
            snprintf(buf, bufsz, "%u", (unsigned)mm);
            break;
        case UI_UNITS_CM: {
            // tenths_of_cm == mm  →  whole = mm/10, frac = mm%10
            unsigned whole = (unsigned)(mm / 10u);
            unsigned frac  = (unsigned)(mm % 10u);
            snprintf(buf, bufsz, "%u.%u", whole, frac);
            break;
        }
        case UI_UNITS_IN: {
            uint32_t tenths = ((uint32_t)mm * 100u + 127u) / 254u;
            snprintf(buf, bufsz, "%u.%u",
                     (unsigned)(tenths / 10u),
                     (unsigned)(tenths % 10u));
            break;
        }
        case UI_UNITS_FT: {
            uint32_t hundredths = ((uint32_t)mm * 1000u + 1524u) / 3048u;
            snprintf(buf, bufsz, "%u.%02u",
                     (unsigned)(hundredths / 100u),
                     (unsigned)(hundredths % 100u));
            break;
        }
        default:
            snprintf(buf, bufsz, "%u", (unsigned)mm);
            break;
    }
}

// mm -> minor unit (smallest display step for `units`).
int ui_units_to_minor(uint16_t mm, ui_units_t units)
{
    switch (units) {
        case UI_UNITS_MM: return (int)mm;
        case UI_UNITS_CM: return (int)mm;  // tenths-of-cm has 1 mm granularity
        case UI_UNITS_IN: return ((int)mm * 100 + 127) / 254;
        case UI_UNITS_FT: return ((int)mm * 1000 + 1524) / 3048;
    }
    return (int)mm;
}

// minor unit -> mm, rounded to nearest. Clamps to uint16_t range.
uint16_t ui_units_from_minor(int minor, ui_units_t units)
{
    if (minor < 0) minor = 0;
    int mm;
    switch (units) {
        case UI_UNITS_MM: mm = minor; break;
        case UI_UNITS_CM: mm = minor; break;
        case UI_UNITS_IN: mm = (minor * 254 + 50) / 100; break;
        case UI_UNITS_FT: mm = (minor * 3048 + 500) / 1000; break;
        default:          mm = minor; break;
    }
    if (mm < 0)     mm = 0;
    if (mm > 65535) mm = 65535;
    return (uint16_t)mm;
}

void ui_state_subscribe(ui_state_field_t mask, ui_state_observer_fn fn, void *user)
{
    for (int i = 0; i < MAX_OBSERVERS; i++) {
        if (!s_obs[i].fn) {
            s_obs[i].mask = mask;
            s_obs[i].fn = fn;
            s_obs[i].user = user;
            return;
        }
    }
}

void ui_state_unsubscribe(ui_state_observer_fn fn, void *user)
{
    for (int i = 0; i < MAX_OBSERVERS; i++) {
        if (s_obs[i].fn == fn && s_obs[i].user == user) {
            s_obs[i].fn = NULL;
            s_obs[i].user = NULL;
            s_obs[i].mask = 0;
            return;
        }
    }
}

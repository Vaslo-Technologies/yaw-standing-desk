// Fake driver + platform model shared by the SDL simulator (main.c) and the
// headless screenshot tool (headless/headless.c).
//
// The sim plays the same role as the real YAW driver: the panel sends a
// command (BUTTON_UP_PRESSED, GOTO_PRESET, STOP), the "driver" decides what
// the motor does, and the panel learns about it only via state updates
// (publish_height / publish_motor) that arrive over time. Nothing in the UI
// code knows this is a sim; firmware replaces this with HAT Bus traffic.
//
// Motion modes:
//   DRIFTING_*  — user is holding an arrow / shifter; advance toward soft limit
//   RAMPING     — preset goto; advance toward a fixed target, then stop
//   IDLE        — nothing happening
//
// ~50 mm/s feels reasonable for a desk; tune as needed.

#include "sim_driver.h"

#include <stdio.h>
#include <string.h>

#include "ui/state/ui_state.h"
#include "ui/state/ui_events.h"

typedef enum {
    SIM_MOTION_IDLE = 0,
    SIM_MOTION_DRIFTING_UP,
    SIM_MOTION_DRIFTING_DOWN,
    SIM_MOTION_RAMPING,
} sim_motion_t;

#define SIM_MOTION_TICK_MS    40
#define SIM_MOTION_STEP_MM    2     // → 50 mm/s

static sim_motion_t s_motion = SIM_MOTION_IDLE;
static uint16_t     s_motion_target = 0;

// Endstop calibration: the real driver captures each travel end when the
// legs stall there. Here "reached the limit while drifting" plays that role.
static bool s_cal_seen_bottom;
static bool s_cal_seen_top;

// What the pairing access point would advertise (standard Wi-Fi QR format).
#define SIM_PAIRING_PAYLOAD "WIFI:T:nopass;S:HAT-setup-7C2A;;"

static void motion_set_idle(void)
{
    s_motion = SIM_MOTION_IDLE;
    ui_state_publish_motor(UI_MOTOR_IDLE);
}

static void motion_tick(lv_timer_t *t)
{
    (void)t;
    if (s_motion == SIM_MOTION_IDLE) return;

    const ui_state_t *s = ui_state_get();
    uint16_t h  = s->height_mm;
    uint16_t lo = s->soft_min_mm;
    uint16_t hi = s->soft_max_mm;

    uint16_t target;
    switch (s_motion) {
        case SIM_MOTION_DRIFTING_UP:   target = hi; break;
        case SIM_MOTION_DRIFTING_DOWN: target = lo; break;
        case SIM_MOTION_RAMPING:       target = s_motion_target; break;
        default: return;
    }

    if (target == h) {
        // Reached the goal. For RAMPING, the motion ends here. For drifting,
        // the user is still holding the input — leave the mode set so they
        // can resume if the soft limit later moves, but report IDLE so the UI
        // doesn't spin its "moving" indicator against a hard stop.
        if (!s->calibrated) {
            if (s_motion == SIM_MOTION_DRIFTING_DOWN) s_cal_seen_bottom = true;
            if (s_motion == SIM_MOTION_DRIFTING_UP)   s_cal_seen_top    = true;
        }
        if (s_motion == SIM_MOTION_RAMPING) s_motion = SIM_MOTION_IDLE;
        ui_state_publish_motor(UI_MOTOR_IDLE);
        if (s_cal_seen_bottom && s_cal_seen_top) {
            s_cal_seen_bottom = s_cal_seen_top = false;
            ui_state_publish_calibrated(true);
        }
        return;
    }

    if (target > h) {
        uint16_t step = (target - h) < SIM_MOTION_STEP_MM
                            ? (uint16_t)(target - h) : SIM_MOTION_STEP_MM;
        ui_state_publish_height((uint16_t)(h + step));
        ui_state_publish_motor(UI_MOTOR_MOVING_UP);
    } else {
        uint16_t step = (h - target) < SIM_MOTION_STEP_MM
                            ? (uint16_t)(h - target) : SIM_MOTION_STEP_MM;
        ui_state_publish_height((uint16_t)(h - step));
        ui_state_publish_motor(UI_MOTOR_MOVING_DOWN);
    }
}

// ---------------------------------------------------------------------------
// Light — what the real driver does with a request (hat_light_logic.c),
// without the PWM: only the fields named in `set` apply, a field the light
// type does not have is ignored, 0 % is "off" or "dimmest" by preference,
// and a changed type switches the light off.
// ---------------------------------------------------------------------------

static ui_light_t s_light = {
    .type = UI_LIGHT_TYPE_CCT, .on = true, .brightness = 70, .cct_k = 4000,
    .mode = UI_LIGHT_MODE_MANUAL, .on2 = false, .brightness2 = 40,
    .modes = 1u << UI_LIGHT_MODE_MANUAL,      // no presence / daylight sensor
};

static void light_set_brightness(bool *on, uint8_t *bri, uint8_t pct)
{
    if (pct > 100) pct = 100;
    if (pct == 0) {
        if (ui_state_get()->light_zero_off) *on = false;
        else                                *bri = 1;
    } else {
        *bri = pct;
    }
}

static void light_apply(const ui_event_light_t *l)
{
    if (s_light.type == UI_LIGHT_TYPE_NONE) return;            // driver: unsupported
    uint8_t set = l->set;
    if (s_light.type == UI_LIGHT_TYPE_CCT) {
        set &= (uint8_t)~(UI_LIGHT_SET_ON2 | UI_LIGHT_SET_BRIGHTNESS2);
    } else {
        set &= (uint8_t)~UI_LIGHT_SET_CCT;
    }
    if ((set & UI_LIGHT_SET_MODE) && !(s_light.modes & (1u << l->mode))) return;
    if (set & UI_LIGHT_SET_ON)          s_light.on  = l->on;
    if (set & UI_LIGHT_SET_ON2)         s_light.on2 = l->on2;
    if (set & UI_LIGHT_SET_BRIGHTNESS)  light_set_brightness(&s_light.on, &s_light.brightness,
                                                             l->brightness);
    if (set & UI_LIGHT_SET_BRIGHTNESS2) light_set_brightness(&s_light.on2, &s_light.brightness2,
                                                             l->brightness2);
    if (set & UI_LIGHT_SET_CCT) {
        s_light.cct_k = l->cct_k < 2700 ? 2700 : l->cct_k > 6500 ? 6500 : l->cct_k;
    }
    if (set & UI_LIGHT_SET_MODE)        s_light.mode = (ui_light_mode_t)l->mode;
    ui_state_publish_light(&s_light);
}

void sim_driver_set_light_type(ui_light_type_t type)
{
    if (type > UI_LIGHT_TYPE_DUAL) return;                     // driver: bad argument
    s_light.type = type;
    s_light.on = s_light.on2 = false;
    ui_state_publish_light(&s_light);
}

void sim_driver_set_light_modes(uint8_t modes)
{
    s_light.modes = (uint8_t)(modes | (1u << UI_LIGHT_MODE_MANUAL));
    if (!(s_light.modes & (1u << s_light.mode))) s_light.mode = UI_LIGHT_MODE_MANUAL;
    ui_state_publish_light(&s_light);
}

// ---------------------------------------------------------------------------
// Event handler — logs every outbound UI event to stderr and reflects the
// ones the real driver / platform would answer.
// ---------------------------------------------------------------------------

static const char *evt_name(ui_event_id_t id)
{
    switch (id) {
        case UI_EVENT_BUTTON_UP_PRESSED:      return "UP pressed";
        case UI_EVENT_BUTTON_UP_RELEASED:     return "UP released";
        case UI_EVENT_BUTTON_DOWN_PRESSED:    return "DOWN pressed";
        case UI_EVENT_BUTTON_DOWN_RELEASED:   return "DOWN released";
        case UI_EVENT_STOP:                   return "STOP";
        case UI_EVENT_GOTO_PRESET:            return "GOTO_PRESET";
        case UI_EVENT_SAVE_PRESET:            return "SAVE_PRESET";
        case UI_EVENT_DELETE_PRESET:          return "DELETE_PRESET";
        case UI_EVENT_SET_LIMITS:             return "SET_LIMITS";
        case UI_EVENT_START_CALIBRATION:      return "START_CAL (touch)";
        case UI_EVENT_THEME_CHANGED:          return "THEME_CHANGED";
        case UI_EVENT_LIMITS_CONFIG_ENTER:    return "LIMITS_CONFIG_ENTER";
        case UI_EVENT_LIMITS_CONFIG_EXIT:     return "LIMITS_CONFIG_EXIT";
        case UI_EVENT_BYPASS_GRANTED:         return "BYPASS_GRANTED";
        case UI_EVENT_SET_REAL_HEIGHT:        return "SET_REAL_HEIGHT";
        case UI_EVENT_START_DESK_CALIBRATION: return "START_DESK_CAL";
        case UI_EVENT_SET_LIGHT:              return "SET_LIGHT";
        case UI_EVENT_SET_LIGHT_TYPE:         return "SET_LIGHT_TYPE";
        case UI_EVENT_PAIRING_START:          return "PAIRING_START";
        case UI_EVENT_PAIRING_STOP:           return "PAIRING_STOP";
        case UI_EVENT_UI_PREFS_CHANGED:       return "UI_PREFS_CHANGED";
        case UI_EVENT_WIFI_SCAN:              return "WIFI_SCAN";
        case UI_EVENT_WIFI_JOIN:              return "WIFI_JOIN (password not logged)";
        case UI_EVENT_SET_DEVICE_NAME:        return "SET_DEVICE_NAME";
        default:                              return "?";
    }
}

// --- Wi-Fi from the display ---------------------------------------------
// Scan answers after SIM_WIFI_SCAN_MS with a fixed list. Join answers after
// SIM_WIFI_JOIN_MS: password "wrongpass" -> wrong password, network
// "Garage" -> not found, anything else connects.
#define SIM_WIFI_SCAN_MS 1200
#define SIM_WIFI_JOIN_MS 1500

static const ui_wifi_ap_t k_sim_aps[] = {
    { "Home-5G",        -48, UI_WIFI_SEC_PSK },
    { "Office",         -61, UI_WIFI_SEC_PSK },
    { "Cafe guest",     -66, UI_WIFI_SEC_OPEN },
    { "Garage",         -72, UI_WIFI_SEC_PSK },
    { "Corp-8021X",     -74, UI_WIFI_SEC_ENTERPRISE },
    { "Neighbour network with long name", -83, UI_WIFI_SEC_PSK },
};

// --- Device identity ------------------------------------------------------
// Like the driver: the id is fixed (from the MAC), the name is a setting
// that SET_DEVICE_NAME stores and the net info echoes back. The IP is only
// there while Wi-Fi is up.
#define SIM_DEV_ID  "hat-3fa2c1"
static const uint8_t k_sim_ip4[4] = { 192, 168, 1, 42 };
static char s_dev_name[UI_DEV_NAME_MAX];

static void publish_net_info(void)
{
    const bool up = ui_state_get()->net_wifi == UI_LINK_UP;
    ui_state_publish_net_info(up ? k_sim_ip4 : NULL, SIM_DEV_ID, s_dev_name);
}

static char s_join_ssid[UI_WIFI_SSID_MAX];
static int  s_join_result;    // 0 ok, else ui_wifi_fail_t

static void wifi_scan_done(lv_timer_t *t)
{
    (void)t;
    ui_state_publish_wifi_scan(UI_WIFI_SCAN_DONE, k_sim_aps,
                               (uint8_t)(sizeof(k_sim_aps) / sizeof(k_sim_aps[0])));
}

static void wifi_join_done(lv_timer_t *t)
{
    (void)t;
    if (s_join_result == 0) {
        const ui_state_t *s = ui_state_get();
        ui_state_publish_net(UI_LINK_UP, s->net_bt, UI_LINK_UP);
        publish_net_info();
        ui_state_publish_clock(true, 8, 48);
        ui_state_publish_wifi_join(UI_WIFI_JOIN_OK, UI_WIFI_FAIL_NONE, s_join_ssid);
    } else {
        ui_state_publish_wifi_join(UI_WIFI_JOIN_FAILED, (ui_wifi_fail_t)s_join_result,
                                   s_join_ssid);
    }
}

static void one_shot(lv_timer_cb_t cb, uint32_t ms)
{
    lv_timer_t *t = lv_timer_create(cb, ms, NULL);
    lv_timer_set_repeat_count(t, 1);
}

static void sim_event_handler(const ui_event_t *evt, void *user)
{
    (void)user;
    switch (evt->id) {
        case UI_EVENT_BUTTON_UP_PRESSED:
            s_motion = SIM_MOTION_DRIFTING_UP;
            ui_state_publish_motor(UI_MOTOR_MOVING_UP);  // instant UI response
            break;
        case UI_EVENT_BUTTON_UP_RELEASED:
            if (s_motion == SIM_MOTION_DRIFTING_UP) motion_set_idle();
            break;
        case UI_EVENT_BUTTON_DOWN_PRESSED:
            s_motion = SIM_MOTION_DRIFTING_DOWN;
            ui_state_publish_motor(UI_MOTOR_MOVING_DOWN);
            break;
        case UI_EVENT_BUTTON_DOWN_RELEASED:
            if (s_motion == SIM_MOTION_DRIFTING_DOWN) motion_set_idle();
            break;
        case UI_EVENT_STOP:
            motion_set_idle();
            break;
        case UI_EVENT_SAVE_PRESET: {
            // Reflect back into state so UI updates immediately. Firmware
            // routes this to the driver and waits for an authoritative frame.
            ui_preset_t p = { .valid = true,
                              .height_mm = evt->payload.preset.height_mm };
            const char *given = evt->payload.preset.label;
            if (given[0]) {
                snprintf(p.label, sizeof(p.label), "%s", given);
            } else {
                // Auto-name empty saves as "P1", "P2", ... using slot index.
                snprintf(p.label, sizeof(p.label), "P%u",
                         (unsigned)(evt->payload.preset.slot + 1));
            }
            ui_state_publish_preset(evt->payload.preset.slot, &p);
            break;
        }
        case UI_EVENT_DELETE_PRESET: {
            uint8_t slot = evt->payload.u8;
            if (slot < UI_PRESET_COUNT) {
                ui_preset_t p = { .valid = false, .height_mm = 0 };
                p.label[0] = '\0';
                ui_state_publish_preset(slot, &p);
            }
            break;
        }
        case UI_EVENT_GOTO_PRESET: {
            const ui_state_t *s = ui_state_get();
            uint8_t slot = evt->payload.u8;
            if (slot < UI_PRESET_COUNT && s->presets[slot].valid) {
                uint16_t target = s->presets[slot].height_mm;
                s_motion_target = target;
                s_motion        = SIM_MOTION_RAMPING;
                // Instant UI response — don't wait for the first tick to
                // light up the direction indicators.
                if      (target > s->height_mm) ui_state_publish_motor(UI_MOTOR_MOVING_UP);
                else if (target < s->height_mm) ui_state_publish_motor(UI_MOTOR_MOVING_DOWN);
            }
            break;
        }
        case UI_EVENT_SET_REAL_HEIGHT: {
            // Like the driver: re-sync heights so the desk now reads the
            // measured value. Implausible entries (> 300 mm off what the
            // desk believes) are refused silently, as a BAD_ARG ack would be.
            const int d = (int)evt->payload.u16 - (int)ui_state_get()->height_mm;
            if (d > -300 && d < 300) ui_state_publish_height(evt->payload.u16);
            break;
        }
        case UI_EVENT_SET_LIMITS:
            ui_state_publish_limits(evt->payload.limits.min_mm,
                                    evt->payload.limits.max_mm);
            break;
        case UI_EVENT_START_DESK_CALIBRATION:
            s_cal_seen_bottom = s_cal_seen_top = false;
            ui_state_publish_calibrated(false);
            break;
        case UI_EVENT_PAIRING_START:
            ui_state_publish_pairing(true, SIM_PAIRING_PAYLOAD);
            break;
        case UI_EVENT_PAIRING_STOP:
            ui_state_publish_pairing(false, "");
            break;
        case UI_EVENT_WIFI_SCAN: {
            const ui_state_t *s = ui_state_get();
            ui_state_publish_wifi_scan(UI_WIFI_SCAN_BUSY, s->wifi_aps, s->wifi_ap_count);
            one_shot(wifi_scan_done, SIM_WIFI_SCAN_MS);
            break;
        }
        case UI_EVENT_WIFI_JOIN:
            snprintf(s_join_ssid, sizeof(s_join_ssid), "%s", evt->payload.wifi.ssid);
            s_join_result = strcmp(evt->payload.wifi.pass, "wrongpass") == 0
                                ? UI_WIFI_FAIL_PASSWORD
                          : strcmp(s_join_ssid, "Garage") == 0 ? UI_WIFI_FAIL_NOT_FOUND : 0;
            ui_state_publish_wifi_join(UI_WIFI_JOIN_CONNECTING, UI_WIFI_FAIL_NONE, s_join_ssid);
            one_shot(wifi_join_done, SIM_WIFI_JOIN_MS);
            break;
        case UI_EVENT_SET_DEVICE_NAME:
            snprintf(s_dev_name, sizeof(s_dev_name), "%s", evt->payload.name);
            publish_net_info();
            break;
        case UI_EVENT_SET_LIGHT:
            light_apply(&evt->payload.light);
            break;
        case UI_EVENT_SET_LIGHT_TYPE:
            // The real driver stores the setting, switches the light off
            // and reports the new type.
            sim_driver_set_light_type((ui_light_type_t)evt->payload.u8);
            break;
        default:
            break;
    }
    fprintf(stderr, "[ui event] %s\n", evt_name(evt->id));
}

// ---------------------------------------------------------------------------
// Seed UI state with realistic-ish dummy data for design iteration.
// ---------------------------------------------------------------------------

static void seed_preset(uint8_t slot, const char *label, uint16_t mm)
{
    ui_preset_t p = { .valid = (label != NULL), .height_mm = mm };
    snprintf(p.label, sizeof(p.label), "%s", label ? label : "");
    ui_state_publish_preset(slot, &p);
}

static void seed_state(void)
{
    ui_state_publish_connected(true);
    ui_state_publish_calibrated(true);
    ui_state_publish_driver_synced(true);   // seed = the full snapshot
    ui_state_publish_mech(620, 1270);
    ui_state_publish_limits(620, 1270);
    ui_state_publish_height(780);

    // Slot 0 / 1 stay Stand / Sit — the default 2-finger swipe bindings point
    // at them. Display order puts Sit first.
    seed_preset(0, "Stand",   1100);
    seed_preset(1, "Sit",      780);
    seed_preset(2, "Walk",    1200);
    seed_preset(3, "Meeting",  950);
    seed_preset(4, "Low",      700);
    seed_preset(5, NULL, 0);
    seed_preset(6, NULL, 0);
    seed_preset(7, NULL, 0);
    static const uint8_t order[UI_PRESET_COUNT] = { 1, 0, 2, 3, 4, 5, 6, 7 };
    ui_state_publish_preset_order(order);
    // Sit and Stand come pre-coloured (blue / orange = the default accents);
    // every other preset starts in the plain text colour.
    ui_state_publish_preset_color(1, 1 /* blue   */);
    ui_state_publish_preset_color(0, 5 /* orange */);

    // Status bar: Wi-Fi + MQTT in use, Bluetooth not used by this build.
    ui_state_publish_net(UI_LINK_UP, UI_LINK_UNUSED, UI_LINK_UP);
    publish_net_info();
    ui_state_publish_wifi_join(UI_WIFI_JOIN_IDLE, UI_WIFI_FAIL_NONE, "Home-5G");
    ui_state_publish_presence(true, true);
    ui_state_publish_env(true, 224, 612);
    ui_state_publish_clock(true, 8, 48);
    ui_state_publish_standing(85, 180);
    ui_state_publish_light(&s_light);
}

void sim_driver_factory_reset(void)
{
    s_motion = SIM_MOTION_IDLE;
    s_cal_seen_bottom = s_cal_seen_top = false;
    ui_state_publish_motor(UI_MOTOR_IDLE);
    ui_state_publish_pairing(false, "");
    ui_state_publish_net(UI_LINK_UNUSED, UI_LINK_UNUSED, UI_LINK_UNUSED);
    s_dev_name[0] = '\0';
    publish_net_info();
    ui_state_publish_wifi_join(UI_WIFI_JOIN_IDLE, UI_WIFI_FAIL_NONE, "");
    ui_state_publish_wifi_scan(UI_WIFI_SCAN_IDLE, NULL, 0);
    ui_state_publish_clock(false, 0, 0);
    ui_state_publish_setup(UI_SETUP_NETWORK | UI_SETUP_LIMITS, 0);
    ui_state_publish_calibrated(false);
}

void sim_driver_wifi_joined(void)
{
    ui_state_publish_pairing(false, "");
    ui_state_publish_net(UI_LINK_UP, UI_LINK_UNUSED, UI_LINK_UP);
    publish_net_info();
    ui_state_publish_wifi_join(UI_WIFI_JOIN_IDLE, UI_WIFI_FAIL_NONE, "Home-5G");
    ui_state_publish_clock(true, 8, 48);
}

void sim_driver_init(void)
{
    ui_event_set_handler(sim_event_handler, NULL);
    seed_state();
    // Runs forever; motion_tick early-returns when s_motion is IDLE so the
    // steady-state cost is a single int compare.
    lv_timer_create(motion_tick, SIM_MOTION_TICK_MS, NULL);
}

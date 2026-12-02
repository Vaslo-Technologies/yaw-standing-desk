// MQTT payload builders (the interface is specified in shared/docs/hat-mqtt.md).
//
// Pure functions over plain inputs: no ESP-IDF, no FreeRTOS, only cJSON and
// the HAT Bus structs, so the exact same code also builds on the host
// (for a test harness that checks the payloads off the device).
// net_mqtt.cpp gathers the inputs on the device and publishes the results.

#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include "cJSON.h"
#include "hatbus_proto.h"

namespace hat::net {

// Desk state as mirrored from the control loop (net_bridge.cpp).
struct DeskState {
    bool            status_valid;       // at least one EVT_STATUS was produced
    hatbus_status_t status;
    bool            limits_valid;
    uint16_t        limit_min;
    uint16_t        limit_max;
    uint8_t         presets_seen;       // bit i = slot i mirrored at least once
    struct Preset {
        uint8_t  valid;
        uint16_t height;
        char     label[HATBUS_LABEL_MAX];
    } presets[HATBUS_PRESET_COUNT];
    bool            light_valid;        // the light state was mirrored
    hatbus_light_t  light;              // as in EVT_LIGHT (type, on, brightness, ...)
};

namespace payload {

constexpr const char *CONV    = "0.2";
constexpr const char *MODEL   = "HAT";
constexpr const char *VENDOR  = "VASLO";
constexpr const char *HW      = "driver-v2.0";
constexpr const char *ORIGIN  = "hat_net";

// Values of the `motion` enum, in exposes order.
constexpr const char *MOTION_VALUES[] = { "idle", "up", "down", "calibrating", "fault" };
constexpr const char *LOG_LEVELS[]    = { "off", "error", "warn", "info", "debug" };
// Values of `fault_reason` (hatbus_fault_reason_t order, see
// fault_reason_name()).
constexpr const char *FAULT_REASONS[] = { "none", "duty_rest", "overheat", "supply",
                                          "overcurrent", "recurring", "chip_lost",
                                          "legs_missing" };
constexpr int FAULT_REASON_COUNT = sizeof(FAULT_REASONS) / sizeof(FAULT_REASONS[0]);
constexpr const char *OTA_TARGETS[]   = { "driver", "panel" };
// Values of the setting `light_type` (HATBUS_LIGHT_TYPE_* order).
constexpr const char *LIGHT_TYPES[]   = { "none", "cct", "dual" };
constexpr int LIGHT_TYPE_COUNT = sizeof(LIGHT_TYPES) / sizeof(LIGHT_TYPES[0]);
// Light keys follow Zigbee2MQTT: brightness 0..254, colour temperature in
// mired. The range is HATBUS_LIGHT_CCT_MAX_K..MIN_K (6500..2700 K).
constexpr int LIGHT_BRI_MAX   = 254;
constexpr int LIGHT_MIRED_MIN = 153;
constexpr int LIGHT_MIRED_MAX = 370;

struct Identity {
    const char *id;          // "hat-3fa2c1"
    const char *name;        // effective name (setting, or the id)
    const char *fw;          // release version
    const char *fw_build;    // git hash or nullptr
    const char *panel_fw;    // "" = unknown
    const char *coproc_fw;   // "" = unknown
};

// ---------------------------------------------------------------------
// small helpers
// ---------------------------------------------------------------------
inline bool desk_moving(const DeskState &d)
{
    if (!d.status_valid) return false;
    return d.status.motor_state == HATBUS_MOTOR_MOVING_UP ||
           d.status.motor_state == HATBUS_MOTOR_MOVING_DOWN ||
           d.status.motor_state == HATBUS_MOTOR_CALIBRATING ||
           (d.status.flags & HATBUS_FLAG_GOTO_ACTIVE) != 0;
}

// hatbus_fault_reason_t as MQTT text (state `fault_reason`, diag
// `last_fault.reason`).
inline const char *fault_reason_name(uint8_t r)
{
    static_assert(HATBUS_FAULT_LEGS_MISSING + 1 == FAULT_REASON_COUNT,
                  "FAULT_REASONS must list every hatbus_fault_reason_t");
    return r < FAULT_REASON_COUNT ? FAULT_REASONS[r] : "unknown";
}

// ---- light: unit conversions between HAT Bus and the MQTT keys ----
inline const char *light_type_name(uint8_t t)
{
    return t < LIGHT_TYPE_COUNT ? LIGHT_TYPES[t] : LIGHT_TYPES[0];
}

// "none" / "cct" / "dual" -> HATBUS_LIGHT_TYPE_*, or -1.
inline int light_type_from_name(const char *s)
{
    for (int i = 0; s && i < LIGHT_TYPE_COUNT; ++i) {
        if (strcmp(s, LIGHT_TYPES[i]) == 0) return i;
    }
    return -1;
}

// What the desk has: HATBUS_LIGHT_TYPE_* (none until the loop reported it).
inline uint8_t desk_light_type(const DeskState &d)
{
    return (d.light_valid && d.light.type < LIGHT_TYPE_COUNT) ? d.light.type
                                                               : (uint8_t)HATBUS_LIGHT_TYPE_NONE;
}

// Percent 1..100 -> 1..254 and back (0 stays 0). A round trip keeps the
// percent.
inline int light_pct_to_bri(int pct)
{
    if (pct <= 0) return 0;
    if (pct >= 100) return LIGHT_BRI_MAX;
    const int b = (pct * LIGHT_BRI_MAX + 50) / 100;
    return b < 1 ? 1 : b;
}

inline int light_bri_to_pct(int bri)
{
    if (bri <= 0) return 0;
    if (bri >= LIGHT_BRI_MAX) return 100;
    const int p = (bri * 100 + LIGHT_BRI_MAX / 2) / LIGHT_BRI_MAX;
    return p < 1 ? 1 : p;
}

inline int light_k_to_mired(int k)
{
    if (k < HATBUS_LIGHT_CCT_MIN_K) k = HATBUS_LIGHT_CCT_MIN_K;
    if (k > HATBUS_LIGHT_CCT_MAX_K) k = HATBUS_LIGHT_CCT_MAX_K;
    int m = (1000000 + k / 2) / k;
    if (m < LIGHT_MIRED_MIN) m = LIGHT_MIRED_MIN;
    if (m > LIGHT_MIRED_MAX) m = LIGHT_MIRED_MAX;
    return m;
}

// The two ends map exactly, so the warmest / coldest setting is reachable.
inline int light_mired_to_k(int mired)
{
    if (mired <= LIGHT_MIRED_MIN) return HATBUS_LIGHT_CCT_MAX_K;
    if (mired >= LIGHT_MIRED_MAX) return HATBUS_LIGHT_CCT_MIN_K;
    return (1000000 + mired / 2) / mired;
}

inline const char *desk_motion(const DeskState &d)
{
    if (!d.status_valid) return nullptr;
    switch (d.status.motor_state) {
    case HATBUS_MOTOR_MOVING_UP:   return "up";
    case HATBUS_MOTOR_MOVING_DOWN: return "down";
    case HATBUS_MOTOR_CALIBRATING: return "calibrating";
    case HATBUS_MOTOR_FAULT:       return "fault";
    default:                       break;
    }
    return d.status.fault_mask ? "fault" : "idle";
}

inline cJSON *add_str_array(cJSON *obj, const char *key, const char *const *v, size_t n)
{
    cJSON *a = cJSON_AddArrayToObject(obj, key);
    for (size_t i = 0; i < n; ++i) cJSON_AddItemToArray(a, cJSON_CreateString(v[i]));
    return a;
}

// ---------------------------------------------------------------------
// exposes (Z2M format)
// ---------------------------------------------------------------------
inline cJSON *expose_base(const char *type, const char *name, int access,
                          const char *category = nullptr)
{
    cJSON *e = cJSON_CreateObject();
    cJSON_AddStringToObject(e, "type", type);
    cJSON_AddStringToObject(e, "name", name);
    cJSON_AddStringToObject(e, "property", name);
    cJSON_AddNumberToObject(e, "access", access);
    if (category) cJSON_AddStringToObject(e, "category", category);
    return e;
}

inline cJSON *expose_numeric(const char *name, const char *unit, int access,
                             const char *category = nullptr)
{
    cJSON *e = expose_base("numeric", name, access, category);
    if (unit) cJSON_AddStringToObject(e, "unit", unit);
    return e;
}

inline cJSON *expose_bool(const char *name, int access, const char *category = nullptr)
{
    cJSON *e = expose_base("binary", name, access, category);
    cJSON_AddBoolToObject(e, "value_on", true);
    cJSON_AddBoolToObject(e, "value_off", false);
    return e;
}

// One light in the Zigbee2MQTT form. `ep` = "" (the only light) or "l1" /
// "l2"; the properties are `light`, `brightness`, `color_temp` plus
// "_<ep>". Access 3: published and settable.
inline cJSON *expose_light(const char *ep, bool cct)
{
    char key[24];
    cJSON *l = cJSON_CreateObject();
    cJSON_AddStringToObject(l, "type", "light");
    if (ep[0]) cJSON_AddStringToObject(l, "endpoint", ep);
    cJSON *f = cJSON_AddArrayToObject(l, "features");

    cJSON *st = cJSON_CreateObject();
    cJSON_AddStringToObject(st, "type", "binary");
    cJSON_AddStringToObject(st, "name", "state");
    snprintf(key, sizeof(key), ep[0] ? "light_%s" : "light", ep);
    cJSON_AddStringToObject(st, "property", key);
    if (ep[0]) cJSON_AddStringToObject(st, "endpoint", ep);
    cJSON_AddNumberToObject(st, "access", 3);
    cJSON_AddStringToObject(st, "value_on", "ON");
    cJSON_AddStringToObject(st, "value_off", "OFF");
    cJSON_AddStringToObject(st, "value_toggle", "TOGGLE");
    cJSON_AddItemToArray(f, st);

    cJSON *b = cJSON_CreateObject();
    cJSON_AddStringToObject(b, "type", "numeric");
    cJSON_AddStringToObject(b, "name", "brightness");
    snprintf(key, sizeof(key), ep[0] ? "brightness_%s" : "brightness", ep);
    cJSON_AddStringToObject(b, "property", key);
    if (ep[0]) cJSON_AddStringToObject(b, "endpoint", ep);
    cJSON_AddNumberToObject(b, "access", 3);
    cJSON_AddNumberToObject(b, "value_min", 0);
    cJSON_AddNumberToObject(b, "value_max", LIGHT_BRI_MAX);
    cJSON_AddItemToArray(f, b);

    if (cct) {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "type", "numeric");
        cJSON_AddStringToObject(c, "name", "color_temp");
        cJSON_AddStringToObject(c, "property", "color_temp");
        cJSON_AddStringToObject(c, "unit", "mired");
        cJSON_AddNumberToObject(c, "access", 3);
        cJSON_AddNumberToObject(c, "value_min", LIGHT_MIRED_MIN);
        cJSON_AddNumberToObject(c, "value_max", LIGHT_MIRED_MAX);
        cJSON_AddItemToArray(f, c);
    }
    return l;
}

inline cJSON *build_exposes(uint8_t light_type)
{
    cJSON *a = cJSON_CreateArray();
    cJSON_AddItemToArray(a, expose_numeric("height", "mm", 1));
    cJSON_AddItemToArray(a, expose_bool("moving", 1));
    cJSON *m = expose_base("enum", "motion", 1);
    add_str_array(m, "values", MOTION_VALUES, 5);
    cJSON_AddItemToArray(a, m);
    cJSON_AddItemToArray(a, expose_bool("calibrated", 1, "diagnostic"));
    cJSON_AddItemToArray(a, expose_numeric("limit_min", "mm", 1, "config"));
    cJSON_AddItemToArray(a, expose_numeric("limit_max", "mm", 1, "config"));

    // presets: list of composite {slot, name, height}; not for HA.
    cJSON *p = expose_base("list", "presets", 1);
    cJSON_AddBoolToObject(p, "ha", false);
    cJSON *item = cJSON_AddObjectToObject(p, "item_type");
    cJSON_AddStringToObject(item, "type", "composite");
    cJSON_AddStringToObject(item, "name", "preset");
    cJSON_AddNumberToObject(item, "access", 1);
    cJSON *f = cJSON_AddArrayToObject(item, "features");
    cJSON *slot = expose_numeric("slot", nullptr, 1);
    cJSON_AddNumberToObject(slot, "value_min", 1);
    cJSON_AddNumberToObject(slot, "value_max", HATBUS_PRESET_COUNT);
    cJSON_AddItemToArray(f, slot);
    cJSON_AddItemToArray(f, expose_base("text", "name", 1));
    cJSON_AddItemToArray(f, expose_numeric("height", "mm", 1));
    cJSON_AddItemToArray(a, p);

    cJSON_AddItemToArray(a, expose_bool("fault", 1, "diagnostic"));
    cJSON *fr = expose_base("enum", "fault_reason", 1, "diagnostic");
    add_str_array(fr, "values", FAULT_REASONS, FAULT_REASON_COUNT);
    cJSON_AddItemToArray(a, fr);
    cJSON_AddItemToArray(a, expose_numeric("cooldown", "s", 1, "diagnostic"));
    if (light_type == HATBUS_LIGHT_TYPE_CCT) {
        cJSON_AddItemToArray(a, expose_light("", true));
    } else if (light_type == HATBUS_LIGHT_TYPE_DUAL) {
        cJSON_AddItemToArray(a, expose_light("l1", false));
        cJSON_AddItemToArray(a, expose_light("l2", false));
    }
    return a;
}

// meta.actions: plain names, or objects with an argument schema (§12.2).
inline cJSON *action_arg(cJSON *args, const char *type, const char *name)
{
    cJSON *x = cJSON_CreateObject();
    cJSON_AddStringToObject(x, "type", type);
    cJSON_AddStringToObject(x, "name", name);
    cJSON_AddItemToArray(args, x);
    return x;
}

inline cJSON *build_actions()
{
    cJSON *a = cJSON_CreateArray();

    cJSON *g = cJSON_CreateObject();
    cJSON_AddStringToObject(g, "name", "goto_preset");
    cJSON *ga = cJSON_AddArrayToObject(g, "args");
    cJSON *pr = action_arg(ga, "numeric", "preset");
    cJSON_AddNumberToObject(pr, "value_min", 1);
    cJSON_AddNumberToObject(pr, "value_max", HATBUS_PRESET_COUNT);
    cJSON_AddItemToArray(a, g);

    cJSON_AddItemToArray(a, cJSON_CreateString("stop"));
    cJSON_AddItemToArray(a, cJSON_CreateString("reboot"));
    cJSON_AddItemToArray(a, cJSON_CreateString("portal"));

    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "name", "ota");
    cJSON *oa = cJSON_AddArrayToObject(o, "args");
    action_arg(oa, "text", "url");
    action_arg(oa, "text", "sha256");
    action_arg(oa, "text", "version");
    cJSON *force = action_arg(oa, "binary", "force");
    cJSON_AddBoolToObject(force, "value_on", true);
    cJSON_AddBoolToObject(force, "value_off", false);
    cJSON *tg = action_arg(oa, "enum", "target");
    add_str_array(tg, "values", OTA_TARGETS, 2);
    cJSON_AddItemToArray(a, o);

    cJSON *l = cJSON_CreateObject();
    cJSON_AddStringToObject(l, "name", "log_level");
    cJSON *la = cJSON_AddArrayToObject(l, "args");
    cJSON *lv = action_arg(la, "enum", "level");
    add_str_array(lv, "values", LOG_LEVELS, 5);
    cJSON_AddItemToArray(a, l);

    cJSON *lt = cJSON_CreateObject();
    cJSON_AddStringToObject(lt, "name", "light_type");
    cJSON *lta = cJSON_AddArrayToObject(lt, "args");
    cJSON *ltv = action_arg(lta, "enum", "type");
    add_str_array(ltv, "values", LIGHT_TYPES, LIGHT_TYPE_COUNT);
    cJSON_AddItemToArray(a, lt);
    return a;
}

// ---------------------------------------------------------------------
// meta (retained)
// ---------------------------------------------------------------------
inline cJSON *build_meta(const Identity &id, uint8_t light_type)
{
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "conv", CONV);
    cJSON_AddStringToObject(m, "id", id.id);
    cJSON_AddStringToObject(m, "name", id.name);
    cJSON_AddStringToObject(m, "model", MODEL);
    cJSON_AddStringToObject(m, "vendor", VENDOR);
    cJSON_AddStringToObject(m, "hw", HW);
    cJSON_AddStringToObject(m, "fw", id.fw);
    if (id.fw_build && id.fw_build[0]) cJSON_AddStringToObject(m, "fw_build", id.fw_build);
    cJSON_AddItemToObject(m, "exposes", build_exposes(light_type));
    cJSON_AddItemToObject(m, "actions", build_actions());
    cJSON_AddBoolToObject(m, "sleepy", false);
    // Extension (hat-mqtt.md): the chips behind this id.
    cJSON *parts = cJSON_AddArrayToObject(m, "parts");
    cJSON *pp = cJSON_CreateObject();
    cJSON_AddStringToObject(pp, "role", "panel");
    if (id.panel_fw && id.panel_fw[0]) cJSON_AddStringToObject(pp, "fw", id.panel_fw);
    else                               cJSON_AddNullToObject(pp, "fw");
    cJSON_AddItemToArray(parts, pp);
    cJSON *pw = cJSON_CreateObject();
    cJSON_AddStringToObject(pw, "role", "wifi");
    if (id.coproc_fw && id.coproc_fw[0]) cJSON_AddStringToObject(pw, "fw", id.coproc_fw);
    else                                 cJSON_AddNullToObject(pw, "fw");
    cJSON_AddItemToArray(parts, pw);
    return m;
}

// ---------------------------------------------------------------------
// state (retained): full snapshot, null for unknowns.
// ---------------------------------------------------------------------
inline cJSON *build_state(const DeskState &d, const char *req, int64_t ts)
{
    cJSON *s = cJSON_CreateObject();
    const bool st = d.status_valid;
    const bool cal = st && (d.status.flags & HATBUS_FLAG_CALIBRATED);
    if (cal) cJSON_AddNumberToObject(s, "height", d.status.height_mm);
    else     cJSON_AddNullToObject(s, "height");
    if (st) cJSON_AddBoolToObject(s, "moving", desk_moving(d));
    else    cJSON_AddNullToObject(s, "moving");
    const char *motion = desk_motion(d);
    if (motion) cJSON_AddStringToObject(s, "motion", motion);
    else        cJSON_AddNullToObject(s, "motion");
    if (st) cJSON_AddBoolToObject(s, "calibrated", cal);
    else    cJSON_AddNullToObject(s, "calibrated");
    if (d.limits_valid) {
        cJSON_AddNumberToObject(s, "limit_min", d.limit_min);
        cJSON_AddNumberToObject(s, "limit_max", d.limit_max);
    } else {
        cJSON_AddNullToObject(s, "limit_min");
        cJSON_AddNullToObject(s, "limit_max");
    }
    if (d.presets_seen) {
        cJSON *a = cJSON_AddArrayToObject(s, "presets");
        for (int i = 0; i < HATBUS_PRESET_COUNT; ++i) {
            if (!((d.presets_seen >> i) & 1) || !d.presets[i].valid) continue;
            cJSON *p = cJSON_CreateObject();
            cJSON_AddNumberToObject(p, "slot", i + 1);
            char label[HATBUS_LABEL_MAX];
            memcpy(label, d.presets[i].label, sizeof(label));
            label[sizeof(label) - 1] = '\0';
            cJSON_AddStringToObject(p, "name", label);
            cJSON_AddNumberToObject(p, "height", d.presets[i].height);
            cJSON_AddItemToArray(a, p);
        }
    } else {
        cJSON_AddNullToObject(s, "presets");
    }
    if (st) cJSON_AddBoolToObject(s, "fault", d.status.fault_mask != 0 ||
                                              d.status.motor_state == HATBUS_MOTOR_FAULT);
    else    cJSON_AddNullToObject(s, "fault");
    // Why motion is refused (duty-cycle rest, overheat hold, halt) and the
    // estimated seconds until it is allowed again (0 = unknown / none).
    if (st) {
        cJSON_AddStringToObject(s, "fault_reason", fault_reason_name(d.status.fault_reason));
        cJSON_AddNumberToObject(s, "cooldown", d.status.cooldown_s);
    } else {
        cJSON_AddNullToObject(s, "fault_reason");
        cJSON_AddNullToObject(s, "cooldown");
    }
    // Light: the keys exist only for the connected kind (setting
    // `light_type`); with none there are no light keys at all.
    switch (desk_light_type(d)) {
    case HATBUS_LIGHT_TYPE_CCT:
        cJSON_AddStringToObject(s, "light", d.light.on ? "ON" : "OFF");
        cJSON_AddNumberToObject(s, "brightness", light_pct_to_bri(d.light.brightness));
        cJSON_AddNumberToObject(s, "color_temp", light_k_to_mired(d.light.cct_k));
        break;
    case HATBUS_LIGHT_TYPE_DUAL:
        cJSON_AddStringToObject(s, "light_l1", d.light.on ? "ON" : "OFF");
        cJSON_AddNumberToObject(s, "brightness_l1", light_pct_to_bri(d.light.brightness));
        cJSON_AddStringToObject(s, "light_l2", d.light.on2 ? "ON" : "OFF");
        cJSON_AddNumberToObject(s, "brightness_l2", light_pct_to_bri(d.light.brightness2));
        break;
    default:
        break;
    }
    if (req && req[0]) cJSON_AddStringToObject(s, "req", req);
    if (ts > 0) cJSON_AddNumberToObject(s, "ts", (double)ts);
    return s;
}

// ---------------------------------------------------------------------
// diag (retained, QoS 0). ota::fill_diag() adds the update keys and
// panel_fw / coproc_fw on top.
// ---------------------------------------------------------------------
struct DiagInfo {
    int64_t     uptime_s;
    uint32_t    heap, min_heap;
    const char *reset;
    const char *ip;            // nullptr = no address
    const char *fw, *fw_build, *fw_elf;
    uint32_t    boot_count;
    bool        has_rssi;
    int         rssi;
    const char *wifi;          // wifi::status_state() word
    const char *ssid;
    bool        panel_connected;
    uint32_t    hatbus_crc_errors;
    int64_t     ts;            // 0 = no synced time
};

inline cJSON *build_diag(const DiagInfo &g)
{
    cJSON *d = cJSON_CreateObject();
    cJSON_AddNumberToObject(d, "uptime", (double)g.uptime_s);
    cJSON_AddNumberToObject(d, "heap", g.heap);
    cJSON_AddNumberToObject(d, "min_heap", g.min_heap);
    cJSON_AddStringToObject(d, "reset", g.reset);
    cJSON_AddStringToObject(d, "ip", g.ip ? g.ip : "");
    cJSON_AddStringToObject(d, "fw", g.fw);
    if (g.fw_build && g.fw_build[0]) cJSON_AddStringToObject(d, "fw_build", g.fw_build);
    if (g.fw_elf && g.fw_elf[0])     cJSON_AddStringToObject(d, "fw_elf", g.fw_elf);
    cJSON_AddNumberToObject(d, "boot_count", g.boot_count);
    if (g.has_rssi) cJSON_AddNumberToObject(d, "rssi", g.rssi);
    cJSON_AddStringToObject(d, "wifi", g.wifi);
    cJSON_AddStringToObject(d, "ssid", g.ssid);
    cJSON_AddStringToObject(d, "panel", g.panel_connected ? "connected" : "disconnected");
    cJSON_AddNumberToObject(d, "hatbus_crc_errors", g.hatbus_crc_errors);
    if (g.ts > 0) cJSON_AddNumberToObject(d, "ts", (double)g.ts);
    return d;
}

// ---------------------------------------------------------------------
// events
// ---------------------------------------------------------------------
inline cJSON *build_reject(const char *req, const char *reason)
{
    cJSON *e = cJSON_CreateObject();
    cJSON_AddStringToObject(e, "type", "reject");
    if (req && req[0]) cJSON_AddStringToObject(e, "req", req);
    cJSON_AddStringToObject(e, "reason", reason);
    return e;
}

// ---------------------------------------------------------------------
// availability
// ---------------------------------------------------------------------
constexpr const char *AVAIL_ONLINE  = "{\"state\":\"online\"}";
constexpr const char *AVAIL_OFFLINE = "{\"state\":\"offline\"}";

// ---------------------------------------------------------------------
// Home Assistant device discovery (hat-mqtt.md "Home Assistant")
// ---------------------------------------------------------------------
inline cJSON *ha_cmp(cJSON *cmps, const char *key, const char *platform,
                     const char *id, const char *name)
{
    cJSON *c = cJSON_CreateObject();
    cJSON_AddStringToObject(c, "p", platform);
    char uid[64];
    snprintf(uid, sizeof(uid), "%s_%s", id, key);
    cJSON_AddStringToObject(c, "unique_id", uid);
    cJSON_AddStringToObject(c, "name", name);
    cJSON_AddItemToObject(cmps, key, c);
    return c;
}

inline void ha_value_tpl(cJSON *c, const char *key)
{
    char t[96];
    snprintf(t, sizeof(t), "{{ value_json.%s }}", key);
    cJSON_AddStringToObject(c, "value_template", t);
}

// binary_sensor from a JSON boolean; null -> "None" = unknown in HA.
inline void ha_bool_tpl(cJSON *c, const char *key)
{
    char t[160];
    snprintf(t, sizeof(t),
             "{%% if value_json.%s is none %%}None{%% elif value_json.%s %%}ON"
             "{%% else %%}OFF{%% endif %%}", key, key);
    cJSON_AddStringToObject(c, "value_template", t);
}

// A diag key as a diagnostic sensor reading the diag topic.
inline cJSON *ha_diag(cJSON *cmps, const char *key, const char *name, const char *id,
                      const char *diag_topic, bool enabled)
{
    cJSON *c = ha_cmp(cmps, key, "sensor", id, name);
    cJSON_AddStringToObject(c, "state_topic", diag_topic);
    ha_value_tpl(c, key);
    cJSON_AddStringToObject(c, "entity_category", "diagnostic");
    if (!enabled) cJSON_AddBoolToObject(c, "enabled_by_default", false);
    return c;
}

// A light entity (MQTT light, template schema) on the shared state and
// command topics. `sfx` = "" or "_l1" / "_l2" (the state keys' suffix).
// With `present` false only the platform is published, which removes the
// entity from Home Assistant.
inline void ha_light(cJSON *cmps, const char *key, const char *name, const char *id,
                     const char *sfx, bool present, bool cct)
{
    if (!present) {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "p", "light");
        cJSON_AddItemToObject(cmps, key, c);
        return;
    }
    cJSON *c = ha_cmp(cmps, key, "light", id, name);
    cJSON_AddStringToObject(c, "schema", "template");
    char t[320];
    // Home Assistant brightness is 0..255, ours 0..254; never send 0 with ON.
    snprintf(t, sizeof(t),
             "{\"light%s\":\"ON\"{%% if brightness is defined %%},\"brightness%s\":"
             "{{ [1, (brightness * 254 / 255) | round | int] | max }}{%% endif %%}%s}",
             sfx, sfx,
             cct ? "{% if color_temp is defined %},\"color_temp\":{{ color_temp | int }}"
                   "{% endif %}"
                 : "");
    cJSON_AddStringToObject(c, "command_on_template", t);
    snprintf(t, sizeof(t), "{\"light%s\":\"OFF\"}", sfx);
    cJSON_AddStringToObject(c, "command_off_template", t);
    snprintf(t, sizeof(t), "{{ value_json.light%s | lower }}", sfx);
    cJSON_AddStringToObject(c, "state_template", t);
    snprintf(t, sizeof(t), "{{ (value_json.brightness%s * 255 / 254) | round | int }}", sfx);
    cJSON_AddStringToObject(c, "brightness_template", t);
    if (cct) {
        cJSON_AddStringToObject(c, "color_temp_template", "{{ value_json.color_temp }}");
        cJSON_AddNumberToObject(c, "min_mireds", LIGHT_MIRED_MIN);
        cJSON_AddNumberToObject(c, "max_mireds", LIGHT_MIRED_MAX);
    }
}

// `base` = "{site}/{id}". `has_rssi`: the link reports a radio signal.
// `light_type`: HATBUS_LIGHT_TYPE_*.
inline cJSON *build_discovery(const Identity &id, const char *base, bool has_rssi,
                              uint8_t light_type)
{
    char t_state[96], t_set[100], t_avail[110], t_diag[100];
    snprintf(t_state, sizeof(t_state), "%s", base);
    snprintf(t_set, sizeof(t_set), "%s/set", base);
    snprintf(t_avail, sizeof(t_avail), "%s/availability", base);
    snprintf(t_diag, sizeof(t_diag), "%s/diag", base);

    cJSON *r = cJSON_CreateObject();
    cJSON *dev = cJSON_AddObjectToObject(r, "dev");
    cJSON *ids = cJSON_AddArrayToObject(dev, "ids");
    cJSON_AddItemToArray(ids, cJSON_CreateString(id.id));
    cJSON_AddStringToObject(dev, "name", id.name);
    cJSON_AddStringToObject(dev, "mdl", MODEL);
    cJSON_AddStringToObject(dev, "mf", VENDOR);
    cJSON_AddStringToObject(dev, "sw", id.fw);
    cJSON_AddStringToObject(dev, "hw", HW);
    cJSON *o = cJSON_AddObjectToObject(r, "o");
    cJSON_AddStringToObject(o, "name", ORIGIN);
    cJSON_AddStringToObject(o, "sw", id.fw);
    cJSON_AddStringToObject(r, "state_topic", t_state);
    cJSON_AddStringToObject(r, "command_topic", t_set);
    cJSON *av = cJSON_AddArrayToObject(r, "availability");
    cJSON *a0 = cJSON_CreateObject();
    cJSON_AddStringToObject(a0, "topic", t_avail);
    cJSON_AddStringToObject(a0, "value_template", "{{ value_json.state }}");
    cJSON_AddItemToArray(av, a0);
    cJSON_AddNumberToObject(r, "qos", 1);

    cJSON *cmps = cJSON_AddObjectToObject(r, "cmps");
    const char *dev_id = id.id;

    // numeric access 1 -> sensor
    cJSON *c = ha_cmp(cmps, "height", "sensor", dev_id, "Height");
    cJSON_AddStringToObject(c, "device_class", "distance");
    cJSON_AddStringToObject(c, "unit_of_measurement", "mm");
    cJSON_AddStringToObject(c, "state_class", "measurement");
    ha_value_tpl(c, "height");

    c = ha_cmp(cmps, "moving", "binary_sensor", dev_id, "Moving");
    cJSON_AddStringToObject(c, "device_class", "moving");
    ha_bool_tpl(c, "moving");

    // enum access 1 -> sensor, device_class enum
    c = ha_cmp(cmps, "motion", "sensor", dev_id, "Motion");
    cJSON_AddStringToObject(c, "device_class", "enum");
    add_str_array(c, "options", MOTION_VALUES, 5);
    ha_value_tpl(c, "motion");

    c = ha_cmp(cmps, "calibrated", "binary_sensor", dev_id, "Calibrated");
    cJSON_AddStringToObject(c, "entity_category", "diagnostic");
    ha_bool_tpl(c, "calibrated");

    // category config + read-only: no entity_category (HA refuses config
    // on a read-only entity, §9).
    c = ha_cmp(cmps, "limit_min", "sensor", dev_id, "Lower limit");
    cJSON_AddStringToObject(c, "device_class", "distance");
    cJSON_AddStringToObject(c, "unit_of_measurement", "mm");
    ha_value_tpl(c, "limit_min");
    c = ha_cmp(cmps, "limit_max", "sensor", dev_id, "Upper limit");
    cJSON_AddStringToObject(c, "device_class", "distance");
    cJSON_AddStringToObject(c, "unit_of_measurement", "mm");
    ha_value_tpl(c, "limit_max");

    c = ha_cmp(cmps, "fault", "binary_sensor", dev_id, "Fault");
    cJSON_AddStringToObject(c, "device_class", "problem");
    cJSON_AddStringToObject(c, "entity_category", "diagnostic");
    ha_bool_tpl(c, "fault");
    c = ha_cmp(cmps, "fault_reason", "sensor", dev_id, "Fault reason");
    cJSON_AddStringToObject(c, "device_class", "enum");
    cJSON_AddStringToObject(c, "entity_category", "diagnostic");
    add_str_array(c, "options", FAULT_REASONS, FAULT_REASON_COUNT);
    ha_value_tpl(c, "fault_reason");
    c = ha_cmp(cmps, "cooldown", "sensor", dev_id, "Cooldown");
    cJSON_AddStringToObject(c, "device_class", "duration");
    cJSON_AddStringToObject(c, "unit_of_measurement", "s");
    cJSON_AddStringToObject(c, "entity_category", "diagnostic");
    ha_value_tpl(c, "cooldown");

    // Light: one entity (cct) or two (dual). The entities of the other
    // kinds are announced empty, so a changed `light_type` removes them.
    ha_light(cmps, "light", "Light", dev_id, "",
             light_type == HATBUS_LIGHT_TYPE_CCT, true);
    ha_light(cmps, "light_l1", "Light 1", dev_id, "_l1",
             light_type == HATBUS_LIGHT_TYPE_DUAL, false);
    ha_light(cmps, "light_l2", "Light 2", dev_id, "_l2",
             light_type == HATBUS_LIGHT_TYPE_DUAL, false);

    // Actions without arguments as buttons on the shared command topic.
    c = ha_cmp(cmps, "stop", "button", dev_id, "Stop");
    cJSON_AddStringToObject(c, "payload_press", "{\"action\":\"stop\"}");
    c = ha_cmp(cmps, "reboot", "button", dev_id, "Restart");
    cJSON_AddStringToObject(c, "device_class", "restart");
    cJSON_AddStringToObject(c, "entity_category", "config");
    cJSON_AddStringToObject(c, "payload_press", "{\"action\":\"reboot\"}");

    // diag keys: rssi / ip / uptime enabled; heap / reset / boot_count off.
    if (has_rssi) {
        c = ha_diag(cmps, "rssi", "Signal strength", dev_id, t_diag, true);
        cJSON_AddStringToObject(c, "device_class", "signal_strength");
        cJSON_AddStringToObject(c, "unit_of_measurement", "dBm");
        cJSON_AddStringToObject(c, "state_class", "measurement");
    }
    ha_diag(cmps, "ip", "IP address", dev_id, t_diag, true);
    c = ha_diag(cmps, "uptime", "Uptime", dev_id, t_diag, true);
    cJSON_AddStringToObject(c, "device_class", "duration");
    cJSON_AddStringToObject(c, "unit_of_measurement", "s");
    c = ha_diag(cmps, "heap", "Free heap", dev_id, t_diag, false);
    cJSON_AddStringToObject(c, "device_class", "data_size");
    cJSON_AddStringToObject(c, "unit_of_measurement", "B");
    cJSON_AddStringToObject(c, "state_class", "measurement");
    ha_diag(cmps, "reset", "Reset reason", dev_id, t_diag, false);
    c = ha_diag(cmps, "boot_count", "Boot count", dev_id, t_diag, false);
    cJSON_AddStringToObject(c, "state_class", "total_increasing");
    return r;
}

// ---------------------------------------------------------------------
// Device name validation (CMD_SET_NAME: up to 32 bytes UTF-8)
// ---------------------------------------------------------------------
// NUL within `cap` bytes, at most 32 bytes before it, well-formed UTF-8
// without control characters.
inline bool name_valid(const char *s, size_t cap)
{
    size_t n = 0;
    while (n < cap && s[n] != '\0') ++n;
    if (n >= cap || n > HATBUS_DEV_NAME_MAX - 1) return false;
    const auto *p = reinterpret_cast<const unsigned char *>(s);
    for (size_t i = 0; i < n;) {
        const unsigned char c = p[i];
        size_t len;
        uint32_t cp;
        if (c < 0x80)                { if (c < 0x20 || c == 0x7F) return false; ++i; continue; }
        else if ((c & 0xE0) == 0xC0) { len = 2; cp = c & 0x1F; }
        else if ((c & 0xF0) == 0xE0) { len = 3; cp = c & 0x0F; }
        else if ((c & 0xF8) == 0xF0) { len = 4; cp = c & 0x07; }
        else return false;
        if (i + len > n) return false;
        for (size_t k = 1; k < len; ++k) {
            if ((p[i + k] & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (p[i + k] & 0x3F);
        }
        // Overlong forms, surrogates, beyond U+10FFFF.
        if ((len == 2 && cp < 0x80) || (len == 3 && cp < 0x800) ||
            (len == 4 && cp < 0x10000) || cp > 0x10FFFF ||
            (cp >= 0xD800 && cp <= 0xDFFF)) {
            return false;
        }
        i += len;
    }
    return true;
}

} // namespace payload
} // namespace hat::net

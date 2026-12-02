// hat_net settings store — see hat_net_config.hpp for the model.

#include "hat_net_config.hpp"

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "nvs.h"

namespace hat::net::config {

static const char *TAG = "net_cfg";

bool valid_site(const char *v)
{
    const size_t n = strlen(v);
    if (n < 2 || n > 8) return false;
    for (size_t i = 0; i < n; ++i) {
        const char c = v[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return false;
    }
    return true;
}

bool valid_cc(const char *v)
{
    return strlen(v) == 2 && v[0] >= 'A' && v[0] <= 'Z' && v[1] >= 'A' && v[1] <= 'Z';
}

bool valid_wifi_pass(const char *v)
{
    const size_t n = strlen(v);
    if (n == 64) {                      // raw WPA PSK: 64 hex digits
        for (size_t i = 0; i < n; ++i) {
            if (!isxdigit((unsigned char)v[i])) return false;
        }
        return true;
    }
    if (n < 8 || n > 63) return false;  // WPA passphrase: 8..63 characters
    for (size_t i = 0; i < n; ++i) {
        if ((unsigned char)v[i] < 0x20 || v[i] == 0x7f) return false;
    }
    return true;
}

namespace {

bool valid_ap_pass(const char *v) { return strlen(v) >= 8; }

bool valid_light_type(const char *v)
{
    return strcmp(v, "none") == 0 || strcmp(v, "cct") == 0 || strcmp(v, "dual") == 0;
}

constexpr const char *TZ_DEFAULT = "CET-1CEST,M3.5.0,M10.5.0/3";

// Key, type, string default, int default, min, max, max_len, flags, help, validator.
const Item ITEMS[] = {
    { "name", Type::Str, "", 0, 0, 0, 32, PORTAL,
      "Device name (empty = device id)", nullptr },
    { "site", Type::Str, "lab", 0, 0, 0, 8, PORTAL,
      "Site prefix for MQTT topics ([a-z0-9]{2,8})", valid_site },
    { "tz", Type::Str, TZ_DEFAULT, 0, 0, 0, 63, PORTAL,
      "Time zone (POSIX TZ string)", nullptr },
    { "ntp", Type::Str, "pool.ntp.org", 0, 0, 0, 63, REBOOT,
      "Fallback NTP server (DHCP-provided servers win)", nullptr },
    { "wifi_ssid", Type::Str, "", 0, 0, 0, 32, PORTAL,
      "Wi-Fi network (SSID)", nullptr },
    // 64, not 63 (the longest passphrase): a 64-hex-digit raw WPA PSK is
    // a valid credential too.
    { "wifi_pass", Type::Str, "", 0, 0, 0, 64, SECRET | PORTAL,
      "Wi-Fi password (8-63 characters or 64 hex digits, empty = open)", valid_wifi_pass },
    { "wifi_cc", Type::Str, "CZ", 0, 0, 0, 2, 0,
      "Wi-Fi country code (ISO alpha-2)", valid_cc },
    { "wifi_noip_h", Type::Int, nullptr, 0, 0, 168, 0, 0,
      "Restart after this many hours without an IP (0 = never)", nullptr },
    { "mqtt_uri", Type::Str, "", 0, 0, 0, 127, PORTAL,
      "MQTT broker, e.g. 192.168.1.10 or mqtt://host:1883 (empty = off)", nullptr },
    { "mqtt_user", Type::Str, "", 0, 0, 0, 63, PORTAL,
      "MQTT user", nullptr },
    { "mqtt_pass", Type::Str, "", 0, 0, 0, 63, SECRET | PORTAL,
      "MQTT password", nullptr },
    { "ha_disc", Type::Bool, nullptr, 0, 0, 1, 0, PORTAL,
      "Home Assistant discovery (unset = on for site 'home')", nullptr },
    { "ap_pass", Type::Str, "", 0, 0, 0, 63, SECRET,
      "Setup AP password (empty = shared default)", valid_ap_pass },
    { "light_type", Type::Str, "none", 0, 0, 0, 4, 0,
      "Light output: none, cct (tunable white: cold on 1, warm on 2) or dual (two strips)",
      valid_light_type },
};
constexpr size_t N_ITEMS = sizeof(ITEMS) / sizeof(ITEMS[0]);

// ---- one-time migration from the untyped store ----
constexpr const char *VER_KEY = "cfg_ver";
constexpr uint8_t     CFG_VER = 1;

struct Value {
    Type    type;
    int32_t i;
    char    s[VALUE_MAX];
};

enum class VErr { Ok, Format, Range, Length };

esp_err_t verr_to_esp(VErr e)
{
    switch (e) {
    case VErr::Ok:     return ESP_OK;
    case VErr::Length: return ESP_ERR_INVALID_SIZE;
    default:           return ESP_ERR_INVALID_ARG;
    }
}

// Is a value acceptable for this item (type, range, length, validator)?
VErr check(const Item &it, const Value &v)
{
    if (v.type != it.type) return VErr::Format;
    switch (it.type) {
    case Type::Int:
        return (v.i < it.min || v.i > it.max) ? VErr::Range : VErr::Ok;
    case Type::Bool:
        return (v.i == 0 || v.i == 1) ? VErr::Ok : VErr::Range;
    case Type::Str:
        if (strnlen(v.s, sizeof(v.s)) > it.max_len) return VErr::Length;
        // Empty is always valid; the validator judges real values only.
        if (v.s[0] != '\0' && it.validate && !it.validate(v.s)) return VErr::Format;
        return VErr::Ok;
    }
    return VErr::Format;
}

// Text (console, portal) -> typed value, validated.
VErr parse(const Item &it, const char *in, Value *out)
{
    memset(out, 0, sizeof(*out));
    out->type = it.type;
    if (!in) return VErr::Format;
    switch (it.type) {
    case Type::Int: {
        if (in[0] == '\0' || isspace((unsigned char)in[0])) return VErr::Format;
        char *end = nullptr;
        errno = 0;
        const long long n = strtoll(in, &end, 10);
        if (*end != '\0') return VErr::Format;
        if (errno == ERANGE || n < INT32_MIN || n > INT32_MAX) return VErr::Range;
        out->i = (int32_t)n;
        break;
    }
    case Type::Bool:
        if (!strcasecmp(in, "1") || !strcasecmp(in, "true") || !strcasecmp(in, "on") ||
            !strcasecmp(in, "yes")) {
            out->i = 1;
        } else if (!strcasecmp(in, "0") || !strcasecmp(in, "false") ||
                   !strcasecmp(in, "off") || !strcasecmp(in, "no")) {
            out->i = 0;
        } else {
            return VErr::Format;
        }
        break;
    case Type::Str:
        if (strlen(in) > it.max_len) return VErr::Length;
        strlcpy(out->s, in, sizeof(out->s));
        break;
    }
    return check(it, *out);
}

void default_value(const Item &it, Value *v)
{
    memset(v, 0, sizeof(*v));
    v->type = it.type;
    if (it.type == Type::Str) strlcpy(v->s, it.def_str ? it.def_str : "", sizeof(v->s));
    else                      v->i = it.def_int;
}

// Stored value of `it` through an open handle. False when missing, of
// another type or invalid (the default applies then).
bool load_h(nvs_handle_t h, const Item &it, Value *v)
{
    memset(v, 0, sizeof(*v));
    v->type = it.type;
    esp_err_t e = ESP_FAIL;
    switch (it.type) {
    case Type::Str: {
        size_t len = sizeof(v->s);
        e = nvs_get_str(h, it.key, v->s, &len);
        break;
    }
    case Type::Int:
        e = nvs_get_i32(h, it.key, &v->i);
        break;
    case Type::Bool: {
        uint8_t b = 0;
        e = nvs_get_u8(h, it.key, &b);
        v->i = b;
        break;
    }
    }
    return e == ESP_OK && check(it, *v) == VErr::Ok;
}

bool load(const Item &it, Value *v)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    const bool ok = load_h(h, it, v);
    nvs_close(h);
    return ok;
}

void effective(const Item &it, Value *v)
{
    if (!load(it, v)) default_value(it, v);
}

bool same(const Value &a, const Value &b)
{
    return a.type == b.type &&
           (a.type == Type::Str ? strcmp(a.s, b.s) == 0 : a.i == b.i);
}

esp_err_t store_h(nvs_handle_t h, const Item &it, const Value &v)
{
    switch (it.type) {
    case Type::Str:  return nvs_set_str(h, it.key, v.s);
    case Type::Int:  return nvs_set_i32(h, it.key, v.i);
    case Type::Bool: return nvs_set_u8(h, it.key, (uint8_t)(v.i ? 1 : 0));
    }
    return ESP_ERR_INVALID_ARG;
}

// ---- lock, transaction, callbacks ----
SemaphoreHandle_t s_lock = nullptr;           // recursive
StaticSemaphore_t s_lock_buf;
portMUX_TYPE      s_init_mux = portMUX_INITIALIZER_UNLOCKED;

struct Staged {
    const Item *it;      // nullptr = slot unused
    Value       v;
};
Staged      *s_staged = nullptr;              // N_ITEMS slots, heap
bool         s_txn_active = false;
bool         s_txn_failed = false;
TaskHandle_t s_txn_owner = nullptr;

constexpr size_t MAX_CHANGE_FNS = 6;
ChangeFn     s_change_fns[MAX_CHANGE_FNS] = {};
size_t       s_n_change = 0;

char         s_id[16] = "";

void ensure_lock()
{
    if (s_lock) return;
    portENTER_CRITICAL(&s_init_mux);
    if (!s_lock) s_lock = xSemaphoreCreateRecursiveMutexStatic(&s_lock_buf);
    portEXIT_CRITICAL(&s_init_mux);
}

void lock()   { ensure_lock(); xSemaphoreTakeRecursive(s_lock, portMAX_DELAY); }
void unlock() { xSemaphoreGiveRecursive(s_lock); }

bool own_txn()
{
    return s_txn_active && s_txn_owner == xTaskGetCurrentTaskHandle();
}

void notify(const char *key)
{
    for (size_t f = 0; f < s_n_change; ++f) s_change_fns[f](key);
}

void end_txn()
{
    if (s_staged) {
        for (size_t i = 0; i < N_ITEMS; ++i) {
            // Wipe staged values (passwords) instead of leaving them in RAM.
            volatile char *p = s_staged[i].v.s;
            for (size_t k = 0; k < sizeof(s_staged[i].v.s); ++k) p[k] = 0;
            s_staged[i].it = nullptr;
        }
    }
    s_txn_active = false;
    s_txn_failed = false;
    s_txn_owner  = nullptr;
}

void migrate()
{
    nvs_handle_t h;
    esp_err_t e = nvs_open(NS, NVS_READWRITE, &h);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open(%s): %s - settings read as defaults", NS, esp_err_to_name(e));
        return;
    }
    uint8_t ver = 0;
    if (nvs_get_u8(h, VER_KEY, &ver) == ESP_OK && ver == CFG_VER) {
        nvs_close(h);
        return;
    }

    int moved = 0;
    // mqtt_prefix -> site, only when it is a valid site name.
    char prefix[72];
    size_t len = sizeof(prefix);
    if (nvs_get_str(h, "mqtt_prefix", prefix, &len) == ESP_OK) {
        Value cur;
        const Item *site = find("site");
        if (load_h(h, *site, &cur)) {
            ESP_LOGW(TAG, "migration: mqtt_prefix dropped (site already set)");
        } else if (valid_site(prefix)) {
            if (nvs_set_str(h, "site", prefix) == ESP_OK) {
                ESP_LOGI(TAG, "migration: mqtt_prefix -> site \"%s\"", prefix);
                ++moved;
            }
        } else {
            ESP_LOGW(TAG, "migration: mqtt_prefix \"%s\" is not a valid site "
                          "([a-z0-9]{2,8}) - dropped, site stays \"lab\"", prefix);
        }
    }
    // Keys that no longer exist.
    static const char *const GONE[] = { "mqtt_prefix", "device_id", "ota_url", "ota_channel" };
    for (const char *k : GONE) {
        const esp_err_t r = nvs_erase_key(h, k);
        if (r == ESP_OK) {
            ESP_LOGI(TAG, "migration: %s removed", k);
            ++moved;
        }
    }
    // Same-named keys stay as they are (they were strings, still are).
    // Report the ones the new limits reject: they read as the default.
    for (const Item &it : ITEMS) {
        Value v;
        if (it.type != Type::Str) continue;
        size_t l = sizeof(v.s);
        if (nvs_get_str(h, it.key, v.s, &l) != ESP_OK) continue;
        v.type = Type::Str;
        v.i = 0;
        if (check(it, v) != VErr::Ok) {
            ESP_LOGW(TAG, "migration: stored %s is not valid any more (limit %u) - "
                          "the default applies until it is set again",
                     it.key, (unsigned)it.max_len);
        }
    }
    e = nvs_set_u8(h, VER_KEY, CFG_VER);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "migration: commit failed: %s", esp_err_to_name(e));
    } else if (moved) {
        ESP_LOGI(TAG, "migration to settings v%u done", (unsigned)CFG_VER);
    }
}

} // namespace

// ---------------------------------------------------------------------
// registry
// ---------------------------------------------------------------------
const Item *find(const char *key)
{
    if (!key) return nullptr;
    for (const Item &it : ITEMS) {
        if (strcmp(it.key, key) == 0) return &it;
    }
    return nullptr;
}

size_t count() { return N_ITEMS; }

const Item *item(size_t index) { return index < N_ITEMS ? &ITEMS[index] : nullptr; }

esp_err_t init()
{
    ensure_lock();
    lock();
    if (!s_staged) {
        s_staged = static_cast<Staged *>(calloc(N_ITEMS, sizeof(Staged)));
    }
    migrate();
    unlock();
    (void)device_id();
    return s_staged ? ESP_OK : ESP_ERR_NO_MEM;
}

// ---------------------------------------------------------------------
// reads
// ---------------------------------------------------------------------
esp_err_t get_str(const char *key, char *buf, size_t len)
{
    const Item *it = find(key);
    if (len) buf[0] = '\0';
    if (!it) return ESP_ERR_NOT_FOUND;
    Value v;
    effective(*it, &v);
    if (it->type == Type::Str) strlcpy(buf, v.s, len);
    else                       snprintf(buf, len, "%ld", (long)v.i);
    return ESP_OK;
}

int32_t get_int(const char *key)
{
    const Item *it = find(key);
    if (!it || it->type == Type::Str) return 0;
    Value v;
    effective(*it, &v);
    return v.i;
}

bool get_bool(const char *key) { return get_int(key) != 0; }

bool is_set(const char *key)
{
    const Item *it = find(key);
    Value v;
    return it && load(*it, &v);
}

const char *source(const char *key) { return is_set(key) ? "nvs" : "default"; }

void format(const Item &it, char *out, size_t cap)
{
    Value v;
    effective(it, &v);
    if (it.flags & SECRET) {
        // The value never leaves this module; a non-empty default is masked too.
        strlcpy(out, (it.type == Type::Str ? v.s[0] != '\0' : true) ? "***" : "", cap);
        return;
    }
    switch (it.type) {
    case Type::Str:  strlcpy(out, v.s, cap); break;
    case Type::Int:  snprintf(out, cap, "%ld", (long)v.i); break;
    case Type::Bool: strlcpy(out, v.i ? "1" : "0", cap); break;
    }
}

// ---------------------------------------------------------------------
// writes
// ---------------------------------------------------------------------
const char *err_str(esp_err_t err)
{
    switch (err) {
    case ESP_OK:                return "ok";
    case ESP_ERR_NOT_FOUND:     return "unknown_key";
    case ESP_ERR_INVALID_ARG:   return "invalid_value";
    case ESP_ERR_INVALID_SIZE:  return "too_long";
    case ESP_ERR_INVALID_STATE: return "transaction_failed";
    case ESP_ERR_NO_MEM:        return "too_many_keys";
    default:                    return "storage_error";
    }
}

esp_err_t validate(const char *key, const char *value)
{
    const Item *it = find(key);
    if (!it) return ESP_ERR_NOT_FOUND;
    Value v;
    return verr_to_esp(parse(*it, value, &v));
}

esp_err_t begin()
{
    if (own_txn()) return ESP_ERR_INVALID_STATE;
    lock();
    if (!s_staged) {
        unlock();
        return ESP_ERR_NO_MEM;
    }
    s_txn_active = true;
    s_txn_failed = false;
    s_txn_owner  = xTaskGetCurrentTaskHandle();
    return ESP_OK;
}

void abort()
{
    if (!own_txn()) return;
    end_txn();
    unlock();
}

esp_err_t set(const char *key, const char *value)
{
    if (!own_txn()) {
        // Outside a transaction: a one-key transaction.
        esp_err_t e = begin();
        if (e != ESP_OK) return e;
        e = set(key, value);
        if (e != ESP_OK) {
            abort();
            return e;
        }
        return commit();
    }
    const Item *it = find(key);
    if (!it) {
        s_txn_failed = true;
        return ESP_ERR_NOT_FOUND;
    }
    Staged *slot = nullptr;
    for (size_t i = 0; i < N_ITEMS; ++i) {
        if (s_staged[i].it == it) { slot = &s_staged[i]; break; }   // set twice: last wins
        if (!slot && s_staged[i].it == nullptr) slot = &s_staged[i];
    }
    if (!slot) {
        s_txn_failed = true;
        return ESP_ERR_NO_MEM;
    }
    Value v;
    const esp_err_t e = verr_to_esp(parse(*it, value, &v));
    if (e != ESP_OK) {
        s_txn_failed = true;
        return e;
    }
    slot->it = it;
    slot->v  = v;
    return ESP_OK;
}

esp_err_t commit()
{
    if (!own_txn()) return ESP_ERR_INVALID_STATE;
    if (s_txn_failed) {
        abort();
        return ESP_ERR_INVALID_STATE;
    }
    // Everything staged is already parsed and validated: write it all.
    bool changed[N_ITEMS] = {};
    nvs_handle_t h;
    esp_err_t e = nvs_open(NS, NVS_READWRITE, &h);
    if (e == ESP_OK) {
        for (size_t i = 0; i < N_ITEMS && e == ESP_OK; ++i) {
            const Staged &st = s_staged[i];
            if (!st.it) continue;
            Value old;
            if (!load_h(h, *st.it, &old)) default_value(*st.it, &old);
            changed[st.it - ITEMS] = !same(old, st.v);
            e = store_h(h, *st.it, st.v);
        }
        const esp_err_t c = nvs_commit(h);
        if (e == ESP_OK) e = c;
        nvs_close(h);
    }
    end_txn();
    unlock();
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "commit failed: %s", esp_err_to_name(e));
        return e;
    }
    for (size_t i = 0; i < N_ITEMS; ++i) {
        if (changed[i]) notify(ITEMS[i].key);
    }
    return ESP_OK;
}

esp_err_t reset(const char *key)
{
    const Item *it = find(key);
    if (!it) return ESP_ERR_NOT_FOUND;
    lock();
    nvs_handle_t h;
    esp_err_t e = nvs_open(NS, NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_erase_key(h, it->key);
        if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;
        if (e == ESP_OK) e = nvs_commit(h);
        nvs_close(h);
    }
    unlock();
    if (e == ESP_OK) notify(it->key);
    return e;
}

esp_err_t factory_reset()
{
    lock();
    nvs_handle_t h;
    esp_err_t e = nvs_open(NS, NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_erase_all(h);
        if (e == ESP_OK) e = nvs_commit(h);
        nvs_close(h);
    }
    unlock();
    ESP_LOGW(TAG, "factory reset: %s", esp_err_to_name(e));
    return e;
}

esp_err_t on_change(ChangeFn fn)
{
    if (!fn) return ESP_ERR_INVALID_ARG;
    lock();
    esp_err_t e = ESP_OK;
    if (s_n_change >= MAX_CHANGE_FNS) e = ESP_ERR_NO_MEM;
    else s_change_fns[s_n_change++] = fn;
    unlock();
    return e;
}

// ---------------------------------------------------------------------
// identity
// ---------------------------------------------------------------------
const char *device_id()
{
    if (s_id[0] == '\0') {
        uint8_t mac[6] = {};
        esp_efuse_mac_get_default(mac);
        char tmp[sizeof(s_id)];
        snprintf(tmp, sizeof(tmp), "hat-%02x%02x%02x", mac[3], mac[4], mac[5]);
        // Same result from every task: a racing second writer writes the same.
        memcpy(s_id, tmp, sizeof(s_id));
    }
    return s_id;
}

void device_name(char *buf, size_t len)
{
    if (get_str("name", buf, len) != ESP_OK || buf[0] == '\0') {
        strlcpy(buf, device_id(), len);
    }
}

bool ha_disc_effective()
{
    if (is_set("ha_disc")) return get_bool("ha_disc");
    char site[16];
    get_str("site", site, sizeof(site));
    return strcmp(site, "home") == 0;
}

void ap_password(char *buf, size_t len)
{
    if (get_str("ap_pass", buf, len) != ESP_OK || buf[0] == '\0') {
        strlcpy(buf, AP_PASS_DEFAULT, len);
    }
}

esp_err_t load(Settings *out)
{
    memset(out, 0, sizeof(*out));
    get_str("name", out->name, sizeof(out->name));
    get_str("site", out->site, sizeof(out->site));
    get_str("tz", out->tz, sizeof(out->tz));
    get_str("ntp", out->ntp, sizeof(out->ntp));
    get_str("wifi_ssid", out->wifi_ssid, sizeof(out->wifi_ssid));
    get_str("wifi_pass", out->wifi_pass, sizeof(out->wifi_pass));
    get_str("wifi_cc", out->wifi_cc, sizeof(out->wifi_cc));
    out->wifi_noip_h = get_int("wifi_noip_h");
    get_str("mqtt_uri", out->mqtt_uri, sizeof(out->mqtt_uri));
    get_str("mqtt_user", out->mqtt_user, sizeof(out->mqtt_user));
    get_str("mqtt_pass", out->mqtt_pass, sizeof(out->mqtt_pass));
    out->ha_disc = ha_disc_effective();
    ap_password(out->ap_pass, sizeof(out->ap_pass));
    return ESP_OK;
}

} // namespace hat::net::config

// hat_net settings store (NVS namespace "hat_net").
//
// Typed settings on top of compiled defaults. The external contract (keys,
// types, limits, flags, console output) is the table below; MQTT, the setup
// portal and the console all go through it.
//
//   key          type  limit       default                       flags
//   -----------  ----  ----------  ----------------------------  ---------------
//   name         str   32          ""  (= device id)             portal
//   site         str   8           "lab"  [a-z0-9]{2,8}          portal
//   tz           str   63          "CET-1CEST,M3.5.0,M10.5.0/3"  portal
//   ntp          str   63          "pool.ntp.org"                reboot
//   wifi_ssid    str   32          ""                            portal
//   wifi_pass    str   64          ""  (64 = raw hex PSK)        secret, portal
//   wifi_cc      str   2           "CZ"  [A-Z]{2}
//   wifi_noip_h  int   0..168      0  (restart after N h without IP, 0 = never)
//   mqtt_uri     str   127         ""  (empty = MQTT off)        portal
//   mqtt_user    str   63          ""                            portal
//   mqtt_pass    str   63          ""                            secret, portal
//   ha_disc      bool              0  (unset = on for site "home") portal
//   ap_pass      str   63          ""  (= shared default, >= 8)  secret
//
// Storage: str -> nvs str, int -> nvs i32, bool -> nvs u8. A stored empty
// string is a value (it overrides a non-empty default); reset() erases the
// key so the default applies again. Reads always return a value: the stored
// one, or the default when the key is missing, has another type or fails
// validation.
//
// Writes are transactions: every value is parsed and validated before
// anything is written; one bad value and nothing is stored. Commit writes
// all keys with one nvs_commit, then calls the on_change callbacks for the
// keys whose effective value changed - from the committing task, with the
// store's lock released. Not crash-atomic (NVS writes key by key).
//
// Thread safety: every function may be called from any task except the
// control loop (NVS access, mutex). The transaction lock is held from
// begin() to commit()/abort(): never wait for the network inside it.

#pragma once

#include <cstddef>
#include <cstdint>
#include "esp_err.h"

namespace hat::net::config {

constexpr const char *NS = "hat_net";

enum class Type : uint8_t { Str, Int, Bool };

enum Flag : uint8_t {
    SECRET = 1u << 0,   // never printed or published; shows as "***" / ""
    REBOOT = 1u << 1,   // applied after a reboot
    PORTAL = 1u << 2,   // offered by the provisioning portal
};

constexpr size_t KEY_MAX   = 15;    // NVS key limit
constexpr size_t VALUE_MAX = 128;   // longest string value (127) + NUL

struct Item {
    const char *key;
    Type        type;
    const char *def_str;                 // Str
    int32_t     def_int;                 // Int, Bool
    int32_t     min, max;                // Int
    uint16_t    max_len;                 // Str (bytes, without NUL)
    uint8_t     flags;
    const char *help;
    bool      (*validate)(const char *); // Str, non-empty values only
};

// Once, before any other call (hat::net::start() does it). Runs the
// one-time migration from the pre-typed store. Idempotent.
esp_err_t init();

// ---- registry ----
const Item *find(const char *key);
size_t      count();
const Item *item(size_t index);          // nullptr past the end

// ---- reads (always a value) ----
// Unknown key: buf = "" / 0 / false and, for get_str, ESP_ERR_NOT_FOUND.
esp_err_t get_str(const char *key, char *buf, size_t len);
int32_t   get_int(const char *key);
bool      get_bool(const char *key);
bool      is_set(const char *key);                 // a valid value is stored
const char *source(const char *key);               // "nvs" | "default"
// Display form: secrets "***" (non-empty) or "", ints decimal, bools 0/1.
void      format(const Item &it, char *out, size_t cap);

// ---- writes ----
esp_err_t begin();                                  // takes the lock
esp_err_t set(const char *key, const char *value);  // stages (or 1-key txn)
esp_err_t commit();                                 // validate-all, write, notify
void      abort();                                  // drop staged values
esp_err_t validate(const char *key, const char *value);   // dry run
esp_err_t reset(const char *key);                   // erase -> default; notifies
// Erases namespace "hat_net" only (boot counter, calibration, presets
// survive). No callbacks: reboot afterwards.
esp_err_t factory_reset();

// ESP_ERR_NOT_FOUND "unknown_key", INVALID_ARG "invalid_value",
// INVALID_SIZE "too_long", INVALID_STATE "transaction_failed",
// NO_MEM "too_many_keys", anything else "storage_error".
const char *err_str(esp_err_t err);

using ChangeFn = void (*)(const char *key);
esp_err_t on_change(ChangeFn fn);                  // up to 6 callbacks

// ---- identity ----
const char *device_id();                       // "hat-" + last 3 MAC bytes, hex
void        device_name(char *buf, size_t len); // `name`, or the device id
bool        ha_disc_effective();               // ha_disc, unset: site == "home"
// Setup-AP password: `ap_pass`, or the shared default when empty.
void        ap_password(char *buf, size_t len);
constexpr const char *AP_PASS_DEFAULT = "yaw-setup";

// Validators (also usable by the portal).
bool valid_site(const char *v);   // [a-z0-9]{2,8}
bool valid_cc(const char *v);     // [A-Z]{2}
bool valid_wifi_pass(const char *v);   // 8..63 printable chars, or 64 hex digits

// ---------------------------------------------------------------------
// Compatibility snapshot for the existing hat_net modules: every setting
// in one struct, filled from the store.
// ---------------------------------------------------------------------
struct Settings {
    char    name[33];
    char    site[9];
    char    tz[64];
    char    ntp[64];
    char    wifi_ssid[33];
    char    wifi_pass[65];   // up to 64 (raw hex PSK) + NUL
    char    wifi_cc[3];
    int32_t wifi_noip_h;
    char    mqtt_uri[128];
    char    mqtt_user[64];
    char    mqtt_pass[64];
    bool    ha_disc;         // effective value (ha_disc_effective())
    char    ap_pass[64];     // effective value (ap_password())
};

// Fill *out from the store. Never fails.
esp_err_t load(Settings *out);

} // namespace hat::net::config

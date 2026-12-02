// Portal logic that needs nothing but the settings store and cJSON: the
// /api/schema document, /api/apply validation and the Wi-Fi QR text.
// Kept free of esp_http_server / esp_wifi so it builds and runs on the host
// (unit tests).
#pragma once

#include <cstddef>
#include "cJSON.h"
#include "esp_err.h"
#include "hat_net_config.hpp"

namespace hat::net::prov {

// Backslash-escape \ ; , : " (WIFI: QR syntax, ZXing). False = no room.
bool qr_escape(const char *in, char *out, size_t cap);

// "WIFI:T:WPA;S:<ssid>;P:<pass>;;" into out[cap]. When the escaped password
// does not fit, the P: part is left out (the phone then asks for it) and
// false is returned; true = the password is in the text.
bool wifi_qr(char *out, size_t cap, const char *ssid, const char *pass);

// GET /api/schema: {id, name, fw, ap_default, fields:[...]} for every
// setting flagged PORTAL. Secrets carry no value. nullptr = no memory.
cJSON *schema_json(const char *fw_version);

// The setup AP still uses the shared default password.
bool ap_pass_is_default();

// A validated /api/apply request: settings to commit in one transaction,
// plus the Wi-Fi credentials to test first.
struct Pending {
    struct Kv {
        const config::Item *it;
        char                value[config::VALUE_MAX];
    };
    static constexpr size_t MAX_KV = 20;
    Kv     kv[MAX_KV];
    size_t n;
    char   ssid[33];
    char   pass[65];
};

// Parse and validate an /api/apply body ({values:{key:value}, ap_pass?}).
// Rules: only PORTAL keys; secrets are write-only (empty =
// unchanged; Wi-Fi: unchanged only for the same SSID, a new SSID with an
// empty password is an open network); an unset setting submitted at its
// default stays unset; wifi_ssid is required; while the AP password is the
// default a new one (>= 8 chars, != default) is required.
// ESP_OK: *out is filled. Otherwise *err is the reason (config::err_str
// vocabulary, "bad_request" or "ap_pass_required") and *err_key the key
// (may be nullptr). *out is wiped either way on failure.
esp_err_t parse_apply(const char *body, Pending *out, const char **err, const char **err_key);

// Zero passwords and values.
void wipe_pending(Pending *p);

// Commit everything in *p in one settings transaction (wifi_ssid/wifi_pass
// included as staged). On failure *bad_key names the offending key.
esp_err_t commit_pending(const Pending &p, const char **bad_key);

} // namespace hat::net::prov

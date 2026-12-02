// Pure OTA decision logic: no ESP-IDF dependencies, so the same code is
// compiled by the firmware (net_ota.cpp, net_panel_ota.cpp) and can be
// compiled into a host-side unit test. Keep it that way: <cstring>/<cstdint>
// only.
//
// Reason strings are the ones listed in shared/docs/hat-mqtt.md "Firmware
// updates".
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace hat::net::ota::logic {

constexpr size_t VERSION_MAX = 32;   // incl. NUL, = esp_app_desc_t::version
constexpr size_t URL_MAX     = 256;  // incl. NUL

// ---- semantic version "X.Y.Z" (digits only, no prefix/suffix) ----------

struct Semver {
    uint32_t major, minor, patch;
};

// Strict: exactly three dot-separated decimal numbers, each 1..9 digits.
inline bool semver_parse(const char *s, Semver *out)
{
    if (!s) return false;
    uint32_t part[3] = {0, 0, 0};
    for (int i = 0; i < 3; ++i) {
        int digits = 0;
        while (*s >= '0' && *s <= '9') {
            if (++digits > 9) return false;
            part[i] = part[i] * 10 + (uint32_t)(*s - '0');
            ++s;
        }
        if (digits == 0) return false;
        if (i < 2) {
            if (*s != '.') return false;
            ++s;
        }
    }
    if (*s != '\0') return false;
    if (out) *out = {part[0], part[1], part[2]};
    return true;
}

enum class Cmp { Older, Same, Newer, Unknown };

// `candidate` relative to `running`. Two non-semver strings that are equal
// compare as Same; anything else that does not parse is Unknown.
inline Cmp version_cmp(const char *candidate, const char *running)
{
    Semver a, b;
    if (!semver_parse(candidate, &a) || !semver_parse(running, &b)) {
        return (candidate && running && strcmp(candidate, running) == 0) ? Cmp::Same
                                                                        : Cmp::Unknown;
    }
    if (a.major != b.major) return a.major < b.major ? Cmp::Older : Cmp::Newer;
    if (a.minor != b.minor) return a.minor < b.minor ? Cmp::Older : Cmp::Newer;
    if (a.patch != b.patch) return a.patch < b.patch ? Cmp::Older : Cmp::Newer;
    return Cmp::Same;
}

// Version policy shared by the request gate and the image check.
// nullptr = allowed. `bad` = version that rolled back before ("" = none).
inline const char *version_gate(const char *candidate, const char *running,
                                const char *bad, bool force)
{
    if (force) return nullptr;
    if (bad && bad[0] && candidate && strcmp(candidate, bad) == 0) return "rolled_back_version";
    switch (version_cmp(candidate, running)) {
    case Cmp::Same:    return "same_version";
    case Cmp::Older:   return "downgrade";
    case Cmp::Unknown: return "unknown_version";
    case Cmp::Newer:   return nullptr;
    }
    return "unknown_version";
}

// ---- request fields --------------------------------------------------------

inline int hexnib(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Exactly 64 hex digits (either case).
inline bool parse_sha256(const char *hex, uint8_t out[32])
{
    if (!hex || strlen(hex) != 64) return false;
    for (int i = 0; i < 32; ++i) {
        const int hi = hexnib(hex[2 * i]), lo = hexnib(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (uint8_t)(hi * 16 + lo);
    }
    return true;
}

// http:// or https:// with a host, printable ASCII without spaces, < URL_MAX.
inline bool url_ok(const char *url)
{
    if (!url) return false;
    const size_t n = strlen(url);
    if (n >= URL_MAX) return false;
    size_t host;
    if (strncmp(url, "http://", 7) == 0)       host = 7;
    else if (strncmp(url, "https://", 8) == 0) host = 8;
    else return false;
    if (n <= host || url[host] == '/') return false;
    for (size_t i = 0; i < n; ++i) {
        const unsigned char c = (unsigned char)url[i];
        if (c <= 0x20 || c >= 0x7f) return false;
    }
    return true;
}

enum class Target { Driver, Panel };

// "driver" (also the default when absent) | "panel". False = bad_target.
inline bool parse_target(const char *s, Target *out)
{
    if (!s || strcmp(s, "driver") == 0) { *out = Target::Driver; return true; }
    if (strcmp(s, "panel") == 0)        { *out = Target::Panel;  return true; }
    return false;
}

// Request-level checks that do not depend on device state, in this order
// (bad_url, bad_sha256, bad_version, version policy when `version` given).
// nullptr = ok. `version` may be nullptr (not given).
inline const char *validate_request(const char *url, const char *sha_hex,
                                    const char *version, bool force,
                                    const char *running, const char *bad,
                                    uint8_t sha_out[32])
{
    if (!url_ok(url)) return "bad_url";
    if (!parse_sha256(sha_hex, sha_out)) return "bad_sha256";
    if (version) {
        if (!version[0] || strlen(version) >= VERSION_MAX) return "bad_version";
        return version_gate(version, running, bad, force);
    }
    return nullptr;
}

// ---- ESP-IDF app image: the app descriptor in the first bytes -------------
//
// esp_image_header_t (24 B) + the first esp_image_segment_header_t (8 B),
// then esp_app_desc_t (bootloader_support/include/esp_app_format.h,
// esp_app_format/include/esp_app_desc.h). net_ota.cpp static_asserts these
// numbers against the real IDF structs.
constexpr size_t   IMAGE_HEADER_SIZE   = 24;
constexpr size_t   SEGMENT_HEADER_SIZE = 8;
constexpr size_t   APP_DESC_OFFSET     = IMAGE_HEADER_SIZE + SEGMENT_HEADER_SIZE;  // 32
constexpr size_t   APP_DESC_SIZE       = 256;
constexpr uint8_t  IMAGE_MAGIC         = 0xE9;
constexpr uint32_t APP_DESC_MAGIC      = 0xABCD5432;
constexpr size_t   DESC_OFF_VERSION    = 16;   // char[32]
constexpr size_t   DESC_OFF_PROJECT    = 48;   // char[32]
constexpr size_t   IMAGE_OFF_CHIP_ID   = 12;   // uint16_t, esp_image_header_t::chip_id

struct AppInfo {
    uint16_t chip_id;
    char     version[VERSION_MAX];
    char     project[32];
};

// Parse the first `len` bytes of an image file. nullptr = ok, else a reason:
// "image_too_short" | "not_an_app_image".
inline const char *parse_app_image(const uint8_t *buf, size_t len, AppInfo *out)
{
    if (len < APP_DESC_OFFSET + APP_DESC_SIZE) return "image_too_short";
    if (buf[0] != IMAGE_MAGIC) return "not_an_app_image";
    const uint8_t *d = buf + APP_DESC_OFFSET;
    const uint32_t magic = (uint32_t)d[0] | (uint32_t)d[1] << 8 |
                           (uint32_t)d[2] << 16 | (uint32_t)d[3] << 24;
    if (magic != APP_DESC_MAGIC) return "not_an_app_image";
    out->chip_id = (uint16_t)(buf[IMAGE_OFF_CHIP_ID] | buf[IMAGE_OFF_CHIP_ID + 1] << 8);
    memcpy(out->version, d + DESC_OFF_VERSION, sizeof(out->version));
    out->version[sizeof(out->version) - 1] = '\0';
    memcpy(out->project, d + DESC_OFF_PROJECT, sizeof(out->project));
    out->project[sizeof(out->project) - 1] = '\0';
    return nullptr;
}

// Image-level checks, before the first byte is written, in this order:
// project name, requested version, version policy. nullptr = ok.
inline const char *check_image(const AppInfo &img, const char *expect_project,
                               const char *requested_version /* "" = none */,
                               const char *running, const char *bad, bool force)
{
    if (strcmp(img.project, expect_project) != 0) return "wrong_project";
    if (requested_version && requested_version[0] &&
        strcmp(img.version, requested_version) != 0) {
        return "version_mismatch";
    }
    return version_gate(img.version, running, bad, force);
}

// ---- progress events: at most every 5 % AND 2 s -----------------------------

struct Throttle {
    int     last_pct = 0;
    int64_t last_ms  = 0;
};

// The start event (pct 0) is sent by the caller and resets the throttle.
inline bool throttle_pass(Throttle &t, int pct, int64_t now_ms)
{
    if (pct - t.last_pct >= 5 && now_ms - t.last_ms >= 2000) {
        t.last_pct = pct;
        t.last_ms  = now_ms;
        return true;
    }
    return false;
}

} // namespace hat::net::ota::logic

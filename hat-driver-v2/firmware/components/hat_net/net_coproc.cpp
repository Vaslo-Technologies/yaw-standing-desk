// Wi-Fi co-processor (ESP32-C6) firmware update, driven from the P4.
//
// The C6 runs the ESP-Hosted "network_adapter" firmware; the P4 talks to it
// over SDIO. Host and co-processor must run the same ESP-Hosted major.minor
// or RPCs may time out. Boards leave the factory with an old C6 image, so
// the P4 updates it through the ESP-Hosted OTA RPCs - no extra wiring.
//
// Source of the image: a staging region in the `storage` partition
// (REGION_OFFSET; the panel OTA staging uses the start). tools/build_c6.sh
// builds the image from the ESP-Hosted sources pinned in this project and
// wraps it in a small header; tools/flash_c6.sh writes it there over USB.
//
//   region + 0   CoprocHeader (64 B): magic, image size, SHA-256
//   region + 64  the ESP-IDF app image (network_adapter.bin)
//
// A panel image may be staged at the start of the same partition
// (tools/flash_panel.sh, net_panel_ota.cpp); both can be staged in one
// session. Order: C6 first (it restarts the chip), the panel relay waits
// for check_done().
//
// At boot the net task calls maybe_update() once, before Wi-Fi starts:
//   * no / invalid staged image                 -> nothing
//   * C6 already on the host's major.minor      -> nothing
//   * this exact image was already tried        -> nothing (no boot loop)
//   * otherwise: take the motion interlock, stream the image to the C6,
//     activate it and restart the P4 (ESP-Hosted wants both sides fresh).
// The panel shows the usual "Updating desk controller" overlay meanwhile.

#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_hosted.h"
#include "esp_hosted_api_types.h"
#include "esp_hosted_host_fw_ver.h"
#include "esp_hosted_ota.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "mbedtls/sha256.h"
#include "nvs.h"
#include "net_internal.hpp"

namespace hat::net::coproc {

static const char *TAG = "coproc";

namespace {

constexpr char     MAGIC[8]      = { 'H', 'A', 'T', 'C', '6', 'F', 'W', '1' };
constexpr size_t   HEADER_SIZE   = 64;
constexpr size_t   CHUNK         = 1400;       // per OTA_WRITE RPC
constexpr int      LOCK_WAIT_MS  = 30000;
constexpr const char *NVS_NS     = "hat_ota";
constexpr const char *NVS_TRIED  = "c6_tried";  // first 8 B of the tried image's SHA

struct __attribute__((packed)) CoprocHeader {
    char     magic[8];
    uint32_t size;          // bytes of the app image that follows
    uint8_t  sha256[32];    // of those bytes
    uint8_t  reserved[HEADER_SIZE - 8 - 4 - 32];
};
static_assert(sizeof(CoprocHeader) == HEADER_SIZE, "header layout");

bool tried_before(const uint8_t sha[32])
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return false;
    uint8_t got[8] = {};
    size_t len = sizeof(got);
    const bool same = nvs_get_blob(h, NVS_TRIED, got, &len) == ESP_OK &&
                      len == sizeof(got) && memcmp(got, sha, sizeof(got)) == 0;
    nvs_close(h);
    return same;
}

void mark_tried(const uint8_t sha[32])
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, NVS_TRIED, sha, 8);
    nvs_commit(h);
    nvs_close(h);
}

// SHA-256 of `len` bytes at `off` in the partition.
esp_err_t sha_of(const esp_partition_t *p, size_t off, size_t len, uint8_t out[32])
{
    uint8_t *buf = static_cast<uint8_t *>(malloc(4096));
    if (!buf) return ESP_ERR_NO_MEM;
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);
    esp_err_t e = ESP_OK;
    for (size_t done = 0, n = 0; done < len; ++n) {
        const size_t l = (len - done) < 4096 ? (len - done) : 4096;
        e = esp_partition_read(p, off + done, buf, l);
        if (e != ESP_OK) break;
        mbedtls_sha256_update(&ctx, buf, l);
        done += l;
        if ((n & 15) == 15) vTaskDelay(1);
    }
    mbedtls_sha256_finish(&ctx, out);
    mbedtls_sha256_free(&ctx);
    free(buf);
    return e;
}

// "2.12.7" -> major/minor. False if it does not parse.
bool parse_version(const char *s, unsigned *major, unsigned *minor)
{
    return sscanf(s, "%u.%u", major, minor) == 2;
}

} // namespace

} // namespace hat::net::coproc

namespace hat::net {

bool flash_range_safe(const esp_partition_t *p, size_t offset, size_t len)
{
    constexpr size_t LIMIT = 16u * 1024 * 1024;
    const size_t end = (size_t)p->address + offset + len;
    if (offset + len > p->size || end > LIMIT) {
        ESP_LOGE("flash", "partition '%s' range 0x%x+0x%x ends at 0x%x - above 16 MB "
                          "it would wrap onto the app; refused (fix partitions.csv)",
                 p->label, (unsigned)offset, (unsigned)len, (unsigned)end);
        return false;
    }
    return true;
}

} // namespace hat::net

namespace hat::net::coproc {

namespace {
char         s_fw_ver[24] = "";     // C6 firmware version, "" = unknown
portMUX_TYPE s_ver_mux = portMUX_INITIALIZER_UNLOCKED;
std::atomic<bool> s_check_done{false};

void cache_version()
{
    esp_hosted_coprocessor_fwver_t v = {};
    if (esp_hosted_get_coprocessor_fwversion(&v) != ESP_OK) return;
    char buf[sizeof(s_fw_ver)];
    snprintf(buf, sizeof(buf), "%" PRIu32 ".%" PRIu32 ".%" PRIu32, v.major1, v.minor1, v.patch1);
    taskENTER_CRITICAL(&s_ver_mux);
    memcpy(s_fw_ver, buf, sizeof(s_fw_ver));
    taskEXIT_CRITICAL(&s_ver_mux);
}
} // namespace

bool fw_version(char *buf, size_t len)
{
    if (len == 0) return false;
    taskENTER_CRITICAL(&s_ver_mux);
    strncpy(buf, s_fw_ver, len - 1);
    taskEXIT_CRITICAL(&s_ver_mux);
    buf[len - 1] = '\0';
    return buf[0] != '\0';
}

bool check_done() { return s_check_done.load(); }

namespace {
void maybe_update_impl();
}

void maybe_update()
{
    maybe_update_impl();            // returns unless it restarts the chip
    s_check_done.store(true);
}

namespace {

void maybe_update_impl()
{
    cache_version();    // for diag coproc_fw (one RPC, the link is up here)

    const esp_partition_t *stg = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "storage");
    if (!stg || !flash_range_safe(stg, REGION_OFFSET, REGION_SIZE)) return;

    CoprocHeader hdr;
    if (esp_partition_read(stg, REGION_OFFSET, &hdr, sizeof(hdr)) != ESP_OK) return;
    if (memcmp(hdr.magic, MAGIC, sizeof(MAGIC)) != 0) return;     // nothing staged
    if (hdr.size < 1024 || hdr.size > REGION_SIZE - HEADER_SIZE) {
        ESP_LOGW(TAG, "staged C6 image: bad size %" PRIu32 " - ignored", hdr.size);
        return;
    }
    const size_t img = REGION_OFFSET + HEADER_SIZE;

    // ESP-IDF image for the C6 with an app descriptor?
    esp_image_header_t ih;
    esp_app_desc_t     ad;
    if (esp_partition_read(stg, img, &ih, sizeof(ih)) != ESP_OK ||
        esp_partition_read(stg, img + sizeof(esp_image_header_t) +
                                sizeof(esp_image_segment_header_t), &ad, sizeof(ad)) != ESP_OK) {
        return;
    }
    if (ih.magic != ESP_IMAGE_HEADER_MAGIC || ih.chip_id != ESP_CHIP_ID_ESP32C6 ||
        ad.magic_word != ESP_APP_DESC_MAGIC_WORD) {
        ESP_LOGW(TAG, "staged image is not an ESP32-C6 app - ignored");
        return;
    }
    ad.version[sizeof(ad.version) - 1] = '\0';
    unsigned img_major = 0, img_minor = 0;
    if (!parse_version(ad.version, &img_major, &img_minor) ||
        img_major != ESP_HOSTED_VERSION_MAJOR_1 || img_minor != ESP_HOSTED_VERSION_MINOR_1) {
        ESP_LOGW(TAG, "staged C6 image is ESP-Hosted %s, host is %d.%d.%d - ignored "
                      "(rebuild it with tools/build_c6.sh)", ad.version,
                 ESP_HOSTED_VERSION_MAJOR_1, ESP_HOSTED_VERSION_MINOR_1,
                 ESP_HOSTED_VERSION_PATCH_1);
        return;
    }

    // What runs on the C6 now? 0.0.0 = firmware too old to report it.
    esp_hosted_coprocessor_fwver_t cur = {};
    if (esp_hosted_get_coprocessor_fwversion(&cur) != ESP_OK) {
        ESP_LOGW(TAG, "C6 version unknown (RPC failed) - assuming an old firmware");
        cur = {};
    }
    if (cur.major1 == ESP_HOSTED_VERSION_MAJOR_1 && cur.minor1 == ESP_HOSTED_VERSION_MINOR_1) {
        ESP_LOGI(TAG, "C6 firmware %" PRIu32 ".%" PRIu32 ".%" PRIu32 " matches the host",
                 cur.major1, cur.minor1, cur.patch1);
        return;
    }

    uint8_t sha[32];
    if (sha_of(stg, img, hdr.size, sha) != ESP_OK || memcmp(sha, hdr.sha256, 32) != 0) {
        ESP_LOGE(TAG, "staged C6 image is corrupt (SHA-256 mismatch) - re-flash it");
        return;
    }
    if (tried_before(sha)) {
        ESP_LOGE(TAG, "C6 still on %" PRIu32 ".%" PRIu32 ".%" PRIu32 " although image %s "
                      "was already sent - not retrying. Flash the C6 over its UART.",
                 cur.major1, cur.minor1, cur.patch1, ad.version);
        return;
    }

    ESP_LOGW(TAG, "updating C6 firmware %" PRIu32 ".%" PRIu32 ".%" PRIu32 " -> %s "
                  "(%" PRIu32 " bytes)", cur.major1, cur.minor1, cur.patch1,
             ad.version, hdr.size);
    // A panel relay (USB-staged image) holds the interlock and the worker;
    // a restart now would cut it. Normally C6 goes first (the panel relay
    // waits for check_done()); this only happens when Wi-Fi came up late.
    if (ota::busy()) {
        ESP_LOGW(TAG, "another update runs - C6 update postponed to the next boot");
        return;
    }
    if (!ota::acquire_motion_lock(LOCK_WAIT_MS)) {
        ESP_LOGW(TAG, "desk busy - C6 update postponed to the next boot");
        return;
    }
    mark_tried(sha);   // before the first write: a crash mid-way must not loop

    ota::report(ota::DEV_DRIVER, HATBUS_OTA_FLASHING, 0, ad.version, nullptr);
    esp_err_t e = esp_hosted_slave_ota_begin();
    uint8_t *buf = static_cast<uint8_t *>(malloc(CHUNK));
    if (!buf) e = ESP_ERR_NO_MEM;
    for (size_t done = 0; e == ESP_OK && done < hdr.size;) {
        const size_t l = (hdr.size - done) < CHUNK ? (hdr.size - done) : CHUNK;
        e = esp_partition_read(stg, img + done, buf, l);
        if (e == ESP_OK) e = esp_hosted_slave_ota_write(buf, l);
        done += l;
        ota::report(ota::DEV_DRIVER, HATBUS_OTA_FLASHING, (int)(done * 100 / hdr.size),
                    ad.version, nullptr);
    }
    free(buf);
    if (e == ESP_OK) e = esp_hosted_slave_ota_end();
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "C6 update failed: %s - the C6 keeps its old firmware",
                 esp_err_to_name(e));
        ota::report(ota::DEV_DRIVER, HATBUS_OTA_FAILED, 0, ad.version, "C6 update failed");
        ota::release_motion_lock();
        return;
    }
    // activate() exists from ESP-Hosted 2.6 on; older C6 firmware switches
    // to the new image by itself at OTA end.
    if (cur.major1 > 2 || (cur.major1 == 2 && cur.minor1 > 5)) {
        e = esp_hosted_slave_ota_activate();
        if (e != ESP_OK) ESP_LOGW(TAG, "C6 activate: %s", esp_err_to_name(e));
    }
    ESP_LOGW(TAG, "C6 firmware %s written - restarting to resync", ad.version);
    ota::report(ota::DEV_DRIVER, HATBUS_OTA_REBOOTING, 100, ad.version, nullptr);
    vTaskDelay(pdMS_TO_TICKS(1500));    // let the panel show it, logs flush
    esp_restart();
}

} // namespace

} // namespace hat::net::coproc

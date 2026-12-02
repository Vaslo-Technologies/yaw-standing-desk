// Panel firmware relay: get a hat_panel image into the raw `storage`
// partition, check it, push it to the panel over HAT Bus (OTA_BEGIN /
// OTA_DATA / OTA_END, answered by CMD_OTA_ACK), and judge the result by the
// panel's next HELLO. Two sources share the check + relay code:
//
//  * HTTP (`action: "ota"` with `target: "panel"`, console `ota ... panel`):
//    downloaded to `storage` + 0.
//  * USB: tools/flash_panel.sh writes a header + the image with esptool
//    while a computer is on the driver's USB-C ("panel flash via the driver");
//    queued at boot by net_ota.cpp usb_tick().
//
// USB staging layout (offsets in `storage`, flash 0x840000):
//
//   0x000000  UsbHeader, alone in its 4 KB sector (rest 0xFF):
//               +0   magic    "HATPNFW1"
//               +8   size     u32 LE, bytes of the image
//               +12  sha256   32 B, of the image bytes
//               +44  state    u32: 0xFFFFFFFF pending (just staged),
//                             0x0000FFFF armed (claimed by this boot),
//                             0x00000000 relay started
//               +48  reserved 16 B (0xFF)
//   0x001000  the hat_panel app image (.bin as built), max USB_IMAGE_MAX
//   0x600000  end (coproc::REGION_OFFSET, the C6 image follows)
//
// The image is meant for the panel that is connected when
// tools/flash_panel.sh runs, i.e. at the boot right after staging (after
// the C6 restart if a C6 image was staged too). Rules:
//  * The first boot that is ready to relay arms the header (`state` only
//    ever loses bits, so it is programmed in place without an erase).
//  * Armed, but no panel within USB_PANEL_WAIT_MS, or its link drops before
//    the relay starts -> discarded (`panel_not_connected`). A panel plugged
//    in later never gets it.
//  * Any later boot that finds an armed or started header discards it
//    (`stale_image` / `relay_interrupted`), e.g. after a power cut
//    mid-relay: the panel keeps its old image, re-run the script.
//  * Every outcome of the relay itself - ok, rolled back, failed, invalid
//    image, `busy` - erases the header sector. So an image is relayed at
//    most once, to the panel that was there.
// A USB-staged image skips the version policy (like `force`): flashing it is
// an explicit user action. Project, size and SHA-256 are still checked.
// An HTTP panel update overwrites the header sector, i.e. cancels it.
//
// Checks, in order: HTTP 200 with a Content-Length (`no_length` without
// one) that fits the staging area; before the first byte is staged the app
// descriptor (offset 32 of the file) - project name `hat_panel`, requested
// version, version policy against the panel's running version (HELLO);
// SHA-256 over the exact file bytes while streaming; the staged bytes read
// back and hashed again. The panel verifies the SHA-256 itself as well.
//
// This code runs on the OTA worker task. It never touches the UART: each
// frame goes into a small queue that the control loop drains (paced by the
// UART TX ring), and the panel's CMD_OTA_ACKs come back through another
// queue. The desk motion interlock is held for the whole job.
//
// Transfer rules (hatbus_proto.h):
//  * always continue from the panel's `next_offset`;
//  * send-ahead window of WINDOW chunks; the panel ignores out-of-order
//    data and repeats its expected offset -> a repeated offset rewinds;
//  * no progress for HATBUS_OTA_ACK_TIMEOUT_MS -> re-send from the last
//    acknowledged offset; HATBUS_OTA_IDLE_ABORT_MS without progress ->
//    give up (the panel aborts on its own at the same point).
//
// MQTT events (target "panel"): download (HTTP into staging) -> verify ->
// download with "stage":"relay" (HAT Bus transfer) -> reboot; then nothing
// on success (diag panel_ota=ok, panel_fw), `rolled_back` or `failed`.

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "mbedtls/sha256.h"
#include "net_internal.hpp"

namespace hat::net::ota {

static const char *TAG = "panel_ota";
static const char *TAG_USB = "panel_usb";

using logic::Target;

namespace {

constexpr const char *PANEL_PROJECT  = "hat_panel";
constexpr int     WINDOW            = 4;        // chunks in flight (~800 B)
constexpr int     LOCK_WAIT_MS      = 2 * 60 * 1000;
constexpr int     BEGIN_RETRY_MS    = 5000;     // panel may erase its slot first
constexpr int     BEGIN_TRIES       = 6;
constexpr int     END_RETRY_MS      = 10000;    // panel hashes + validates
constexpr int     END_TRIES         = 3;
constexpr int64_t HELLO_WAIT_MS     = 120 * 1000;
constexpr size_t  PAGE              = 4096;
constexpr size_t  ERASE_BLOCK       = 64 * 1024;
// The C6 image lives above coproc::REGION_OFFSET in the same partition.
constexpr size_t  STAGING_MAX       = coproc::REGION_OFFSET;

// ---- USB staging (layout in the file comment) ----
constexpr char     USB_MAGIC[8]     = { 'H', 'A', 'T', 'P', 'N', 'F', 'W', '1' };
constexpr size_t   USB_HEADER_SIZE  = 64;
constexpr size_t   USB_IMAGE_OFF    = 0x1000;
constexpr size_t   USB_IMAGE_MAX    = STAGING_MAX - USB_IMAGE_OFF;
constexpr size_t   USB_STATE_OFF    = 44;
constexpr uint32_t USB_ST_PENDING   = 0xFFFFFFFFu;
constexpr uint32_t USB_ST_ARMED     = 0x0000FFFFu;
constexpr uint32_t USB_ST_STARTED   = 0x00000000u;

struct __attribute__((packed)) UsbHeader {
    char     magic[8];
    uint32_t size;
    uint8_t  sha256[32];
    uint32_t state;
    uint8_t  reserved[USB_HEADER_SIZE - 48];
};
static_assert(sizeof(UsbHeader) == USB_HEADER_SIZE, "USB header layout");
static_assert(offsetof(UsbHeader, state) == USB_STATE_OFF, "USB header state");

struct Img {
    uint32_t    base;       // offset of the image in `storage`
    uint32_t    size;
    uint8_t     sha256[32];
    char        version[logic::VERSION_MAX];
    const char *source;     // MQTT event `source`, nullptr = HTTP (key omitted)
};

const char *ack_reason(uint8_t st)
{
    switch (st) {
    case HATBUS_OTA_ACK_BAD_STATE: return "panel_state";
    case HATBUS_OTA_ACK_BAD_SIZE:  return "too_big";
    case HATBUS_OTA_ACK_FLASH:     return "panel_flash";
    case HATBUS_OTA_ACK_SHA:       return "sha256_mismatch";
    case HATBUS_OTA_ACK_IMAGE:     return "image_invalid";
    case HATBUS_OTA_ACK_SHORT:     return "short_read";
    default:                       return "panel_error";
    }
}

void send_abort()
{
    BusFrame f = {};
    f.type = HATBUS_OTA_ABORT;
    f.len  = 0;
    bridge::panel_tx_flush();
    bridge::panel_tx_push(f, 500);
}

// Stream the image into the staging partition, checking the descriptor
// before the first write. nullptr = ok (img filled), else the reason.
const char *download(const esp_partition_t *stg, const Job &j, Img *img)
{
    char running[logic::VERSION_MAX], bad[logic::VERSION_MAX];
    bridge::panel_version(running, sizeof(running));
    panel_bad(bad, sizeof(bad));

    esp_http_client_config_t hc = {};
    hc.url               = j.url;
    hc.timeout_ms        = 15000;
    hc.buffer_size       = 4096;
    hc.keep_alive_enable = true;
    if (strncmp(j.url, "https://", 8) == 0) hc.crt_bundle_attach = esp_crt_bundle_attach;
    esp_http_client_handle_t c = esp_http_client_init(&hc);
    if (!c) return "bad_url";

    const char *fail = nullptr;
    uint8_t *buf = (uint8_t *)malloc(PAGE);
    int64_t clen = 0;
    if (!buf) {
        fail = "no_mem";
    } else if (esp_http_client_open(c, 0) != ESP_OK) {
        fail = "connect_failed";
    } else {
        clen = esp_http_client_fetch_headers(c);
        const int status = esp_http_client_get_status_code(c);
        if (status != 200) {
            ESP_LOGE(TAG, "image HTTP %d", status);
            fail = "http_status";
        } else if (clen <= 0) {
            fail = "no_length";     // the staging erase + relay need the size up front
        } else if (clen > (int64_t)STAGING_MAX) {
            fail = "too_big";
        }
    }

    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    mbedtls_sha256_starts(&sha, 0);
    uint32_t off = 0;
    logic::Throttle thr;
    thr.last_ms = now_ms();
    while (!fail) {
        // Fill a full page (the last one may be short).
        size_t fill = 0;
        while (fill < PAGE) {
            const int r = esp_http_client_read(c, (char *)buf + fill, PAGE - fill);
            if (r < 0) { fail = "read_failed"; break; }
            if (r == 0) break;
            fill += (size_t)r;
        }
        if (fail || fill == 0) break;
        if (off + fill > (uint64_t)clen) { fail = "too_big"; break; }
        if (off == 0) {
            logic::AppInfo info;
            fail = logic::parse_app_image(buf, fill, &info);
            if (!fail) {
                fail = logic::check_image(info, PANEL_PROJECT, j.version, running, bad, j.force);
                if (fail) {
                    ESP_LOGE(TAG, "image %.32s %.32s refused (%s); panel runs %s", info.project,
                             info.version, fail, running);
                }
            }
            if (fail) break;
            snprintf(img->version, sizeof(img->version), "%s", info.version);
            ESP_LOGI(TAG, "panel update %s -> %s (%lld bytes)", running, info.version,
                     (long long)clen);
        }
        if (off % ERASE_BLOCK == 0) {
            size_t span = (((size_t)clen + PAGE - 1) & ~(PAGE - 1)) - off;
            if (span > ERASE_BLOCK) span = ERASE_BLOCK;
            if (esp_partition_erase_range(stg, off, span) != ESP_OK) {
                fail = "flash_write";
                break;
            }
        }
        if (esp_partition_write(stg, off, buf, fill) != ESP_OK) { fail = "flash_write"; break; }
        mbedtls_sha256_update(&sha, buf, fill);
        off += (uint32_t)fill;
        const int pct = (int)((int64_t)off * 100 / clen);
        report(DEV_PANEL, HATBUS_OTA_DOWNLOADING, pct, img->version, nullptr);
        if (logic::throttle_pass(thr, pct, now_ms())) {
            emit(Target::Panel, "download", pct, img->version, nullptr);
        }
        if (fill < PAGE) break;          // end of stream
    }
    uint8_t digest[32];
    mbedtls_sha256_finish(&sha, digest);
    mbedtls_sha256_free(&sha);
    free(buf);
    esp_http_client_close(c);
    esp_http_client_cleanup(c);

    if (!fail && off == 0) fail = "image_too_short";
    if (!fail && off != (uint64_t)clen) fail = "short_read";
    if (fail) return fail;

    img->size = off;
    memcpy(img->sha256, j.sha256, 32);
    report(DEV_PANEL, HATBUS_OTA_VERIFYING, 0, img->version, nullptr);
    emit(Target::Panel, "verify", 100, img->version, nullptr);
    if (memcmp(digest, j.sha256, 32) != 0) return "sha256_mismatch";
    uint8_t rb[32];
    if (sha256_of_partition(stg, off, rb) != ESP_OK || memcmp(rb, digest, 32) != 0) {
        return "readback_mismatch";
    }
    return nullptr;
}

// Wait for an ack of `phase`; other phases are stale and dropped.
bool wait_ack(uint8_t phase, int timeout_ms, hatbus_ota_ack_t *out)
{
    const int64_t until = now_ms() + timeout_ms;
    while (true) {
        const int64_t left = until - now_ms();
        if (left <= 0) return false;
        if (bridge::panel_ack_wait(out, (int)left) && out->phase == phase) return true;
    }
}

// Push the staged image to the panel. nullptr = the panel accepted it.
const char *transfer(const esp_partition_t *stg, const Img &m)
{
    bridge::panel_tx_flush();
    bridge::panel_ack_flush();

    // ---- BEGIN ----
    BusFrame f = {};
    hatbus_ota_begin_t b = {};
    b.size = m.size;
    memcpy(b.sha256, m.sha256, sizeof(b.sha256));
    snprintf(b.version, sizeof(b.version), "%s", m.version);
    f.type = HATBUS_OTA_BEGIN;
    f.len  = sizeof(b);
    memcpy(f.payload, &b, sizeof(b));
    hatbus_ota_ack_t a = {};
    bool begun = false;
    for (int t = 0; t < BEGIN_TRIES && !begun; ++t) {
        if (!bridge::panel_tx_push(f, 1000)) continue;
        if (wait_ack(HATBUS_OTA_BEGIN, BEGIN_RETRY_MS, &a)) begun = true;
    }
    if (!begun) return "panel_timeout";
    if (a.status != HATBUS_OTA_ACK_OK) return ack_reason(a.status);
    if (a.next_offset > m.size) return "panel_error";

    // ---- DATA ----
    constexpr uint32_t CHUNK = HATBUS_OTA_CHUNK_MAX;
    uint32_t acked    = a.next_offset;
    uint32_t send_ptr = acked;
    bool     rewound  = false;
    int      low_streak = 0;
    int64_t  last_progress = now_ms();
    int64_t  resend_at     = last_progress + HATBUS_OTA_ACK_TIMEOUT_MS;
    hatbus_ota_data_hdr_t hdr;
    logic::Throttle thr;
    thr.last_ms = last_progress;
    emit(Target::Panel, "download", 0, m.version, nullptr, "relay", m.source);

    while (acked < m.size) {
        while (send_ptr < m.size && send_ptr < acked + WINDOW * CHUNK) {
            const uint32_t n = (m.size - send_ptr) < CHUNK ? (m.size - send_ptr) : CHUNK;
            hdr.offset = send_ptr;
            memcpy(f.payload, &hdr, sizeof(hdr));
            if (esp_partition_read(stg, m.base + send_ptr, f.payload + sizeof(hdr), n) !=
                ESP_OK) {
                send_abort();
                return "readback_mismatch";
            }
            f.type = HATBUS_OTA_DATA;
            f.len  = (uint8_t)(sizeof(hdr) + n);
            if (!bridge::panel_tx_push(f, 100)) break;   // control loop paces us
            send_ptr += n;
        }

        if (bridge::panel_ack_wait(&a, 50) && a.phase == HATBUS_OTA_DATA) {
            if (a.status != HATBUS_OTA_ACK_OK) {
                send_abort();
                return ack_reason(a.status);
            }
            if (a.next_offset > m.size) {
                send_abort();
                return "panel_error";
            }
            if (a.next_offset < acked) {
                // Up to WINDOW answers to older frames are stale; more than
                // that means the panel really went back (restarted the
                // transfer) - follow it, as the protocol says.
                if (++low_streak > WINDOW) {
                    bridge::panel_tx_flush();
                    acked = send_ptr = a.next_offset;
                    low_streak = 0;
                    rewound    = false;
                }
            } else {
                low_streak = 0;
            }
            if (a.next_offset > acked) {
                acked = a.next_offset;
                if (send_ptr < acked) send_ptr = acked;
                rewound       = false;
                last_progress = now_ms();
                resend_at     = last_progress + HATBUS_OTA_ACK_TIMEOUT_MS;
                const int pct = (int)((int64_t)acked * 100 / m.size);
                report(DEV_PANEL, HATBUS_OTA_FLASHING, pct, m.version, nullptr);
                if (logic::throttle_pass(thr, pct, last_progress)) {
                    emit(Target::Panel, "download", pct, m.version, nullptr, "relay",
                         m.source);
                }
            } else if (a.next_offset == acked && send_ptr > acked && !rewound) {
                // Panel repeats its expected offset: a chunk got lost.
                bridge::panel_tx_flush();
                send_ptr = acked;
                rewound  = true;
            }
        }

        const int64_t now = now_ms();
        if (now - last_progress >= HATBUS_OTA_IDLE_ABORT_MS) {
            ESP_LOGE(TAG, "panel stopped answering at %u/%u", (unsigned)acked, (unsigned)m.size);
            send_abort();
            return "panel_timeout";
        }
        if (now >= resend_at) {
            bridge::panel_tx_flush();
            send_ptr  = acked;
            rewound   = false;
            resend_at = now + HATBUS_OTA_ACK_TIMEOUT_MS;
        }
    }

    // ---- END ----
    f.type = HATBUS_OTA_END;
    f.len  = 0;
    bool ended = false;
    for (int t = 0; t < END_TRIES && !ended; ++t) {
        if (!bridge::panel_tx_push(f, 1000)) continue;
        if (wait_ack(HATBUS_OTA_END, END_RETRY_MS, &a)) ended = true;
    }
    if (!ended) return "panel_timeout";
    if (a.status != HATBUS_OTA_ACK_OK) return ack_reason(a.status);
    return nullptr;
}

// Shared by both sources, from "image staged and checked" on: push it to
// the panel and judge the result by the next HELLO. The caller holds the
// motion interlock (and releases it). `accepted` runs once the panel took
// the image (OTA_END ok), before it reboots. nullptr = finished (ok or
// rolled_back, already recorded), else the failure reason.
const char *relay(const esp_partition_t *stg, const Img &img, const char *old_ver,
                  void (*accepted)(const esp_partition_t *))
{
    if (!bridge::panel_link_alive()) return "panel_not_connected";
    report(DEV_PANEL, HATBUS_OTA_FLASHING, 0, img.version, nullptr);
    const char *fail = transfer(stg, img);
    if (fail) return fail;
    if (accepted) accepted(stg);

    // Panel verified, switched its boot slot and reboots now.
    const uint32_t hellos = bridge::panel_hello_count();
    report(DEV_PANEL, HATBUS_OTA_REBOOTING, 100, img.version, nullptr);
    emit(Target::Panel, "reboot", 100, img.version, nullptr, nullptr, img.source);
    const int64_t until = now_ms() + HELLO_WAIT_MS;
    while (now_ms() < until && bridge::panel_hello_count() == hellos) {
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    if (bridge::panel_hello_count() == hellos) return "no_hello";

    char pv[logic::VERSION_MAX];
    bridge::panel_version(pv, sizeof(pv));
    if (strcmp(pv, img.version) == 0) {
        ESP_LOGI(TAG, "panel runs %s - update ok", pv);
        report(DEV_PANEL, HATBUS_OTA_OK, 100, img.version, nullptr);
        panel_set_result("ok", nullptr);
    } else if (strcmp(pv, old_ver) == 0) {
        ESP_LOGW(TAG, "panel came back with %s - update to %s ROLLED BACK", pv, img.version);
        report(DEV_PANEL, HATBUS_OTA_ROLLED_BACK, 0, img.version, nullptr);
        panel_set_result("rolled_back", img.version);   // also emits rolled_back
    } else {
        ESP_LOGE(TAG, "panel came back with %s (expected %s)", pv[0] ? pv : "(none)",
                 img.version);
        return "unexpected_version";
    }
    return nullptr;
}

const esp_partition_t *staging()
{
    const esp_partition_t *stg = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "storage");
    if (!stg || !flash_range_safe(stg, 0, STAGING_MAX)) return nullptr;
    return stg;
}

const char *run_http(const Job &j, char *ver, size_t ver_len)
{
    const esp_partition_t *stg = staging();
    if (!stg) return "no_staging";
    if (!acquire_motion_lock(LOCK_WAIT_MS)) return "busy";

    Img img = {};
    img.base = 0;
    snprintf(img.version, sizeof(img.version), "%s", j.version);
    report(DEV_PANEL, HATBUS_OTA_DOWNLOADING, 0, img.version, nullptr);
    emit(Target::Panel, "download", 0, img.version, nullptr);

    char old_ver[logic::VERSION_MAX];
    bridge::panel_version(old_ver, sizeof(old_ver));
    const char *fail = download(stg, j, &img);
    snprintf(ver, ver_len, "%s", img.version);
    if (!fail) fail = relay(stg, img, old_ver, nullptr);
    release_motion_lock();
    return fail;            // the worker reports a failure (event failed, diag)
}

// ---- USB-staged image ----

void usb_clear(const esp_partition_t *stg)
{
    const esp_err_t e = esp_partition_erase_range(stg, 0, PAGE);
    if (e == ESP_OK) {
        ESP_LOGI(TAG_USB, "staged image cleared");
    } else {
        ESP_LOGE(TAG_USB, "clearing the staged image failed: %s", esp_err_to_name(e));
    }
}

void usb_mark(const esp_partition_t *stg, uint32_t state)
{
    const esp_err_t e = esp_partition_write(stg, USB_STATE_OFF, &state, sizeof(state));
    if (e != ESP_OK) ESP_LOGE(TAG_USB, "marking the attempt failed: %s", esp_err_to_name(e));
}

const char *run_usb_staged(const esp_partition_t *stg, char *ver, size_t ver_len)
{
    UsbHeader h;
    if (esp_partition_read(stg, 0, &h, sizeof(h)) != ESP_OK ||
        memcmp(h.magic, USB_MAGIC, sizeof(USB_MAGIC)) != 0) {
        return "no_staging";              // vanished since usb_tick() looked
    }
    if (h.state != USB_ST_ARMED) return "stale_image";   // usb_tick() arms it
    if (h.size < logic::APP_DESC_OFFSET + logic::APP_DESC_SIZE || h.size > USB_IMAGE_MAX) {
        ESP_LOGE(TAG_USB, "staged image: bad size %u", (unsigned)h.size);
        return h.size > USB_IMAGE_MAX ? "too_big" : "image_too_short";
    }

    // Descriptor first: a driver image staged by mistake is refused here.
    uint8_t *buf = (uint8_t *)malloc(logic::APP_DESC_OFFSET + logic::APP_DESC_SIZE);
    if (!buf) return "no_mem";
    logic::AppInfo info;
    const char *fail = nullptr;
    if (esp_partition_read(stg, USB_IMAGE_OFF, buf,
                           logic::APP_DESC_OFFSET + logic::APP_DESC_SIZE) != ESP_OK) {
        fail = "readback_mismatch";
    } else {
        fail = logic::parse_app_image(buf, logic::APP_DESC_OFFSET + logic::APP_DESC_SIZE, &info);
    }
    free(buf);
    char running[logic::VERSION_MAX];
    bridge::panel_version(running, sizeof(running));
    if (!fail) {
        // force: same version, downgrade, rolled back or unknown are fine.
        fail = logic::check_image(info, PANEL_PROJECT, "", running, "", true);
        snprintf(ver, ver_len, "%s", info.version);
    }
    if (fail) {
        if (strcmp(fail, "wrong_project") == 0) {
            ESP_LOGE(TAG_USB, "staged image is project '%.32s', not %s - refused",
                     info.project, PANEL_PROJECT);
        } else {
            ESP_LOGE(TAG_USB, "staged image refused (%s)", fail);
        }
        return fail;
    }

    if (!bridge::panel_link_alive()) return "panel_not_connected";
    if (!acquire_motion_lock(LOCK_WAIT_MS)) return "busy";

    Img img = {};
    img.base   = USB_IMAGE_OFF;
    img.size   = h.size;
    img.source = "usb";
    memcpy(img.sha256, h.sha256, sizeof(img.sha256));
    snprintf(img.version, sizeof(img.version), "%s", info.version);
    ESP_LOGW(TAG_USB, "panel flash via the driver: %s -> %s (%u bytes)", running,
             img.version, (unsigned)img.size);

    report(DEV_PANEL, HATBUS_OTA_VERIFYING, 0, img.version, nullptr);
    uint8_t digest[32];
    if (sha256_of_range(stg, USB_IMAGE_OFF, img.size, digest) != ESP_OK ||
        memcmp(digest, h.sha256, sizeof(digest)) != 0) {
        ESP_LOGE(TAG_USB, "staged image is corrupt (SHA-256 mismatch) - re-run flash_panel.sh");
        release_motion_lock();
        return "sha256_mismatch";
    }
    emit(Target::Panel, "verify", 100, img.version, nullptr, nullptr, img.source);

    // A later boot that finds STARTED discards the image (power cut
    // mid-relay: the panel keeps its old image).
    usb_mark(stg, USB_ST_STARTED);
    fail = relay(stg, img, running, usb_clear);
    release_motion_lock();
    return fail;
}

const char *run_usb(char *ver, size_t ver_len)
{
    const esp_partition_t *stg = staging();
    if (!stg) return "no_staging";
    const char *fail = run_usb_staged(stg, ver, ver_len);
    // Every outcome is final (after OTA_END the header is already gone).
    if (panel_usb_pending()) usb_clear(stg);
    return fail;
}

} // namespace

bool panel_usb_pending()
{
    const esp_partition_t *stg = staging();
    char magic[sizeof(USB_MAGIC)];
    return stg && esp_partition_read(stg, 0, magic, sizeof(magic)) == ESP_OK &&
           memcmp(magic, USB_MAGIC, sizeof(USB_MAGIC)) == 0;
}

const char *panel_usb_arm()
{
    const esp_partition_t *stg = staging();
    UsbHeader h;
    if (!stg || esp_partition_read(stg, 0, &h, sizeof(h)) != ESP_OK ||
        memcmp(h.magic, USB_MAGIC, sizeof(USB_MAGIC)) != 0) {
        return "no_staging";
    }
    if (h.state == USB_ST_PENDING) {
        usb_mark(stg, USB_ST_ARMED);
        return nullptr;
    }
    const bool started = h.state == USB_ST_STARTED;
    ESP_LOGW(TAG_USB, "staged image left over from an earlier boot (%s) - discarded; "
                      "re-run tools/flash_panel.sh with the panel connected",
             started ? "relay interrupted" : "never relayed");
    usb_clear(stg);
    return started ? "relay_interrupted" : "stale_image";
}

void panel_usb_discard()
{
    const esp_partition_t *stg = staging();
    if (stg && panel_usb_pending()) usb_clear(stg);
}

const char *run_panel_update(const Job &j, char *ver, size_t ver_len)
{
    return j.usb ? run_usb(ver, ver_len) : run_http(j, ver, ver_len);
}

} // namespace hat::net::ota

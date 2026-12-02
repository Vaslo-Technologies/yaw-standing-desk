// Firmware updates (shared/docs/hat-mqtt.md "Firmware updates"): request gate, worker task, driver self-update, confirmation /
// rollback of a freshly installed image, persistent result, diag.
//
// Request: MQTT `set` {"action":"ota","url","sha256","version"?,"force"?,
// "target"?} or the console `ota <url> <sha256> [force] [panel]`. The gate
// validates synchronously and queues one job to the worker (CPU1, low
// priority). Panel images are relayed by net_panel_ota.cpp.
//
// Third source, panel only: an image staged over USB by
// tools/flash_panel.sh (header HATPNFW1, net_panel_ota.cpp). usb_tick()
// queues it once, for the panel connected at this boot only.
//
// Driver update, in order:
//   1. motion interlock (granted only while the desk is idle; `busy` if
//      it is not granted within LOCK_WAIT_MS) - held until failure/reboot;
//   2. HTTP(S) stream; before the first byte is written the app descriptor
//      is checked: project name = running project (`hat_driver`), version =
//      requested one, version policy;
//   3. SHA-256 over the exact file bytes while streaming, then the same
//      hash over the slot read back from flash (catches a bad write);
//   4. esp_ota_end (image structure) -> boot partition -> NVS attempt ->
//      event reboot -> MQTT offline -> restart.
//
// Confirmation: the new image boots PENDING_VERIFY. It confirms once the
// control loop has run VERIFY_HEALTHY_MS without a fault halt AND, with
// MQTT configured, MQTT reached `ready` (state published) at least once.
// Not confirmed within CONFIRM_DEADLINE_MS -> rollback at the next moment
// the desk is idle (never mid-move).
//
// NVS `hat_ota` (shared with net_coproc.cpp, key c6_tried):
//   attempt  version written, waiting for its verdict
//   from     ELF hash (8 hex) of the image that started the attempt
//   result   last driver result (none|verifying|ok|rolled_back|failed:<r>)
//   image    ELF hash of the image that wrote `result`
//   bad      driver version that rolled back (refused without force)
//   p_result / p_bad / p_from   the same for the panel (p_from = panel
//                               version the result describes)
// An image that is neither the attempt nor the one that started it nor the
// one that wrote the result was flashed over USB: state reset, `bad`
// cleared (rule: a USB flash resets the OTA state).

#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_core_dump.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "mbedtls/sha256.h"
#include "nvs.h"
#include "net_internal.hpp"

namespace hat::net::ota {

static const char *TAG = "ota";

using logic::Target;

// The pure parser in net_ota_logic.hpp hard-codes the IDF image layout.
static_assert(sizeof(esp_image_header_t) == logic::IMAGE_HEADER_SIZE, "image header");
static_assert(sizeof(esp_image_segment_header_t) == logic::SEGMENT_HEADER_SIZE, "segment header");
static_assert(sizeof(esp_app_desc_t) == logic::APP_DESC_SIZE, "app desc size");
static_assert(offsetof(esp_app_desc_t, version) == logic::DESC_OFF_VERSION, "app desc version");
static_assert(offsetof(esp_app_desc_t, project_name) == logic::DESC_OFF_PROJECT, "app desc project");
static_assert(offsetof(esp_image_header_t, chip_id) == logic::IMAGE_OFF_CHIP_ID, "chip id");
static_assert(ESP_APP_DESC_MAGIC_WORD == logic::APP_DESC_MAGIC, "app desc magic");
static_assert(ESP_IMAGE_HEADER_MAGIC == logic::IMAGE_MAGIC, "image magic");

namespace {

constexpr const char *NVS_NS = "hat_ota";
constexpr const char *K_ATTEMPT = "attempt";
constexpr const char *K_FROM    = "from";
constexpr const char *K_RESULT  = "result";
constexpr const char *K_IMAGE   = "image";
constexpr const char *K_BAD     = "bad";
constexpr const char *K_PRESULT = "p_result";
constexpr const char *K_PBAD    = "p_bad";
constexpr const char *K_PFROM   = "p_from";
constexpr const char *K_LEGACY  = "drv_pend";     // pre-0.2 manifest OTA

constexpr int64_t VERIFY_HEALTHY_MS   = 60 * 1000;    // loop must tick this long
constexpr int64_t CONFIRM_DEADLINE_MS = 180 * 1000;   // else roll back
constexpr int     LOCK_WAIT_MS        = 2 * 60 * 1000;
constexpr size_t  CHUNK               = 4096;
constexpr int     HTTP_TIMEOUT_MS     = 15000;
constexpr size_t  RESULT_MAX          = 48;
constexpr size_t  ELF_HEX             = 9;            // 8 hex + NUL

enum : int { BUSY_NONE = 0, BUSY_DRIVER = 1, BUSY_PANEL = 2 };

QueueHandle_t     s_jobs = nullptr;
std::atomic<int>  s_busy{BUSY_NONE};
std::atomic<bool> s_pending_verify{false};
std::atomic<bool> s_confirmed{false};
std::atomic<bool> s_mqtt_ready_seen{false};
std::atomic<bool> s_announce_driver{false};    // rolled_back event owed
std::atomic<bool> s_announce_panel{false};
std::atomic<bool> s_coredump_erase{false};
std::atomic<int>  s_pct{-1};                   // driver download %
int64_t           s_loop_ok_since = -1;        // net task only
bool              s_rollback_logged = false;   // net task only
bool              s_noconfirm_logged = false;  // net task only

// String state, read by fill_diag()/status_str() from other tasks.
portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
char s_result[RESULT_MAX]  = "none";
char s_bad[logic::VERSION_MAX] = "";
char s_presult[RESULT_MAX] = "none";
char s_pbad[logic::VERSION_MAX] = "";
char s_pfrom[logic::VERSION_MAX] = "";
char s_elf[ELF_HEX] = "";
char s_status[RESULT_MAX] = "none";            // stable copy for status_str()

// Last panel-display state per device (dedup), guarded by s_rep_mux.
portMUX_TYPE s_rep_mux = portMUX_INITIALIZER_UNLOCKED;
struct LastReport { int state = -1; int progress = -1; };
LastReport s_last[2];

const char *running_version() { return esp_app_get_description()->version; }
const char *running_project() { return esp_app_get_description()->project_name; }

bool is_active(hatbus_ota_state_t s)
{
    return s == HATBUS_OTA_DOWNLOADING || s == HATBUS_OTA_VERIFYING ||
           s == HATBUS_OTA_FLASHING   || s == HATBUS_OTA_REBOOTING;
}

void copy_locked(char *dst, size_t dlen, const char *src)
{
    taskENTER_CRITICAL(&s_mux);
    strncpy(dst, src ? src : "", dlen - 1);
    dst[dlen - 1] = '\0';
    taskEXIT_CRITICAL(&s_mux);
}

// ---- NVS ----

void nvs_put(const char *key, const char *val)   // nullptr = erase
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    if (val) nvs_set_str(h, key, val);
    else     nvs_erase_key(h, key);
    nvs_commit(h);
    nvs_close(h);
}

bool nvs_get(const char *key, char *buf, size_t len)
{
    buf[0] = '\0';
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return false;
    const bool ok = nvs_get_str(h, key, buf, &len) == ESP_OK;
    nvs_close(h);
    if (!ok) buf[0] = '\0';
    return ok;
}

void set_result(const char *r)
{
    copy_locked(s_result, sizeof(s_result), r);
    nvs_put(K_RESULT, r);
    nvs_put(K_IMAGE, s_elf);
}

void set_bad(const char *v)        // nullptr = clear
{
    copy_locked(s_bad, sizeof(s_bad), v);
    nvs_put(K_BAD, (v && v[0]) ? v : nullptr);
}

// ---- reporting ----

void announce_pending()
{
    if (!mqtt::ready()) return;
    if (s_announce_driver.exchange(false)) {
        char bad[logic::VERSION_MAX];
        copy_locked(bad, sizeof(bad), s_bad);
        emit(Target::Driver, "rolled_back", -1, bad, nullptr);
    }
    if (s_announce_panel.exchange(false)) {
        char bad[logic::VERSION_MAX];
        copy_locked(bad, sizeof(bad), s_pbad);
        emit(Target::Panel, "rolled_back", -1, bad, nullptr);
    }
}

// mqtt::on_ready: MQTT connected and the state is published. Runs on the
// MQTT task - flags and one small event only.
void on_mqtt_ready()
{
    s_mqtt_ready_seen.store(true);
    announce_pending();
}

void fail_job(const Job &j, const char *version, const char *reason)
{
    ESP_LOGE(TAG, "%s update%s%s failed: %s", j.target == Target::Panel ? "panel" : "driver",
             version[0] ? " to " : "", version, reason);
    char r[RESULT_MAX];
    snprintf(r, sizeof(r), "failed:%s", reason);
    if (j.target == Target::Panel) {
        panel_set_result(r, nullptr);
        report(DEV_PANEL, HATBUS_OTA_FAILED, 0, version, reason);
    } else {
        set_result(r);
        report(DEV_DRIVER, HATBUS_OTA_FAILED, 0, version, reason);
    }
    emit(j.target, "failed", -1, version, reason, nullptr, j.usb ? "usb" : nullptr);
    mqtt::state_changed();
}

// ---- driver update ----

// Returns nullptr after a successful install (boot partition switched),
// else the failure reason. `ver` receives the image's version.
const char *run_driver_update(const Job &j, char *ver, size_t ver_len)
{
    const esp_partition_t *update = esp_ota_get_next_update_partition(nullptr);
    if (!update) return "no_ota_layout";
    if (!acquire_motion_lock(LOCK_WAIT_MS)) return "busy";

    snprintf(ver, ver_len, "%s", j.version);
    s_pct.store(0);
    report(DEV_DRIVER, HATBUS_OTA_DOWNLOADING, 0, ver, nullptr);
    emit(Target::Driver, "download", 0, ver, nullptr);

    char bad[logic::VERSION_MAX];
    copy_locked(bad, sizeof(bad), s_bad);

    esp_http_client_config_t hc = {};
    hc.url               = j.url;
    hc.timeout_ms        = HTTP_TIMEOUT_MS;
    hc.keep_alive_enable = true;
    hc.buffer_size       = 4096;
    hc.buffer_size_tx    = 1024;
    if (strncmp(j.url, "https://", 8) == 0) hc.crt_bundle_attach = esp_crt_bundle_attach;
    esp_http_client_handle_t c = esp_http_client_init(&hc);
    if (!c) return "bad_url";

    const char *fail = nullptr;
    esp_ota_handle_t ota = 0;
    bool ota_open = false;
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    mbedtls_sha256_starts(&sha, 0);
    uint8_t *buf = (uint8_t *)malloc(CHUNK);

    int64_t total = 0;
    if (!buf) {
        fail = "no_mem";
    } else if (esp_http_client_open(c, 0) != ESP_OK) {
        fail = "connect_failed";
    } else {
        total = esp_http_client_fetch_headers(c);
        const int status = esp_http_client_get_status_code(c);
        if (status != 200) {
            ESP_LOGE(TAG, "image HTTP %d", status);
            fail = "http_status";
        } else if (total > (int64_t)update->size) {
            fail = "too_big";
        }
    }

    size_t got = 0;
    bool desc_checked = false;
    logic::Throttle thr;
    thr.last_ms = now_ms();
    while (!fail) {
        int n = esp_http_client_read(c, (char *)buf, CHUNK);
        // The descriptor sits in the first 288 bytes: top a short first
        // read up before deciding anything.
        while (!desc_checked && n > 0 &&
               (size_t)n < logic::APP_DESC_OFFSET + logic::APP_DESC_SIZE) {
            const int more = esp_http_client_read(c, (char *)buf + n, CHUNK - n);
            if (more <= 0) break;
            n += more;
        }
        if (n < 0) { fail = "read_failed"; break; }
        if (n == 0) {
            if (!esp_http_client_is_complete_data_received(c)) fail = "short_read";
            break;
        }
        if (got + (size_t)n > update->size) { fail = "too_big"; break; }
        if (!desc_checked) {
            logic::AppInfo info;
            fail = logic::parse_app_image(buf, (size_t)n, &info);
            if (!fail) {
                fail = logic::check_image(info, running_project(), j.version,
                                          running_version(), bad, j.force);
                if (fail) {
                    ESP_LOGE(TAG, "image %.32s %.32s refused (%s); running %s %s", info.project,
                             info.version, fail, running_project(), running_version());
                }
            }
            if (fail) break;
            snprintf(ver, ver_len, "%s", info.version);
            if (esp_ota_begin(update, OTA_WITH_SEQUENTIAL_WRITES, &ota) != ESP_OK) {
                fail = "flash_begin";
                break;
            }
            ota_open = true;
            desc_checked = true;
            ESP_LOGI(TAG, "driver update %s -> %s (%lld B into %s)", running_version(), ver,
                     (long long)total, update->label);
        }
        mbedtls_sha256_update(&sha, buf, (size_t)n);
        if (esp_ota_write(ota, buf, (size_t)n) != ESP_OK) { fail = "flash_write"; break; }
        got += (size_t)n;
        if (total > 0) {
            int pct = (int)((int64_t)got * 100 / total);
            if (pct > 99) pct = 99;
            s_pct.store(pct);
            report(DEV_DRIVER, HATBUS_OTA_DOWNLOADING, pct, ver, nullptr);
            if (logic::throttle_pass(thr, pct, now_ms())) {
                emit(Target::Driver, "download", pct, ver, nullptr);
            }
        }
    }

    uint8_t digest[32];
    mbedtls_sha256_finish(&sha, digest);
    mbedtls_sha256_free(&sha);
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
    free(buf);

    if (!fail && !desc_checked) fail = "image_too_short";
    if (!fail && total > 0 && (int64_t)got != total) fail = "short_read";
    if (!fail) {
        s_pct.store(100);
        report(DEV_DRIVER, HATBUS_OTA_VERIFYING, 0, ver, nullptr);
        emit(Target::Driver, "verify", 100, ver, nullptr);
        if (memcmp(digest, j.sha256, 32) != 0) {
            fail = "sha256_mismatch";
        } else {
            // Extra: hash what really landed in flash.
            uint8_t rb[32];
            if (sha256_of_partition(update, got, rb) != ESP_OK || memcmp(rb, digest, 32) != 0) {
                fail = "readback_mismatch";
            }
        }
    }
    if (fail) {
        if (ota_open) esp_ota_abort(ota);
        return fail;
    }
    report(DEV_DRIVER, HATBUS_OTA_FLASHING, 100, ver, nullptr);
    if (esp_ota_end(ota) != ESP_OK) return "image_invalid";      // structure, checksum
    if (esp_ota_set_boot_partition(update) != ESP_OK) return "set_boot_failed";
    nvs_put(K_ATTEMPT, ver);
    nvs_put(K_FROM, s_elf);
    return nullptr;
}

void run_job(const Job &j)
{
    char ver[logic::VERSION_MAX] = "";
    if (j.target == Target::Panel) {
        snprintf(ver, sizeof(ver), "%s", j.version);
        const char *fail = run_panel_update(j, ver, sizeof(ver));
        if (fail) fail_job(j, ver, fail);
        return;
    }
    const char *fail = run_driver_update(j, ver, sizeof(ver));
    if (fail) {
        s_pct.store(-1);
        fail_job(j, ver, fail);
        return;
    }
    ESP_LOGW(TAG, "verified - rebooting into %s (desk interlocked, idle)", ver);
    report(DEV_DRIVER, HATBUS_OTA_REBOOTING, 100, ver, nullptr);
    emit(Target::Driver, "reboot", 100, ver, nullptr);
    vTaskDelay(pdMS_TO_TICKS(1000));    // event + panel frame out
    sys::restart("ota");                // MQTT offline first
}

void worker(void *)
{
    Job j;
    while (true) {
        if (xQueueReceive(s_jobs, &j, portMAX_DELAY) != pdTRUE) continue;
        run_job(j);
        release_motion_lock();          // belt and braces: never leak the lock
        s_pct.store(-1);
        s_busy.store(BUSY_NONE);
    }
}

// ---- request gate ----

const char *gate(Job &j, const char *url, const char *sha, const char *version, bool force)
{
    if (!s_jobs) return "busy";
    if (s_busy.load() != BUSY_NONE) return "busy";
    // The running image has to prove itself first (IDF refuses an OTA from
    // a pending image anyway, and a panel relay must not race the rollback).
    if (s_pending_verify.load() && !s_confirmed.load()) return "unconfirmed_image";

    char running[logic::VERSION_MAX];
    char bad[logic::VERSION_MAX];
    if (j.target == Target::Panel) {
        bridge::panel_version(running, sizeof(running));
        if (!bridge::panel_link_alive() || !running[0]) return "panel_not_connected";
        copy_locked(bad, sizeof(bad), s_pbad);
    } else {
        snprintf(running, sizeof(running), "%s", running_version());
        copy_locked(bad, sizeof(bad), s_bad);
    }
    const char *why = logic::validate_request(url, sha, version, force, running, bad, j.sha256);
    if (why) return why;

    snprintf(j.url, sizeof(j.url), "%s", url);
    snprintf(j.version, sizeof(j.version), "%s", version ? version : "");
    j.force = force;

    int expected = BUSY_NONE;
    if (!s_busy.compare_exchange_strong(expected,
                                        j.target == Target::Panel ? BUSY_PANEL : BUSY_DRIVER)) {
        return "busy";
    }
    if (xQueueSend(s_jobs, &j, 0) != pdTRUE) {
        s_busy.store(BUSY_NONE);
        return "busy";
    }
    ESP_LOGI(TAG, "%s update queued: %s%s%s%s", j.target == Target::Panel ? "panel" : "driver",
             j.url, j.version[0] ? " version " : "", j.version, force ? " (force)" : "");
    return nullptr;
}

// ---- confirmation ----

void confirm(const char *why)
{
#ifdef HAT_OTA_TEST_NO_CONFIRM
    if (!s_noconfirm_logged) {
        s_noconfirm_logged = true;
        ESP_LOGW(TAG, "TEST build (HAT_OTA_TEST_NO_CONFIRM): healthy (%s) but NOT confirming "
                      "- rollback after %d s", why, (int)(CONFIRM_DEADLINE_MS / 1000));
    }
    return;
#else
    (void)s_noconfirm_logged;
    const esp_err_t e = esp_ota_mark_app_valid_cancel_rollback();
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "confirm failed: %s", esp_err_to_name(e));
        return;
    }
    s_confirmed.store(true);
    nvs_put(K_ATTEMPT, nullptr);
    set_result("ok");
    ESP_LOGI(TAG, "image %s CONFIRMED (%s)", running_version(), why);
    report(DEV_DRIVER, HATBUS_OTA_OK, 100, running_version(), nullptr);
    mqtt::state_changed();
#endif
}

// ---- panel image staged over USB (tools/flash_panel.sh) ----

constexpr int64_t USB_COPROC_WAIT_MS = 60 * 1000;   // C6 never came up: go anyway
constexpr int64_t USB_PANEL_WAIT_MS  = 30 * 1000;   // after arming: panel must be there

enum class UsbSched : uint8_t { Check, Wait, Done };
UsbSched s_usb = UsbSched::Check;   // net task only
int64_t  s_usb_armed_at = -1;       // -1 = not armed yet
bool     s_usb_panel_seen = false;

// Final "not relayed" outcome before a job ran: same reporting as a job.
void usb_give_up(const char *reason)
{
    Job j = {};
    j.target = Target::Panel;
    j.usb    = true;
    fail_job(j, "", reason);
    s_usb = UsbSched::Done;
}

// Net task, once per second. Never blocks. The staged image goes only to
// the panel connected at this boot (layout + rules: net_panel_ota.cpp).
void usb_tick(int64_t now)
{
    if (s_usb == UsbSched::Done) return;
    if (s_usb == UsbSched::Check) {
        if (!panel_usb_pending()) { s_usb = UsbSched::Done; return; }
        ESP_LOGI("panel_usb", "panel image staged over USB");
        s_usb = UsbSched::Wait;
    }
    if (busy()) return;
    // C6 first: its update restarts the chip, the panel image must survive
    // that un-armed and go to the panel present at the following boot.
    if (s_usb_armed_at < 0) {
        if (!coproc::check_done() && now < USB_COPROC_WAIT_MS) return;
        if (const char *why = panel_usb_arm()) {
            if (strcmp(why, "no_staging") == 0) s_usb = UsbSched::Done;
            else usb_give_up(why);
            return;
        }
        s_usb_armed_at = now;
        ESP_LOGI("panel_usb", "relaying it to the connected panel");
    }
    char pv[logic::VERSION_MAX];
    bridge::panel_version(pv, sizeof(pv));
    if (!bridge::panel_link_alive() || !pv[0]) {
        if (s_usb_panel_seen || now - s_usb_armed_at >= USB_PANEL_WAIT_MS) {
            ESP_LOGW("panel_usb", "%s - staged image discarded (it is only for the panel "
                                  "connected when flash_panel.sh runs)",
                     s_usb_panel_seen ? "panel disconnected" : "no panel connected");
            panel_usb_discard();
            usb_give_up("panel_not_connected");
        }
        return;
    }
    s_usb_panel_seen = true;
    if (s_pending_verify.load() && !s_confirmed.load()) return;   // driver image first

    Job j = {};
    j.target = Target::Panel;
    j.force  = true;            // explicit user action: no version policy
    j.usb    = true;
    int expected = BUSY_NONE;
    if (!s_busy.compare_exchange_strong(expected, BUSY_PANEL)) return;
    if (xQueueSend(s_jobs, &j, 0) != pdTRUE) {
        s_busy.store(BUSY_NONE);
        return;
    }
    ESP_LOGI(TAG, "panel update queued: staged over USB");
    s_usb = UsbSched::Done;     // the job clears the header whatever happens
}

// Panel replaced outside our OTA (USB flash): forget its OTA history.
void check_panel_changed()
{
    if (s_busy.load() == BUSY_PANEL) return;
    char cur[logic::VERSION_MAX], from[logic::VERSION_MAX], res[RESULT_MAX];
    bridge::panel_version(cur, sizeof(cur));
    copy_locked(from, sizeof(from), s_pfrom);
    copy_locked(res, sizeof(res), s_presult);
    if (!cur[0] || !from[0] || strcmp(cur, from) == 0) return;
    ESP_LOGI(TAG, "panel firmware changed outside OTA (%s -> %s) - panel OTA state reset",
             from, cur);
    copy_locked(s_presult, sizeof(s_presult), "none");
    copy_locked(s_pbad, sizeof(s_pbad), "");
    copy_locked(s_pfrom, sizeof(s_pfrom), "");
    nvs_put(K_PRESULT, nullptr);
    nvs_put(K_PBAD, nullptr);
    nvs_put(K_PFROM, nullptr);
}

} // namespace

// ---------------------------------------------------------------------

const char *state_name(hatbus_ota_state_t s)
{
    switch (s) {
    case HATBUS_OTA_IDLE:        return "idle";
    case HATBUS_OTA_DOWNLOADING: return "downloading";
    case HATBUS_OTA_VERIFYING:   return "verifying";
    case HATBUS_OTA_FLASHING:    return "flashing";
    case HATBUS_OTA_REBOOTING:   return "rebooting";
    case HATBUS_OTA_OK:          return "ok";
    case HATBUS_OTA_FAILED:      return "failed";
    case HATBUS_OTA_ROLLED_BACK: return "rolled_back";
    }
    return "idle";
}

void report(const char *device, hatbus_ota_state_t state, int progress,
            const char *version, const char *error)
{
    const bool panel = strcmp(device, DEV_PANEL) == 0;
    if (progress < 0)   progress = 0;
    if (progress > 100) progress = 100;

    taskENTER_CRITICAL(&s_rep_mux);
    LastReport &l = s_last[panel ? 1 : 0];
    const bool state_changed = l.state != (int)state;
    const bool changed = state_changed || l.progress != progress;
    l.state    = (int)state;
    l.progress = progress;
    taskEXIT_CRITICAL(&s_rep_mux);

    if (changed) {
        bridge::post_ota_status(panel ? HATBUS_OTA_DEV_PANEL : HATBUS_OTA_DEV_DRIVER,
                                (uint8_t)state, (uint8_t)progress, is_active(state));
    }
    if (state_changed) {
        ESP_LOGI(TAG, "%s: %s %d%% %s%s%s", device, state_name(state), progress,
                 version ? version : "", (error && error[0]) ? " - " : "",
                 error ? error : "");
    }
}

void emit(Target t, const char *phase, int pct, const char *version, const char *reason,
          const char *stage, const char *source)
{
    cJSON *e = cJSON_CreateObject();
    if (!e) return;
    cJSON_AddStringToObject(e, "type", "ota");
    cJSON_AddStringToObject(e, "target", t == Target::Panel ? "panel" : "driver");
    cJSON_AddStringToObject(e, "phase", phase);
    if (stage) cJSON_AddStringToObject(e, "stage", stage);
    if (source) cJSON_AddStringToObject(e, "source", source);
    if (pct >= 0) cJSON_AddNumberToObject(e, "pct", pct);
    if (reason) cJSON_AddStringToObject(e, "reason", reason);
    if (version && version[0]) cJSON_AddStringToObject(e, "version", version);
    mqtt::publish_event(e);             // takes ownership
}

void panel_bad(char *buf, size_t len) { copy_locked(buf, len, s_pbad); }

void panel_set_result(const char *result, const char *bad)
{
    char cur[logic::VERSION_MAX];
    bridge::panel_version(cur, sizeof(cur));
    copy_locked(s_presult, sizeof(s_presult), result);
    copy_locked(s_pfrom, sizeof(s_pfrom), cur);
    nvs_put(K_PRESULT, result);
    nvs_put(K_PFROM, cur[0] ? cur : nullptr);
    if (bad) {
        copy_locked(s_pbad, sizeof(s_pbad), bad);
        nvs_put(K_PBAD, bad[0] ? bad : nullptr);
        if (bad[0]) {
            s_announce_panel.store(true);
            announce_pending();         // now, or on the next MQTT ready
        }
    } else if (strcmp(result, "ok") == 0) {
        copy_locked(s_pbad, sizeof(s_pbad), "");
        nvs_put(K_PBAD, nullptr);
    }
    mqtt::state_changed();
}

bool acquire_motion_lock(int timeout_ms)
{
    bridge::request_lock(true);
    for (int waited = 0; !bridge::lock_granted(); waited += 100) {
        if (waited >= timeout_ms) {
            bridge::request_lock(false);
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    ESP_LOGI(TAG, "motion interlock held - desk motion refused until done");
    return true;
}

void release_motion_lock()
{
    bridge::request_lock(false);
}

esp_err_t sha256_of_partition(const esp_partition_t *part, size_t len, uint8_t out[32])
{
    return sha256_of_range(part, 0, len, out);
}

esp_err_t sha256_of_range(const esp_partition_t *part, size_t start, size_t len, uint8_t out[32])
{
    uint8_t *buf = (uint8_t *)malloc(CHUNK);
    if (!buf) return ESP_ERR_NO_MEM;
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);
    esp_err_t e = ESP_OK;
    for (size_t off = 0, n = 0; off < len; off += CHUNK, ++n) {
        const size_t l = (len - off) < CHUNK ? (len - off) : CHUNK;
        e = esp_partition_read(part, start + off, buf, l);
        if (e != ESP_OK) break;
        mbedtls_sha256_update(&ctx, buf, l);
        if ((n & 15) == 15) vTaskDelay(1);    // let IDLE1 feed the TWDT
    }
    if (e == ESP_OK) mbedtls_sha256_finish(&ctx, out);
    mbedtls_sha256_free(&ctx);
    free(buf);
    return e;
}

void init()
{
    if (!s_jobs) s_jobs = xQueueCreate(1, sizeof(Job));
    esp_app_get_elf_sha256(s_elf, sizeof(s_elf));

    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    const bool have_state = run && esp_ota_get_state_partition(run, &st) == ESP_OK;
    s_pending_verify.store(have_state && st == ESP_OTA_IMG_PENDING_VERIFY);
#ifdef HAT_FW_BUILD
    const char *build = HAT_FW_BUILD;
#else
    const char *build = "?";
#endif
    ESP_LOGI(TAG, "running %s %s (build %s, elf %s) from %s%s", running_project(),
             running_version(), build, s_elf, run ? run->label : "?",
             s_pending_verify.load() ? " - PENDING VERIFY (rollback armed)" : "");

    // ---- driver OTA history ----
    char result[RESULT_MAX], image[ELF_HEX], from[ELF_HEX], attempt[logic::VERSION_MAX];
    nvs_get(K_RESULT, result, sizeof(result));
    if (!result[0]) snprintf(result, sizeof(result), "none");
    nvs_get(K_IMAGE, image, sizeof(image));
    nvs_get(K_FROM, from, sizeof(from));
    nvs_get(K_BAD, s_bad, sizeof(s_bad));
    const bool have_attempt = nvs_get(K_ATTEMPT, attempt, sizeof(attempt));
    snprintf(s_result, sizeof(s_result), "%s", result);
    nvs_put(K_LEGACY, nullptr);

    if (have_attempt && strcmp(attempt, running_version()) == 0) {
        set_result(s_pending_verify.load() ? "verifying" : "ok");
        if (!s_pending_verify.load()) nvs_put(K_ATTEMPT, nullptr);   // e.g. USB, same version
    } else if (have_attempt && strcmp(from, s_elf) == 0) {
        // We installed `attempt`, but the image that started it runs: the
        // bootloader (or our deadline) rolled back. Never auto-accept again.
        ESP_LOGW(TAG, "update to %s ROLLED BACK - running %s", attempt, running_version());
        set_bad(attempt);
        nvs_put(K_ATTEMPT, nullptr);
        set_result("rolled_back");
        s_announce_driver.store(true);
        bridge::post_ota_status(HATBUS_OTA_DEV_DRIVER, HATBUS_OTA_ROLLED_BACK, 0, false);
    } else if (have_attempt || strcmp(image, s_elf) != 0) {
        if (strcmp(result, "none") != 0 || s_bad[0] || have_attempt) {
            ESP_LOGI(TAG, "image changed outside OTA - OTA state reset (was %s, bad %s)",
                     result, s_bad[0] ? s_bad : "-");
        }
        set_bad(nullptr);
        nvs_put(K_ATTEMPT, nullptr);
        set_result("none");
    }
    if (s_pending_verify.load() && strcmp(s_result, "verifying") != 0) {
        set_result("verifying");    // pending without our attempt record
    }

    // ---- panel OTA history ----
    nvs_get(K_PRESULT, s_presult, sizeof(s_presult));
    if (!s_presult[0]) snprintf(s_presult, sizeof(s_presult), "none");
    nvs_get(K_PBAD, s_pbad, sizeof(s_pbad));
    nvs_get(K_PFROM, s_pfrom, sizeof(s_pfrom));

    // ---- core dump ----
    const esp_err_t c = esp_core_dump_image_check();
    if (c == ESP_OK) {
        size_t addr = 0, size = 0;
        esp_core_dump_image_get(&addr, &size);
        ESP_LOGW(TAG, "core dump present (%u bytes) - summary goes to MQTT, "
                      "then it is erased", (unsigned)size);
    } else if (c != ESP_ERR_NOT_FOUND) {
        // Leftover bytes (e.g. of the pre-OTA factory app that used to live
        // at this address) - clear once the desk is idle.
        ESP_LOGW(TAG, "core dump partition holds no valid dump (%s) - will erase",
                 esp_err_to_name(c));
        s_coredump_erase.store(true);
    }

    mqtt::on_ready(on_mqtt_ready);
    if (mqtt::ready()) on_mqtt_ready();
}

void erase_coredump_when_idle() { s_coredump_erase.store(true); }

void start_worker()
{
    // Low priority on CPU1: the control loop (CPU0) is never touched.
    xTaskCreatePinnedToCore(worker, "net_ota", 8192, nullptr, 3, nullptr, NET_CORE);
}

bool busy() { return s_busy.load() != BUSY_NONE; }

const char *start_from_mqtt(const cJSON *msg)
{
    const cJSON *url   = cJSON_GetObjectItemCaseSensitive(msg, "url");
    const cJSON *sha   = cJSON_GetObjectItemCaseSensitive(msg, "sha256");
    const cJSON *ver   = cJSON_GetObjectItemCaseSensitive(msg, "version");
    const cJSON *force = cJSON_GetObjectItemCaseSensitive(msg, "force");
    const cJSON *tgt   = cJSON_GetObjectItemCaseSensitive(msg, "target");
    if (!cJSON_IsString(url) || !cJSON_IsString(sha) || (ver && !cJSON_IsString(ver)) ||
        (force && !cJSON_IsBool(force)) || (tgt && !cJSON_IsString(tgt))) {
        return "invalid_args";
    }
    Job j = {};
    if (!logic::parse_target(tgt ? tgt->valuestring : nullptr, &j.target)) return "bad_target";
    return gate(j, url->valuestring, sha->valuestring, ver ? ver->valuestring : nullptr,
                cJSON_IsTrue(force));
}

esp_err_t request_from_console(const char *url, const char *sha256, bool force,
                               const char *target, char *err, size_t err_len)
{
    Job j = {};
    const char *why = logic::parse_target(target, &j.target) ? nullptr : "bad_target";
    if (!why) why = gate(j, url, sha256, nullptr, force);
    if (why) {
        snprintf(err, err_len, "%s", why);
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

void fill_diag(cJSON *diag)
{
    char buf[RESULT_MAX];
    const int b = s_busy.load();
    copy_locked(buf, sizeof(buf), s_result);
    cJSON_AddStringToObject(diag, "ota", b == BUSY_DRIVER ? "running" : buf);
    const int pct = s_pct.load();
    if (b == BUSY_DRIVER && pct >= 0) cJSON_AddNumberToObject(diag, "ota_pct", pct);
    copy_locked(buf, sizeof(buf), s_bad);
    if (buf[0]) cJSON_AddStringToObject(diag, "ota_bad", buf);
    if (s_pending_verify.load() && !s_confirmed.load()) {
        cJSON_AddBoolToObject(diag, "ota_unconfirmed", true);
    }
    bridge::panel_version(buf, sizeof(buf));
    if (buf[0]) cJSON_AddStringToObject(diag, "panel_fw", buf);
    copy_locked(buf, sizeof(buf), s_presult);
    cJSON_AddStringToObject(diag, "panel_ota", b == BUSY_PANEL ? "running" : buf);
    copy_locked(buf, sizeof(buf), s_pbad);
    if (buf[0]) cJSON_AddStringToObject(diag, "panel_ota_bad", buf);
    if (coproc::fw_version(buf, sizeof(buf))) cJSON_AddStringToObject(diag, "coproc_fw", buf);
}

const char *status_str()
{
    if (s_busy.load() != BUSY_NONE) return "running";
    copy_locked(s_status, sizeof(s_status), s_result);
    return s_status;
}

void rollback_tick()
{
    // Erasing 128 KB of flash pauses CPU0 (the control loop) a sector at a
    // time, so it runs under the same motion interlock as an update: a
    // button press cannot start the desk in the middle of it. Never waits -
    // asks for the lock and erases on a later tick once it is granted.
    if (s_coredump_erase.load() && !busy()) {
        if (!bridge::lock_granted()) {
            bridge::request_lock(true);
        } else {
            s_coredump_erase.store(false);
            esp_core_dump_image_erase();
            release_motion_lock();
            ESP_LOGI(TAG, "core dump erased");
        }
    }
    check_panel_changed();
    const int64_t now = now_ms();
    usb_tick(now);
    if (!s_pending_verify.load() || s_confirmed.load()) return;

    const uint32_t now32 = (uint32_t)now;
    const bool ticking = bridge::loop_ticks() > 0 &&
                         (uint32_t)(now32 - bridge::last_tick_ms()) < 2000 &&
                         !bridge::outputs_disabled();
    if (ticking) {
        if (s_loop_ok_since < 0) s_loop_ok_since = now;
    } else {
        s_loop_ok_since = -1;
    }
    const bool loop_healthy = s_loop_ok_since >= 0 && (now - s_loop_ok_since) >= VERIFY_HEALTHY_MS;
    const bool mqtt_ok = !mqtt::configured() || s_mqtt_ready_seen.load();

    if (loop_healthy && mqtt_ok) {
        confirm(mqtt::configured() ? "control loop healthy, MQTT ready"
                                   : "control loop healthy, MQTT not configured");
        if (s_confirmed.load()) return;
    }
    if (now < CONFIRM_DEADLINE_MS || busy()) return;

    if (!s_rollback_logged) {
        s_rollback_logged = true;
        ESP_LOGE(TAG, "image %s not confirmed in %d s (loop %s, mqtt %s) "
                      "- rolling back as soon as the desk is idle",
                 running_version(), (int)(CONFIRM_DEADLINE_MS / 1000),
                 loop_healthy ? "ok" : "NOT healthy", mqtt_ok ? "ok" : "NOT ready");
    }
    // Reboot only when nothing can move: the control loop granted the
    // interlock, or it is not running at all (init halt / safety halt -
    // in both the bridges are disabled) and did not report motion.
    bool safe;
    if (bridge::outputs_disabled() || bridge::loop_ticks() == 0) {
        safe = true;
    } else if (!ticking) {
        safe = !bridge::desk_moving();
    } else {
        bridge::request_lock(true);
        safe = bridge::lock_granted();
    }
    if (!safe) return;
    mqtt::before_restart();             // availability offline
    const esp_err_t e = esp_ota_mark_app_invalid_rollback_and_reboot();
    // Only returns on failure (no previous valid image).
    ESP_LOGE(TAG, "rollback impossible (%s) - keeping this image", esp_err_to_name(e));
    s_pending_verify.store(false);
    set_result("failed:rollback");
    bridge::request_lock(false);
}

} // namespace hat::net::ota

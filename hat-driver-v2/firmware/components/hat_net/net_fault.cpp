// Last desk fault record (hat_net.hpp record_fault()).
//
// The control loop reports every fault that stopped the desk. The last one
// is kept in NVS so it survives the power-cycle a halt needs, and shows up
// in the console `status` command and in MQTT diag (`last_fault`). Without
// this, the reason of a halt was only ever printed once to the serial log.

#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <ctime>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "nvs.h"
#include "net_internal.hpp"
#include "net_mqtt_payload.hpp"

namespace hat::net {
namespace {

constexpr const char *TAG = "fault";
constexpr const char *NS  = "fault";
constexpr const char *KEY = "last";

struct __attribute__((packed)) Record {
    uint8_t  version;          // RECORD_VERSION
    uint8_t  reason;           // hatbus_fault_reason_t
    uint8_t  legs;             // bit i = leg i+1
    uint8_t  reserved;
    uint32_t boot_count;       // boot the fault happened in
    uint32_t uptime_s;
    int64_t  unix_ts;          // 0 = clock not synced
    char     detail[48];
};
constexpr uint8_t RECORD_VERSION = 1;

portMUX_TYPE s_mux    = portMUX_INITIALIZER_UNLOCKED;
Record       s_last   = {};
bool         s_loaded = false;
bool         s_valid  = false;

void load_once()
{
    taskENTER_CRITICAL(&s_mux);
    const bool loaded = s_loaded;
    taskEXIT_CRITICAL(&s_mux);
    if (loaded) return;
    Record r = {};
    bool ok = false;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(r);
        ok = nvs_get_blob(h, KEY, &r, &len) == ESP_OK && len == sizeof(r) &&
             r.version == RECORD_VERSION;
        nvs_close(h);
    }
    r.detail[sizeof(r.detail) - 1] = '\0';
    taskENTER_CRITICAL(&s_mux);
    if (!s_loaded) {
        s_last   = r;
        s_valid  = ok;
        s_loaded = true;
    }
    taskEXIT_CRITICAL(&s_mux);
}

bool snapshot(Record *out)
{
    load_once();
    taskENTER_CRITICAL(&s_mux);
    const bool valid = s_valid;
    *out = s_last;
    taskEXIT_CRITICAL(&s_mux);
    return valid;
}

} // namespace

void record_fault(uint8_t reason, uint8_t legs, const char *detail)
{
    load_once();
    Record r = {};
    r.version    = RECORD_VERSION;
    r.reason     = reason;
    r.legs       = legs;
    r.boot_count = sys::boot_count();
    r.uptime_s   = (uint32_t)(esp_timer_get_time() / 1000000);
    const time_t now = time(nullptr);
    r.unix_ts    = (wifi::time_synced() && now > 1700000000) ? (int64_t)now : 0;
    strlcpy(r.detail, detail ? detail : "", sizeof(r.detail));

    taskENTER_CRITICAL(&s_mux);
    s_last  = r;
    s_valid = true;
    taskEXIT_CRITICAL(&s_mux);

    nvs_handle_t h;
    esp_err_t e = nvs_open(NS, NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_set_blob(h, KEY, &r, sizeof(r));
        if (e == ESP_OK) e = nvs_commit(h);
        nvs_close(h);
    }
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "storing the fault record failed: %s", esp_err_to_name(e));
    }
    mqtt::diag_changed();
}

namespace fault {

void log_at_boot()
{
    Record r;
    if (!snapshot(&r)) return;
    ESP_LOGW(TAG, "last fault: %s legs=0x%X \"%s\" (boot %" PRIu32 ", uptime %" PRIu32 " s)",
             payload::fault_reason_name(r.reason), r.legs, r.detail,
             r.boot_count, r.uptime_s);
}

void print_status()
{
    Record r;
    if (!snapshot(&r)) {
        printf("last_fault=none\n");
        return;
    }
    printf("last_fault=%s\n", payload::fault_reason_name(r.reason));
    printf("last_fault_legs=0x%X\n", r.legs);
    printf("last_fault_detail=%s\n", r.detail);
    printf("last_fault_boot=%" PRIu32 "\n", r.boot_count);
    printf("last_fault_uptime=%" PRIu32 "\n", r.uptime_s);
    if (r.unix_ts > 0) printf("last_fault_ts=%" PRId64 "\n", r.unix_ts);
}

void fill_diag(cJSON *d)
{
    Record r;
    if (!snapshot(&r)) return;
    cJSON *f = cJSON_AddObjectToObject(d, "last_fault");
    if (!f) return;
    cJSON_AddStringToObject(f, "reason", payload::fault_reason_name(r.reason));
    cJSON *legs = cJSON_AddArrayToObject(f, "legs");
    for (int i = 0; i < 8; ++i) {
        if ((r.legs >> i) & 1) cJSON_AddItemToArray(legs, cJSON_CreateNumber(i + 1));
    }
    cJSON_AddStringToObject(f, "detail", r.detail);
    cJSON_AddNumberToObject(f, "boot", r.boot_count);
    cJSON_AddNumberToObject(f, "uptime", r.uptime_s);
    if (r.unix_ts > 0) cJSON_AddNumberToObject(f, "ts", (double)r.unix_ts);
}

} // namespace fault
} // namespace hat::net

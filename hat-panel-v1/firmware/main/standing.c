#include "standing.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "lvgl.h"
#include "nvs.h"

#include "panel_prefs.h"
#include "ui/state/ui_state.h"

static const char *TAG     = "standing";
static const char *NVS_NS  = "panel";
static const char *NVS_KEY = "stand";

#define SAMPLE_PERIOD_S   10
#define SAVE_INTERVAL_MS  (5 * 60 * 1000)   // at most one flash write per 5 min
#define DAY_UNKNOWN       0xFFFFFFFFu

typedef struct __attribute__((packed)) {
    uint16_t day;
    uint16_t minutes;
} stand_blob_t;

// Written under the LVGL lock, read by the writer task. Plain 32-bit
// values, each read once - a torn pair costs at most one stale save.
static volatile uint32_t s_seconds;             // standing time today
static volatile uint32_t s_day = DAY_UNKNOWN;   // local day number, once known

static stand_blob_t s_stored;                   // what NVS held at boot
static bool         s_stored_valid;
static uint32_t     s_saved_minutes;
static uint32_t     s_saved_day = DAY_UNKNOWN;
static int64_t      s_last_save_ms;

static void publish(void)
{
    ui_state_publish_standing((uint16_t)(s_seconds / 60),
                              ui_state_get()->stand_goal_min);
}

static void sample_cb(lv_timer_t *t)
{
    (void)t;
    const ui_state_t *s = ui_state_get();
    if (!s->driver_connected || !s->calibrated) return;
    if (s->height_mm < s->stand_threshold_mm) return;
    if (s->presence_valid && !s->presence) return;
    s_seconds += SAMPLE_PERIOD_S;
    publish();
}

void standing_on_clock(bool valid, uint16_t day)
{
    if (!valid) return;
    if (s_day == DAY_UNKNOWN) {
        // First clock since boot. If the stored total is from today, the
        // panel merely restarted: carry it over.
        if (s_stored_valid && s_stored.day == day) {
            s_seconds += (uint32_t)s_stored.minutes * 60u;
            s_saved_minutes = s_stored.minutes;
            s_saved_day     = day;
        }
        s_day = day;
        publish();
    } else if (s_day != day) {
        s_day     = day;
        s_seconds = 0;
        publish();
    }
}

// Writer task (panel_prefs), every ~0.5 s.
static void flush(void)
{
    const uint32_t day     = s_day;
    const uint32_t minutes = s_seconds / 60;
    if (day == DAY_UNKNOWN) return;             // a total without a date is useless
    if (day == s_saved_day && minutes == s_saved_minutes) return;

    const int64_t now = esp_timer_get_time() / 1000;
    // A new day is written at once (it resets the stored total); within a
    // day the write is rate-limited.
    if (day == s_saved_day && now - s_last_save_ms < SAVE_INTERVAL_MS) return;

    stand_blob_t b = { .day = (uint16_t)day, .minutes = (uint16_t)minutes };
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    if (nvs_set_blob(h, NVS_KEY, &b, sizeof(b)) == ESP_OK) nvs_commit(h);
    nvs_close(h);
    s_saved_day     = day;
    s_saved_minutes = minutes;
    s_last_save_ms  = now;
}

void standing_start(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(s_stored);
        s_stored_valid = nvs_get_blob(h, NVS_KEY, &s_stored, &len) == ESP_OK &&
                         len == sizeof(s_stored);
        nvs_close(h);
    }
    if (s_stored_valid) {
        ESP_LOGI(TAG, "stored: day %u, %u min",
                 (unsigned)s_stored.day, (unsigned)s_stored.minutes);
    }
    publish();
    lv_timer_create(sample_cb, SAMPLE_PERIOD_S * 1000, NULL);
    panel_prefs_set_extra_flush(flush);
}

#include "panel_prefs.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#include "esp_lvgl_port.h"

#include "hatbus_proto.h"
#include "ui/state/ui_state.h"

static const char *TAG     = "prefs";
static const char *NVS_NS  = "panel";      // shared with touch_calib
static const char *NVS_KEY = "ui_prefs";

#define PREFS_VERSION        1
#define SAVE_DEBOUNCE_MS     1500   // quiet time after the last change
#define WRITER_PERIOD_MS     500

// Stored as one blob. Append-only: new fields go at the end, so an older
// (shorter) blob still loads and the new fields keep their defaults.
typedef struct __attribute__((packed)) {
    uint8_t version;
    uint8_t theme_pref;
    uint8_t home_layout;
    uint8_t accent_primary;
    uint8_t accent_secondary;
    uint8_t card_align;
    uint8_t control_mode;
    uint8_t units;
    uint8_t gesture_up_slot;          // legacy (before gesture_action[]),
    uint8_t gesture_down_slot;        // still written for older firmware
    uint8_t preset_order[UI_PRESET_COUNT];
    uint8_t preset_color[UI_PRESET_COUNT];
    uint8_t setup_todo;
    uint8_t setup_skipped;
    uint8_t light_flags;              // HATBUS_LIGHT_PREF_*
    uint8_t  disp_brightness;         // 10..100 %
    uint16_t disp_timeout_s;          // 0 = never
    uint8_t  disp_auto;
    uint8_t  gesture_mode;            // ui_gesture_mode_t
    uint8_t  ladder_mask;             // bit = preset slot
    uint8_t  gesture_action[UI_GESTURE_MAX];   // UI_GACT_*
} prefs_blob_t;

// Blobs shorter than this predate the gesture table (migrated on load).
#define PREFS_GESTURES_END  (offsetof(prefs_blob_t, gesture_action) + UI_GESTURE_MAX)

static prefs_blob_t s_loaded;         // what app_main applies at boot
static prefs_blob_t s_saved;          // last blob written to (or read from) NVS
static prefs_blob_t s_pending;        // latest snapshot; guarded by the LVGL lock
static bool         s_dirty;          // guarded by the LVGL lock
static int64_t      s_dirty_since_ms; // guarded by the LVGL lock
static panel_prefs_flush_fn s_extra_flush;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void defaults(prefs_blob_t *p)
{
    memset(p, 0, sizeof(*p));
    p->version          = PREFS_VERSION;
    p->theme_pref       = UI_THEME_PREF_DARK;
    p->home_layout      = UI_HOME_LAYOUT_RING;
    p->accent_primary   = THEME_ACCENT_BLUE;
    p->accent_secondary = THEME_ACCENT_ORANGE;
    p->card_align       = UI_CARD_ALIGN_LEFT;
    p->control_mode     = UI_CONTROL_SHIFTER;
    p->units            = UI_UNITS_MM;
    p->gesture_up_slot   = 0;
    p->gesture_down_slot = 1;
    for (uint8_t i = 0; i < UI_PRESET_COUNT; i++) p->preset_order[i] = i;
    // A panel that has never been set up still owes the user the network
    // and soft-limit steps of the setup guide.
    p->setup_todo  = UI_SETUP_NETWORK | UI_SETUP_LIMITS;
    p->light_flags = HATBUS_LIGHT_PREF_FADE | HATBUS_LIGHT_PREF_ZERO_OFF;
    p->disp_brightness = 80;
    p->disp_timeout_s  = 300;
    p->disp_auto       = 0;
    // Ladder over Stand (slot 0) + Sit (slot 1); the Fixed table keeps the
    // old bindings (up = Stand, down = Sit).
    p->gesture_mode = UI_GESTURE_MODE_LADDER;
    p->ladder_mask  = (1u << 0) | (1u << 1);
    p->gesture_action[UI_GESTURE_2F_UP]   = UI_GACT_PRESET | 0;
    p->gesture_action[UI_GESTURE_2F_DOWN] = UI_GACT_PRESET | 1;
}

static bool action_valid(uint8_t a)
{
    if (UI_GACT_IS_PRESET(a)) return UI_GACT_SLOT(a) < UI_PRESET_COUNT;
    return a == UI_GACT_NONE || a == UI_GACT_LADDER_UP || a == UI_GACT_LADDER_DOWN ||
           a == UI_GACT_LIGHT_TOGGLE;
}

// A blob from before the gesture table: the two old bindings become the
// Fixed actions, and the user stays in Fixed mode so nothing behaves
// differently after the update (Ladder is one tap away).
static void migrate_gestures(prefs_blob_t *p)
{
    memset(p->gesture_action, UI_GACT_NONE, sizeof(p->gesture_action));
    if (p->gesture_up_slot < UI_PRESET_COUNT) {
        p->gesture_action[UI_GESTURE_2F_UP] = UI_GACT_PRESET | p->gesture_up_slot;
    }
    if (p->gesture_down_slot < UI_PRESET_COUNT) {
        p->gesture_action[UI_GESTURE_2F_DOWN] = UI_GACT_PRESET | p->gesture_down_slot;
    }
    p->gesture_mode = UI_GESTURE_MODE_FIXED;
    p->ladder_mask  = (1u << 0) | (1u << 1);
}

// Stored data outlives firmware versions; never trust it blindly.
static void sanitize(prefs_blob_t *p)
{
    prefs_blob_t d;
    defaults(&d);

    if (p->theme_pref > UI_THEME_PREF_AUTO)        p->theme_pref = d.theme_pref;
    if (p->home_layout > UI_HOME_LAYOUT_TILES)     p->home_layout = d.home_layout;
    if (p->accent_primary >= THEME_ACCENT__COUNT)  p->accent_primary = d.accent_primary;
    if (p->accent_secondary >= THEME_ACCENT__COUNT) p->accent_secondary = d.accent_secondary;
    if (p->card_align > UI_CARD_ALIGN_CENTER)      p->card_align = d.card_align;
    if (p->control_mode > UI_CONTROL_BUTTONS)      p->control_mode = d.control_mode;
    if (p->units > UI_UNITS_FT)                    p->units = d.units;

    uint8_t seen = 0;
    for (uint8_t i = 0; i < UI_PRESET_COUNT; i++) {
        if (p->preset_order[i] < UI_PRESET_COUNT) seen |= (uint8_t)(1u << p->preset_order[i]);
        if (p->preset_color[i] >= UI_PRESET_COLOR_COUNT) {
            p->preset_color[i] = UI_PRESET_COLOR_DEFAULT;
        }
    }
    if (seen != 0xFF) memcpy(p->preset_order, d.preset_order, sizeof(p->preset_order));

    p->setup_todo    &= (uint8_t)(UI_SETUP_NETWORK | UI_SETUP_LIMITS);
    p->setup_skipped &= (uint8_t)(UI_SETUP_CALIBRATION | UI_SETUP_NETWORK | UI_SETUP_LIMITS);
    p->light_flags   &= (uint8_t)(HATBUS_LIGHT_PREF_FADE | HATBUS_LIGHT_PREF_SWAP_CCT |
                                  HATBUS_LIGHT_PREF_ZERO_OFF);
    if (p->disp_brightness < 10 || p->disp_brightness > 100) {
        p->disp_brightness = d.disp_brightness;
    }
    if (p->disp_timeout_s > 3600) p->disp_timeout_s = d.disp_timeout_s;
    p->disp_auto = p->disp_auto ? 1 : 0;
    if (p->gesture_mode > UI_GESTURE_MODE_FIXED) p->gesture_mode = d.gesture_mode;
    for (uint8_t i = 0; i < UI_GESTURE_MAX; i++) {
        if (!action_valid(p->gesture_action[i])) p->gesture_action[i] = UI_GACT_NONE;
    }
    p->version = PREFS_VERSION;
}

void panel_prefs_load(void)
{
    defaults(&s_loaded);

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        prefs_blob_t tmp = s_loaded;
        size_t len = sizeof(tmp);
        esp_err_t e = nvs_get_blob(h, NVS_KEY, &tmp, &len);
        if (e == ESP_OK && len >= 1 && tmp.version == PREFS_VERSION) {
            s_loaded = tmp;
            if (len < PREFS_GESTURES_END) {
                migrate_gestures(&s_loaded);
                ESP_LOGI(TAG, "gesture bindings migrated to the Fixed table");
            }
            sanitize(&s_loaded);
            ESP_LOGI(TAG, "loaded (%u bytes)", (unsigned)len);
        } else if (e == ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGI(TAG, "none stored - first-boot defaults");
        } else {
            ESP_LOGW(TAG, "stored settings unusable (%s) - defaults",
                     esp_err_to_name(e));
        }
        nvs_close(h);
    } else {
        ESP_LOGI(TAG, "namespace not created yet - first-boot defaults");
    }
    s_saved   = s_loaded;
    s_pending = s_loaded;
}

theme_mode_t panel_prefs_initial_theme(void)
{
    // AUTO resolves through ui_state.ambient_dark, which is false until
    // the driver's clock says it is evening - so AUTO starts light, and
    // starting it dark here would only make the first frame flip.
    return s_loaded.theme_pref == UI_THEME_PREF_DARK ? THEME_DARK : THEME_LIGHT;
}

static void snapshot(prefs_blob_t *p)
{
    const ui_state_t *s = ui_state_get();
    memset(p, 0, sizeof(*p));
    p->version           = PREFS_VERSION;
    p->theme_pref        = (uint8_t)s->theme_pref;
    p->home_layout       = (uint8_t)s->home_layout;
    p->accent_primary    = s->accent_primary;
    p->accent_secondary  = s->accent_secondary;
    p->card_align        = (uint8_t)s->card_align;
    p->control_mode      = (uint8_t)s->control_mode;
    p->units             = (uint8_t)s->units;
    {
        const uint8_t up = s->gesture_action[UI_GESTURE_2F_UP];
        const uint8_t dn = s->gesture_action[UI_GESTURE_2F_DOWN];
        p->gesture_up_slot   = UI_GACT_IS_PRESET(up) ? UI_GACT_SLOT(up) : 0xFF;
        p->gesture_down_slot = UI_GACT_IS_PRESET(dn) ? UI_GACT_SLOT(dn) : 0xFF;
    }
    memcpy(p->preset_order, s->preset_order, sizeof(p->preset_order));
    memcpy(p->preset_color, s->preset_color, sizeof(p->preset_color));
    p->setup_todo        = s->setup_todo;
    p->setup_skipped     = s->setup_skipped;
    p->light_flags       = panel_prefs_light_flags();
    p->disp_brightness   = s->disp_brightness;
    p->disp_timeout_s    = s->disp_timeout_s;
    p->disp_auto         = s->disp_auto ? 1 : 0;
    p->gesture_mode      = (uint8_t)s->gesture_mode;
    p->ladder_mask       = s->ladder_mask;
    memcpy(p->gesture_action, s->gesture_action, sizeof(p->gesture_action));
}

uint8_t panel_prefs_light_flags(void)
{
    const ui_state_t *s = ui_state_get();
    return (uint8_t)((s->light_fade     ? HATBUS_LIGHT_PREF_FADE     : 0) |
                     (s->light_swap_cct ? HATBUS_LIGHT_PREF_SWAP_CCT : 0) |
                     (s->light_zero_off ? HATBUS_LIGHT_PREF_ZERO_OFF : 0));
}

// Runs wherever ui_state was published from - always under the LVGL lock.
static void on_state_change(ui_state_field_t changed, void *user)
{
    (void)changed; (void)user;
    prefs_blob_t now;
    snapshot(&now);
    if (memcmp(&now, &s_pending, sizeof(now)) == 0) return;
    s_pending        = now;
    s_dirty          = true;
    s_dirty_since_ms = now_ms();
}

void panel_prefs_apply_and_watch(void)
{
    const prefs_blob_t *p = &s_loaded;
    ui_state_publish_theme_pref((ui_theme_pref_t)p->theme_pref);
    ui_state_publish_home_layout((ui_home_layout_t)p->home_layout);
    ui_state_publish_accents(p->accent_primary, p->accent_secondary);
    ui_state_publish_card_align((ui_card_align_t)p->card_align);
    ui_state_publish_control_mode((ui_control_mode_t)p->control_mode);
    ui_state_publish_units((ui_units_t)p->units);
    ui_state_publish_gestures((ui_gesture_mode_t)p->gesture_mode, p->ladder_mask,
                              p->gesture_action);
    ui_state_publish_preset_order(p->preset_order);
    for (uint8_t i = 0; i < UI_PRESET_COUNT; i++) {
        ui_state_publish_preset_color(i, p->preset_color[i]);
    }
    ui_state_publish_setup(p->setup_todo, p->setup_skipped);
    ui_state_publish_light_prefs((p->light_flags & HATBUS_LIGHT_PREF_FADE) != 0,
                                 (p->light_flags & HATBUS_LIGHT_PREF_SWAP_CCT) != 0,
                                 (p->light_flags & HATBUS_LIGHT_PREF_ZERO_OFF) != 0);

    ui_state_publish_display_prefs(p->disp_brightness, p->disp_timeout_s,
                                   p->disp_auto != 0);

    // STATUS is in the mask because a Wi-Fi link coming up clears the
    // network step of the setup guide inside ui_state_publish_net().
    ui_state_subscribe(UI_STATE_FIELD_CONTROL_MODE | UI_STATE_FIELD_UNITS |
                       UI_STATE_FIELD_PRESET_ORDER | UI_STATE_FIELD_GESTURES |
                       UI_STATE_FIELD_UI_PREFS | UI_STATE_FIELD_SETUP |
                       UI_STATE_FIELD_PRESETS | UI_STATE_FIELD_STATUS,
                       on_state_change, NULL);
}

static void write_blob(const prefs_blob_t *p)
{
    nvs_handle_t h;
    esp_err_t e = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_set_blob(h, NVS_KEY, p, sizeof(*p));
        if (e == ESP_OK) e = nvs_commit(h);
        nvs_close(h);
    }
    if (e == ESP_OK) {
        s_saved = *p;
        ESP_LOGI(TAG, "saved");
    } else {
        ESP_LOGW(TAG, "save failed: %s", esp_err_to_name(e));
    }
}

static void writer_task(void *arg)
{
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(WRITER_PERIOD_MS));

        prefs_blob_t todo;
        bool write = false;
        lvgl_port_lock(0);
        if (s_dirty && now_ms() - s_dirty_since_ms >= SAVE_DEBOUNCE_MS) {
            s_dirty = false;
            todo    = s_pending;
            write   = memcmp(&todo, &s_saved, sizeof(todo)) != 0;
        }
        lvgl_port_unlock();
        if (write) write_blob(&todo);

        if (s_extra_flush) s_extra_flush();
    }
}

void panel_prefs_set_extra_flush(panel_prefs_flush_fn fn)
{
    s_extra_flush = fn;
}

void panel_prefs_start_writer(void)
{
    // CPU 0, below the link task: a slow flash write must never delay the
    // MOVE keepalive.
    xTaskCreatePinnedToCore(writer_task, "prefs", 4096, NULL, 2, NULL, 0);
}

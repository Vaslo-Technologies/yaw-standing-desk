#include "ui_events.h"
#include "ui_state.h"
#include <stdio.h>
#include <string.h>
#include <stddef.h>

static ui_event_handler_fn s_handler = NULL;
static void               *s_user    = NULL;

void ui_event_set_handler(ui_event_handler_fn fn, void *user)
{
    s_handler = fn;
    s_user = user;
}

void ui_event_emit(const ui_event_t *evt)
{
    if (s_handler && evt) s_handler(evt, s_user);
}

void ui_event_button_up(bool pressed)
{
    ui_event_t e = {
        .id = pressed ? UI_EVENT_BUTTON_UP_PRESSED : UI_EVENT_BUTTON_UP_RELEASED,
    };
    ui_event_emit(&e);
}

void ui_event_button_down(bool pressed)
{
    ui_event_t e = {
        .id = pressed ? UI_EVENT_BUTTON_DOWN_PRESSED : UI_EVENT_BUTTON_DOWN_RELEASED,
    };
    ui_event_emit(&e);
}

void ui_event_stop(void)
{
    ui_event_t e = { .id = UI_EVENT_STOP };
    ui_event_emit(&e);
}

void ui_event_set_limits(uint16_t min_mm, uint16_t max_mm)
{
    ui_event_t e = { .id = UI_EVENT_SET_LIMITS };
    e.payload.limits.min_mm = min_mm;
    e.payload.limits.max_mm = max_mm;
    ui_event_emit(&e);
}

void ui_event_set_real_height(uint16_t measured_mm)
{
    ui_event_t e = { .id = UI_EVENT_SET_REAL_HEIGHT, .payload.u16 = measured_mm };
    ui_event_emit(&e);
}

void ui_event_goto_preset(uint8_t slot)
{
    ui_event_t e = { .id = UI_EVENT_GOTO_PRESET, .payload.u8 = slot };
    ui_event_emit(&e);
}

void ui_event_save_preset(uint8_t slot, uint16_t height_mm, const char *label)
{
    ui_event_t e = { .id = UI_EVENT_SAVE_PRESET };
    e.payload.preset.slot = slot;
    e.payload.preset.height_mm = height_mm;
    if (label) {
        strncpy(e.payload.preset.label, label, sizeof(e.payload.preset.label) - 1);
        e.payload.preset.label[sizeof(e.payload.preset.label) - 1] = '\0';
    }
    ui_event_emit(&e);
}

void ui_event_delete_preset(uint8_t slot)
{
    ui_event_t e = { .id = UI_EVENT_DELETE_PRESET, .payload.u8 = slot };
    ui_event_emit(&e);
}

void ui_event_start_calibration(void)
{
    ui_event_t e = { .id = UI_EVENT_START_CALIBRATION };
    ui_event_emit(&e);
}

void ui_event_start_desk_calibration(void)
{
    ui_event_t e = { .id = UI_EVENT_START_DESK_CALIBRATION };
    ui_event_emit(&e);
}

void ui_event_limits_config(bool entering)
{
    ui_event_t e = { .id = entering ? UI_EVENT_LIMITS_CONFIG_ENTER
                                    : UI_EVENT_LIMITS_CONFIG_EXIT };
    ui_event_emit(&e);
}

void ui_event_bypass_granted(bool upper)
{
    ui_event_t e = { .id = UI_EVENT_BYPASS_GRANTED,
                     .payload.u8 = (uint8_t)(upper ? 1 : 0) };
    ui_event_emit(&e);
}

void ui_event_set_light(bool on, uint8_t brightness, uint16_t cct_k, uint8_t mode)
{
    ui_event_t e = { .id = UI_EVENT_SET_LIGHT };
    e.payload.light.set        = UI_LIGHT_SET_ON | UI_LIGHT_SET_BRIGHTNESS |
                                 UI_LIGHT_SET_CCT | UI_LIGHT_SET_MODE;
    e.payload.light.on         = on;
    e.payload.light.brightness = brightness;
    e.payload.light.cct_k      = cct_k;
    e.payload.light.mode       = mode;
    ui_event_emit(&e);
}

void ui_event_set_light_channel(uint8_t channel, bool on, uint8_t brightness)
{
    ui_event_t e = { .id = UI_EVENT_SET_LIGHT };
    if (channel == 0) {
        e.payload.light.set        = UI_LIGHT_SET_ON | UI_LIGHT_SET_BRIGHTNESS;
        e.payload.light.on         = on;
        e.payload.light.brightness = brightness;
    } else {
        e.payload.light.set         = UI_LIGHT_SET_ON2 | UI_LIGHT_SET_BRIGHTNESS2;
        e.payload.light.on2         = on;
        e.payload.light.brightness2 = brightness;
    }
    ui_event_emit(&e);
}

void ui_event_light_toggle(void)
{
    const ui_state_t *s = ui_state_get();
    if (s->light_type == UI_LIGHT_TYPE_NONE) return;
    const bool on = !ui_state_light_any_on();
    ui_event_t e = { .id = UI_EVENT_SET_LIGHT };
    e.payload.light.set = UI_LIGHT_SET_ON;
    e.payload.light.on  = on;
    if (s->light_type == UI_LIGHT_TYPE_DUAL) {
        e.payload.light.set |= UI_LIGHT_SET_ON2;
        e.payload.light.on2  = on;
    }
    ui_event_emit(&e);
}

void ui_event_set_light_type(uint8_t type)
{
    ui_event_t e = { .id = UI_EVENT_SET_LIGHT_TYPE, .payload.u8 = type };
    ui_event_emit(&e);
}

void ui_event_ui_prefs_changed(void)
{
    ui_event_t e = { .id = UI_EVENT_UI_PREFS_CHANGED };
    ui_event_emit(&e);
}

void ui_event_pairing(bool start)
{
    ui_event_t e = { .id = start ? UI_EVENT_PAIRING_START : UI_EVENT_PAIRING_STOP };
    ui_event_emit(&e);
}

void ui_event_wifi_scan(void)
{
    ui_event_t e = { .id = UI_EVENT_WIFI_SCAN };
    ui_event_emit(&e);
}

void ui_event_wifi_join(const char *ssid, const char *pass)
{
    ui_event_t e = { .id = UI_EVENT_WIFI_JOIN };
    snprintf(e.payload.wifi.ssid, sizeof(e.payload.wifi.ssid), "%s", ssid ? ssid : "");
    snprintf(e.payload.wifi.pass, sizeof(e.payload.wifi.pass), "%s", pass ? pass : "");
    ui_event_emit(&e);
    // Wipe through a volatile pointer so the compiler cannot drop it.
    volatile char *p = (volatile char *)&e.payload.wifi;
    for (size_t i = 0; i < sizeof(e.payload.wifi); i++) p[i] = 0;
}

void ui_event_set_device_name(const char *name)
{
    ui_event_t e = { .id = UI_EVENT_SET_DEVICE_NAME };
    snprintf(e.payload.name, sizeof(e.payload.name), "%s", name ? name : "");
    ui_event_emit(&e);
}

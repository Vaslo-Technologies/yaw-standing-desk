// hat_light.cpp: see include/hat_light.hpp.

#include "hat_light.hpp"

#include <atomic>
#include <cstring>

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#include "hat_dimmer.h"
#include "hat_dimmer_curve.h"
#include "hat_light_logic.h"

namespace hat::light {

namespace {

constexpr const char *TAG = "light";

// Fade times with HATBUS_LIGHT_PREF_FADE (without it everything jumps).
constexpr uint32_t FADE_ONOFF_MS = 500;   // switching a channel on or off
constexpr uint32_t FADE_VALUE_MS = 150;   // brightness / colour temperature

constexpr float GAMMA = HAT_DIMMER_GAMMA_DEFAULT;

// Flash: namespace "yaw_light", one u32 "values" =
// brightness 1 | brightness 2 << 8 | colour temperature << 16.
constexpr const char *NVS_NS        = "yaw_light";
constexpr const char *NVS_KEY       = "values";
constexpr uint32_t    SAVE_POLL_MS  = 500;
constexpr uint32_t    SAVE_QUIET_MS = 3000;   // written this long after the last change

hat_light_state_t   s_state;
hat_dimmer_handle_t s_dim[2] = {nullptr, nullptr};
bool                s_ready  = false;
uint32_t            s_freq_hz = 0;

std::atomic<uint32_t> s_values{0};   // what the flash writer should store

uint32_t pack(const hat_light_state_t &s)
{
    return (uint32_t)s.bri[0] | ((uint32_t)s.bri[1] << 8) | ((uint32_t)s.cct_k << 16);
}

void saver_task(void *)
{
    nvs_handle_t h = 0;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "flash not available: brightness is not remembered");
        vTaskDelete(nullptr);
        return;
    }
    uint32_t saved = s_values.load();
    uint32_t seen  = saved;
    uint32_t quiet_ms = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(SAVE_POLL_MS));
        const uint32_t now = s_values.load();
        if (now != seen) {
            seen = now;
            quiet_ms = 0;
            continue;
        }
        if (now == saved) continue;
        quiet_ms += SAVE_POLL_MS;
        if (quiet_ms < SAVE_QUIET_MS) continue;
        if (nvs_set_u32(h, NVS_KEY, now) == ESP_OK && nvs_commit(h) == ESP_OK) {
            saved = now;
        } else {
            ESP_LOGW(TAG, "storing the light values failed");
        }
        quiet_ms = 0;
    }
}

// Send the state to the two outputs. `onoff` = a channel was switched.
void drive(bool onoff)
{
    if (!s_ready) return;
    float levels[2];
    hat_light_levels(&s_state, GAMMA, levels);
    uint32_t fade = 0;
    if (s_state.prefs & HATBUS_LIGHT_PREF_FADE) fade = onoff ? FADE_ONOFF_MS : FADE_VALUE_MS;
    hat_dimmer_set_group(s_dim, levels, 2, fade);
}

} // namespace

void park(int gpio_ch1, int gpio_ch2)
{
    const int pins[2] = {gpio_ch1, gpio_ch2};
    for (int p : pins) {
        gpio_set_level((gpio_num_t)p, 0);
        gpio_set_direction((gpio_num_t)p, GPIO_MODE_OUTPUT);
        gpio_set_level((gpio_num_t)p, 0);
    }
}

esp_err_t init(const Config &cfg, uint8_t type, uint8_t prefs)
{
    if (s_ready) return ESP_ERR_INVALID_STATE;

    hat_light_defaults(&s_state);
    nvs_handle_t h = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        uint32_t v = 0;
        if (nvs_get_u32(h, NVS_KEY, &v) == ESP_OK) {
            s_state.bri[0] = (uint8_t)(v & 0xFF);
            s_state.bri[1] = (uint8_t)((v >> 8) & 0xFF);
            s_state.cct_k  = (uint16_t)(v >> 16);
        }
        nvs_close(h);
    }
    s_state.prefs = prefs;
    hat_light_set_type(&s_state, type);
    hat_light_sanitize(&s_state);
    s_values.store(pack(s_state));

    const int gpio[2] = {cfg.gpio_ch1, cfg.gpio_ch2};
    const int chan[2] = {cfg.ledc_channel1, cfg.ledc_channel2};
    for (int i = 0; i < 2; i++) {
        hat_dimmer_cfg_t d = {};
        d.gpio         = (gpio_num_t)gpio[i];
        d.active_high  = true;      // non-inverting gate driver, low-side switch
        d.ledc_timer   = (ledc_timer_t)cfg.ledc_timer;
        d.ledc_channel = (ledc_channel_t)chan[i];
        d.freq_hz      = cfg.freq_hz;
        d.gamma        = GAMMA;
        esp_err_t err = hat_dimmer_create(&d, &s_dim[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "channel %d (GPIO%d) failed: %s; light disabled",
                     i + 1, gpio[i], esp_err_to_name(err));
            // A channel already created stays at level 0 (off).
            park(i == 0 ? cfg.gpio_ch1 : cfg.gpio_ch2, cfg.gpio_ch2);
            s_state.type = HATBUS_LIGHT_TYPE_NONE;
            return err;
        }
    }
    s_freq_hz = hat_dimmer_freq_hz(s_dim[0]);
    s_ready = true;

    // Low priority, on the network core: flash writes must never share a
    // core or a priority with the control loop.
    xTaskCreatePinnedToCore(saver_task, "light_save", 3072, nullptr, 1, nullptr, 1);

    ESP_LOGI(TAG, "PWM %lu Hz, %lu steps, GPIO%d + GPIO%d, type %u",
             (unsigned long)s_freq_hz, (unsigned long)hat_dimmer_duty_max(s_dim[0]),
             cfg.gpio_ch1, cfg.gpio_ch2, s_state.type);
    return ESP_OK;
}

bool ready() { return s_ready; }

void set_prefs(uint8_t prefs)
{
    if (!s_ready || prefs == s_state.prefs) { s_state.prefs = prefs; return; }
    s_state.prefs = prefs;
    drive(false);     // a changed cold/warm swap shows at once
}

bool set_type(uint8_t t)
{
    if (!s_ready) return false;
    if (t > HATBUS_LIGHT_TYPE_DUAL) t = HATBUS_LIGHT_TYPE_NONE;
    if (t == s_state.type) return false;
    hat_light_set_type(&s_state, t);
    drive(true);
    ESP_LOGI(TAG, "type %u, light off", t);
    return true;
}

uint8_t type() { return s_ready ? s_state.type : (uint8_t)HATBUS_LIGHT_TYPE_NONE; }

uint8_t command(const uint8_t *payload, size_t len)
{
    if (!s_ready) return HATBUS_ERR_UNSUPPORTED;
    const hat_light_state_t before = s_state;
    const uint8_t st = hat_light_apply(&s_state, payload, len);
    if (st != HATBUS_OK) return st;
    const bool onoff = before.on[0] != s_state.on[0] || before.on[1] != s_state.on[1];
    if (onoff || memcmp(&before, &s_state, sizeof(before)) != 0) drive(onoff);
    s_values.store(pack(s_state));
    return HATBUS_OK;
}

void wire(hatbus_light_t *out)
{
    if (!s_ready) {
        hat_light_state_t none;
        hat_light_defaults(&none);
        hat_light_wire(&none, out);
        return;
    }
    hat_light_wire(&s_state, out);
}

uint32_t duty(int channel)
{
    return (s_ready && (channel == 0 || channel == 1)) ? hat_dimmer_duty(s_dim[channel]) : 0;
}
uint32_t duty_max() { return s_ready ? hat_dimmer_duty_max(s_dim[0]) : 0; }
uint32_t freq_hz()  { return s_freq_hz; }

} // namespace hat::light

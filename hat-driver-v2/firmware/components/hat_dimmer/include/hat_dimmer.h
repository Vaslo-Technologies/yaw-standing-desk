// hat_dimmer: one PWM dimmer channel on LEDC.
//
// Perceptual level 0..100 % is mapped to duty through a gamma curve; fades
// are non-blocking and driven by one shared esp_timer. See README.md for
// the frequency, resolution and fade rules.
//
// LEDC timer and channel are given by the caller: this firmware has other
// LEDC users (the motors: timer 0, channels 0..3), so nothing is allocated
// automatically.
//
// Thread safety: every function may be called from any task (not from an
// ISR). The state is guarded by one module-wide mutex, which is only ever
// held for a duty computation and write: no call waits for a fade.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "driver/gpio.h"
#include "driver/ledc.h"

#ifdef __cplusplus
extern "C" {
#endif

#define HAT_DIMMER_MAX_CHANNELS 4
#define HAT_DIMMER_TICK_MS      10      // fade update period

typedef struct {
    gpio_num_t     gpio;
    bool           active_high;   // false = inverted output (pin high = off)
    ledc_timer_t   ledc_timer;    // channels with the same timer must use the same freq_hz
    ledc_channel_t ledc_channel;
    uint32_t       freq_hz;       // 100 .. 40000
    float          gamma;         // 0 = default 2.2; 1.0 = linear; valid (0, 5]
} hat_dimmer_cfg_t;

typedef struct hat_dimmer *hat_dimmer_handle_t;

// Create a channel. The output is driven to "off" at once and stays at
// level 0 until the first hat_dimmer_set(). Channels are never deleted.
// Errors: ESP_ERR_INVALID_ARG (pin, gamma, frequency, a pin or LEDC channel
// used twice, a timer already running at another frequency),
// ESP_ERR_NOT_FOUND (more than HAT_DIMMER_MAX_CHANNELS), or what LEDC
// returns.
esp_err_t hat_dimmer_create(const hat_dimmer_cfg_t *cfg, hat_dimmer_handle_t *out);

// level 0..100 % (perceptual, gamma applied; values outside are clamped,
// NaN is ESP_ERR_INVALID_ARG). fade_ms 0 = jump. A new call interrupts a
// running fade from the level it has reached. Returns at once.
// A fade always takes fade_ms from the current level to the new target and
// is linear in perceptual space.
esp_err_t hat_dimmer_set(hat_dimmer_handle_t d, float level, uint32_t fade_ms);

// Set n channels under one lock with one shared start time, so they move
// in step (two channels of a tunable-white strip).
esp_err_t hat_dimmer_set_group(const hat_dimmer_handle_t *d, const float *levels,
                               size_t n, uint32_t fade_ms);

float hat_dimmer_level(hat_dimmer_handle_t d);    // current (mid-fade); 0 for NULL
float hat_dimmer_target(hat_dimmer_handle_t d);   // last requested level; 0 for NULL

// Diagnostics: raw duty now on the hardware, the duty that means 100 %
// (1 << resolution bits) and the PWM frequency after rounding.
uint32_t hat_dimmer_duty(hat_dimmer_handle_t d);
uint32_t hat_dimmer_duty_max(hat_dimmer_handle_t d);
uint32_t hat_dimmer_freq_hz(hat_dimmer_handle_t d);

#ifdef __cplusplus
}
#endif

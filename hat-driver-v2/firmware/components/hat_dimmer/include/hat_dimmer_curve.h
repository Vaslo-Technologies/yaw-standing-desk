// hat_dimmer_curve: the pure math behind hat_dimmer (no ESP-IDF dependency,
// tested on the host: test_host/).

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HAT_DIMMER_GAMMA_DEFAULT 2.2f
#define HAT_DIMMER_GAMMA_MAX     5.0f

// Clamp a level to 0..100. NaN maps to 0 (callers reject NaN before this).
float hat_dimmer_curve_clamp(float level);

// Resolve a configured gamma: 0 -> default 2.2. Returns a negative value
// when the gamma is invalid (negative, NaN, infinite or above
// HAT_DIMMER_GAMMA_MAX).
float hat_dimmer_curve_gamma(float cfg_gamma);

// Perceptual level 0..100 -> duty 0..duty_max:
//   duty = round((level / 100)^gamma * duty_max)
// level <= 0 -> 0 (fully off), level >= 100 -> duty_max (fully on), any
// level > 0 -> at least 1, so a lit channel never rounds to off.
uint32_t hat_dimmer_curve_duty(float level, float gamma, uint32_t duty_max);

// Linear interpolation from -> to over dur_us; elapsed >= dur (or
// dur <= 0) -> to.
float hat_dimmer_curve_fade(float from, float to, int64_t elapsed_us, int64_t dur_us);

#ifdef __cplusplus
}
#endif

// hat_dimmer_curve.c: see include/hat_dimmer_curve.h.
//
// powf() is used instead of a lookup table: it runs only on a fade tick
// (at most 100 calls/s per fading channel), costs no RAM and is exact for
// any gamma. Gamma 1 and 2 take exact fast paths.

#include "hat_dimmer_curve.h"
#include <math.h>

float hat_dimmer_curve_clamp(float level)
{
    if (!(level > 0.0f)) {      // also catches NaN
        return 0.0f;
    }
    return level > 100.0f ? 100.0f : level;
}

float hat_dimmer_curve_gamma(float cfg_gamma)
{
    if (cfg_gamma == 0.0f) {
        return HAT_DIMMER_GAMMA_DEFAULT;
    }
    if (!(cfg_gamma > 0.0f) || !(cfg_gamma <= HAT_DIMMER_GAMMA_MAX)) {
        return -1.0f;
    }
    return cfg_gamma;
}

uint32_t hat_dimmer_curve_duty(float level, float gamma, uint32_t duty_max)
{
    if (!(level > 0.0f) || duty_max == 0) {
        return 0;
    }
    if (level >= 100.0f) {
        return duty_max;
    }
    float x = level / 100.0f;
    float y;
    if (gamma == 1.0f) {
        y = x;
    } else if (gamma == 2.0f) {
        y = x * x;
    } else {
        y = powf(x, gamma);
    }
    float f = y * (float)duty_max + 0.5f;
    uint32_t d = f >= (float)duty_max ? duty_max : (uint32_t)f;
    return d ? d : 1;
}

float hat_dimmer_curve_fade(float from, float to, int64_t elapsed_us, int64_t dur_us)
{
    if (dur_us <= 0 || elapsed_us >= dur_us) {
        return to;
    }
    if (elapsed_us <= 0) {
        return from;
    }
    float t = (float)elapsed_us / (float)dur_us;   // 24-bit relative precision is plenty
    return from + (to - from) * t;
}

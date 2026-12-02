// hat_light_logic.c: see include/hat_light_logic.h.

#include "hat_light_logic.h"
#include <math.h>
#include <string.h>

static uint16_t clamp_cct(uint16_t k)
{
    if (k < HAT_LIGHT_CCT_MIN_K) return HAT_LIGHT_CCT_MIN_K;
    if (k > HAT_LIGHT_CCT_MAX_K) return HAT_LIGHT_CCT_MAX_K;
    return k;
}

void hat_light_defaults(hat_light_state_t *s)
{
    memset(s, 0, sizeof(*s));
    s->type   = HATBUS_LIGHT_TYPE_NONE;
    s->bri[0] = HAT_LIGHT_DEFAULT_BRIGHTNESS;
    s->bri[1] = HAT_LIGHT_DEFAULT_BRIGHTNESS;
    s->cct_k  = HAT_LIGHT_DEFAULT_CCT_K;
}

void hat_light_sanitize(hat_light_state_t *s)
{
    if (s->type > HATBUS_LIGHT_TYPE_DUAL) s->type = HATBUS_LIGHT_TYPE_NONE;
    for (int i = 0; i < 2; i++) {
        if (s->bri[i] < 1)   s->bri[i] = 1;
        if (s->bri[i] > 100) s->bri[i] = 100;
    }
    s->cct_k = clamp_cct(s->cct_k);
    if (s->type == HATBUS_LIGHT_TYPE_NONE) s->on[0] = s->on[1] = false;
    if (s->type == HATBUS_LIGHT_TYPE_CCT)  s->on[1] = false;
}

void hat_light_set_type(hat_light_state_t *s, uint8_t type)
{
    s->type  = type <= HATBUS_LIGHT_TYPE_DUAL ? type : HATBUS_LIGHT_TYPE_NONE;
    s->on[0] = false;
    s->on[1] = false;
}

// Brightness request for one channel (see the header for 0).
static void set_brightness(hat_light_state_t *s, int ch, uint8_t pct)
{
    if (pct == 0) {
        if (s->prefs & HATBUS_LIGHT_PREF_ZERO_OFF) s->on[ch] = false;
        else                                       s->bri[ch] = 1;
    } else {
        s->bri[ch] = pct;
    }
}

uint8_t hat_light_apply(hat_light_state_t *s, const uint8_t *payload, size_t len)
{
    if (!payload || len < HATBUS_LIGHT_V2_LEN) return HATBUS_ERR_BAD_ARG;
    hatbus_light_t l;
    memset(&l, 0, sizeof(l));
    const bool full = len >= sizeof(l);
    memcpy(&l, payload, full ? sizeof(l) : HATBUS_LIGHT_V2_LEN);

    if (s->type != HATBUS_LIGHT_TYPE_CCT && s->type != HATBUS_LIGHT_TYPE_DUAL) {
        return HATBUS_ERR_UNSUPPORTED;
    }
    uint8_t set = l.set;
    if (!full) {
        // Older panel: one light. With two strips it drives both.
        set = HATBUS_LIGHT_SET_ON | HATBUS_LIGHT_SET_BRIGHTNESS | HATBUS_LIGHT_SET_CCT |
              HATBUS_LIGHT_SET_MODE;
        if (s->type == HATBUS_LIGHT_TYPE_DUAL) {
            set |= HATBUS_LIGHT_SET_ON2 | HATBUS_LIGHT_SET_BRIGHTNESS2;
            l.on2         = l.on;
            l.brightness2 = l.brightness;
        }
    }
    if (s->type == HATBUS_LIGHT_TYPE_CCT) {
        set &= (uint8_t)~(HATBUS_LIGHT_SET_ON2 | HATBUS_LIGHT_SET_BRIGHTNESS2);
    } else {
        set &= (uint8_t)~HATBUS_LIGHT_SET_CCT;
    }

    // Validate everything before touching the state.
    if ((set & HATBUS_LIGHT_SET_MODE) && l.mode != HATBUS_LIGHT_MODE_MANUAL) {
        return HATBUS_ERR_UNSUPPORTED;
    }
    if ((set & HATBUS_LIGHT_SET_BRIGHTNESS) && l.brightness > 100)   return HATBUS_ERR_BAD_ARG;
    if ((set & HATBUS_LIGHT_SET_BRIGHTNESS2) && l.brightness2 > 100) return HATBUS_ERR_BAD_ARG;

    // On / off first, so "on at 0 %" ends up off when 0 % means off.
    if (set & HATBUS_LIGHT_SET_ON)          s->on[0] = l.on != 0;
    if (set & HATBUS_LIGHT_SET_ON2)         s->on[1] = l.on2 != 0;
    if (set & HATBUS_LIGHT_SET_BRIGHTNESS)  set_brightness(s, 0, l.brightness);
    if (set & HATBUS_LIGHT_SET_BRIGHTNESS2) set_brightness(s, 1, l.brightness2);
    if (set & HATBUS_LIGHT_SET_CCT)         s->cct_k = clamp_cct(l.cct_k);
    return HATBUS_OK;
}

float hat_light_level(uint8_t brightness_pct)
{
    if (brightness_pct == 0) return 0.0f;
    if (brightness_pct >= 100) return 100.0f;
    return HAT_LIGHT_MIN_LEVEL +
           (100.0f - HAT_LIGHT_MIN_LEVEL) * (float)(brightness_pct - 1) / 99.0f;
}

void hat_light_mix_cct(float level, uint16_t cct_k, float gamma, float *cold, float *warm)
{
    const float t = (float)(clamp_cct(cct_k) - HAT_LIGHT_CCT_MIN_K) /
                    (float)(HAT_LIGHT_CCT_MAX_K - HAT_LIGHT_CCT_MIN_K);
    if (!(level > 0.0f)) {
        *cold = 0.0f;
        *warm = 0.0f;
        return;
    }
    if (!(gamma > 0.0f)) gamma = 1.0f;
    // The dimmer raises (level / 100) to gamma, so a share t of the linear
    // output is the factor t^(1/gamma) on the level.
    *cold = t <= 0.0f ? 0.0f : level * powf(t, 1.0f / gamma);
    *warm = t >= 1.0f ? 0.0f : level * powf(1.0f - t, 1.0f / gamma);
}

void hat_light_levels(const hat_light_state_t *s, float gamma, float out[2])
{
    out[0] = 0.0f;
    out[1] = 0.0f;
    if (s->type == HATBUS_LIGHT_TYPE_CCT) {
        if (!s->on[0]) return;
        float cold, warm;
        hat_light_mix_cct(hat_light_level(s->bri[0]), s->cct_k, gamma, &cold, &warm);
        const bool swap = (s->prefs & HATBUS_LIGHT_PREF_SWAP_CCT) != 0;
        out[0] = swap ? warm : cold;
        out[1] = swap ? cold : warm;
    } else if (s->type == HATBUS_LIGHT_TYPE_DUAL) {
        if (s->on[0]) out[0] = hat_light_level(s->bri[0]);
        if (s->on[1]) out[1] = hat_light_level(s->bri[1]);
    }
}

void hat_light_wire(const hat_light_state_t *s, hatbus_light_t *out)
{
    memset(out, 0, sizeof(*out));
    out->type        = s->type;
    out->on          = s->on[0] ? 1 : 0;
    out->brightness  = s->bri[0];
    out->cct_k       = s->cct_k;
    out->mode        = HATBUS_LIGHT_MODE_MANUAL;
    out->on2         = s->on[1] ? 1 : 0;
    out->brightness2 = s->bri[1];
    out->modes       = 1u << HATBUS_LIGHT_MODE_MANUAL;
}

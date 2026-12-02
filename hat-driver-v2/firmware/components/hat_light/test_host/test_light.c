/* Host test for hat_light_logic.c: request handling, brightness mapping and
 * the tunable-white mix (checked through the dimmer's duty curve). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hat_light_logic.h"
#include "hat_dimmer_curve.h"

static int s_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); s_fail++; } } while (0)

static int feq(float a, float b) { return fabsf(a - b) < 1e-3f; }

#define GAMMA 2.2f

/* Linear light output (0..1) of a perceptual level, as the dimmer makes it. */
static float lin(float level) { return powf(level / 100.0f, GAMMA); }

static hatbus_light_t cmd(uint8_t set)
{
    hatbus_light_t l;
    memset(&l, 0, sizeof(l));
    l.set = set;
    return l;
}

static uint8_t apply(hat_light_state_t *s, const hatbus_light_t *l)
{
    return hat_light_apply(s, (const uint8_t *)l, sizeof(*l));
}

static void test_level(void)
{
    CHECK(feq(hat_light_level(0), 0.0f));
    CHECK(feq(hat_light_level(1), HAT_LIGHT_MIN_LEVEL));
    CHECK(feq(hat_light_level(100), 100.0f));
    CHECK(feq(hat_light_level(200), 100.0f));
    float prev = 0.0f;
    for (int b = 1; b <= 100; b++) {
        float l = hat_light_level((uint8_t)b);
        CHECK(l > prev);
        prev = l;
    }
}

static void test_mix(void)
{
    float c, w;
    /* extremes: one channel carries everything */
    hat_light_mix_cct(80.0f, HAT_LIGHT_CCT_MIN_K, GAMMA, &c, &w);
    CHECK(feq(c, 0.0f) && feq(w, 80.0f));
    hat_light_mix_cct(80.0f, HAT_LIGHT_CCT_MAX_K, GAMMA, &c, &w);
    CHECK(feq(c, 80.0f) && feq(w, 0.0f));
    /* out of range is clamped */
    hat_light_mix_cct(80.0f, 1000, GAMMA, &c, &w);
    CHECK(feq(c, 0.0f) && feq(w, 80.0f));
    hat_light_mix_cct(80.0f, 9000, GAMMA, &c, &w);
    CHECK(feq(c, 80.0f) && feq(w, 0.0f));
    /* off stays off */
    hat_light_mix_cct(0.0f, 4000, GAMMA, &c, &w);
    CHECK(feq(c, 0.0f) && feq(w, 0.0f));

    /* middle: both channels carry half of the light */
    hat_light_mix_cct(100.0f, 4600, GAMMA, &c, &w);
    CHECK(feq(c, w));
    CHECK(fabsf(lin(c) - 0.5f) < 1e-3f);

    /* the sum of the two light outputs does not depend on the temperature,
     * and the cold share grows with it */
    for (int level = 5; level <= 100; level += 5) {
        const float total = lin((float)level);
        float prev_cold = -1.0f;
        for (int k = HAT_LIGHT_CCT_MIN_K; k <= HAT_LIGHT_CCT_MAX_K; k += 100) {
            hat_light_mix_cct((float)level, (uint16_t)k, GAMMA, &c, &w);
            CHECK(fabsf(lin(c) + lin(w) - total) < 1e-4f);
            CHECK(c >= prev_cold);
            CHECK(c <= (float)level + 1e-3f && w <= (float)level + 1e-3f);
            prev_cold = c;
        }
    }

    /* the same through the real duty curve, 12 bit: at most one step per
     * channel of rounding */
    const uint32_t max = 4096;
    for (int k = HAT_LIGHT_CCT_MIN_K; k <= HAT_LIGHT_CCT_MAX_K; k += 190) {
        hat_light_mix_cct(100.0f, (uint16_t)k, GAMMA, &c, &w);
        long sum = (long)hat_dimmer_curve_duty(c, GAMMA, max) +
                   (long)hat_dimmer_curve_duty(w, GAMMA, max);
        CHECK(labs(sum - (long)max) <= 2);
    }
}

static void test_none(void)
{
    hat_light_state_t s;
    hat_light_defaults(&s);
    CHECK(s.type == HATBUS_LIGHT_TYPE_NONE);
    hatbus_light_t l = cmd(HATBUS_LIGHT_SET_ON);
    l.on = 1;
    CHECK(apply(&s, &l) == HATBUS_ERR_UNSUPPORTED);
    float out[2];
    hat_light_levels(&s, GAMMA, out);
    CHECK(feq(out[0], 0.0f) && feq(out[1], 0.0f));
    hatbus_light_t w;
    hat_light_wire(&s, &w);
    CHECK(w.type == HATBUS_LIGHT_TYPE_NONE && w.on == 0 && w.on2 == 0 && w.set == 0);
    CHECK(w.modes == 1);
}

static void test_cct(void)
{
    hat_light_state_t s;
    hat_light_defaults(&s);
    hat_light_set_type(&s, HATBUS_LIGHT_TYPE_CCT);
    CHECK(!s.on[0]);
    float out[2];

    /* only the named field changes */
    hatbus_light_t l = cmd(HATBUS_LIGHT_SET_ON);
    l.on = 1;
    l.brightness = 3;           /* not in `set`: ignored */
    l.cct_k = 6500;
    CHECK(apply(&s, &l) == HATBUS_OK);
    CHECK(s.on[0] && s.bri[0] == HAT_LIGHT_DEFAULT_BRIGHTNESS &&
          s.cct_k == HAT_LIGHT_DEFAULT_CCT_K);

    l = cmd(HATBUS_LIGHT_SET_BRIGHTNESS | HATBUS_LIGHT_SET_CCT);
    l.brightness = 100;
    l.cct_k = 6500;
    CHECK(apply(&s, &l) == HATBUS_OK);
    CHECK(s.on[0] && s.bri[0] == 100 && s.cct_k == 6500);
    hat_light_levels(&s, GAMMA, out);
    CHECK(feq(out[0], 100.0f) && feq(out[1], 0.0f));      /* channel 1 = cold */

    /* swapped wiring */
    s.prefs = HATBUS_LIGHT_PREF_SWAP_CCT;
    hat_light_levels(&s, GAMMA, out);
    CHECK(feq(out[0], 0.0f) && feq(out[1], 100.0f));
    s.prefs = 0;

    /* warm end */
    l = cmd(HATBUS_LIGHT_SET_CCT);
    l.cct_k = 2700;
    CHECK(apply(&s, &l) == HATBUS_OK);
    hat_light_levels(&s, GAMMA, out);
    CHECK(feq(out[0], 0.0f) && feq(out[1], 100.0f));

    /* clamped, channel 2 fields ignored */
    l = cmd(HATBUS_LIGHT_SET_CCT | HATBUS_LIGHT_SET_ON2 | HATBUS_LIGHT_SET_BRIGHTNESS2);
    l.cct_k = 10000;
    l.on2 = 1;
    l.brightness2 = 5;
    CHECK(apply(&s, &l) == HATBUS_OK);
    CHECK(s.cct_k == HAT_LIGHT_CCT_MAX_K && !s.on[1] && s.bri[1] == HAT_LIGHT_DEFAULT_BRIGHTNESS);

    /* brightness 0 without ZERO_OFF: dimmest, stays on */
    l = cmd(HATBUS_LIGHT_SET_BRIGHTNESS);
    l.brightness = 0;
    CHECK(apply(&s, &l) == HATBUS_OK);
    CHECK(s.on[0] && s.bri[0] == 1);
    hat_light_levels(&s, GAMMA, out);
    CHECK(feq(out[0], HAT_LIGHT_MIN_LEVEL));

    /* brightness 0 with ZERO_OFF: off, brightness kept */
    s.prefs = HATBUS_LIGHT_PREF_ZERO_OFF;
    l = cmd(HATBUS_LIGHT_SET_BRIGHTNESS);
    l.brightness = 40;
    CHECK(apply(&s, &l) == HATBUS_OK);
    l = cmd(HATBUS_LIGHT_SET_ON | HATBUS_LIGHT_SET_BRIGHTNESS);
    l.on = 1;
    l.brightness = 0;
    CHECK(apply(&s, &l) == HATBUS_OK);
    CHECK(!s.on[0] && s.bri[0] == 40);
    hat_light_levels(&s, GAMMA, out);
    CHECK(feq(out[0], 0.0f) && feq(out[1], 0.0f));

    /* errors change nothing */
    hat_light_state_t before = s;
    l = cmd(HATBUS_LIGHT_SET_ON | HATBUS_LIGHT_SET_BRIGHTNESS);
    l.on = 1;
    l.brightness = 101;
    CHECK(apply(&s, &l) == HATBUS_ERR_BAD_ARG);
    CHECK(memcmp(&before, &s, sizeof(s)) == 0);
    l = cmd(HATBUS_LIGHT_SET_ON | HATBUS_LIGHT_SET_MODE);
    l.on = 1;
    l.mode = HATBUS_LIGHT_MODE_PRESENCE;
    CHECK(apply(&s, &l) == HATBUS_ERR_UNSUPPORTED);
    CHECK(memcmp(&before, &s, sizeof(s)) == 0);
    CHECK(hat_light_apply(&s, (const uint8_t *)&l, 3) == HATBUS_ERR_BAD_ARG);
    CHECK(hat_light_apply(&s, NULL, sizeof(l)) == HATBUS_ERR_BAD_ARG);

    /* short form from an older panel: everything applies */
    hatbus_light_t old;
    memset(&old, 0, sizeof(old));
    old.on = 1;
    old.brightness = 55;
    old.cct_k = 3000;
    old.mode = HATBUS_LIGHT_MODE_MANUAL;
    old.set = 0;
    CHECK(hat_light_apply(&s, (const uint8_t *)&old, HATBUS_LIGHT_V2_LEN) == HATBUS_OK);
    CHECK(s.on[0] && s.bri[0] == 55 && s.cct_k == 3000);

    /* wire */
    hatbus_light_t w;
    hat_light_wire(&s, &w);
    CHECK(w.type == HATBUS_LIGHT_TYPE_CCT && w.on == 1 && w.brightness == 55 &&
          w.cct_k == 3000 && w.mode == HATBUS_LIGHT_MODE_MANUAL && w.on2 == 0 && w.set == 0);

    /* changing the type switches off and keeps the values */
    hat_light_set_type(&s, HATBUS_LIGHT_TYPE_DUAL);
    CHECK(!s.on[0] && !s.on[1] && s.bri[0] == 55 && s.cct_k == 3000);
    hat_light_set_type(&s, 77);
    CHECK(s.type == HATBUS_LIGHT_TYPE_NONE);
}

static void test_dual(void)
{
    hat_light_state_t s;
    hat_light_defaults(&s);
    hat_light_set_type(&s, HATBUS_LIGHT_TYPE_DUAL);
    s.prefs = HATBUS_LIGHT_PREF_SWAP_CCT;      /* must not matter here */
    float out[2];

    hatbus_light_t l = cmd(HATBUS_LIGHT_SET_ON | HATBUS_LIGHT_SET_BRIGHTNESS);
    l.on = 1;
    l.brightness = 100;
    CHECK(apply(&s, &l) == HATBUS_OK);
    CHECK(s.on[0] && !s.on[1]);
    hat_light_levels(&s, GAMMA, out);
    CHECK(feq(out[0], 100.0f) && feq(out[1], 0.0f));

    l = cmd(HATBUS_LIGHT_SET_ON2 | HATBUS_LIGHT_SET_BRIGHTNESS2 | HATBUS_LIGHT_SET_CCT);
    l.on2 = 1;
    l.brightness2 = 1;
    l.cct_k = 2700;                            /* ignored with two strips */
    CHECK(apply(&s, &l) == HATBUS_OK);
    CHECK(s.on[0] && s.on[1] && s.bri[0] == 100 && s.bri[1] == 1 &&
          s.cct_k == HAT_LIGHT_DEFAULT_CCT_K);
    hat_light_levels(&s, GAMMA, out);
    CHECK(feq(out[0], 100.0f) && feq(out[1], HAT_LIGHT_MIN_LEVEL));

    /* the bulb: both at once */
    l = cmd(HATBUS_LIGHT_SET_ON | HATBUS_LIGHT_SET_ON2);
    CHECK(apply(&s, &l) == HATBUS_OK);
    CHECK(!s.on[0] && !s.on[1] && s.bri[0] == 100 && s.bri[1] == 1);

    /* short form drives both strips */
    hatbus_light_t old;
    memset(&old, 0, sizeof(old));
    old.on = 1;
    old.brightness = 30;
    old.cct_k = 5000;
    CHECK(hat_light_apply(&s, (const uint8_t *)&old, HATBUS_LIGHT_V2_LEN) == HATBUS_OK);
    CHECK(s.on[0] && s.on[1] && s.bri[0] == 30 && s.bri[1] == 30);

    hatbus_light_t w;
    hat_light_wire(&s, &w);
    CHECK(w.type == HATBUS_LIGHT_TYPE_DUAL && w.on == 1 && w.on2 == 1 &&
          w.brightness == 30 && w.brightness2 == 30);
}

static void test_sanitize(void)
{
    hat_light_state_t s;
    memset(&s, 0xFF, sizeof(s));
    hat_light_sanitize(&s);
    CHECK(s.type == HATBUS_LIGHT_TYPE_NONE && !s.on[0] && !s.on[1]);
    CHECK(s.bri[0] == 100 && s.bri[1] == 100 && s.cct_k == HAT_LIGHT_CCT_MAX_K);
    memset(&s, 0, sizeof(s));
    hat_light_sanitize(&s);
    CHECK(s.bri[0] == 1 && s.bri[1] == 1 && s.cct_k == HAT_LIGHT_CCT_MIN_K);
}

int main(void)
{
    test_level();
    test_mix();
    test_none();
    test_cct();
    test_dual();
    test_sanitize();
    if (s_fail) {
        printf("%d check(s) failed\n", s_fail);
        return 1;
    }
    printf("hat_light_logic: all checks passed\n");
    return 0;
}

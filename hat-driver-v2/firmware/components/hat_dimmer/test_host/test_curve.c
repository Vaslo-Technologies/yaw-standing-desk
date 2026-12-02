/* Host test for hat_dimmer_curve.c: gamma mapping and fade interpolation. */
#include <math.h>
#include <stdio.h>
#include "hat_dimmer_curve.h"

static int s_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); s_fail++; } } while (0)

static int feq(float a, float b) { return fabsf(a - b) < 1e-4f; }

int main(void)
{
    const uint32_t m11 = 2048, m1k = 1000;

    /* endpoints: 0 = fully off, 100 = fully on */
    CHECK(hat_dimmer_curve_duty(0.0f, 2.2f, m11) == 0);
    CHECK(hat_dimmer_curve_duty(-5.0f, 2.2f, m11) == 0);
    CHECK(hat_dimmer_curve_duty(NAN, 2.2f, m11) == 0);
    CHECK(hat_dimmer_curve_duty(100.0f, 2.2f, m11) == m11);
    CHECK(hat_dimmer_curve_duty(150.0f, 2.2f, m11) == m11);
    CHECK(hat_dimmer_curve_duty(100.0f, 2.2f, m1k) == m1k);

    /* non-zero never rounds to off */
    CHECK(hat_dimmer_curve_duty(0.01f, 2.2f, m1k) == 1);
    CHECK(hat_dimmer_curve_duty(1.0f, 2.2f, m11) >= 1);

    /* linear and square fast paths are exact */
    CHECK(hat_dimmer_curve_duty(50.0f, 1.0f, 1000) == 500);
    CHECK(hat_dimmer_curve_duty(50.0f, 2.0f, 1000) == 250);
    /* gamma 2.2: 50 % -> 0.2176 */
    CHECK(hat_dimmer_curve_duty(50.0f, 2.2f, 10000) == 2176);

    /* monotonic over the whole range */
    uint32_t prev = 0;
    for (int i = 0; i <= 10000; i++) {
        uint32_t d = hat_dimmer_curve_duty(i / 100.0f, 2.2f, m11);
        CHECK(d >= prev);
        prev = d;
    }

    /* gamma resolution */
    CHECK(feq(hat_dimmer_curve_gamma(0.0f), 2.2f));
    CHECK(feq(hat_dimmer_curve_gamma(1.0f), 1.0f));
    CHECK(hat_dimmer_curve_gamma(-1.0f) < 0);
    CHECK(hat_dimmer_curve_gamma(5.5f) < 0);
    CHECK(hat_dimmer_curve_gamma(NAN) < 0);
    CHECK(hat_dimmer_curve_gamma(INFINITY) < 0);

    /* clamp */
    CHECK(feq(hat_dimmer_curve_clamp(-1.0f), 0.0f));
    CHECK(feq(hat_dimmer_curve_clamp(101.0f), 100.0f));
    CHECK(feq(hat_dimmer_curve_clamp(42.5f), 42.5f));

    /* fade: linear in perceptual space, ms resolution */
    CHECK(feq(hat_dimmer_curve_fade(0, 100, 0, 300000), 0.0f));
    CHECK(feq(hat_dimmer_curve_fade(0, 100, 150000, 300000), 50.0f));
    CHECK(feq(hat_dimmer_curve_fade(0, 100, 1000, 300000), 100.0f / 300.0f));
    CHECK(feq(hat_dimmer_curve_fade(0, 100, 300000, 300000), 100.0f));
    CHECK(feq(hat_dimmer_curve_fade(0, 100, 999999, 300000), 100.0f));
    CHECK(feq(hat_dimmer_curve_fade(80, 20, 250000, 1000000), 65.0f));
    CHECK(feq(hat_dimmer_curve_fade(10, 60, 5, 0), 60.0f));   /* 0 duration = jump */
    CHECK(feq(hat_dimmer_curve_fade(10, 60, -5, 1000), 10.0f));
    /* long fade (1 h) keeps precision */
    CHECK(fabsf(hat_dimmer_curve_fade(0, 100, 1800000000LL, 3600000000LL) - 50.0f) < 1e-3f);

    /* interrupt mid-fade: new fade starts from the current level, no jump */
    float cur = hat_dimmer_curve_fade(0, 100, 400000, 1000000);   /* 40 % */
    CHECK(feq(hat_dimmer_curve_fade(cur, 10, 0, 500000), cur));
    CHECK(feq(hat_dimmer_curve_fade(cur, 10, 250000, 500000), 25.0f));

    if (s_fail) {
        printf("%d check(s) failed\n", s_fail);
        return 1;
    }
    printf("hat_dimmer_curve: all checks passed\n");
    return 0;
}

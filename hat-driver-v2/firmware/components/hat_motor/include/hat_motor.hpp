// hat_motor — PH/EN-mode brushed DC motor on top of a DRV8873S.
//
// Speed model: signed velocity command in -100..+100 (% duty). The driver
// runs a non-blocking ramp toward that target — call tick(dt_ms) at a
// fixed cadence from your main loop. Sign of the velocity selects the PH
// pin level (direction); magnitude becomes EN duty cycle. At 0% duty the
// chip outputs go Hi-Z and the motor coasts (the YAW worm gear is self-
// locking, so explicit braking is never needed).
//
// PH polarity (empirically validated on YAW HAT V2):
//   PH=1, EN duty>0 → forward (positive velocity)  → encoder counts up
//   PH=0, EN duty>0 → reverse (negative velocity)  → encoder counts down

#pragma once

#include <cstdint>
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_err.h"

#include "hat_drv8873.hpp"

namespace hat {

struct MotorConfig {
    Drv8873*           drv                 = nullptr;
    int                ph_gpio             = -1;     // direction (digital out)
    int                en_gpio             = -1;     // PWM (LEDC channel)
    ledc_timer_t       ledc_timer          = LEDC_TIMER_0;
    ledc_channel_t     ledc_channel        = LEDC_CHANNEL_0;
    int                pwm_freq_hz         = 20'000;
    ledc_timer_bit_t   pwm_resolution      = LEDC_TIMER_11_BIT;
    int                ramp_rate_pct_per_s = 500;    // 0→100% in 200 ms
    // Deceleration rate (magnitude moving toward zero). 0 = same as
    // ramp_rate. A slower decel hands the worm-gear inertia off under a
    // shrinking torque instead of a hard cut — softer stops.
    int                decel_rate_pct_per_s = 0;
    // Flip the PH polarity so positive velocity matches "table up" on
    // installations where the motor/leg cabling runs the other way.
    // Must be paired with an inverted encoder direction (swap the A/B
    // GPIOs) so "+velocity → encoder counts up" stays true.
    bool               invert_dir          = false;
};

class Motor {
public:
    Motor() = default;
    ~Motor();

    Motor(const Motor&) = delete;
    Motor& operator=(const Motor&) = delete;

    esp_err_t init(const MotorConfig& cfg);

    // Set the target velocity (-100..+100). Sign = direction, magnitude =
    // duty %. The actual output is reached via ramp; call tick() to
    // advance toward it.
    esp_err_t set_target_velocity(int pct);

    // Advance the current velocity toward the target by
    //   ramp_rate_pct_per_s * dt_ms / 1000  (rounded to >=1 per call)
    // Apply the resulting (PH, duty) to the chip. Call from the main
    // loop at a known cadence (typically 10 ms).
    esp_err_t tick(int dt_ms);

    // Cut speed to 0 immediately (skips ramp). PH polarity is preserved
    // so a subsequent set_target_velocity() ramps cleanly back up.
    esp_err_t coast();

    int target_velocity() const  { return target_pct_; }
    int current_velocity() const { return current_pct_; }

private:
    MotorConfig cfg_{};
    int  target_pct_  = 0;
    int  current_pct_ = 0;
    bool ledc_inited_ = false;
    int  max_duty_    = 0;

    esp_err_t apply_();
};

}  // namespace hat

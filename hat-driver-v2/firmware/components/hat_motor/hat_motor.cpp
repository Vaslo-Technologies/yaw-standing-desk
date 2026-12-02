#include "hat_motor.hpp"

#include "esp_log.h"

namespace hat {

namespace {
constexpr const char* TAG = "hat_motor";
}

Motor::~Motor() {}

esp_err_t Motor::init(const MotorConfig& cfg) {
    if (!cfg.drv || cfg.ph_gpio < 0 || cfg.en_gpio < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    cfg_ = cfg;

    // EN first, and never through gpio_reset_pin: reset parks the pin as
    // an input with the pull-up enabled, and with the bridge already
    // configured (outputs enabled) a pulled-up EN can drive the motor at
    // full duty until the LEDC channel attaches below. Drive it low as a
    // plain output immediately instead.
    gpio_config_t en_io = {};
    en_io.pin_bit_mask = 1ULL << cfg.en_gpio;
    en_io.mode         = GPIO_MODE_OUTPUT;
    en_io.pull_up_en   = GPIO_PULLUP_DISABLE;
    en_io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    en_io.intr_type    = GPIO_INTR_DISABLE;
    esp_err_t err = gpio_config(&en_io);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "EN gpio_config failed: %s", esp_err_to_name(err));
        return err;
    }
    gpio_set_level(static_cast<gpio_num_t>(cfg.en_gpio), 0);

    // PH = direction (plain digital output, default LOW = reverse).
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << cfg.ph_gpio;
    io.mode         = GPIO_MODE_OUTPUT;
    io.pull_up_en   = GPIO_PULLUP_DISABLE;
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io.intr_type    = GPIO_INTR_DISABLE;
    err = gpio_config(&io);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "PH gpio_config failed: %s", esp_err_to_name(err));
        return err;
    }
    gpio_set_level(static_cast<gpio_num_t>(cfg.ph_gpio), 0);

    // Cap the PWM resolution to whatever the requested freq supports on a
    // 80 MHz APB. ledc_timer_config rejects mismatches, so be generous.
    int max_res_bits = 1;
    {
        const uint32_t apb_hz = 80'000'000u;
        uint32_t ratio = apb_hz / static_cast<uint32_t>(cfg.pwm_freq_hz);
        while ((1u << (max_res_bits + 1)) <= ratio) ++max_res_bits;
        if (max_res_bits > 14) max_res_bits = 14;
    }
    ledc_timer_bit_t res = cfg.pwm_resolution;
    if (static_cast<int>(res) > max_res_bits) {
        ESP_LOGW(TAG, "Requested %d-bit PWM > supported %d-bit at %d Hz; "
                      "downgrading.",
                 static_cast<int>(res), max_res_bits, cfg.pwm_freq_hz);
        res = static_cast<ledc_timer_bit_t>(max_res_bits);
    }

    ledc_timer_config_t tcfg = {};
    tcfg.speed_mode      = LEDC_LOW_SPEED_MODE;
    tcfg.timer_num       = cfg.ledc_timer;
    tcfg.duty_resolution = res;
    tcfg.freq_hz         = cfg.pwm_freq_hz;
    tcfg.clk_cfg         = LEDC_AUTO_CLK;
    err = ledc_timer_config(&tcfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ledc_timer_config failed: %s", esp_err_to_name(err));
        return err;
    }

    ledc_channel_config_t ccfg = {};
    ccfg.speed_mode = LEDC_LOW_SPEED_MODE;
    ccfg.channel    = cfg.ledc_channel;
    ccfg.timer_sel  = cfg.ledc_timer;
    ccfg.intr_type  = LEDC_INTR_DISABLE;
    ccfg.gpio_num   = cfg.en_gpio;
    ccfg.duty       = 0;
    ccfg.hpoint     = 0;
    err = ledc_channel_config(&ccfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ledc_channel_config failed: %s", esp_err_to_name(err));
        return err;
    }

    max_duty_     = (1 << static_cast<int>(res)) - 1;
    ledc_inited_  = true;
    target_pct_   = 0;
    current_pct_  = 0;

    ESP_LOGI(TAG, "Motor init OK  PH=GPIO%d  EN=GPIO%d  CS=GPIO%d  "
                  "PWM %d Hz @ %d-bit (max_duty=%d)  ramp=%d %%/s",
             cfg.ph_gpio, cfg.en_gpio, cfg.drv->cs_gpio(),
             cfg.pwm_freq_hz, static_cast<int>(res), max_duty_,
             cfg.ramp_rate_pct_per_s);
    return ESP_OK;
}

esp_err_t Motor::set_target_velocity(int pct) {
    if (pct < -100) pct = -100;
    if (pct >  100) pct =  100;
    target_pct_ = pct;
    return ESP_OK;
}

esp_err_t Motor::tick(int dt_ms) {
    if (!ledc_inited_) return ESP_ERR_INVALID_STATE;
    if (current_pct_ == target_pct_) return ESP_OK;

    // Decelerating = the ramp step moves the (signed) command toward
    // zero from a non-zero value. A reversal decelerates first, then
    // accelerates after crossing zero.
    const int step_dir = (target_pct_ > current_pct_) ? 1 : -1;
    const bool decel   = (current_pct_ != 0) && (step_dir * current_pct_ < 0);
    const int rate = (decel && cfg_.decel_rate_pct_per_s > 0)
                         ? cfg_.decel_rate_pct_per_s
                         : cfg_.ramp_rate_pct_per_s;
    int step = (rate * dt_ms) / 1000;
    if (step < 1) step = 1;

    if (target_pct_ > current_pct_) {
        current_pct_ += step;
        if (current_pct_ > target_pct_) current_pct_ = target_pct_;
    } else {
        current_pct_ -= step;
        if (current_pct_ < target_pct_) current_pct_ = target_pct_;
    }

    return apply_();
}

esp_err_t Motor::coast() {
    target_pct_  = 0;
    current_pct_ = 0;
    // Guard like tick(): on a never-inited Motor, apply_() would poke
    // LEDC channel 0 (another leg's EN pin) via the zeroed config.
    if (!ledc_inited_) return ESP_ERR_INVALID_STATE;
    return apply_();
}

esp_err_t Motor::apply_() {
    // PH = direction. Positive velocity → PH=1 (forward); negative → PH=0
    // (reverse). At 0% duty the EN-driven outputs go Hi-Z so PH state is
    // a don't-care, but keep it consistent with the last sign.
    const int magnitude = current_pct_ < 0 ? -current_pct_ : current_pct_;
    int ph_level        = current_pct_ >= 0 ? 1 : 0;
    if (cfg_.invert_dir) ph_level ^= 1;
    gpio_set_level(static_cast<gpio_num_t>(cfg_.ph_gpio), ph_level);

    int duty = (max_duty_ * magnitude) / 100;
    if (duty < 0)         duty = 0;
    if (duty > max_duty_) duty = max_duty_;

    ledc_set_duty(LEDC_LOW_SPEED_MODE, cfg_.ledc_channel, duty);
    return ledc_update_duty(LEDC_LOW_SPEED_MODE, cfg_.ledc_channel);
}

}  // namespace hat

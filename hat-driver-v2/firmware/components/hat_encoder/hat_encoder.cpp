#include "hat_encoder.hpp"

#include "esp_log.h"

namespace hat {

namespace {
constexpr const char* TAG = "hat_encoder";
}

Encoder::~Encoder() {
    if (unit_) {
        pcnt_unit_stop(unit_);
        pcnt_unit_disable(unit_);
        if (ch_a_) pcnt_del_channel(ch_a_);
        if (ch_b_) pcnt_del_channel(ch_b_);
        pcnt_del_unit(unit_);
    }
}

bool Encoder::on_reach_(pcnt_unit_handle_t /*unit*/,
                        const pcnt_watch_event_data_t* edata,
                        void* user_ctx) {
    auto* self = static_cast<Encoder*>(user_ctx);
    // The watch fires when the counter hits high_limit or low_limit and
    // wraps. Add the wrap delta into the 32-bit accumulator so callers
    // see a monotonic position across wraps.
    self->accumulated_ += edata->watch_point_value;
    return false;   // no high-priority task wakeup
}

esp_err_t Encoder::init(const EncoderConfig& cfg) {
    if (cfg.gpio_a < 0 || cfg.gpio_b < 0) return ESP_ERR_INVALID_ARG;
    cfg_ = cfg;

    pcnt_unit_config_t uc = {};
    uc.high_limit = cfg.high_limit;
    uc.low_limit  = cfg.low_limit;
    esp_err_t err = pcnt_new_unit(&uc, &unit_);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "pcnt_new_unit failed: %s", esp_err_to_name(err));
        return err;
    }

    if (cfg.glitch_filter_ns > 0) {
        pcnt_glitch_filter_config_t gf = {};
        gf.max_glitch_ns = cfg.glitch_filter_ns;
        err = pcnt_unit_set_glitch_filter(unit_, &gf);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "set_glitch_filter(%d ns) failed: %s",
                     cfg.glitch_filter_ns, esp_err_to_name(err));
        }
    }

    // Two channels for full 4× quadrature decoding.
    // Channel A: edge on A, level on B — counts on rising/falling A.
    // Channel B: edge on B, level on A — counts on rising/falling B (with
    // direction inverted relative to A so each tick is unique).
    pcnt_chan_config_t ca = {};
    ca.edge_gpio_num  = cfg.gpio_a;
    ca.level_gpio_num = cfg.gpio_b;
    err = pcnt_new_channel(unit_, &ca, &ch_a_);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "pcnt_new_channel A failed: %s", esp_err_to_name(err));
        return err;
    }
    pcnt_channel_set_edge_action(ch_a_,
        PCNT_CHANNEL_EDGE_ACTION_DECREASE,   // A rising  + B low  → -1
        PCNT_CHANNEL_EDGE_ACTION_INCREASE);  // A falling + B low  → +1
    pcnt_channel_set_level_action(ch_a_,
        PCNT_CHANNEL_LEVEL_ACTION_KEEP,
        PCNT_CHANNEL_LEVEL_ACTION_INVERSE);

    pcnt_chan_config_t cb = {};
    cb.edge_gpio_num  = cfg.gpio_b;
    cb.level_gpio_num = cfg.gpio_a;
    err = pcnt_new_channel(unit_, &cb, &ch_b_);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "pcnt_new_channel B failed: %s", esp_err_to_name(err));
        return err;
    }
    pcnt_channel_set_edge_action(ch_b_,
        PCNT_CHANNEL_EDGE_ACTION_INCREASE,
        PCNT_CHANNEL_EDGE_ACTION_DECREASE);
    pcnt_channel_set_level_action(ch_b_,
        PCNT_CHANNEL_LEVEL_ACTION_KEEP,
        PCNT_CHANNEL_LEVEL_ACTION_INVERSE);

    // Watch points at limit boundaries — fires on wrap so we can accumulate.
    pcnt_unit_add_watch_point(unit_, cfg.high_limit);
    pcnt_unit_add_watch_point(unit_, cfg.low_limit);

    pcnt_event_callbacks_t cbs = {};
    cbs.on_reach = &Encoder::on_reach_;
    err = pcnt_unit_register_event_callbacks(unit_, &cbs, this);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "register_event_callbacks failed: %s", esp_err_to_name(err));
        return err;
    }

    err = pcnt_unit_enable(unit_);
    if (err != ESP_OK) return err;
    err = pcnt_unit_clear_count(unit_);
    if (err != ESP_OK) return err;
    err = pcnt_unit_start(unit_);
    if (err != ESP_OK) return err;

    accumulated_ = 0;
    last_raw_ = 0;
    ESP_LOGI(TAG, "encoder init OK  HALL_A=GPIO%d  HALL_B=GPIO%d  filter=%d ns",
             cfg.gpio_a, cfg.gpio_b, cfg.glitch_filter_ns);
    return ESP_OK;
}

int Encoder::raw_count() {
    int c = 0;
    if (unit_) pcnt_unit_get_count(unit_, &c);
    return c;
}

int32_t Encoder::position() {
    // The wrap ISR can bump accumulated_ between reading the hardware
    // counter and reading the accumulator, which would glitch the result
    // by a full ±32000 wrap for one sample. Re-read until the accumulator
    // is stable around the counter read.
    int32_t acc_before, acc_after;
    int c;
    do {
        acc_before = accumulated_;
        c = raw_count();
        acc_after = accumulated_;
    } while (acc_before != acc_after);
    last_raw_ = c;
    return acc_after + c;
}

void Encoder::reset_position() {
    if (unit_) pcnt_unit_clear_count(unit_);
    accumulated_ = 0;
    last_raw_ = 0;
}

void Encoder::set_position(int32_t value) {
    if (unit_) pcnt_unit_clear_count(unit_);
    accumulated_ = value;
    last_raw_ = 0;
}

}  // namespace hat

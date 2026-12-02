// hat_encoder — quadrature decoder for one HALL pair, backed by ESP32-P4
// PCNT hardware. Counts 4× per electrical cycle by watching both edges
// of channel A and B.
//
// Multi-instance: one Encoder per leg (one PCNT unit per leg). The P4 has
// 4 PCNT units, so all four legs fit.

#pragma once

#include <cstdint>
#include "driver/pulse_cnt.h"
#include "esp_err.h"

namespace hat {

struct EncoderConfig {
    int gpio_a            = -1;
    int gpio_b            = -1;
    int glitch_filter_ns  = 1000;        // 1 µs default — tunes against contact bounce / noise
    int high_limit        = 32'000;      // PCNT 16-bit signed range
    int low_limit         = -32'000;
};

class Encoder {
public:
    Encoder() = default;
    ~Encoder();

    Encoder(const Encoder&) = delete;
    Encoder& operator=(const Encoder&) = delete;

    esp_err_t init(const EncoderConfig& cfg);

    // Cumulative position in encoder ticks (4× per electrical cycle).
    // Negative when net rotation is the "down" direction. The PCNT unit
    // wraps internally at high_limit/low_limit; we accumulate the wraps
    // into a 32-bit total transparently.
    int32_t  position();
    void     reset_position();

    // Force position() to return `value` next time. Atomically clears the
    // PCNT raw counter and rebases the wrap accumulator. Used to (a) zero a
    // leg at the bottom soft endstop during calibration and (b) restore the
    // last known position from NVS on boot.
    void     set_position(int32_t value);

    // Raw PCNT counter value (drift-free, but bounded ±high_limit). Useful
    // for verifying that wraps are being captured correctly.
    int      raw_count();

private:
    EncoderConfig cfg_{};
    pcnt_unit_handle_t    unit_  = nullptr;
    pcnt_channel_handle_t ch_a_  = nullptr;
    pcnt_channel_handle_t ch_b_  = nullptr;
    // Mutated from the PCNT wrap ISR; readers must use the stable-pair
    // re-read in position() rather than a single load.
    volatile int32_t accumulated_ = 0;
    int      last_raw_     = 0;

    static bool on_reach_(pcnt_unit_handle_t unit,
                          const pcnt_watch_event_data_t* edata,
                          void* user_ctx);
};

}  // namespace hat

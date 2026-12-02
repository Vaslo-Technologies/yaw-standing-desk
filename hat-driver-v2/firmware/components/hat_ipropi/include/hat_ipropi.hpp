// hat_ipropi — DRV8873S IPROPI current-mirror → ADC reading + conversion.
//
// The DRV8873S sources A_IPROPI µA per A of motor current out of each IPROPI
// pin (high-side mirror). On the YAW HAT V2 board, IPROPI1+IPROPI2 of each
// driver are summed through a single sense resistor (default 511 Ω) and the
// resulting voltage is read by an ESP32-P4 ADC channel.
//
//     V_ipropi  =  I_motor · A_IPROPI · R_SENSE
//
// With A_IPROPI = 1175 µA/A and R_SENSE = 511 Ω this gives ~600.4 mV/A,
// so a 5 A motor current shows up as ~3.0 V on the ADC pin.
//
// Multi-instance: one Ipropi per driver. Internally each ADC unit (ADC1,
// ADC2) is shared across all Ipropi instances on that unit.

#pragma once

#include <cstdint>
#include "esp_adc/adc_oneshot.h"
#include "esp_err.h"

namespace hat {

struct IpropiConfig {
    adc_unit_t    unit         = ADC_UNIT_1;
    adc_channel_t channel      = ADC_CHANNEL_0;
    adc_atten_t   atten        = ADC_ATTEN_DB_12;     // up to ~3.1 V usable

    // Conversion constants. Defaults match DRV8873S + 511 Ω as on YAW V2.
    int   r_sense_ohm           = 511;
    float a_ipropi_uA_per_A     = 1175.0f;

    // Number of raw samples averaged per read_*().
    int   avg_samples           = 8;
};

class Ipropi {
public:
    Ipropi() = default;
    ~Ipropi();

    Ipropi(const Ipropi&) = delete;
    Ipropi& operator=(const Ipropi&) = delete;

    esp_err_t init(const IpropiConfig& cfg);

    // Read ADC voltage with the tare offset subtracted (in millivolts).
    // Before tare() has been called, offset is 0 and this is identical
    // to read_voltage_mv_raw(). Negative residuals are returned as-is.
    esp_err_t read_voltage_mv(int& out_mv);

    // Read raw ADC voltage in millivolts, ignoring the tare offset.
    // Useful for diagnostics ("what is the chip actually seeing?").
    esp_err_t read_voltage_mv_raw(int& out_mv);

    // Read averaged raw ADC counts (0 .. 4095 on a 12-bit unit). Bypasses
    // both calibration and offset — purely for diagnostic comparisons
    // between channels / units.
    esp_err_t read_raw(int& out_raw);

    // Read motor current in milliamperes (offset-corrected). Negative
    // readings (noise around zero) are clamped to 0 to keep logs clean
    // — pass `signed_clamp=false` if you need to see them.
    esp_err_t read_current_ma(int& out_ma, bool signed_clamp = true);

    // Take N samples of read_voltage_mv_raw() and store the mean as the
    // zero offset. Call this after DRV8873S is configured + outputs
    // disabled + no motor connected (ideally during startup).
    //
    // Returns the captured offset in *out_offset_mv (if non-null).
    esp_err_t tare(int samples = 64, int* out_offset_mv = nullptr);

    int  offset_mv() const { return offset_mv_; }
    void set_offset_mv(int mv) { offset_mv_ = mv; }

    // Convert any voltage (mV) to current (mA) using this instance's
    // R_SENSE and A_IPROPI. Useful for tests / unit checks.
    int voltage_mv_to_current_ma(int mv) const;

    adc_unit_t unit() const { return cfg_.unit; }
    adc_channel_t channel() const { return cfg_.channel; }

private:
    IpropiConfig cfg_{};
    adc_oneshot_unit_handle_t unit_handle_ = nullptr;   // shared per unit
    void* cali_handle_ = nullptr;                       // adc_cali_handle_t opaquely
    int offset_mv_ = 0;                                  // tare baseline

    esp_err_t read_raw_avg_(int& raw_avg);
    esp_err_t raw_to_mv_(int raw, int& mv) const;
};

}  // namespace hat

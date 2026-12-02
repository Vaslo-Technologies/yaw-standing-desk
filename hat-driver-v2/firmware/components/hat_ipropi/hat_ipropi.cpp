#include "hat_ipropi.hpp"

#include <cstring>
#include "esp_log.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"

namespace hat {

namespace {
constexpr const char* TAG = "hat_ipropi";

constexpr int ADC_BITWIDTH_VAL = 12;        // ESP32-P4 ADC resolution
constexpr int ADC_RAW_MAX      = (1 << ADC_BITWIDTH_VAL) - 1;

// Approximate full-scale mV per attenuation step. Used only as a fallback
// when no calibration scheme is available on the target chip (e.g. P4 in
// IDF v5.4 — no scheme yet). Numbers from the ADC characterization tables
// in the technical reference; close enough for diagnostic readings.
int approx_vmax_mv(adc_atten_t atten) {
    switch (atten) {
        case ADC_ATTEN_DB_0:    return 1100;
        case ADC_ATTEN_DB_2_5:  return 1500;
        case ADC_ATTEN_DB_6:    return 2200;
        case ADC_ATTEN_DB_12:   return 3300;
        default:                return 3300;
    }
}

// One oneshot unit handle per ADC unit — shared across all Ipropi
// instances reading on that unit. Index 0 = ADC1, 1 = ADC2.
struct UnitState {
    adc_oneshot_unit_handle_t handle = nullptr;
    int                       refcount = 0;
};
UnitState g_units[2];

esp_err_t acquire_unit(adc_unit_t unit, adc_oneshot_unit_handle_t* out) {
    const int idx = (unit == ADC_UNIT_1) ? 0 : 1;
    if (!g_units[idx].handle) {
        adc_oneshot_unit_init_cfg_t cfg = {};
        cfg.unit_id  = unit;
        cfg.ulp_mode = ADC_ULP_MODE_DISABLE;
        esp_err_t err = adc_oneshot_new_unit(&cfg, &g_units[idx].handle);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "adc_oneshot_new_unit(%d) failed: %s",
                     (int)unit, esp_err_to_name(err));
            return err;
        }
        ESP_LOGI(TAG, "ADC%d oneshot unit created", (int)unit + 1);
    }
    g_units[idx].refcount++;
    *out = g_units[idx].handle;
    return ESP_OK;
}

}  // namespace

Ipropi::~Ipropi() {
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    if (cali_handle_) {
        adc_cali_delete_scheme_curve_fitting(static_cast<adc_cali_handle_t>(cali_handle_));
        cali_handle_ = nullptr;
    }
#endif
    // We deliberately do *not* tear down the shared unit handle: it lives
    // for the program lifetime in this sandbox. Production code that
    // dynamically destroys Ipropi instances would need a refcounted release.
}

esp_err_t Ipropi::init(const IpropiConfig& cfg) {
    cfg_ = cfg;

    esp_err_t err = acquire_unit(cfg.unit, &unit_handle_);
    if (err != ESP_OK) return err;

    adc_oneshot_chan_cfg_t chcfg = {};
    chcfg.atten    = cfg.atten;
    chcfg.bitwidth = ADC_BITWIDTH_DEFAULT;
    err = adc_oneshot_config_channel(unit_handle_, cfg.channel, &chcfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "adc_oneshot_config_channel(unit=%d ch=%d) failed: %s",
                 (int)cfg.unit, (int)cfg.channel, esp_err_to_name(err));
        return err;
    }

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_handle_t cali = nullptr;
    adc_cali_curve_fitting_config_t calicfg = {};
    calicfg.unit_id  = cfg.unit;
    calicfg.chan     = cfg.channel;
    calicfg.atten    = cfg.atten;
    calicfg.bitwidth = ADC_BITWIDTH_DEFAULT;
    esp_err_t cerr = adc_cali_create_scheme_curve_fitting(&calicfg, &cali);
    if (cerr == ESP_OK) {
        cali_handle_ = cali;
        ESP_LOGI(TAG, "unit=%d ch=%d  curve-fitting calibration enabled",
                 (int)cfg.unit, (int)cfg.channel);
    } else {
        ESP_LOGW(TAG, "unit=%d ch=%d  no calibration (%s) — using raw→mV approx",
                 (int)cfg.unit, (int)cfg.channel, esp_err_to_name(cerr));
    }
#else
    ESP_LOGW(TAG, "unit=%d ch=%d  no ADC calibration scheme on this target — "
                  "using raw→mV approx (~%d mV full scale)",
             (int)cfg.unit, (int)cfg.channel, approx_vmax_mv(cfg.atten));
#endif

    const float v_per_a = 1e-6f * cfg_.a_ipropi_uA_per_A * cfg_.r_sense_ohm;
    ESP_LOGI(TAG, "unit=%d ch=%d  R_SENSE=%dΩ A_IPROPI=%.0fµA/A  →  %.1f mV/A",
             (int)cfg.unit, (int)cfg.channel,
             cfg_.r_sense_ohm, cfg_.a_ipropi_uA_per_A, v_per_a * 1000.f);
    return ESP_OK;
}

esp_err_t Ipropi::read_raw_avg_(int& raw_avg) {
    if (!unit_handle_) return ESP_ERR_INVALID_STATE;

    int n = cfg_.avg_samples > 0 ? cfg_.avg_samples : 1;
    int64_t sum = 0;
    for (int i = 0; i < n; ++i) {
        int raw = 0;
        esp_err_t err = adc_oneshot_read(unit_handle_, cfg_.channel, &raw);
        if (err != ESP_OK) return err;
        sum += raw;
    }
    raw_avg = static_cast<int>(sum / n);
    return ESP_OK;
}

esp_err_t Ipropi::raw_to_mv_(int raw, int& mv) const {
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    if (cali_handle_) {
        return adc_cali_raw_to_voltage(static_cast<adc_cali_handle_t>(cali_handle_),
                                       raw, &mv);
    }
#endif
    // Linear fallback: raw scaled across approx full-scale mV.
    mv = (raw * approx_vmax_mv(cfg_.atten)) / ADC_RAW_MAX;
    return ESP_OK;
}

esp_err_t Ipropi::read_raw(int& out_raw) {
    return read_raw_avg_(out_raw);
}

esp_err_t Ipropi::read_voltage_mv_raw(int& out_mv) {
    int raw = 0;
    esp_err_t err = read_raw_avg_(raw);
    if (err != ESP_OK) return err;
    return raw_to_mv_(raw, out_mv);
}

esp_err_t Ipropi::read_voltage_mv(int& out_mv) {
    int raw_mv = 0;
    esp_err_t err = read_voltage_mv_raw(raw_mv);
    if (err != ESP_OK) return err;
    out_mv = raw_mv - offset_mv_;
    return ESP_OK;
}

esp_err_t Ipropi::tare(int samples, int* out_offset_mv) {
    if (samples <= 0) samples = 64;

    // Use the configured avg_samples *per inner read*; just sum the result
    // of N read_voltage_mv_raw() calls. This piggybacks on the existing
    // averaging path (which already handles ADC noise per-sample).
    int64_t sum_mv = 0;
    for (int i = 0; i < samples; ++i) {
        int mv = 0;
        esp_err_t err = read_voltage_mv_raw(mv);
        if (err != ESP_OK) return err;
        sum_mv += mv;
    }
    offset_mv_ = static_cast<int>(sum_mv / samples);
    if (out_offset_mv) *out_offset_mv = offset_mv_;
    ESP_LOGI(TAG, "unit=%d ch=%d  tared at %d mV  (%d samples)",
             (int)cfg_.unit, (int)cfg_.channel, offset_mv_, samples);
    return ESP_OK;
}

int Ipropi::voltage_mv_to_current_ma(int mv) const {
    // V_ipropi = I · A_IPROPI · R_SENSE
    // I[A]    = V[V] / (A_IPROPI · R_SENSE)
    // I[mA]   = mv / (A_IPROPI[A/A] · R_SENSE)
    //         = mv / (A_IPROPI[µA/A] · 1e-6 · R_SENSE)
    const float v_per_a_mv = 1e-3f * cfg_.a_ipropi_uA_per_A * cfg_.r_sense_ohm;  // mV per A
    if (v_per_a_mv <= 0.f) return 0;
    const float ma = static_cast<float>(mv) * 1000.f / v_per_a_mv;
    return static_cast<int>(ma);
}

esp_err_t Ipropi::read_current_ma(int& out_ma, bool signed_clamp) {
    int mv = 0;
    esp_err_t err = read_voltage_mv(mv);
    if (err != ESP_OK) return err;
    int ma = voltage_mv_to_current_ma(mv);
    if (signed_clamp && ma < 0) ma = 0;
    out_ma = ma;
    return ESP_OK;
}

}  // namespace hat

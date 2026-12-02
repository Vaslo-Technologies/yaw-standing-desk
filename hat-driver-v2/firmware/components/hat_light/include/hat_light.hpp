// hat_light: the light output of the HAT Driver (two PWM channels).
//
// Glue between the request logic (hat_light_logic.h, pure and host
// tested), the PWM channels (hat_dimmer) and flash. What is connected is
// the setting `light_type`: nothing, one tunable-white strip (channel 1
// cold, channel 2 warm) or two independent single-colour strips.
//
// Threading: every function here is called from ONE task (the control
// loop). No call blocks: a request only computes two levels and hands them
// to hat_dimmer, which fades from its own esp_timer. Brightness and colour
// temperature are written to flash by a low-priority task a few seconds
// after the last change, never from the caller.
//
// After a reboot the light is off; brightness and colour temperature are
// the last stored ones.

#pragma once

#include <cstddef>
#include <cstdint>
#include "esp_err.h"
#include "hatbus_proto.h"

namespace hat::light {

struct Config {
    int      gpio_ch1;       // channel 1: cold white / strip 1
    int      gpio_ch2;       // channel 2: warm white / strip 2
    int      ledc_timer;     // a timer nothing else uses
    int      ledc_channel1;
    int      ledc_channel2;
    uint32_t freq_hz;
};

// Drive both outputs low as plain GPIOs. Call early in boot, before the
// slow parts of the bring-up, so the strips stay dark until init().
void park(int gpio_ch1, int gpio_ch2);

// Start PWM (outputs off), load the stored values, start the flash
// writer. Needs nvs_flash_init() done. `type` is HATBUS_LIGHT_TYPE_*,
// `prefs` HATBUS_LIGHT_PREF_* bits. On an error the light behaves as type
// none for good.
esp_err_t init(const Config &cfg, uint8_t type, uint8_t prefs);

// False when init() failed or was never called.
bool ready();

// HATBUS_LIGHT_PREF_* bits changed (applied to the output at once).
void set_prefs(uint8_t prefs);

// Kind of installation changed: the light is switched off. Returns true
// when the type really changed.
bool set_type(uint8_t type);
uint8_t type();

// Apply a CMD_SET_LIGHT payload; returns a hatbus_status_code_t.
uint8_t command(const uint8_t *payload, size_t len);

// Current state as an EVT_LIGHT payload.
void wire(hatbus_light_t *out);

// Diagnostics: raw PWM duty of a channel (0 or 1) and the duty that means
// 100 %, and the PWM frequency.
uint32_t duty(int channel);
uint32_t duty_max();
uint32_t freq_hz();

} // namespace hat::light

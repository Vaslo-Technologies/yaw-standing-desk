// hat_light_logic: what the light does with a request, as pure functions
// (no ESP-IDF dependency, tested on the host: test_host/).
//
// Two PWM channels, three kinds of installation (HATBUS_LIGHT_TYPE_*):
//   none  nothing connected; every request is refused
//   cct   one tunable-white strip: channel 1 = cold, channel 2 = warm.
//         State: on, brightness, colour temperature.
//   dual  two independent single-colour strips. State per channel: on,
//         brightness.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "hatbus_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

// Colour temperature range of the tunable-white mix (K).
#define HAT_LIGHT_CCT_MIN_K   HATBUS_LIGHT_CCT_MIN_K
#define HAT_LIGHT_CCT_MAX_K   HATBUS_LIGHT_CCT_MAX_K

// Perceptual level (0..100, the input of hat_dimmer) that brightness 1 %
// maps to; brightness 100 % is level 100, linear in between. Below this
// level the PWM pulses are too short for the output stage to light the
// strip. Raise it if the bottom of the slider stays dark, lower it if
// 1 % is too bright.
#define HAT_LIGHT_MIN_LEVEL   5.0f

// Defaults for a desk that never stored anything.
#define HAT_LIGHT_DEFAULT_BRIGHTNESS 70
#define HAT_LIGHT_DEFAULT_CCT_K      4000

typedef struct {
    uint8_t  type;        // HATBUS_LIGHT_TYPE_*
    uint8_t  prefs;       // HATBUS_LIGHT_PREF_* bits
    bool     on[2];       // cct: on[0] is the light; dual: per channel
    uint8_t  bri[2];      // 1..100 %; cct: bri[0]
    uint16_t cct_k;       // HAT_LIGHT_CCT_MIN_K..HAT_LIGHT_CCT_MAX_K
} hat_light_state_t;

// Type none, everything off, default values.
void hat_light_defaults(hat_light_state_t *s);

// Bring stored values into range (after loading them from flash).
void hat_light_sanitize(hat_light_state_t *s);

// Change the kind of installation. The light is switched off; brightness
// and colour temperature are kept. An unknown type becomes none.
void hat_light_set_type(hat_light_state_t *s, uint8_t type);

// Apply a CMD_SET_LIGHT payload. Returns a hatbus_status_code_t:
//   HATBUS_ERR_UNSUPPORTED  type is none, or a mode other than manual
//   HATBUS_ERR_BAD_ARG      short payload, brightness above 100
// On an error nothing is changed.
//
// Long form (len >= sizeof(hatbus_light_t)): only the fields named in
// `set` are applied. Short form (HATBUS_LIGHT_V2_LEN bytes, older panels):
// on, brightness and cct_k are all applied; with type dual, on and
// brightness go to both channels.
//
// Brightness 0: with HATBUS_LIGHT_PREF_ZERO_OFF the channel is switched
// off and keeps its previous brightness; without it the brightness
// becomes 1 % (the dimmest level). Colour temperature is clamped to the
// range. Fields that do not exist for the type (cct_k with dual, channel 2
// with cct) are ignored.
uint8_t hat_light_apply(hat_light_state_t *s, const uint8_t *payload, size_t len);

// Perceptual level (0..100) for a brightness in percent (0 = off).
float hat_light_level(uint8_t brightness_pct);

// Split a perceptual level between the cold and the warm channel so that
// the sum of the two light outputs (after the dimmer's gamma curve) is the
// same for every colour temperature: cold share t = (K - min) / (max - min)
// of the linear output, warm share 1 - t.
void hat_light_mix_cct(float level, uint16_t cct_k, float gamma, float *cold, float *warm);

// Perceptual levels for the two physical outputs (channel 1, channel 2).
// HATBUS_LIGHT_PREF_SWAP_CCT swaps cold and warm (type cct only).
void hat_light_levels(const hat_light_state_t *s, float gamma, float out[2]);

// EVT_LIGHT payload for this state.
void hat_light_wire(const hat_light_state_t *s, hatbus_light_t *out);

#ifdef __cplusplus
}
#endif

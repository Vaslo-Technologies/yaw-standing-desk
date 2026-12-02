# hat_dimmer

One PWM dimmer channel on the ESP32 LEDC peripheral. Used by `hat_light` for the two light
outputs of the HAT Driver.

- **Level.** The input is a perceptual level 0–100 %. It is mapped to PWM duty through a gamma
  curve (default 2.2): `duty = round((level / 100)^gamma × duty_max)`. Level 0 is fully off,
  level 100 is constant high, and any level above 0 gives at least one PWM step.
- **Fades.** `hat_dimmer_set(d, level, fade_ms)` returns at once. A fade is linear in
  perceptual space and always takes `fade_ms` from the current level; a new call interrupts a
  running fade from the level it has reached. One shared `esp_timer` (10 ms period) drives all
  channels and stops itself when nothing is fading. `hat_dimmer_set_group()` starts several
  channels in step (the two channels of a tunable-white strip).
- **Threads.** Every function may be called from any task. One mutex guards the state and is
  held only for a duty computation and write; no call waits for a fade.
- **LEDC.** Low-speed mode. The caller chooses the timer and the channel, because the firmware
  has other LEDC users (the motors use timer 0 and channels 0–3). Channels on the same timer
  must ask for the same frequency.
- **Resolution.** The highest bit depth an 80 MHz source clock gives at the requested frequency,
  between 10 and 14 bit. The light uses 19 531 Hz (80 MHz / 4096), which gives 12 bit with a
  whole clock divider.

## Files

| File | What |
|---|---|
| `include/hat_dimmer.h`, `hat_dimmer.c` | channels, lock, fades, LEDC output |
| `include/hat_dimmer_curve.h`, `hat_dimmer_curve.c` | the pure math (clamp, gamma, duty, fade); no ESP-IDF |
| `test_host/` | host test of the math |

## Host test

```sh
make -C test_host
```

Needs only a C compiler. It prints `hat_dimmer_curve: all checks passed`.

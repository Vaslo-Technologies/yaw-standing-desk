# Changelog

All notable changes to the YAW / HAT desk controller. Versions are the firmware release
version from `firmware/version.txt` (driver and panel are released together).

## [0.3.0-rc1] - 2026-12-02

Pre-release. Built and checked with the host tests and the panel simulator, not yet run on the
desk. The firmware reports itself as 0.3.0.

### Light (driver, panel, MQTT)
- **The LED outputs work.** New driver setting `light_type`: `none` (default), `cct` (one
  tunable-white strip: cold white on channel 1, warm white on channel 2) or `dual` (two
  separate single-colour strips). Set it from the panel (Settings → Light), the USB console
  (`config set light_type cct`) or MQTT (action `light_type`). Changing it switches the light
  off. Wiring in `docs/pinout.md`.
- Driver: new components `hat_dimmer` (PWM on LEDC timer 1, channels 4–5, 19.5 kHz, 12 bit,
  gamma 2.2, non-blocking fades) and `hat_light` (request logic, tunable-white mix with
  constant total output over 2700–6500 K, brightness and colour temperature kept in NVS). Both
  have host tests. The light honours the preferences fade, swap warm / cold and "0 % = off",
  starts switched off after a restart and does not depend on motion, faults or the duty cycle.
- HAT Bus (still v2): `SET_LIGHT` / `EVT_LIGHT` extended with the light type, a second channel
  and a field mask (the short form of an older panel still works); new `SET_LIGHT_TYPE`
  (0x16). `SET_LIGHT` is no longer answered with `UNSUPPORTED` when a light is connected.
- Panel: the bulb and the Light screen are hidden without a light; two strips get a row each
  ("Light 1", "Light 2": switch and brightness) and the bulb switches both; Settings → Light
  has the type selector. The modes Presence and Circadian are shown only when the driver
  reports them (it has no sensors for them yet).
- MQTT: state keys and `set` for `light`, `brightness`, `color_temp` (cct) or `light_l1`,
  `brightness_l1`, `light_l2`, `brightness_l2` (dual); Home Assistant discovery announces one
  or two light entities and removes them when the type changes; `diag` and the console
  `status` show `light_type`.
- Simulator: the fake driver knows the three light types (key `b` cycles them).
- Not yet tried with a strip on the desk. The maximum current per channel is still to be
  confirmed.

### Panel
- Home shows why the desk does not move (status line + posture label): resting with the
  remaining time, driver hot / cooling down, power dip, or the halt reason with "power-cycle".
- **Gestures screen** (Settings → Controls → Gestures): two-finger swipe either walks a preset
  *ladder* (presets sorted by height, drag in or out) or jumps to a fixed preset per direction.
  Only gestures the hardware reports are offered.
- **Real height screen**: one measurement fixes the offset, a second one at least 200 mm away
  fixes the scale. The rail drives the desk while you measure.
- **Wi-Fi screen**: scan list (strongest first, unsupported networks greyed out), password
  entry with show/hide, connecting / wrong password / connected states, "use phone" fallback.
- Settings → Network shows the device id, name and IP. The desk name can be edited (new HAT
  Bus message `SET_NAME`).
- Picker component removed; soft-limits, settings and home screens reworked to match.

### Driver
- **Duty cycle 10 %** (2 min of motion, then rest; compile-time `manual::DUTY_*` in
  `main.cpp`, leaky bucket). With the budget used up no new motion starts until ~9 min of rest;
  a ride in progress may overrun by 20 s. The panel shows "Motors resting · N min".
- **Over-temperature:** the DRV8873 OTW warning is now reported and stops the desk before
  thermal shutdown. Thermal holds wait 60 s of clean readouts and no longer count towards the
  "faults keep recurring" halt (only supply faults do). That escalation was the likely cause
  of a desk stopping for good after a lot of driving.
- **A halt no longer cuts the link.** `safety_halt()` used to end in an endless LED-blink loop
  that sent a status only every ~3.6 s, so the panel showed "Reconnecting" / "Check the desk
  cable". Now the loop keeps running with every output off; the panel and MQTT show the reason.
  Same for "legs missing at boot".
- New `EVT_STATUS` fields `fault_reason` + `cooldown_s` (v1 form still accepted), MQTT state
  `fault_reason` / `cooldown`, diag `last_fault` (kept in NVS, survives the power-cycle).
- Status LED: red blinking = resting / cooling down (resumes by itself), red solid = halted.
- **Serial console** on USB (`key=value` output, line editor with history and tab completion). Log lines print above the prompt.
- Captive-portal form logic split into `net_portal_form` (schema, validation, apply only after
  a successful Wi-Fi test).
- MQTT payload builder split out (`net_mqtt_payload.hpp`). Larger rework of `net_mqtt`,
  `net_wifi`, `net_ota`, `net_config`.
- OTA version policy pulled into `net_ota_logic.hpp`: semver only, downgrade and unknown
  version refused unless forced.
- `EVT_NET` extended with IPv4, device id and name (v1 short form still accepted).
- Setup access point: the default password is now `yaw-setup`. MQTT `action: "portal"` is
  refused (`default_ap_pass`) while the access point still has the default password.

### Repository
- Board folders renamed to `hat-driver-v2/` and `hat-panel-v1/` (no spaces); the schematic is
  `hat-driver-v2/hat-driver-v2-schematic.pdf`.
- **Panel simulator** (`hat-panel-v1/sim/`): the real UI sources with LVGL and a fake driver,
  as an SDL2 window or headless for screenshots and checks.
- Panel UI tools (`hat-panel-v1/tools/`): font generator, accent palette, contrast check.
- `AGENTS.md` (root, driver, panel) and `CLAUDE.md` for AI assistants; `tools/check_public.sh`
  with a CI workflow.

### Docs
- `shared/docs/hat-mqtt.md`: MQTT topics, state keys, actions, firmware updates, settings,
  console.
- `hat-driver-v2/docs/anti_collision.md`: plan for collision detection beyond today's
  stall / lag / no-motion checks (tilt, impact, load loss), test rig and test matrix.
- `hat-panel-v1/docs/`: UI design language, design tokens, home screen anatomy, LVGL gotchas.
- `docs/pinout.md`: every connector of the driver board, with wire colours for the RJ45.
- Root `README.md` (what YAW is, features, control options, how the hardware and firmware
  work, getting started, history, planned changes) with a hardware block diagram
  (`docs/images/hardware-block-diagram.svg`, generated by `docs/images/src/`).
- `docs/legs.md`: the legs and their motor (ZYT45JS, labelled 18 V, run from 24 V and why).
- `docs/firmware.md`: control loop, motion states, manual and preset moves, calibration,
  protection.
- Panel README with the UI and settings, and this changelog.
- All documentation in English (HAT Bus protocol, anti-collision plan, panel UI docs
  translated).

## [0.2.0] - 2026-11-19

### Panel (ESP32-S3)
- **UI v2**, designed in the LVGL simulator and ported: setup guide (calibration, Wi-Fi via QR,
  soft limits), light-bar screen, Today screen, keyboard and numpad, shared app bar, custom
  Montserrat fonts and icons, dark / light / auto theme, user accents.
- Settings stored in NVS (theme, layout, accents, preset order and colours, swipe bindings,
  light preferences), standing-time tracker, backlight PWM with dim / off, log forwarding.
- **OTA over HAT Bus**: receiver, SHA-256 check, rollback when the driver doesn't answer
  within 90 s, update overlay.
- Wi-Fi set-up from the display: scan / join over HAT Bus.

### Driver (ESP32-P4 + ESP32-C6)
- `hat_net`: Wi-Fi through the C6 (ESP-Hosted), SoftAP pairing portal, SNTP, MQTT with Home
  Assistant discovery, remote logs, driver OTA and panel image relay, motion interlock
  during updates.
- Wi-Fi credentials saved only after a successful join; the previous network is restored on
  failure.
- C6 co-processor update over SDIO (`tools/build_c6.sh`, `tools/flash_c6.sh`).
- Boot fix: control loop in its own task, smaller ESP-Hosted queues, start-up heap probe.
- **Flash layout:** all partitions below 16 MB. The 32 MB chip is addressed with 24 bits, and
  writes above 16 MB wrapped onto the running app.
- Retargeting a goto in the same direction keeps the running motion profile.

### Shared
- **HAT Bus v2**: 200 B payload, decoder idle resync, OTA messages, net / clock / pairing /
  light / environment events, Wi-Fi scan / join.

## [0.1.0] - 2026-07-07

First field-tested firmware for both boards.

- `shared/components/hatbus_proto`: framed UART protocol with CRC16 and a streaming decoder,
  built into both firmwares.
- Driver: 4-leg motion in encoder ticks with a trapezoidal profile, floating setpoint and
  per-leg PI + velocity feed-forward (legs level within ~5 ticks), stall-based end-stop
  calibration saved in NVS, soft limits, fault hold with auto-recovery, position snapshots
  during motion.
- Panel (ESP32-S3 + ILI9488 + LVGL 9): home, settings and soft-limits screens, presets,
  two-point real-height calibration, desk recalibration.

## Before 0.1.0

- **2026-05:** HAT Driver V2.0 boards assembled and brought up (sandbox projects
  `bringup_smoke`, `motor_spin`, `accel_explore`). Driver installed under the desk on
  2026-05-18.
- **2026-04-05:** repository created.
- **2025-10:** frame welded, legs (AlzaErgo Table ET1 NewGen spares) reverse engineered and mounted.
- **2025 – February 2026:** V1 controller on ESP32-S3 with a GPIO expander for the encoders
  (firmware by Mára, [@internax](https://github.com/internax)). Lost pulses at full speed and was shelved.

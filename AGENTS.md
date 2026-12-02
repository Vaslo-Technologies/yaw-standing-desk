# AGENTS.md

Orientation for AI assistants (and humans) working with this repository. Read this first,
then the file it points to for the question at hand. Facts here are a summary; when this file
and the code disagree, the code is right and this file needs fixing.

## What this is

YAW is an open controller for electric standing desks with up to four legs (brushed DC motor
plus quadrature encoder per leg). Two boards and one cable:

- **HAT Driver V2.0**: the motor board. ESP32-P4 (runs the desk) + ESP32-C6 (Wi-Fi, via
  ESP-Hosted over SDIO), four DRV8873S H-bridges. It owns **all** desk state: position,
  calibration, presets, soft limits, faults, network settings.
- **HAT Panel V1.0**: a 3.5" touch panel, ESP32-S3 + LVGL 9. It only shows state and sends
  requests. Its radio is not used; network status and firmware updates come through the driver.
- **HAT Bus**: the control port of the driver, one straight RJ45 patch cable. It is meant to
  take any kind of controller, not only this panel: 5 V, a UART, I²C and spare GPIOs on one
  connector. Today it runs plain push buttons (Mode A, no electronics) or a panel with its own
  microcontroller talking the HAT Bus protocol over the UART (Mode C, the default). An I²C
  button expander (Mode B) is designed but not implemented. See
  `hat-driver-v2/docs/control_panel_types.md`. When the docs say "the panel", they mean the
  Mode C controller.

The firmware in the repo is built and tested for four legs on one desk ("HAT"). It is a
personal project and a prototype, not a product.

## Where things are

```
README.md                         start here: what, why, how it works, status, build steps
docs/firmware.md                  driver control loop, motion states, calibration, protection
docs/legs.md                      what a leg must provide; the legs we use; supply voltage
docs/pinout.md                    every connector of the driver, with RJ45 wire colours
shared/docs/hatbus_protocol.md    driver <-> panel protocol (semantics)
shared/docs/hat-mqtt.md           MQTT topics, actions, OTA, settings, USB console
shared/components/hatbus_proto/   protocol wire format (single source of truth, used by both)
hat-driver-v2/README.md           the board: parts, power, GPIO tables, C6 and panel flashing
hat-driver-v2/docs/               control options (buttons / I2C / panel), anti-collision plan
hat-driver-v2/firmware/main/main.cpp   control loop, calibration, presets, limits, safety
hat-driver-v2/firmware/components/     hat_drv8873, hat_motor, hat_encoder, hat_ipropi,
                                       hat_dimmer + hat_light (LED outputs; host tests in
                                       their test_host/, run with make),
                                       hat_net (Wi-Fi, portal, MQTT, OTA, console, logs)
hat-panel-v1/README.md            using the panel, settings, wiring, flash layout
hat-panel-v1/ui/                  platform-neutral LVGL UI (screens, components, theme, state)
hat-panel-v1/firmware/            ESP-IDF project; main/bsp/ = all hardware glue
hat-panel-v1/docs/                UI design language, tokens, home screen, LVGL pitfalls
hat-panel-v1/sim/                 desktop simulator: the real ui/ + LVGL + a fake driver
hat-panel-v1/tools/               font generator, accent palette, contrast check
hat-driver-v2/hardware/, hat-panel-v1/hardware/   board and enclosure files (mostly planned)
hat-driver-v2/AGENTS.md, hat-panel-v1/AGENTS.md   extra rules for work inside those folders
CHANGELOG.md                      what changed per release
tools/check_public.sh             link / forbidden-string check, run in CI
```

## Key ideas

- **The driver is authoritative.** The panel mirrors state from `EVT_STATUS` and friends; a
  local change on the panel is only an optimistic echo until the driver confirms it.
- **Units.** The driver works in encoder ticks (about 18.5 per mm on our legs) and converts
  to mm through the calibrated stroke plus an optional tape-measure correction. Everything
  outside the driver speaks mm.
- **Dead-man rule.** A manual move lasts only while "held" keeps arriving (pin level for
  buttons, `MOVE` every 100 ms from the panel, 300 ms timeout). Preset moves run to the target
  but abort on STOP, stall, link loss and similar. There is no hold-to-move over MQTT.
- **Calibration without end switches.** Each leg runs into its mechanical stop once; the stall
  is the end. Stored in NVS (`motor_cal`), presets and limits in `yaw_cfg`.
- **Safety checks** (stall, lag, no-motion, driver faults, duty cycle 10 %) are listed with
  their constants in `docs/firmware.md#protection`. Real anti-collision is not done.
- **Presets** are slots 0-7 on the HAT Bus and 1-8 on MQTT.
- **Control modes** on the RJ45: smart panel over UART (default build), two push buttons
  (`CTRL_VIA_HATBUS 0` in `main.cpp`), I2C expander (designed, not implemented).

## Building

Both firmwares are plain ESP-IDF v5.4 projects:

```sh
cd hat-driver-v2/firmware && idf.py build      # driver (ESP32-P4)
hat-driver-v2/firmware/tools/build_c6.sh       # Wi-Fi co-processor image (ESP32-C6)
cd hat-panel-v1/firmware && idf.py build       # panel (ESP32-S3)
```

The scripts in `*/firmware/tools/` wrap build, flash and monitor. With `YAW_DEV_HOST` set they
fetch the build from another machine over rsync; unset, they use the local build.

## Panel simulator

The panel UI runs on a PC without any hardware (details: `hat-panel-v1/sim/README.md`):

```sh
hat-panel-v1/sim/build.sh run        # window, needs SDL2 (mouse = finger)
hat-panel-v1/sim/build.sh shots DIR  # headless: PNG screenshots + PASS/FAIL checks, no SDL
```

**Check UI work there first**, before building firmware: the headless run must end with
"all checks passed", and a changed screen should be looked at in its PNG. When a screen that
is shown in `docs/images/ui/` changes, replace that image with the new render. New behaviour
of the driver that the UI depends on also goes into the fake driver (`sim/sim_driver.c`).

## Rules for changes

- All text in the repository is English.
- Never commit credentials, host names or private paths. Settings with secrets are
  write-only in firmware (never printed or published); keep it that way.
- The protocol lives in `hatbus_proto.h`; change both firmwares together and update
  `shared/docs/hatbus_protocol.md`.
- Motion code is safety-relevant. Don't loosen a protection (limits, dead-man, stall, duty
  cycle) without saying so explicitly, and test on the desk with someone at it.
- Run `tools/check_public.sh` before committing; CI runs it too. It fails on a broken relative
  link or anchor in a Markdown file, on private host names and paths, and on non-English text
  (Czech letters).

## Known gaps (check before trusting docs)

- `NUM_LEGS` is fixed at 4; fewer legs needs firmware work.
- The light output (setting `light_type`) is implemented but not yet tried with a strip on
  the desk; the maximum current per channel is not confirmed.
- Presence radar, CO2/temperature and the accelerometer: hardware only.
- The schematic is the prototype as designed; the driver README lists the hand rework.

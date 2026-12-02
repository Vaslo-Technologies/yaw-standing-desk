# HAT Panel simulator

The panel UI on a desktop computer. It compiles the **same UI sources** as the firmware
([`../ui/`](../ui)) against LVGL and puts a **fake driver** behind them instead of HAT Bus. Use
it to try a UI change in seconds, without a panel, a driver or a desk.

Two builds from the same sources:

| Build | What it gives | Needs |
|---|---|---|
| SDL window (`build.sh`, `build.sh run`) | the 480 × 320 screen in a window; mouse = finger | SDL2 |
| Headless (`build.sh shots`) | a fixed tour through the UI rendered to PNG files, plus pass/fail checks and redraw-cost figures | nothing beyond a C compiler |

LVGL is not stored in the repository. The first run of `build.sh` clones the version the
firmware pins (9.2.2, see [`../firmware/dependencies.lock`](../firmware/dependencies.lock)) into
`sim/third_party/lvgl` (ignored by git).

## Install

macOS (Homebrew):

```sh
brew install cmake sdl2 pkg-config
```

Linux (Debian / Ubuntu):

```sh
sudo apt install build-essential cmake git pkg-config libsdl2-dev
```

`python3` is needed for the screenshots (standard library only). SDL2 and `pkg-config` are only
needed for the window; the headless build works without them.

## Build and run

From anywhere in the repository:

```sh
hat-panel-v1/sim/build.sh            # build the SDL simulator
hat-panel-v1/sim/build.sh run        # build and start it
hat-panel-v1/sim/build.sh shots      # headless: PNGs into hat-panel-v1/sim/screenshots/
hat-panel-v1/sim/build.sh shots DIR  # headless: PNGs into DIR
hat-panel-v1/sim/build.sh clean      # remove the build directories
```

`LVGL_DIR=<path>` makes the headless build use an existing LVGL 9.2.2 checkout instead of
cloning one.

## Controls (SDL window)

The mouse is the finger: click = tap, hold = long press, drag = swipe. Two-finger gestures have
keys. Hold a key briefly; keys repeat every 200 ms.

| Key | Effect |
|---|---|
| `t` | theme: Dark → Light → Auto |
| `a` | "the room is dark" on/off (only matters with theme Auto) |
| `l` | home layout: Ring ↔ Tiles |
| `n` | connectivity: Wi-Fi + MQTT → Bluetooth only → all down → none |
| `p` | presence: at desk → away → no sensor |
| `c` | driver connected / offline |
| `k` | calibrated / not calibrated |
| `m` | control mode: shifter ↔ buttons |
| `s` | +15 min standing today |
| `f` | factory state: not calibrated, no network, so the setup guide offers itself |
| `w` | the phone finished the Wi-Fi pairing |
| `b` | light type: tunable white → two strips → none |
| `↑` / `↓` | desk height ±10 mm |
| `PgUp` / `PgDn` | two-finger swipe up / down |
| `Esc`, `q` | quit |

Every request the UI sends is printed to the terminal (`[ui event] …`).

## Headless screenshots

`build.sh shots` runs `headless/headless.c`: a script that taps, holds and drags through the
UI with virtual time (so animations and the fake desk are deterministic), saves a numbered PNG
per scene and checks behaviour on the way (`PASS` / `FAIL` lines; the exit code is non-zero
when a check fails). `PERF` lines show how many pixels LVGL redraws per refresh in a scene; on
the real panel every pixel goes over an 8-bit bus, so this number decides how fluid a screen
feels.

The images in [`docs/images/ui/`](../../docs/images/ui) are a selection of these files. After a
UI change, render the set again and replace the ones that changed.

## The fake driver (`sim_driver.c`)

It plays the role the real driver has on the desk: the UI sends a request, the fake driver
decides, and the UI learns the result only from state updates. The UI code can't tell the
difference.

- **Motion.** 50 mm/s. Holding up / down drives towards the soft limit; a preset drives to its
  height and stops; STOP stops. No ramps, no faults, no duty-cycle rest.
- **Calibration.** A not-calibrated desk becomes calibrated once it has been driven to both
  ends (the real driver finds the ends by stalling the legs).
- **Presets, limits, real height.** Stored as sent. A measured height more than 300 mm away
  from the current one is refused, like the driver does.
- **Wi-Fi.** A scan answers after 1.2 s with a fixed list. Joining answers after 1.5 s:
  password `wrongpass` fails as a wrong password, network `Garage` is "not found", anything
  else connects. The pairing QR code is a fixed sample.
- **Light.** The fake driver follows the real one's rules without the PWM: a request changes
  only the fields it names, 0 % switches off or holds the dimmest level (the "Slider at 0 %"
  setting), and changing the light type (Settings → Light, or key `b`) switches the light off.
  It starts as a tunable-white strip, on at 70 % and 4000 K, with no extra modes (the real
  driver has no presence or daylight sensor either, so the mode buttons stay hidden).
- **Start state.** Calibrated, 780 mm, limits 620–1270 mm, five presets, Wi-Fi and MQTT up,
  the desk id `hat-3fa2c1`.

## Limits

- Sensor values are samples: temperature, CO2, presence, clock (08:48) and the standing time
  never change by themselves.
- No HAT Bus: link loss, NAKs, timeouts and firmware updates of the real protocol are not
  simulated (`c` only toggles "driver connected").
- No touch calibration, no backlight dimming, no persistence: every start is the same state.
- A PC redraws instantly. Use the `PERF` figures, not the feel of the window, to judge speed
  on the device.
- Colours are RGB565 like the panel, but a monitor shows them better than the panel's display.

The firmware also has a small on-panel fake motion model (`USE_DRIVER_SIM` in
`firmware/main/main.c`) for trying the UI on the real display without a desk.

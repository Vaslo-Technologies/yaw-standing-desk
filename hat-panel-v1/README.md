# HAT Panel V1.0

Touch control panel for the YAW desk controller — ESP32-S3 + 3.5" ILI9488
(480x320, 8-bit i80 bus) + capacitive touch (FT6236/GT911), LVGL 9.2 UI.
Talks to the HAT Driver over the HAT Bus UART (RJ45); protocol lives in
`../shared/components/hatbus_proto/` and is documented in
`../shared/docs/hatbus_protocol.md`.

The panel only displays state and sends requests. Motion, presets, limits,
calibration and the network live in the driver, so the desk works the same
whether it is controlled from here, from push buttons or over MQTT.

<p>
  <img src="../docs/images/panel/home-light.jpg" width="49%" alt="The panel under the desk edge, light theme">
  <img src="../docs/images/panel/home-dark.jpg" width="49%" alt="The panel under the desk edge, dark theme">
</p>

## The hardware, honestly

The panel is the weakest part of the build right now. It's a cheap 3.5" ILI9488 module from
AliExpress with poor colours and narrow viewing angles, on a carrier board we want to redo.
Its touch controller (an FT6236 clone) doesn't even drive its interrupt line, so the firmware
polls it. The UI and the firmware are in good shape; the screen is what we want to replace.

### Using another display

You don't need this panel. Any ESP32-S3 touch display with **8 MB PSRAM and 16 MB flash**
should run this firmware after two changes in `firmware/main/bsp/`: the display driver (ours
is ILI9488 on an 8-bit parallel bus; most 3.5" boards use ST7796 or ILI9488 over SPI) and the
pin map in `pins.h`. Touch controllers FT6x36 and GT911 are detected automatically. The UI is
laid out for 480×320.

We haven't tested another board yet. Classic ESP32 boards such as the "Cheap Yellow Display"
usually have no PSRAM and only 4 MB flash, so they are not a drop-in.

To the driver it needs four wires, see [Wiring](#wiring-hat-bus).

## Using the panel

<p>
  <img src="../docs/images/ui/01-home-ring-dark.png" width="32%" alt="Home screen, dark theme">
  <img src="../docs/images/ui/02-home-ring-light.png" width="32%" alt="Home screen, light theme">
  <img src="../docs/images/ui/07-home-moving-dark.png" width="32%" alt="Home screen while moving">
</p>

*Screenshots from the desktop simulator, which builds the same `ui/` code. The simulator fills
in sample values: temperature, CO₂ and presence are shown, but the driver has no firmware for
those sensors yet.*

The home screen shows the current height, the presets and the standing time
for today (as a ring, or as tiles with CO₂ and temperature once those
sensors exist).

- **Moving the desk.** Drag the rail on the left up or down and hold; let go
  to stop. Settings → Controls can switch the rail to classic hold-to-move
  buttons. The stop square stops any motion, including a preset move.
- **Presets.** Tap a card to drive to it. Hold a card for *Save current height*,
  *Rename and colour* or *Delete*. Up to 8 presets; Sit and
  Stand exist from the start. The order on the home screen is set in
  Settings → Controls.
- **Gestures.** A two-finger swipe moves to the next preset up or down a
  *ladder* you put together from your presets, or to one fixed preset per
  direction.
- **Light.** Tap the bulb to switch the light on or off, hold it for the
  light screen. What the screen shows depends on what is connected to the
  driver (Settings → Light): a tunable-white strip has brightness and colour
  temperature; two separate strips have a switch and a brightness slider
  each ("Light 1", "Light 2"), and the bulb switches both. With no light
  connected the bulb is hidden. The modes *Presence* and *Circadian* appear
  only when the driver reports that it has the sensors for them (not yet).
- **Today.** Standing time against a daily goal, plus air quality and
  presence when the sensors are fitted.

<p>
  <img src="../docs/images/ui/58-gestures-ladder-dark.png" width="32%" alt="Gesture ladder">
  <img src="../docs/images/ui/06-light-dark.png" width="32%" alt="Light: tunable-white strip">
  <img src="../docs/images/ui/06b-light-dual-dark.png" width="32%" alt="Light: two separate strips">
  <img src="../docs/images/ui/16-today-dark.png" width="32%" alt="Today">
</p>

### First-run setup guide

A new desk opens a short guide. Every step can be skipped and finished later
from Settings; a dot on the gear icon shows that something is still open.

1. **Calibration.** Hold down until the desk stops at the bottom, then up
   until it stops at the top. Each leg runs into its own mechanical stop and
   the driver stores that end.
2. **Network.** Pick a Wi-Fi network from the list and type the password,
   or scan the QR code with a phone and use the desk's setup page.
3. **Soft limits.** The lowest and highest height you want to use.

After the guide, measure the desk top with a tape and enter it under
Settings → Desk → Real height. One measurement corrects the offset; a
second one at least 200 mm away also corrects the scale.

<p>
  <img src="../docs/images/ui/31-setup-calibration-dark.png" width="32%" alt="Setup: calibration">
  <img src="../docs/images/ui/34-setup-pairing-qr-dark.png" width="32%" alt="Setup: Wi-Fi by QR code">
  <img src="../docs/images/ui/36-setup-limits-dark.png" width="32%" alt="Setup: soft limits">
</p>

### Settings

| Page | What it holds |
|---|---|
| Display | theme (dark, light, auto), accent colours, home layout, brightness, screen-off timeout |
| Controls | rail or buttons, two-finger swipe actions, preset order |
| Desk | soft limits, desk calibration, real height |
| Light | what is connected to the driver's light output (none, a tunable-white strip, two separate strips); for a connected light: fade, what the slider does at 0 % (off or dimmest), and for tunable white: swap the warm and cold channels |
| Network | Wi-Fi, desk name, address and IP, Bluetooth, MQTT, desk link status |
| System | units (mm, cm, in, ft), setup guide, touch calibration, firmware version |

<p>
  <img src="../docs/images/panel/settings-light.jpg" width="49%" alt="Settings on the panel, light theme">
  <img src="../docs/images/panel/accent-colours.jpg" width="49%" alt="Display settings: theme and accent colours">
</p>

<p>
  <img src="../docs/images/ui/13-settings-tiles-dark.png" width="32%" alt="Settings">
  <img src="../docs/images/ui/62-wifi-list-dark.png" width="32%" alt="Wi-Fi list">
  <img src="../docs/images/ui/12-home-accent-violet-amber-dark.png" width="32%" alt="Custom accent colours">
</p>

The design rules (spacing, colours, fonts, which control does what) are in
[docs/ui-design-language.md](docs/ui-design-language.md) and
[docs/ui-design-tokens.md](docs/ui-design-tokens.md).

## Layout

```
ui/         Platform-neutral LVGL code (screens, components, theme,
            state mirror + outbound events). No esp_* includes — the
            same tree also builds in a desktop SDL simulator.
firmware/   ESP-IDF project. main/bsp/ holds all hardware glue
            (LCD, touch, pin map); main/hatbus_link.c is the UART
            transport to the driver.
```

## Wiring (HAT Bus)

The panel uses four of the eight RJ45 wires (colours for a T568B cable; full table in
[docs/pinout.md](../docs/pinout.md)):

| Driver RJ45 pin | Wire colour (T568B) | Signal | Panel side |
|---|---|---|---|
| 1 | white-orange | GND | GND |
| 2 | orange | 5 V from the driver | 5 V in |
| 4 | blue | driver RX1 | panel TX (GPIO40) |
| 5 | white-blue | driver TX1 | panel RX (GPIO41) |

UART 115200 8N1. Pin 3 (RTR) is reserved and can stay open.

Panel pins, named by their function on this board:

| panel pin | function            |
|-----------|---------------------|
| GPIO40    | UART **TX**         |
| GPIO41    | UART **RX**         |
| GPIO2     | RTR (spare, reserved)|

The driver's CTRL RJ45 names its signals from the driver's side (pin 5 =
TX1, driver output; pin 4 = RX1, driver input). The cable is a straight
patch cable, so the crossover is on the panel board: panel TX (GPIO40) is
wired to RJ45 pin 4 and panel RX (GPIO41) to pin 5. A panel you build
yourself has to do the same; on an ESP32 any free pins can be the UART,
so swapping TX and RX in software works too.

## Build & flash

Build with `firmware/tools/build_fw.sh` (or `idf.py build` in `firmware/`).
Flash either directly, with the panel on USB: `firmware/tools/flash.sh`
(autodetects the port; it can fetch the build from another machine, see
the script header), or through the driver, with only the driver on USB:
`hat-driver-v2/firmware/tools/flash_panel.sh` (the driver relays the
image over HAT Bus; see the driver README, "Panel firmware through the
driver"). The second way writes the app slot only, like an OTA, and the
panel keeps its rollback.

`USE_DRIVER_SIM` in `firmware/main/main.c` switches between the real
HAT Bus driver (0, default) and an on-panel fake motion model (1) for
UI work without a desk attached.

## Simulator and tools

The UI also runs on a PC: [`sim/`](sim/README.md) builds the same `ui/`
sources with LVGL and a fake driver, as a window (SDL2) or headless for
screenshots and checks. Try a UI change there first:
`sim/build.sh run`. The scripts that generate the fonts and the accent
palette and check text contrast are in [`tools/`](tools/README.md).

## Flash layout and updates

16 MB flash, two app slots (`firmware/partitions.csv`):

| partition | size | use |
|-----------|------|-----|
| `nvs`      | 24 KB  | touch calibration, panel settings, standing total |
| `otadata`  | 8 KB   | which app slot boots, rollback state |
| `nvs_ext`  | 60 KB  | spare |
| `coredump` | 128 KB | crash dump |
| `ota_0`, `ota_1` | 4 MB each | firmware |
| `storage`  | 7.75 MB | spare |

The partition table and the bootloader (which holds the rollback switch)
are written by the first USB flash and cannot be changed over the air.

The panel firmware does not use the ESP32-S3's Wi-Fi or Bluetooth. A firmware update is downloaded by the driver and
sent over HAT Bus; `firmware/main/panel_ota.c` writes it to the inactive
slot, checks its SHA-256 and restarts. The new image is confirmed when the
driver answers its first `HELLO`; if that does not happen within 90 s the
panel returns to the previous image. Protocol details:
`../shared/docs/hatbus_protocol.md`.

The firmware version comes from `firmware/version.txt` (a plain `X.Y.Z`,
shown in Settings → System → About and sent to the driver in `HELLO`).

## What the panel stores itself

`firmware/main/panel_prefs.c` keeps the choices the driver knows nothing
about in NVS (namespace `panel`): theme, home layout, accents, card
alignment, preset order and name colours, units, control mode, swipe
bindings, setup guide progress, light preferences. A change is written
about 1.5 s after the last edit. Light preferences are also sent to the
driver, which applies them. The kind of light (none, tunable white, two
strips) is not a panel preference: it is the driver's setting `light_type`,
which the panel only asks to change and then shows as reported.

`firmware/main/standing.c` counts minutes at standing height for the home
ring. The day changes with the driver's clock; without a clock it counts
since power-up.

Presets, soft limits, calibration and everything network-related live in
the driver.

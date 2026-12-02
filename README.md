# Your Awesome Workbench (YAW)

**An open controller for electric standing desks, built for our own desk.** The board has four
independent motor channels for legs with brushed DC motors and encoder feedback. The firmware
keeps the legs level in software, and the desk can be controlled from a touch panel, a couple
of buttons, MQTT or your own code. It runs entirely on the desk, with no cloud and no app
account.

Ready-made standing desks come with a frame you can't change and a closed control box that
offers a few memory buttons and nothing else. We wanted a desk built around a frame of our
own, and a controller we could program, automate and extend.

This repository is the code and the build log: how the desk came together, what worked, what
didn't and what we'd change. It's a first version of a personal project, not a finished
product. Read [Status](#status) before you build one.

The first desk running it is **HAT** (Height Adjustable Table): a welded steel frame, four
off-the-shelf 24 V legs and the two boards in this repository. It has been on our desk since
May 2026. The boards are named after it: the motor board is the *HAT Driver*, the touch panel
the *HAT Panel*, and the cable between them the *HAT Bus*. YAW is the project as a whole.

> **Safety.** This moves a heavy desk top with four motors and can trap or crush whatever is
> in its way. Collision detection is basic and untested against real obstacles (see
> [Status](#status)). Stay at the desk while it moves, and don't build one for somebody who
> doesn't know that.

<p align="center">
  <img src="docs/images/desk-standing-front.jpg" width="49%" alt="The HAT desk at standing height">
  <img src="docs/images/driver-in-enclosure.jpg" width="49%" alt="The HAT Driver V2.0 in its enclosure, seen from above, with four legs, the panel cable and 24 V connected">
</p>
<p align="center"><em>The desk at standing height, and the driver board that runs it.</em></p>

## Why

**Any frame you want.** We didn't want another desk from a catalogue. With YAW each leg is
driven and measured on its own, so the frame can be whatever fits the room and the work: four
legs in a rectangle, an L-shape, a long workbench, two legs against a wall. The board doesn't
care how many of its four channels are used. The firmware in this repository is set up for our
four-leg desk; fewer legs is a firmware change today (see [Status](#status)).

**An open interface.** The desk has a documented protocol for its control panel and speaks
MQTT on the network, so you can:

- automate it (stand up when a meeting starts, go down in the evening),
- build your own controls, from two push buttons to a full touch screen,
- read the height and state from anything that speaks MQTT,
- add features we never thought of.

**Repairable and updatable.** The driver schematic is in the repository, the firmware updates over
the network, and nothing depends on a vendor app.

**Our own control logic.** How the desk levels, accelerates, stops at limits and reacts when
something is in the way is ours to change.

## Features

- **Four legs in sync.** The legs stay within about 0.3 mm of each other during a move.
- **Presets.** Up to 8 named heights. A preset move accelerates and slows down smoothly and
  ends within 0.7 mm of the target.
- **Soft limits.** Set the lowest and highest height you allow, for example to keep the desk
  above a radiator or a monitor below a shelf. The limits hold whatever controls the desk,
  even if someone keeps a button pressed or presses it by accident, and the desk slows down
  as it gets close to them.
- **Calibration without end switches.** The desk learns where the legs end by driving into
  their mechanical stops once. A tape-measure step makes the displayed height the real
  height of the top. The position survives a power cut.
- **Safety checks.** The desk stops when the control link drops, when a leg stalls or falls
  behind, or when a motor driver reports a fault. Full anti-collision is not done yet, see
  [Status](#status).
- **Duty-cycle limit.** Desk legs are rated for short runs (10 %: 2 minutes of motion, then
  rest). The firmware keeps to that and tells you on the panel when the motors are resting.
- **Standing time.** The panel counts the time spent at standing height against a daily goal.
- **Network.** Wi-Fi, MQTT with Home Assistant discovery, and firmware updates over the air
  for both boards.
- **Light.** Two dimmable 24 V LED outputs: one tunable-white strip (brightness and colour
  temperature, for example a light bar above the monitor) or two separate single-colour
  strips. Controlled from the panel, MQTT and Home Assistant. You choose what is connected in
  a setting; without a light the controls stay hidden. See
  [pinout.md](docs/pinout.md#light--cct-3-pin-35-mm) for the wiring.

On the board but not in the firmware yet: an accelerometer, and connectors for a presence
radar and I²C sensors.

## Ways to control it

The controller is designed so that the desk itself doesn't care what's controlling it. All
state (calibration, presets, limits, position) lives in the motor board, and every kind of
control is just a client:

- **Touch panel.** The HAT Panel on the desk edge, connected with one RJ45 patch cable that
  carries UART, I²C, GPIO and 5 V (the *HAT Bus*). Its protocol is
  [documented](shared/docs/hatbus_protocol.md), so you can build a different panel.
- **Push buttons.** Plain switches wired to the same RJ45 connector, no electronics at the
  other end. Today: up and down, selected at build time. Variants with preset buttons are
  designed.
- **Buttons on an I²C expander.** A small board at the end of the RJ45 cable with a
  TCA9555: up to 16 inputs, each bound to an action, optionally with a small OLED. The HAT
  Bus connector carries I²C and a GPIO for the expander's interrupt line. Designed, not
  implemented yet.
- **Network only.** Over MQTT the desk reports its height, state, limits and presets, and can
  be sent to a preset or stopped. No panel is needed for that. Hold-to-move is not offered
  over the network.
- **USB console.** For setup, diagnostics and scripting. Moving the desk over USB is planned,
  so that an app on a computer, or a handheld such as a Steam Deck, can act as the panel.

For manual moves the desk only keeps moving while the button is still reported as held, so a
pulled cable or a crashed panel stops it. Details:
[control_panel_types.md](hat-driver-v2/docs/control_panel_types.md),
[hat-mqtt.md](shared/docs/hat-mqtt.md).

## How it works

### The legs

YAW is made for legs with a brushed DC motor and a quadrature encoder. Ours are spare legs
for the AlzaErgo Table ET1 NewGen: a 24 V-driven motor (labelled 18 V, see
[legs.md](docs/legs.md#supply-voltage) for why that works), a worm gear and a spindle, and two
Hall sensors on the motor shaft. There are no end switches and no electronics in the leg. Any
other encoder type works as long as it gives A/B quadrature signals. Legs with stepper motors
are not supported.

<p>
  <img src="docs/images/leg-profile.jpg" width="32%" alt="A leg lying on its side, motor housing at the left">
  <img src="docs/images/leg-gearbox.jpg" width="32%" alt="Opened motor housing: worm wheel and motor">
  <img src="docs/images/leg-motor-worm.jpg" width="32%" alt="The motor taken out, with the worm on its shaft">
</p>

So the controller has three jobs: power each motor in either direction, count the encoder
pulses to know where each leg is, and notice when a leg can't move any further. More about the
legs, the motor and the measured currents: [docs/legs.md](docs/legs.md).

### Hardware

<p align="center">
  <img src="docs/images/hardware-block-diagram.svg" width="100%" alt="Block diagram of the HAT Driver V2.0">
</p>

- **Compute.** A Waveshare module pairs an ESP32-P4, which runs the desk, with an ESP32-C6 for
  Wi-Fi 6 and BLE, connected internally over SDIO.
- **Motors.** One TI DRV8873S H-bridge per leg in PH/EN mode: one pin sets the direction, a
  20 kHz PWM sets the speed. The chips are configured over a shared SPI bus, report faults in
  a status register, and have a current mirror (IPROPI) read by the ADC.
- **Position.** The encoder signals go straight to the ESP32-P4, whose hardware pulse
  counters decode them without CPU load. Our legs give about 18.5 counts per millimetre.
- **Power.** One 24 V input feeds the H-bridges, the LED driver and the OUT1 output. A buck
  converter makes 5 V for the panel (through the HAT Bus), the OUT2 output and the 3.3 V LDO,
  which powers the ESP32-P4, the ESP32-C6 and the sensors. 24 V is the usual voltage for desk
  legs and LED strips, so one supply covers both. It is also the upper limit of this board
  revision: the H-bridges would take up to 38 V, but the input TVS diode (SMAJ24CA), the LED
  MOSFETs (25 V) and the 5 V buck (28 V max) would not.
- **Expansion.** An accelerometer, three QWIIC connectors on the I²C bus, a connector for a
  presence radar, and a status LED.

Connector pinouts: [docs/pinout.md](docs/pinout.md). The board in detail:
[hat-driver-v2/README.md](hat-driver-v2/README.md).
The [schematic](hat-driver-v2/hat-driver-v2-schematic.pdf) is the prototype as
built, with the known errors listed under [Planned changes](#next-driver-board-revision). It
is not a finished design to order boards from.

### Firmware

One control loop, running every 10 ms on the ESP32-P4, reads the encoders, the panel link and
the driver faults, and sets the PWM of each leg. Networking runs in separate tasks, so a slow
network never delays the motors.

- **Manual moves.** The slowest leg sets the pace and the others are trimmed back to it. Near
  a limit the desk slows down, and on release any leg left behind catches up.
- **Preset moves.** A smooth motion profile moves one virtual setpoint and every leg follows it
  with its own control loop, which keeps the top level for the whole ride.
- **Calibration.** Each leg runs into its own mechanical stop once; the end is detected from
  the stall and stored. The position is saved during moves.

More, including the motion states and every protection with its numbers:
[docs/firmware.md](docs/firmware.md).

### Panel

An ESP32-S3 with a 3.5" touch screen and an LVGL interface: height, presets, standing time,
light, settings and a first-run setup guide. The ESP32-S3 has Wi-Fi and Bluetooth, but the panel
firmware doesn't use them: network status and its firmware updates come through the motor board. See
[hat-panel-v1/README.md](hat-panel-v1/README.md).

<p>
  <img src="docs/images/panel/home-light.jpg" width="49%" alt="The panel under the desk edge, light theme">
  <img src="docs/images/panel/home-dark.jpg" width="49%" alt="The panel under the desk edge, dark theme">
</p>

The panel hardware is the weakest part of the build so far: a cheap display module with poor
colours and viewing angles. The UI is fine; the screen is what we want to replace.

## Status

Release 0.2.0 runs on our desk. The current version, **0.3.0-rc1**, is a pre-release: it
builds and passes the host tests and the panel simulator, but its changes since 0.2.0 (duty
cycle limit, driver faults, light output, panel updates) have not run on the desk yet. If you
flash it, expect rough edges and tell us. What changed in each release is in
[CHANGELOG.md](CHANGELOG.md).

| Area | State |
|---|---|
| Synchronised motion, presets, calibration, soft limits | working, field-tested since July 2026 |
| Panel UI, setup guide, Wi-Fi from the display | working |
| MQTT, OTA for both boards | implemented, being tested |
| Home Assistant discovery | implemented, not tried with Home Assistant yet |
| Push buttons on GPIOs | up / down only, build option |
| I²C expander buttons, automatic control-mode detection | designed, not implemented |
| Anti-collision | basic obstruction checks only |
| Light (tunable-white strip or two strips) | implemented, being tested (not yet tried with a strip on the desk) |
| Presence radar, CO₂ and temperature | hardware ready, firmware not yet (the panel already has the screens for them) |
| Desks with fewer than 4 legs | supported by the board, not by the firmware yet (`NUM_LEGS = 4`) |

**About anti-collision.** The firmware stops a leg that stalls or falls behind, but this hasn't
been tuned or tested against real obstacles, and it doesn't catch the desk being lowered onto
something: the obstacle carries the top while the legs keep retracting, and the encoders still
show normal motion. The accelerometer is on the board and was tested in a separate build, but
the main firmware doesn't use it yet. The plan is in
[anti_collision.md](hat-driver-v2/docs/anti_collision.md). **Don't leave the desk
moving unattended.**

## Getting started

You need ESP-IDF v5.4, a HAT Driver V2.0 with the Waveshare ESP32-P4 + C6 module, a HAT Panel
(or two push buttons), up to four legs with brushed DC motors and quadrature encoders, and a
24 V supply big enough for all motors starting at once.

1. **Wire it.** Legs to motor connectors 1–4, 24 V to INPUT (never more than 24 V), the panel
   to the CTRL RJ45 with a straight patch cable. Every connector, with wire colours for the
   RJ45: [docs/pinout.md](docs/pinout.md).
2. **Build.**
   ```sh
   hat-driver-v2/firmware/tools/build.sh       # driver, ESP32-P4
   hat-driver-v2/firmware/tools/build_c6.sh    # Wi-Fi co-processor image
   hat-panel-v1/firmware/tools/build_fw.sh     # panel, ESP32-S3
   ```
3. **Flash over USB** the first time. That also writes the partition table and bootloader;
   after that, updates can go over the air.
   ```sh
   hat-driver-v2/firmware/tools/flash.sh
   hat-driver-v2/firmware/tools/flash_c6.sh    # the P4 updates the C6 on next boot
   hat-panel-v1/firmware/tools/flash.sh
   ```
   The scripts were written for building on one machine and flashing from another (they
   rsync the build from the host named in `YAW_DEV_HOST`). Both firmwares are ordinary ESP-IDF
   projects, so `idf.py build` and `idf.py -p <port> flash` in each `firmware/` folder work too.
4. **Run the setup guide** on the panel: calibrate (drive to both ends), connect to Wi-Fi, set
   the soft limits. Then measure the desk with a tape and enter it under
   *Settings → Desk → Real height*.

## If you want to build on this

You're welcome to, but go in knowing what this is: one desk, one set of legs, a hand-patched
prototype board and firmware tested on exactly that. Things that would need work for your desk:

- **Other legs.** Anything with a brushed DC motor and A/B quadrature encoder should work, but
  the speeds, currents and counts per millimetre in the firmware are tuned for ours
  ([legs.md](docs/legs.md)). Fewer than four legs needs a firmware change.
- **The board.** The schematic has known errors (see [Planned changes](#next-driver-board-revision)).
  Use it to understand the design, not as a ready board to order. The repository has the
  driver schematic as a PDF only. Board files, bill of materials and enclosure files will be
  published with the corrected V3 board; until then you can ask for them
  ([why](hat-driver-v2/hardware/README.md)).
- **Another panel.** The panel needs four wires from the RJ45: GND, 5 V, TX and RX. The cable
  is a straight patch cable, so the panel board has to cross TX and RX itself
  ([pinout](docs/pinout.md#ctrl--hat-bus--rj45)). Any
  ESP32-S3 touch display with 8 MB PSRAM and 16 MB flash should run the panel firmware after
  changing the display driver and `bsp/pins.h`, but we haven't tested one yet. Classic ESP32
  boards such as the "Cheap Yellow Display" usually have no PSRAM and 4 MB flash, so they are
  not a drop-in.

Issues and pull requests are welcome. There is no support promise, but we read them.

### Want a board?

We don't sell boards yet, but we can make them. If you would like to buy an assembled driver board
(the next revision, with the known V2 errors fixed), or want help building your own, write to
[development@vaslo.tech](mailto:development@vaslo.tech) with a word about your desk. The
interest decides whether we make a batch.

## Repository layout

```
hat-driver-v2/      motor board: schematic, hardware/ (board and enclosure files), docs, firmware (ESP32-P4)
hat-panel-v1/       touch panel: hardware/, firmware (ESP32-S3) and the LVGL UI
shared/             HAT Bus protocol library, protocol and MQTT docs
docs/               pinouts, legs, firmware overview, images
```

Documentation:
[connector pinouts](docs/pinout.md) ·
[legs and motors](docs/legs.md) ·
[firmware](docs/firmware.md) ·
[HAT Bus protocol](shared/docs/hatbus_protocol.md) ·
[MQTT interface](shared/docs/hat-mqtt.md) ·
[control options](hat-driver-v2/docs/control_panel_types.md) ·
[anti-collision plan](hat-driver-v2/docs/anti_collision.md) ·
[driver board](hat-driver-v2/README.md) ·
[panel](hat-panel-v1/README.md)

## How we got here

**The frame, October 2025.** We bought four spare legs for the AlzaErgo Table ET1 NewGen,
took one apart to see how it works, ran it straight from a bench supply to check the motor
and Hall wiring, and welded a steel frame to fit our desk top.

<p>
  <img src="docs/images/leg-in-box.jpg" width="24%" alt="A new spare leg in its box, packed in foam">
  <img src="docs/images/frame-welding.jpg" width="24%" alt="Welding the steel frame outdoors, in a welding helmet">
  <img src="docs/images/frame-legs-assembly.jpg" width="24%" alt="Frame and legs, upside down on the floor">
  <img src="docs/images/leg-bench-test.jpg" width="24%" alt="One leg extended, powered from a bench supply">
</p>

**The first controller didn't keep up.** Version 1 ran on an ESP32-S3 and read the Hall
sensors through a GPIO expander. With eight encoder lines at full speed it lost pulses, the
legs drifted apart, and we moved on. (The one V1 that was built still runs a friend's desk,
which is why it appears here only as a render.)

<p align="center">
  <img src="docs/images/driver-v1-vs-v2.png" width="100%" alt="Renders of the two driver boards: V1 with an ESP32-S3 on the left, V2 with the ESP32-P4 + C6 module on the right">
</p>

**A board around the ESP32-P4, spring 2026.** The P4 has enough pins and hardware counters to
read every encoder directly. We redesigned the board around Waveshare's P4 + C6 module and
assembled it by hand. Bring-up included two hours with a scope before we found why the motors
wouldn't run: the DRV8873S takes its operating mode only on a falling edge of its DISABLE pin,
and the board tied that pin to ground. A wire from the DISABLE pins to a free GPIO fixed it
(the grey wire on the right).

<p>
  <img src="docs/images/driver-v2-top.jpg" width="66%" alt="HAT Driver V2.0, assembled board">
  <img src="docs/images/bringup-probing.jpg" width="31%" alt="Probing a motor output during bring-up">
</p>

**Under the desk, May 2026.** The driver went into a printed enclosure under the top, with
heatsinks on the H-bridges and a 24 V supply next to it.

<p>
  <img src="docs/images/driver-installed.jpg" width="40%" alt="Driver in its enclosure with four legs connected">
  <img src="docs/images/underside-wiring.jpg" width="58%" alt="Underside of the desk: supply, driver, cables">
</p>

**Firmware, July and November 2026.** July brought the synchronised motion control and the
calibration that the desk still uses (0.1.0). November added the redesigned panel, Wi-Fi, MQTT
and over-the-air updates (0.2.0).

<p align="center">
  <img src="docs/images/panel/settings-light.jpg" width="60%" alt="The redesigned panel UI on the desk">
</p>

## Planned changes

### Next driver board revision

Things we learned from V2.0, most of them patched on our board by hand:

- **DISABLE to a GPIO.** Route the DRV8873S DISABLE pins to the MCU instead of ground, so the
  mode bits latch without a bodge wire.
- **Room for a higher supply voltage.** A 5 V regulator with a wider input range, plus an
  input TVS diode rated for it, so the board can run from more than 24 V. The LED output
  then needs its own supply: a separate LED input terminal, bridged to the main input on a
  24 V system, or a footprint for an add-on step-down.
- **More 5 V headroom.** The MP2338 is a 3 A part, and the 5 V rail feeds the module (through
  the 3.3 V regulator), the panel over the HAT Bus, OUT2, the status LED and the sensors. The
  next revision should leave about 1 A spare for whatever people plug in, and make 3.3 V with
  a switching regulator instead of the AMS1117.
- **Power distribution to the H-bridges.** Leg 4, the farthest from the input, dropped into
  undervoltage on motor start until the firmware ramp was slowed down. More bulk capacitance
  and wider copper near each driver.
- **Cooling.** Moving up, each leg draws 2–3 A and the drivers get hot; ours needed stick-on
  heatsinks. More copper and thermal vias under the chips.
- **Fault lines.** nFAULT goes only to an LED on each driver. Route it to the MCU so a fault
  interrupts instead of waiting for the next SPI poll.
- **No solder jumpers for shared pins.** The accelerometer INT2 and one CTRL pin share lines
  with the radar connector and need solder bridges.
- **Isolate the encoder inputs.** Today the Hall signals from the leg cables go straight to
  ESP32-P4 pins. Optocouplers or digital isolators would keep motor noise and faults in the
  cable away from the MCU. Full isolation also needs an isolated supply for the sensors; ESD
  protection, series resistors and Schmitt-trigger buffers are the cheaper middle ground.

- **Toward production.** The Waveshare P4 + C6 module is fine for a prototype but not for a
  product. A production board would carry a bare ESP32-P4 with its crystal and an ESP32-C6
  module, either with a chip antenna placed at the board edge or a u.FL connector for an
  external one.

### Firmware

- Anti-collision that also works when moving down onto an obstacle, using the accelerometer
  and the current profile, validated on a test rig
- Test with Home Assistant
- Control-mode detection at boot, preset buttons on GPIOs, the I²C expander mode
- Desk control over USB: the HAT Bus protocol on the USB port, so a computer app can act as
  the panel
- A build option for desks with one to three legs, and a configurable leg order
- Presence radar (dim the panel, switch the light), CO₂, temperature and ambient light
- Light modes that follow presence and the time of day (they need the sensors above)
- Config export and import, and a firmware store on a home server for updates
- Measure motor temperatures and decide whether to cap the PWM duty in manual moves (see
  [legs.md](docs/legs.md#supply-voltage))

## Credits

V1 controller firmware by Mára ([@internax](https://github.com/internax)). V2 hardware,
firmware and the desk by [VASLO Technologies](https://github.com/Vaslo-Technologies). Built on
[ESP-IDF](https://github.com/espressif/esp-idf), [ESP-Hosted](https://github.com/espressif/esp-hosted)
and [LVGL](https://lvgl.io).

## License

YAW is open source. Use it, change it, build it and share it, also commercially, as long as
you keep the credit and share your changes under the same terms.

| What | Licence | File |
|---|---|---|
| Firmware and other code | [GNU GPL v3.0](https://www.gnu.org/licenses/gpl-3.0.html) | [LICENSE](LICENSE) |
| Hardware design (schematic) | [CERN-OHL-S v2](https://ohwr.org/cern_ohl_s_v2.txt) | [hat-driver-v2/LICENSE](hat-driver-v2/LICENSE) |
| Documentation and photos | [CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/) | [docs/LICENSE](docs/LICENSE) |

Copyright 2025–2026 Patrik Vasilčo, VASLO Technologies.

All three are "share-alike" licences: whoever distributes a modified version, as firmware, a
board or a document, has to publish their changes under the same licence and say that it is
based on YAW. Third-party parts (ESP-IDF, LVGL, fonts and others) keep their own licences, see
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

The names *YAW*, *HAT* and *VASLO* and the VASLO logo are not licensed. You can say that your
project is based on YAW, but please don't sell it or a modified version under these names.

If these terms don't fit what you want to do with YAW, write to
[development@vaslo.tech](mailto:development@vaslo.tech) and we'll find a way.

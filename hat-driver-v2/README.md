# HAT Driver V2.0

![HAT Driver V2.0 in its enclosure with the lid off: four legs, the panel cable and 24 V connected](../docs/images/driver-in-enclosure.jpg)

> **Prototype.** V2.0 is the board we built and run, with known errors that we patched by
> hand (see [Planned changes](../README.md#next-driver-board-revision)). The
> [schematic](hat-driver-v2-schematic.pdf) shows it as designed, not as patched.
> Don't order boards from it without reading that list. Board files, bill of materials and
> enclosure files are not published for V2; they come with V3. See [hardware/](hardware/).

The HAT Driver is the motor board of the YAW desk controller. It drives up to four brushed DC
motors with quadrature encoders, holds all the state of the desk, and connects to a control
panel or buttons over one RJ45 cable (the HAT Bus) and to the network over Wi-Fi.

- Connector pinouts, with wire colours for the RJ45: [docs/pinout.md](../docs/pinout.md)
- How the firmware moves the desk: [docs/firmware.md](../docs/firmware.md)
- Panel protocol: [hatbus_protocol.md](../shared/docs/hatbus_protocol.md),
  control options: [control_panel_types.md](docs/control_panel_types.md)
- MQTT, settings, console: [hat-mqtt.md](../shared/docs/hat-mqtt.md)

## What is on the board

| Part | Component | Used by the firmware |
|---|---|---|
| MCU | Waveshare module with ESP32-P4 and ESP32-C6 (Wi-Fi 6, BLE), linked by SDIO | yes (Wi-Fi; BLE not used) |
| Motor drivers | 4× TI [DRV8873S](https://www.ti.com/product/DRV8873) H-bridge, SPI variant | yes |
| Encoder inputs | 4× quadrature (A/B), straight to ESP32-P4 pulse counters | yes |
| Current sense | IPROPI current mirror of each driver, 511 Ω to the ADC | read and logged |
| Accelerometer | ST [LIS2DW12](https://www.st.com/resource/en/datasheet/lis2dw12.pdf), I²C `0x19` | not yet |
| LED output | 2 PWM channels, TC4427 gate driver + N-MOSFETs, for one tunable-white (warm/cold) strip or two single-colour strips, 24 V | yes, being tested ([wiring](../docs/pinout.md#light--cct-3-pin-35-mm)) |
| Status LED | WS2812B | yes |
| Expansion | 3× QWIIC (I²C), NET/RDR connector (UART, for a presence radar) | not yet |
| Power | 24 V in, MP2338 buck to 5 V, AMS1117 LDO to 3.3 V | |
| USB-C | ESP32-P4 native USB: flashing and console | yes |

## Power

One **24 V DC** input feeds the motor drivers, the LED output and OUT1 directly, and the 5 V
buck converter.

- **Maximum input: 24 V. Do not exceed it.** The input TVS diode (SMAJ24CA), the LED MOSFETs
  and the buck converter leave no room above that.
- Lower voltages down to 12 V work, with less motor speed and torque.
- Choose a supply for the worst case: all legs starting at once, plus the LED strip. Our legs
  draw 2–3 A each going up ([legs.md](../docs/legs.md)).
- USB-C powers the logic for flashing. It does not power the motors.

Outputs: 5 V to the panel over the HAT Bus, OUT1 (24 V) and OUT2 (5 V) terminals, 3.3 V on
the QWIIC connectors.

## Motor drivers (DRV8873S)

One H-bridge per leg, configured over a shared SPI bus with one chip-select each. They run in
**PH/EN mode**: the PH pin sets the direction and EN takes a 20 kHz PWM for the speed, so
each leg needs one PWM channel.

| Signal | DRV1 | DRV2 | DRV3 | DRV4 | Notes |
|---|---|---|---|---|---|
| nSCS | GPIO 10 | GPIO 28 | GPIO 33 | GPIO 41 | SPI chip select |
| EN / IN1 | GPIO 9 | GPIO 27 | GPIO 32 | GPIO 40 | PWM, speed |
| PH / IN2 | GPIO 8 | GPIO 26 | GPIO 31 | GPIO 39 | direction |
| IPROPI | GPIO 21 | GPIO 22 | GPIO 52 | GPIO 53 | current mirror → ADC |

| Shared signal | GPIO | Notes |
|---|---|---|
| SCLK | GPIO 42 | SPI clock |
| SDI (MOSI) | GPIO 43 | |
| SDO (MISO) | GPIO 44 | |
| nSLEEP | GPIO 47 | common sleep line |
| DISABLE | GPIO 34 | **hand rework, not in the schematic**, see below |

- **DISABLE rework.** The schematic ties the DISABLE pins to ground through 0 Ω resistors.
  The DRV8873S takes its operating mode only on a falling edge of DISABLE, so with the pin
  grounded the mode never latched and the motors didn't run. On our board the four 0 Ω
  resistors to ground (R1, R10, R11, R12) are removed, the four DISABLE pins are wired together
  to GPIO 34, and the firmware pulses them at start-up. Remove the resistors before adding the
  wire, or GPIO 34 drives straight into ground.
- **nFAULT** is not routed to the MCU. Each driver has a fault LED, and the firmware reads the
  fault bits over SPI.
- **Current limit.** The drivers chop the motor current at their ITRIP level, set to 5.4 A.
- **Position and stall detection use the encoders.** The measured current is logged; it is not
  used for detection yet.

What the firmware does on a driver fault (overheating, undervoltage, overcurrent) is described
in [firmware.md](../docs/firmware.md#protection).

## Encoders

Each motor connector carries the two encoder channels and the encoder supply (`HALL_VCC`,
5 V or 3.3 V, selected by the solder jumper HVCC). The channels go straight to ESP32-P4 pins.

| Channel | Leg 1 | Leg 2 | Leg 3 | Leg 4 |
|---|---|---|---|---|
| HALL_A | GPIO 20 | GPIO 13 | GPIO 49 | GPIO 48 |
| HALL_B | GPIO 11 | GPIO 12 | GPIO 51 | GPIO 50 |

## Other on-board signals

| Signal | GPIO | Notes |
|---|---|---|
| I²C SDA / SCL | GPIO 7 / GPIO 6 | accelerometer, QWIIC, CTRL pins 8 / 7 |
| Accelerometer INT1 | GPIO 29 | |
| Accelerometer INT2 | GPIO 30 | through a solder jumper, shared with the radar connector |
| LED channel 1 (cold white, or strip 1) | GPIO 46 | PWM to the gate driver, high = on |
| LED channel 2 (warm white, or strip 2) | GPIO 45 | PWM to the gate driver, high = on |
| Status LED | GPIO 2 | WS2812B data |

## Status LED

| Colour | Meaning |
|---|---|
| blue | booting |
| yellow | idle, calibration incomplete |
| green | idle, calibrated |
| cyan / magenta | moving up / down |
| orange | a leg stalled, release the button |
| **red, blinking** | resting or cooling down: duty-cycle budget used up, a motor driver too hot, or the supply sagged. Resumes by itself |
| **red, solid** | halted: overcurrent, recurring supply faults, a driver chip not answering, or a leg missing at boot. Power-cycle the board; the reason is on the panel, in the console `status` and in MQTT `diag.last_fault` |

## Firmware

The firmware is an ESP-IDF (v5.4) project in [`firmware/`](firmware/).

```sh
firmware/tools/build.sh      # or: idf.py build
firmware/tools/flash.sh      # or: idf.py -p <port> flash
firmware/tools/monitor.sh
```

The scripts were written for building on one machine and flashing from another: the flash
scripts fetch the build with rsync from the host named in `YAW_DEV_HOST`. The ESP32-P4 is
flashed over its native USB-C; there is no USB-UART bridge. The download button (DWNLD, on the
boot strapping pin GPIO 35) is needed only if the USB port doesn't enumerate.

`CTRL_VIA_HATBUS` in `firmware/main/main.cpp` selects between the smart panel (UART, the
default) and two plain push buttons on the same CTRL pins.

### Wi-Fi co-processor (ESP32-C6)

The C6 runs Espressif's ESP-Hosted `network_adapter` firmware. Its version must match the
ESP-Hosted version the P4 firmware is built with (same major.minor). If it doesn't, the boot
log shows `Version mismatch: Host [2.12.x] > Co-proc [...]` and Wi-Fi calls may time out.
Modules ship with an old C6 image that reports `0.0.0`.

Updating it needs no extra wiring. The P4 sends the image to the C6 over the SDIO link inside
the module:

1. `firmware/tools/build.sh`, then `firmware/tools/build_c6.sh`. This builds the C6 firmware
   from the ESP-Hosted sources pinned in this project into `firmware/build_c6/c6_fw.bin`.
2. With the driver on USB-C: `firmware/tools/flash_c6.sh`. It writes the image into the
   `storage` partition and resets the board.
3. At boot the driver checks the staged image (SHA-256, chip, version), blocks desk motion,
   updates the C6 and restarts. The panel shows "Updating desk controller".

Each image is tried once. If the C6 is still old afterwards, for example because its factory
firmware cannot be updated this way, the log says so and the C6 has to be flashed over its own
UART pads.

### Panel firmware through the driver

The panel can be flashed through the driver, with a cable only on the driver's USB-C: no
cable on the panel, no Wi-Fi, no MQTT.

1. Build the panel firmware (`hat-panel-v1/firmware/tools/build_fw.sh`).
2. With the driver on USB-C: `firmware/tools/flash_panel.sh`. It checks the image (an ESP-IDF
   application of the project `hat_panel`), writes it into the panel staging area of the
   driver's `storage` partition and resets the driver. Options: `--no-monitor`, `--port`,
   `--build-dir <dir>`, `--bin <file>`.
3. At boot the driver waits for the panel's `HELLO`, checks the image again, blocks desk
   motion and sends the image over the HAT Bus. The panel verifies it, restarts and confirms
   it, exactly as after an update over the network.

The image is meant for the panel that is connected at the boot right after the script ran. It
is discarded if no panel answers within 30 s, if the panel disconnects, if power is lost
during the transfer, or if the desk doesn't go idle within 2 minutes. It is sent at most once;
to try again, run the script again. The version policy of network updates doesn't apply here:
the same version or an older one is accepted.

### Flash layout

Every partition ends below 16 MB (`firmware/partitions.csv`). The module has 32 MB of flash,
but ESP-IDF addresses this chip with 24 bits, so anything above 16 MB wraps onto the
application.

## Credits

The V1 controller firmware was written by Mára ([@internax](https://github.com/internax)).
V2 hardware and firmware are a redesign by VASLO Technologies, building on what V1 taught us.

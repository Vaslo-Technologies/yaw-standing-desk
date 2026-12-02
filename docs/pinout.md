# Connector pinouts — HAT Driver V2.0

Every connector on the motor board, with the ESP32-P4 GPIO behind each pin. Taken from the
board file and checked against the pin table in
[`hat-driver-v2/firmware/main/main.cpp`](../hat-driver-v2/firmware/main/main.cpp).

> These are the pinouts of the prototype as designed. Some pins depend on solder jumpers,
> marked below. The board is not final; if something doesn't match what you measure on your
> board, trust the multimeter and open an issue.

<p align="center">
  <img src="images/driver-in-enclosure.jpg" width="60%" alt="HAT Driver V2.0 in its enclosure: four legs, RJ45 and power connected">
</p>

## CTRL / HAT Bus — RJ45

One patch cable to the control panel or to push buttons. The panel needs only GND, 5 V and the
two UART lines; the other pins are for buttons and future add-ons.

Colours are for a standard **T568B** cable (most patch cables). Each function sits on its own twisted pair: power and GND on pins 1–2, the UART on 4–5, I²C on 7–8, the spare lines on 3–6. A T568A cable swaps orange and
green.

| RJ45 pin | Wire colour (T568B) | Signal | ESP32-P4 | Function / notes |
|---|---|---|---|---|
| 1 | white-orange | GND | – | |
| 2 | orange | 5V0 | – | 5 V out to the panel |
| 3 | white-green | RTR | GPIO 23 | reserved, not used by the firmware; jumper RTR |
| 4 | blue | RX1 | GPIO 5 | HAT Bus UART, panel → driver; button DOWN in the button build |
| 5 | white-blue | TX1 | GPIO 4 | HAT Bus UART, driver → panel; button UP in the button build |
| 6 | green | SP1 | GPIO 3 | spare GPIO, via solder jumper SP1/TX2 (shared with NET/RDR) |
| 7 | white-brown | SCL | GPIO 6 | I²C clock, via solder jumper SCLX |
| 8 | brown | SDA | GPIO 7 | I²C data, via solder jumper SDAX |

UART 115200 8N1, protocol in [hatbus_protocol.md](../shared/docs/hatbus_protocol.md). TX and RX
are named from the driver's side: the driver transmits on pin 5 and receives on pin 4. With a
straight cable the panel does the opposite: its TX goes to pin 4 and its RX to pin 5. Pin
numbers 4 and 5 are taken from the schematic and the board file; on the board the UART is
GPIO 4 (TX) and GPIO 5 (RX), so check with a multimeter if you build your own cable or panel.

GPIO 4 and 5 are either the panel UART or two plain push buttons (active low), set by
`CTRL_VIA_HATBUS` in `main.cpp`. A panel and buttons can't share the connector.

## Legs 1–4 — Molex Micro-Fit 3.0, 2×3

The four motor connectors are identical. Pin numbers as in the board footprint; the photos show
the same thing from the board side and from the leg cable.

| Pin | Signal | Leg 1 | Leg 2 | Leg 3 | Leg 4 | Function / notes |
|---|---|---|---|---|---|---|
| 1 | HALL_B | GPIO 11 | GPIO 12 | GPIO 51 | GPIO 50 | encoder channel B |
| 2 | GND | – | – | – | – | |
| 3 | HALL_VCC | – | – | – | – | encoder supply, 5 V or 3.3 V by jumper HVCC |
| 4 | M_A | DRV1 OUT1 | DRV2 OUT1 | DRV3 OUT1 | DRV4 OUT1 | motor |
| 5 | M_B | DRV1 OUT2 | DRV2 OUT2 | DRV3 OUT2 | DRV4 OUT2 | motor |
| 6 | HALL_A | GPIO 20 | GPIO 13 | GPIO 49 | GPIO 48 | encoder channel A |

<p>
  <img src="images/driver-motor-connector-pinout.jpg" width="49%" alt="Board motor connector pinout">
  <img src="images/leg-connector-pinout.jpg" width="49%" alt="Leg cable connector pinout">
</p>

More about the legs: [legs.md](legs.md).

## Power

| Connector | Pin | Signal | Function / notes |
|---|---|---|---|
| INPUT (4-pin terminal) | 1, 2 | GND | |
| | 3, 4 | 24V | main supply, **24 V max** (TVS SMAJ24CA) |
| OUT1 (2-pin, 3.5 mm) | 1 | GND | |
| | 2 | 24V | straight from the input |
| OUT2 (2-pin, 3.5 mm) | 1 | GND | |
| | 2 | 5V0 | from the on-board buck converter |

## Light — CCT (3-pin, 3.5 mm)

Two dimmable outputs for **24 V** LED strips with a common positive: either one tunable-white
strip (warm and cold white) or two separate single-colour strips.

| Pin | Signal | ESP32-P4 | Function / notes |
|---|---|---|---|
| 1 | L2G | GPIO 45 | channel 2, switched negative (low-side MOSFET) |
| 2 | L1G | GPIO 46 | channel 1, switched negative (low-side MOSFET) |
| 3 | 24V | – | strip positive, straight from the 24 V input |

What to connect, by the setting `light_type`:

| `light_type` | Pin 1 | Pin 2 | Pin 3 |
|---|---|---|---|
| `cct`: one tunable-white strip | warm white − | cold white − | common + |
| `dual`: two single-colour strips | strip 2 − | strip 1 − | + of both strips |
| `none` (default) | – | – | – |

- The setting is `none` until you change it: Settings → Light on the panel, `config set
  light_type cct` (or `dual`) on the USB console, or the MQTT action `light_type`
  ([hat-mqtt.md](../shared/docs/hat-mqtt.md#light)). With `none` both outputs stay off.
- If warm and cold are the wrong way round on a tunable-white strip, you don't have to rewire:
  turn on *Swap warm and cool* in Settings → Light.
- **Voltage.** The strip gets the board's input voltage, so use 24 V strips with a 24 V
  supply. The outputs have no current limit and no fuse of their own.
- **Current.** The maximum current per channel is not confirmed yet (it depends on the
  MOSFETs fitted, which are still to be checked against their datasheet). Until it is, keep
  each channel at 1 A or less (about 24 W of strip) and check that the board stays cool at
  full brightness. Count the strip into the size of the power supply.
- **How it is driven.** PWM at 19.5 kHz with 12-bit resolution (4096 steps) through a TC4427
  gate driver (non-inverting: GPIO high = strip on) to two N-MOSFETs that switch the strip's
  negative side. Brightness follows a gamma 2.2 curve. On a tunable-white strip the two
  channels share the light, so the total stays the same across 2700–6500 K; at either end
  only one channel is on.
- After power-up or a restart the light is off. Brightness and colour temperature are
  remembered.

## NET/RDR — JST-SH 5-pin

For a presence radar or another UART module.

| Pin | Signal | ESP32-P4 | Function / notes |
|---|---|---|---|
| 1 | GND | – | |
| 2 | 5V0 | – | |
| 3 | RX2 | GPIO 30 | via solder jumper AI2/RX2 (shared with accelerometer INT2) |
| 4 | TX2 | GPIO 3 | via solder jumper SP1/TX2 (shared with RJ45 pin 6) |
| 5 | RTR | GPIO 23 | via solder jumper RTDT (shared with RJ45 pin 3) |

## QWIIC — JST-SH 4-pin (×3)

Two vertical and one side-entry connector, all on the same I²C bus as the on-board
accelerometer (LIS2DW12, address `0x19`).

| Pin | Signal | ESP32-P4 |
|---|---|---|
| 1 | GND | – |
| 2 | 3V3 | – |
| 3 | SDA | GPIO 7 |
| 4 | SCL | GPIO 6 |

## Other

| Connector | Pins | Function / notes |
|---|---|---|
| USB-C | – | ESP32-P4 native USB: flashing and console. Does not power the motors. |
| LED out (JST-XH 2-pin) | 1 = data, 2 = GND | data out of the status LED (WS2812B on GPIO 2), to chain more addressable LEDs. No 5 V on this connector. |
| Test pads, bottom | 5V, 3V3, GND, RX0, TX0, EN, DWNLD | UART and boot pins of the ESP32-P4 and, separately, the ESP32-C6 |
| Hand rework | DISABLE of all four DRV8873S → GPIO 34 | not in the schematic, see the [driver README](../hat-driver-v2/README.md#motor-drivers-drv8873s) |

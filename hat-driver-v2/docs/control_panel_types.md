# Control options

The HAT Driver has one connector for whatever controls the desk: the CTRL RJ45, also called
the HAT Bus. The same eight wires can serve three kinds of control. Only part of this is
implemented; the table says what works today and what is a design.

| | What is at the other end of the cable | State |
|---|---|---|
| **Mode A** | plain push buttons, no electronics | up / down works (build option); preset buttons designed |
| **Mode B** | an I²C port expander with buttons, optionally a small display | designed, not implemented |
| **Mode C** | a panel with its own microcontroller, talking UART | implemented, the default build |

In every mode the driver owns all the state: position, calibration, presets, limits, faults.
A control only sends requests and shows what the driver reports. That is why a panel can be
swapped or reset without the desk forgetting anything.

Network control (MQTT) is separate from this connector and works next to any of the modes,
see [hat-mqtt.md](../../shared/docs/hat-mqtt.md).

## How the pins are used

Connector pinout with wire colours: [pinout.md](../../docs/pinout.md#ctrl--hat-bus--rj45).

| RJ45 pin | Signal | GPIO | Mode A | Mode B | Mode C |
|---|---|---|---|---|---|
| 1 | GND | – | ground | ground | ground |
| 2 | 5V0 | – | – | supply for the expander board | supply for the panel |
| 3 | RTR | 23 | third button (designed) | interrupt from the expander | reserved |
| 4 | RX1 | 5 | button DOWN | spare output | UART, panel → driver |
| 5 | TX1 | 4 | button UP | spare output | UART, driver → panel |
| 6 | SP1 | 3 | fourth button (designed) | spare | unused |
| 7 | SCL | 6 | – | I²C clock | unused |
| 8 | SDA | 7 | – | I²C data | unused |

Pins 3, 6, 7 and 8 reach the connector through solder jumpers. Pins 3 and 6 share their GPIOs
with the radar connector, so extra buttons and a radar can exclude each other. The I²C bus on pins 7–8
is the same bus as the on-board accelerometer and the QWIIC connectors.

## Mode A: push buttons

Switches wired straight to the connector, each between its pin and GND. The driver uses its
internal pull-ups; a pressed button reads low.

**Today:** two buttons, UP on pin 5 (GPIO 4) and DOWN on pin 4 (GPIO 5). The desk moves while a button is held.
This is selected at build time with `CTRL_VIA_HATBUS 0` in `firmware/main/main.cpp`, and it
replaces the panel: pins 4 and 5 are either buttons or the UART, never both.

**Designed, not implemented:** variants with one or two extra buttons for two presets.

| Variant | Buttons | Presets |
|---|---|---|
| 2 buttons | UP, DOWN | none |
| 3 buttons | UP, DOWN, M | hold M and tap UP or DOWN to save; double-click UP or DOWN to recall |
| 4 buttons | UP, DOWN, M1, M2 | tap M1 or M2 to recall, hold to save |

For a long cable, put a 100 nF capacitor from each button pin to GND at the button end. It
filters contact bounce and noise picked up along the cable. It cannot sit on the driver board,
because the same pins carry the UART in Mode C.

## Mode B: buttons on an I²C expander

**Designed, not implemented.** A small board at the end of the cable carries a TCA9555 port
expander (not the TCA9535, which is the same chip without the internal pull-ups the buttons
rely on): up to 16 inputs for buttons or switches, each bound to an action (move, go to a
preset, save a preset). The expander's interrupt output goes to pin 3, so the driver reads the
inputs only when something changes. A small I²C display, for example an SSD1306 OLED showing
the height, can share the bus.

## Mode C: smart panel

A panel with its own microcontroller talks to the driver over UART on pins 4 and 5. This is
what the HAT Panel does. The protocol is documented in
[hatbus_protocol.md](../../shared/docs/hatbus_protocol.md), and any panel that speaks it works.

The cable is a straight patch cable, so the panel board crosses the UART itself: the panel's
TX goes to pin 4 (driver RX1) and its RX to pin 5 (driver TX1).

## Choosing the mode

Today the mode is fixed at build time (`CTRL_VIA_HATBUS`). The plan is to detect it at boot:
wait briefly for a panel's `HELLO` on the UART, then look for an expander on the I²C bus, and
fall back to plain buttons.

## Dead-man rule for held buttons

A manual move lasts only as long as the driver keeps being told that the button is held. With
plain buttons that is the pin level, read in every pass of the control loop. A smart panel
repeats its `MOVE` message every 100 ms, and the driver stops the desk after 300 ms without
one. A crashed panel, a pulled cable and a panel that lost power therefore all stop the desk.

A preset move doesn't need the button held, but it is not unsupervised either: it is aborted
by STOP, by a manual move, by a stall, and when the link to a connected panel drops.

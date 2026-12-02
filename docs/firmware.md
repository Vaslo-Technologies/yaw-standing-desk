# How the driver firmware works

The driver firmware (ESP-IDF, C++) lives in [`hat-driver-v2/firmware`](../hat-driver-v2/firmware).
This page explains how it moves the desk and what keeps it safe. The constants quoted here
are in `firmware/main/main.cpp`.

## Structure

One control loop runs the desk: a FreeRTOS task with a 10 ms period. Each pass reads the
encoders, the panel link and the driver faults, decides what the desk should be doing, and
sets the PWM for each leg. Motion profiles advance by the time that actually passed, so a
late pass (a flash write, a burst of logs) doesn't turn into a jerk.

Networking (Wi-Fi, MQTT, firmware updates, the serial console) runs in separate tasks in the
`hat_net` component. It talks to the control loop only through non-blocking hand-offs, so a
slow network never delays the motors.

| Component | Job |
|---|---|
| `hat_drv8873` | SPI configuration and fault readout of the DRV8873S H-bridges |
| `hat_motor` | direction and PWM per leg, with ramps |
| `hat_encoder` | quadrature decoding in the ESP32-P4 hardware pulse counters (PCNT) |
| `hat_ipropi` | motor current per leg from the IPROPI outputs |
| `hat_dimmer` | one PWM dimmer channel (gamma curve, non-blocking fades) |
| `hat_light` | the light output: tunable-white strip or two strips on two dimmer channels |
| `hat_net` | Wi-Fi via the ESP32-C6, setup portal, MQTT, OTA, console, remote logs |
| `main.cpp` | control loop, calibration, presets, limits, safety, HAT Bus link |

## Motion states

```mermaid
stateDiagram-v2
    Boot --> Idle: all legs came up
    Boot --> Halted: a leg failed bring-up
    Idle --> Manual: up/down held
    Manual --> Leveling: released
    Leveling --> Idle: legs level
    Idle --> Goto: preset (panel or MQTT)
    Goto --> Idle: arrived / stopped / aborted
    Manual --> Stalled: stall or no motion
    Stalled --> Idle: button released
    Idle --> FaultHold: driver fault
    Manual --> FaultHold: driver fault
    Goto --> FaultHold: driver fault
    FaultHold --> Idle: clean for 5 s (60 s after overheating)
    FaultHold --> Halted: overcurrent, or 3 supply faults in 30 min
    Idle --> Resting: duty-cycle budget used up
    Resting --> Idle: rested
    Idle --> UpdateLock: firmware update
    UpdateLock --> Idle: update done or failed
```

## Manual drive

While a direction is held, the slowest leg sets the pace and runs at full duty. Every other
leg gets its duty trimmed in proportion to how far it is ahead (0.5 % per count, never below
50 %). Within 400 counts (~22 mm) of a known limit the speed is capped in proportion to the
remaining distance, so the desk glides into its limits instead of stopping with a jerk. On
release, if the legs are more than 40 counts apart, the ones behind catch up before the desk
stops.

## Going to a preset

A trapezoidal motion profile (accelerate, cruise, decelerate, crawl near the target) moves one
virtual setpoint. Each leg follows that setpoint with its own PI loop plus a speed
feed-forward. Because every leg tracks the same moving plane, and not its neighbours, the top
stays level for the whole ride; the integral term absorbs uneven loading (one of our legs
carries about 40 % more than another). In practice the legs stay within about 5 counts
(0.3 mm) of each other. The move ends when every leg is within 12 counts (0.7 mm) of the
target.

## Calibration and height

The legs have no end switches. On first setup the user drives the desk to the bottom and to
the top. In this phase each leg runs to its own mechanical stop independently, the stall
detector notices, and that end is stored. From then on every height is counted from these
ends, and the anti-tilt rules apply: if one leg reaches a limit, the whole desk stops.

The position is saved to flash every 2 s while the desk moves and when it stops, so a power
cut doesn't lose it. At boot the legs are checked against each other; if they disagree by
more than 300 counts, the stored calibration is dropped and a new one is requested.

Counts become millimetres through the calibrated stroke. A tape-measure step (one or two
points) corrects the offset and the scale, so the panel shows the real height of the top.

## Protection

- **Dead-man link.** The panel repeats "button held" every 100 ms; after 300 ms without it the
  desk stops. A pulled cable or a frozen panel stops the desk.
- **Stall detection.** A leg driven at 50 % or more that moves fewer than 15 counts per 100 ms
  for 300 ms is stopped. The first 500 ms after a start are ignored because of start-up
  current.
- **Lag abort.** During a preset move, a leg more than 350 counts (~19 mm) behind the common
  setpoint stops the whole desk.
- **Obstacle vs end stop.** Once the ends are known, a stall more than ~5 mm from a known end
  is treated as an obstacle and never becomes the new end, so heights don't shift.
- **Soft limits.** Lowest and highest allowed height, enforced for every kind of control.
  They can be overridden only from the limits screen on the panel, one direction at a time.
- **No-motion guard.** Any leg driven at 15 % or more that hasn't moved for 1.5 s is cut. This
  is the last line against pushing a motor into a stop and overheating it.
- **H-bridge current limit.** The DRV8873S chops the current at 5.4 A per leg.
- **Driver faults.** Undervoltage stops the desk, which resumes after 5 s of clean readings.
  Overheating (the H-bridge's warning, before its thermal shutdown) stops it too, and it
  resumes after 60 s of clean readings. Overcurrent, or three supply faults within 30 minutes,
  halts the desk until it is power-cycled. A halted driver keeps talking to the panel and to
  MQTT, so the reason stays visible.
- **Duty cycle.** Desk legs are rated for 10 % duty: 2 minutes of motion, then rest. The
  firmware counts motor-on time in a leaky bucket that drains at one ninth of the rate it
  fills. With 2 minutes used up, no new move starts until about 9 minutes of rest have passed
  (then 1 minute of motion is available again). A move in progress may overrun by 20 s, so a
  preset move isn't cut just short of its target.
- **Interlocks.** The desk won't move during a firmware update, and won't start at all unless
  every leg comes up at boot.

What's missing is real anti-collision. These checks stop a leg that is blocked, but they
haven't been tuned or tested against real obstacles, and moving down onto something is the
case they don't catch. See [anti_collision.md](../hat-driver-v2/docs/anti_collision.md).

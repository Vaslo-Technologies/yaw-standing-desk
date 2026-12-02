# Anti-collision: detection design and test plan

> Status: design (November 2026). The firmware today has the basic obstruction checks listed
> below; the improved detection described here is not implemented yet. The current constants
> live in `firmware/main/main.cpp` (the `STALL_*` and `GOTO_LAG_*` constants).
>
> Goal: stop the desk when it hits a real hard object (a chair, a radiator thermostat head,
> the edge of a cabinet), including a gentle hit, before a significant part of the desk's
> weight rests on the object. Soft obstacles (a pillow) are not a goal.

## What the firmware does today

- Stall detection looks at the encoders only: three bad 100 ms windows in a row
  (`STALL_TRIP_MS = 300`) with fewer than `STALL_MIN_TICKS_PER_WIN = 15` ticks, and only at a
  duty of 50 % or more.
- `STALL_CURRENT_MA = 2800` is only logged.
- `STALL_GUARD_MS = 500`: for the first 500 ms after a command, detection is off. A hit right
  after the start is caught after ≥ 800 ms.
- During a preset move, a leg more than `GOTO_LAG_ABORT_TICKS` (≈ 19 mm) behind the common
  setpoint stops the whole desk.
- A user setting for the sensitivity (low / medium / high) is planned. How such levels map
  to real hits has not been validated.

## Why moving down is the hard case

When the top moves down and lands on an obstacle, the legs keep retracting and lift the frame
off the floor. **The encoders report normal motion**, so stall detection sees nothing. The
current going down is small (about 1 A per leg) because the weight of the top helps (measured:
2–3 A per leg up, about 1 A per leg down).

## Detection signals

| # | Signal | Direction | What to watch | Note |
|---|---|---|---|---|
| 1 | Load loss (IPROPI) | down | current **drops** below the learned profile for this height and direction | measure the size of the drop: running free vs. onto an obstacle |
| 2 | Tilt (LIS2DW12, gravity vector) | both | the top tilts while the encoders say it is level | strongest signal for one-sided obstacles |
| 3 | Impact (LIS2DW12, high-pass Z) | both | the jolt when the top lands | mask ~150 ms at start (motor kick) |
| 4 | Deviation from the plane (preset PI loop) | up | a leg lags the setpoint by more than N ticks although the PI loop adds duty | works during the start too, because the profile is known |
| 5 | Current rise / dI/dt | up | current above the learned profile | the base current going up is high, so use the relative change |

Tilt estimate: going down at ~720 ticks/s ÷ 18.5 ticks/mm ≈ 39 mm/s. With an obstacle under
the front edge of a 0.8 m deep top that is ~2.8 °/s, so a 0.3 ° threshold trips after
~110 ms and ~4 mm of travel. The top depth, accelerometer noise and frame flex still need to
be measured.

The accelerometer was brought up in a separate test build in May 2026 (streamed together with
the motor telemetry, tap detection through the INT1 interrupt). None of that is in the main
firmware yet.

## Starting just above an obstacle

- The start is symmetric (all legs at once), so the top does not tilt. **Don't mask tilt
  detection during the start.**
- Compare the current against a **learned start-up envelope** (per direction and height)
  instead of a blind `STALL_GUARD_MS`. If the top already rests on something, the current
  going down looks like running free from the very beginning, so don't move.
- Mask only the impact detector (~150 ms).
- Run the first ~20 mm slower (crawl). A hit then carries less energy and there is more time
  to react.

## Reaction

Stop all active legs at once (the coordinated stop already exists), brake actively and back
off 10–20 mm. Manufacturers back off 12–15 mm.

## Panel

Incident in November 2026: someone leaning on the panel started a move down onto a radiator
thermostat head. Proposed changes:

- ignore touches with a large contact area (a palm),
- require a deliberate hold of the button,
- after a collision stop, require a release and a new press.

## Test rig

- **Measured obstacle:** a 50–100 kg load cell with an ADC, with swappable heads:
  - a cheap thermostat head (consumable),
  - a block with 5 mm of rubber instead of a chair armrest,
  - a steel block as the worst case.
- **Mechanical fuse:** under the head, a spring of known stiffness with a hard stop, or a block
  of polystyrene that collapses at a known force. The force ceiling holds even if detection
  fails. Build it all on a plywood base on the floor.
- **Exact moment of contact:** two strips of copper foil on the head as a contact switch, wired
  to a free driver GPIO, in the same log as the other signals.
- **E-stop:** a mushroom button on the shared DISABLE line (GPIO34 → all four drivers Hi-Z),
  independent of the firmware logic. First tests at a lower speed and a lower ITRIP.

## Test matrix

- **Speed:** crawl → 50 % → full.
- **Stiffness:** soft spring → stiffer → real objects.
- **Obstacle position:** centre, front edge, back edge, corner.
- **Load:** empty top, then 20–30 kg (monitors, sandbags).
- **Start:** at rest on the obstacle, 2 mm above it, mid-travel at full speed.
- **False stops to avoid:**
  - leaning on the top while it moves,
  - a heavy box put on the moving desk,
  - walking or stomping on a wooden floor,
  - typing on a keyboard.

**Metrics per run:** latency contact → stop (ms), travel after contact (mm), peak force (N).
Manufacturers quote 50–70 N as a guideline
([Eureka](https://eurekaergonomic.com/blogs/eureka-ergonomic-blog/standing-desk-anti-collision-systems-explained)).
Set our own target after the first measurements.

## Logging (first implementation step)

At ≥ 500 Hz to CSV over USB:

- `t_ms`,
- IPROPI ×4,
- encoders ×4,
- duty ×4,
- accelerometer XYZ,
- obstacle contact,
- state-machine state.

These logs are used to learn the current profiles per height and direction and to set the
thresholds for the low / medium / high sensitivity levels.

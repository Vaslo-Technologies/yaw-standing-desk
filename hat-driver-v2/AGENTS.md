# AGENTS.md: HAT Driver

Rules for work in this folder. The repository-wide notes are in [../AGENTS.md](../AGENTS.md).

## This code moves a desk

`firmware/main/main.cpp` drives four motors under a table top that people sit and stand at. A
mistake can crush something or tear the frame apart. How the control loop works and every
protection with its constants: [../docs/firmware.md](../docs/firmware.md).

**Do not loosen any of these without saying so explicitly in the change description**, and
never as a side effect of another change:

- the dead-man rule for manual moves (button level, or `MOVE` every 100 ms with a 300 ms
  timeout) and the stop on panel link loss;
- soft limits and the mechanical range from calibration;
- stall, lag (leg synchronisation) and no-motion detection, and their thresholds;
- handling of DRV8873S faults (overcurrent, over-temperature, supply) and the halts that need a
  power-cycle;
- the duty-cycle budget (10 %);
- the update interlock (no motion during a firmware update, no update during motion);
- "no hold-to-move over MQTT".

Also:

- The control loop runs every 10 ms. Nothing slow (flash writes, network, logging bursts,
  blocking waits) may run in it. Network code lives in `components/hat_net` in its own tasks
  and talks to the loop through queues and snapshots.
- The motor PWM uses LEDC timer 0 and channels 0–3. Other PWM users take another timer and
  other channels: the light (`hat_light` on `hat_dimmer`) has timer 1 and channels 4–5. The
  light is called from the control loop but only computes two levels there; fades run in an
  `esp_timer` and flash writes in a low-priority task. Its logic has host tests
  (`make -C firmware/components/hat_light/test_host`, the same for `hat_dimmer`).
- `NUM_LEGS` is fixed at 4. Code paths for fewer legs are not tested.
- Secrets (Wi-Fi, MQTT, access point passwords) are write-only: never log, print or publish
  them.
- Pin assignments: `namespace pins` in `main.cpp`, the tables in [README.md](README.md) and
  [../docs/pinout.md](../docs/pinout.md). The schematic shows the board as designed; the README
  lists the hand rework.

## Testing

There is no hardware-in-the-loop test. A change is tested in this order:

1. It builds: `firmware/tools/build.sh`, and `firmware/tools/build_c6.sh` if the ESP-Hosted
   version changed.
2. Pure logic (curves, payload builders, parsers) gets a host test where the code allows it.
3. On the desk, by a person, with a hand on the supply switch: nothing under or on the desk
   that can be damaged, first move short and from mid-height, then both directions, STOP, a
   preset, both soft limits, and the case the change is about. Watch the console
   (`firmware/tools/monitor.sh`).

An assistant can't do step 3. Say clearly in the summary what was only compiled and what a
person still has to try on the desk.

## Protocol and MQTT

The HAT Bus wire format is `../shared/components/hatbus_proto/`; change it together with the
panel, the panel simulator's fake driver and `../shared/docs/hatbus_protocol.md`. MQTT topics,
keys and reject reasons are documented in `../shared/docs/hat-mqtt.md`; keep it in step.

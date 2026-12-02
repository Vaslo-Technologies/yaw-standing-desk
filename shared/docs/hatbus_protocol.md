# HAT Bus protocol v2

The UART command and status link between the HAT Driver (ESP32-P4) and the HAT Panel
(ESP32-S3). The single source of truth for the wire format is
`shared/components/hatbus_proto/include/hatbus_proto.h` in this repository. Both firmwares
compile that component directly (through `EXTRA_COMPONENT_DIRS`), so the two sides cannot
drift apart. This document describes the semantics.

## Physical layer

UART 115200 8N1 over the CTRL RJ45, 3.3 V logic. The cable is a standard straight patch cable
(pin 1 to pin 1). The RJ45 signal names (TX1/RX1) are from the driver's point of view, so the
panel has to cross them: the panel connects its UART TX to RJ45 pin 4 (the driver's RX1) and its
UART RX to pin 5 (the driver's TX1). All pins of the connector: [pinout.md](../../docs/pinout.md).

| RJ45 pin | Signal | Direction | Driver (ESP32-P4) | Our panel (ESP32-S3) |
|---|---|---|---|---|
| 1 | GND | | | |
| 2 | 5V0 | driver → panel | 5 V supply for the panel | |
| 3 | RTR | reserved | GPIO 23 | GPIO 2 (`HATBUS_PIN_RTR`) |
| 4 | RX1 | panel → driver | GPIO 5, UART RX | GPIO 40, UART TX (`HATBUS_PIN_TX`) |
| 5 | TX1 | driver → panel | GPIO 4, UART TX | GPIO 41, UART RX (`HATBUS_PIN_RX`) |

Note 1: on the driver side, GPIO4/5 are the same pins the push-button build reads. A smart
panel and plain buttons are therefore mutually exclusive in hardware (switch
`CTRL_VIA_HATBUS` in `hat-driver-v2/firmware/main/main.cpp`).
Note 2: on the panel side, GPIO 35/36/37 are not usable on the S3 N16R8 module (octal PSRAM),
which is why the UART sits on the JTAG pins 40/41.

## Frame

```
[SOF 0xAA][LEN u8][TYPE u8][SEQ u8][PAYLOAD ...][CRC16 lo][CRC16 hi]
```

CRC16-CCITT-FALSE over LEN..payload. Little-endian. No end-of-frame byte: the decoder
resynchronises on SOF and the CRC rejects garbage. Maximum payload 200 B (v1: 32 B).

The sender writes a frame in one go. After ≥ 20 ms of silence on the line, the receiver calls
`hatbus_decoder_idle()`, which drops any half-received frame and starts looking for SOF again.
Without it, a noise byte `0xAA` followed by a large LEN could swallow up to 206 B of traffic,
about 3 s of MOVE keepalives (confirmed by a host test).

## Versions

v2 (November 2026) adds to v1: payloads up to 200 B, firmware versions in `HELLO` /
`RSP_HELLO`, and messages for network, clock, pairing, light and panel firmware transfer.
v1 frames remain valid in v2. Not the other way round: a v1 decoder drops every frame with
LEN > 32, so a v2 driver and a v1 panel cannot talk (`RSP_HELLO` is 39 B). Flash both boards
to v2 together.

December 2026, still v2: `SET_LIGHT` / `EVT_LIGHT` grew (light type, second channel, field
mask) and `SET_LIGHT_TYPE` was added, see [Light](#light). The version number did not change:
an older panel's short `SET_LIGHT` still works, and an older driver answers the new messages
with `UNSUPPORTED`, which a newer panel shows as "no light".

## Messages

Panel → driver: `HELLO`, `MOVE{dir}`, `STOP`, `GOTO_PRESET{slot}`,
`SAVE_PRESET{slot,height,label}`, `DELETE_PRESET{slot}`,
`SET_LIMITS{min,max}`, `LIMITS_CONFIG{on}`, `BYPASS_GRANT{upper}`,
`CALIBRATE`, `GET_STATE`, `PING` (idle heartbeat, not acknowledged), and
`SET_REAL_HEIGHT{measured_mm}`.

- `CALIBRATE` forgets the travel ends, zeroes the encoders and returns the desk to the
  uncalibrated state. The user then drives the desk to both physical stops again. Presets
  and real-height points are kept.
- `SET_REAL_HEIGHT`: the user has measured the current height with a tape. The driver stores
  an (encoder, mm) reference point. One point corrects the offset; two points at different
  heights also correct the ticks→mm scale. Requires a full end-stop calibration and a
  stationary desk (otherwise NAK). A new point less than 500 ticks from an existing one
  replaces it (a correction of the same spot); otherwise the nearer of the two is replaced.
  After accepting a point the driver sends a full sync, because the mm envelope changed.
  Status flags: bit 5 = at least one point, bit 6 = both points (scale corrected).

Driver → panel: `RSP_HELLO{proto,fw,mech_min,mech_max}`,
`EVT_STATUS{height,motor_state,flags,leg_mask,fault_mask,fault_reason,cooldown_s}`
(`fault_reason` / `cooldown_s` since 2026-11; receivers accept the 6-byte v1 form, see
`hatbus_fault_reason_t` and [Faults](#faults)),
`EVT_LIMITS{min,max}`, `EVT_PRESET{slot,...}` (8× during a sync),
`EVT_LIMIT_HIT{which}` (one-shot event, not part of the status),
`RSP_ACK{cmd_type,cmd_seq,status}` (status ≠ 0 means NAK with an error code).

### New in v2

Panel → driver:

| Message | Payload | Response |
|---|---|---|
| `HELLO` | adds the panel's `fw_version[32]` (the short v1 form still works) | `RSP_HELLO` + full sync |
| `SET_LIGHT` | `{on, brightness %, cct_k, mode, type, on2, brightness2 %, modes, set}`, see [Light](#light) | `RSP_ACK` (`UNSUPPORTED` while the light type is none or for a mode the driver does not have, `BAD_ARG` for a brightness above 100), then `EVT_LIGHT` with the actual state |
| `LIGHT_PREFS` | bits `FADE`, `SWAP_CCT`, `ZERO_OFF` | `RSP_ACK`. The panel stores them and resends them after every connect; the driver applies them to the light |
| `PAIRING` | 1 = open the pairing access point, 0 = close it | `RSP_ACK`, then `EVT_PAIRING` |
| `OTA_ACK` | `{phase, status, next_offset}` | not acknowledged |
| `LOG` | one log line (text) | not acknowledged; only while enabled through `LOG_CTRL` |
| `WIFI_SCAN` (0x13) | empty | `RSP_ACK`, then `EVT_WIFI_SCAN` (paged) |
| `WIFI_JOIN` (0x14) | `{ssid[33], pass[65]}`, both NUL-terminated | `RSP_ACK` (`BAD_ARG` on a wrong length), then `EVT_WIFI_JOIN` |
| `SET_LIGHT_TYPE` (0x16) | `{type}`: 0 = none, 1 = cct, 2 = dual | `RSP_ACK` (`OK`; `BAD_ARG` for an unknown type; `UNSUPPORTED` from an older driver), then `EVT_LIGHT` with the new type once the setting is stored |
| `SET_NAME` (0x15) | `{name[33]}` NUL-terminated UTF-8, 0–32 bytes; `""` clears it | `RSP_ACK` (`OK`; `BAD_ARG` without NUL or invalid; `BUSY` when it can't be saved right now; `UNSUPPORTED` from an older driver), then `EVT_NET` with the new name |

Driver → panel:

| Message | Payload | When |
|---|---|---|
| `RSP_HELLO` | adds the driver's `fw_version[32]` | as before |
| `EVT_NET` | `{wifi, bt, mqtt, rssi, ip4[4], dev_id[16], name[33]}`; link 0 = unused, 1 = down, 2 = up; `ip4` 0.0.0.0 = no address; strings NUL-terminated. The short v1 form (`HATBUS_NET_V1_LEN` = 4 B, links and RSSI only) is still accepted | on change (including IP or name) and in the full sync |
| `EVT_CLOCK` | `{valid, hour, minute, day}` local time; `day` = days since 1970 | when the minute changes and in the full sync |
| `EVT_PAIRING` | `{active, QR text}` (variable length) | on change |
| `EVT_ENV` | `{valid, temp_c10, co2_ppm}` | once the driver has the sensors |
| `EVT_PRESENCE` | `{valid, present}` | once the driver has the radar |
| `EVT_LIGHT` | the same struct as `SET_LIGHT`, see [Light](#light) | after `SET_LIGHT`, when the light type changes and in the full sync |
| `EVT_OTA_STATUS` | `{device, state, progress}` | progress of an update of either board |
| `OTA_BEGIN` / `OTA_DATA` / `OTA_END` / `OTA_ABORT` | see below | panel firmware transfer |
| `LOG_CTRL` | 0 = off, otherwise the log level | turns panel logs on |
| `EVT_WIFI_SCAN` (0x4D) | `{status, page, pages, count, ap[≤5]}`, `ap = {ssid[33], rssi, auth}` (variable length) | after `WIFI_SCAN` |
| `EVT_WIFI_JOIN` (0x4E) | `{state, reason, ssid[33]}` | during a join and in the full sync |

When the link drops, the panel hides the clock, the network icons, pairing and the light
controls: the driver is their source, and without it they are stale.

### Light

The driver has two PWM outputs. What is wired to them is the driver's setting `light_type`
(the panel changes it with `SET_LIGHT_TYPE`):

| `type` | Meaning | Fields that exist |
|---|---|---|
| 0 none | nothing connected; the panel hides the light | none |
| 1 cct | one tunable-white strip: channel 1 cold, channel 2 warm | `on`, `brightness`, `cct_k` |
| 2 dual | two separate single-colour strips | `on`, `brightness` (channel 1), `on2`, `brightness2` (channel 2) |

`EVT_LIGHT` and `SET_LIGHT` share one struct (10 B, added to in December 2026: everything
after `mode`):

| Field | `EVT_LIGHT` (driver → panel) | `SET_LIGHT` (panel → driver) |
|---|---|---|
| `on` (u8) | cct: the light; dual: channel 1 | applied when `set` has `ON` |
| `brightness` (u8) | 1–100 % | applied with `BRIGHTNESS`; 0 = off or dimmest, by `LIGHT_PREFS` `ZERO_OFF` |
| `cct_k` (u16) | 2700–6500 K | applied with `CCT`, clamped to the range |
| `mode` (u8) | 0 manual, 1 presence, 2 circadian | applied with `MODE` |
| `type` (u8) | the light type | ignored |
| `on2`, `brightness2` (u8) | dual: channel 2 | applied with `ON2`, `BRIGHTNESS2` |
| `modes` (u8) | bit n = mode n is available (today only bit 0, manual) | ignored |
| `set` (u8) | 0 | which fields to apply: bit 0 `ON`, 1 `BRIGHTNESS`, 2 `CCT`, 3 `MODE`, 4 `ON2`, 5 `BRIGHTNESS2` |

- `SET_LIGHT` changes only the fields named in `set`, so two controls (or the panel and MQTT)
  never overwrite each other's values. Fields the light type does not have are ignored. The
  bulb button with two strips sends `ON | ON2`.
- The driver still accepts the 5 B form `{on, brightness, cct_k, mode}` of an older panel: all
  four fields apply, and with type dual `on` and `brightness` go to both channels. Such a panel
  reads the first 5 bytes of the longer `EVT_LIGHT`, which keep their old meaning.
- A panel that never gets an `EVT_LIGHT` (an older driver answers `SET_LIGHT` with
  `UNSUPPORTED` and never sends one) treats the light as type none.
- Changing the type switches the light off; the driver then sends `EVT_LIGHT` with the new
  type. After a restart the light is off and keeps its last brightness and colour
  temperature.
- The light does not depend on motion: `SET_LIGHT` is accepted during a fault, a halt, the
  duty-cycle rest and a firmware update.

### Device identity (name, id, IP)

The device id is `hat-` followed by the last 3 bytes of the MAC in lowercase hex
(`hat-3fa2c1`). It never changes and is also the DHCP hostname and mDNS name
(`hat-3fa2c1.local`). The human-readable name is a separate setting, `name` (up to 32
characters; empty shows the id). The driver sends the id, the name and the current IPv4
address in `EVT_NET`. The panel shows them under Settings → Network and changes the name with
`SET_NAME`. The driver stores the new name and sends a fresh `EVT_NET`.

### Wi-Fi from the display

The second way to connect, next to pairing with a phone (QR code). The panel asks for a list
of networks, the user picks one and types the password on the display.

1. `WIFI_SCAN`: the driver scans all channels through the C6 (2–4 s). It skips hidden
   networks, lists each SSID once (strongest access point) and sends at most the 15
   strongest, strongest first. The result goes out in pages of 5 networks (`page`
   0..`pages`−1; page 0 starts a new result; `pages = 0` means nothing found).
   `status = FAILED` when a scan isn't possible (the C6 isn't running, a join is in
   progress). A scan closes an open pairing access point. A running attempt to reconnect to
   the old network is paused for the scan and resumed afterwards; a working connection stays
   up. `auth`: 0 open, 1 password (WPA/WPA2/WPA3 personal), 2 enterprise (can't be joined
   from the panel).
2. `WIFI_JOIN{ssid, pass}`: the driver tries the new credentials and reports
   `EVT_WIFI_JOIN`: `CONNECTING`, then `OK` (got an IP address; credentials are saved in the
   driver's NVS) or `FAILED` with the reason `PASSWORD`, `NOT_FOUND`, `TIMEOUT` or `OTHER`.
   On failure the driver saves nothing and returns to the previous network.
3. In the full sync the driver sends `EVT_WIFI_JOIN` with the last state; after boot that is
   `IDLE` with the SSID of the saved network (`""` = none).

The password travels only in `WIFI_JOIN` and is never logged or sent back. The panel doesn't
store it and clears its copy after sending; the driver keeps it only in NVS. If the link
drops, the panel ends an unfinished scan or join as failed. The panel itself waits at most
20 s for the network list and 60 s for the join result.

### Panel firmware transfer

The panel firmware does not use the ESP32-S3's radio. The driver downloads the image, verifies it and sends it over the bus:

1. `OTA_BEGIN{size, sha256, version}`: the panel opens its inactive slot and answers
   `OTA_ACK{BEGIN, OK, next_offset}`. A repeated `BEGIN` with the same size and SHA doesn't
   restart the transfer; it only returns `next_offset` (resume after an interruption).
2. `OTA_DATA{offset, data ≤ 192 B}`: the panel writes only the block that continues the
   image (`offset == next_offset`) and always answers `OTA_ACK` with `next_offset`. An
   out-of-order block is not an error; the driver continues from `next_offset`. The driver
   may send a few blocks ahead; without an ACK within `HATBUS_OTA_ACK_TIMEOUT_MS` (1 s) it
   resends from the last confirmed offset.
3. `OTA_END`: the panel compares the SHA-256 of the received data, has the image checked
   (`esp_ota_end`), switches the boot slot, answers `OK` and restarts 0.8 s later. Errors:
   `SHORT` (data missing, the transfer stays open), `SHA`, `IMAGE`, `FLASH`, `BAD_SIZE`,
   `BAD_STATE`.
4. The new image boots as "pending verify". The panel confirms it once the driver answers its
   `HELLO`. If the driver doesn't answer within 90 s, the panel rolls back to the previous
   image. The driver recognises success by the `fw_version` in the new `HELLO`.

The panel drops a transfer that has been silent for 15 s. While either board is updating,
the driver refuses motion and the panel shows the progress full screen.

## Key rules

1. **MOVE dead-man (safety).** A manual MOVE is valid only for `HATBUS_MOVE_DEADMAN_MS`
   (300 ms). While the control is held, the panel repeats it every
   `HATBUS_MOVE_KEEPALIVE_MS` (100 ms). A crashed panel or a pulled cable is an immediate
   "button released" on the driver.
2. **Handshake.** The panel sends `HELLO` every second until it receives `RSP_HELLO`. The
   driver answers `HELLO` / `GET_STATE` with a full sync (`RSP_HELLO` + `EVT_LIMITS` +
   8× `EVT_PRESET` + `EVT_STATUS`). This repeats after every reconnect of either side.
3. **Status cadence.** 100 ms while moving, a 500 ms heartbeat at rest; a change of
   `motor_state` goes out immediately. The panel reports a disconnect after
   `HATBUS_LINK_TIMEOUT_MS` (1.5 s) without a frame.
   **The other direction:** at rest the panel sends `PING` every `HATBUS_PANEL_PING_MS`
   (500 ms). Without it the driver would see a quiet panel as disconnected and abort a
   running preset move. (Found in the first field test on 2026-07-07; while a button is
   held, the MOVE keepalives act as the heartbeat, so it only showed up with presets.)
4. **The driver is authoritative** for presets, limits and height. The panel only mirrors
   them (`ui_state`); a local update is just an optimistic echo.
5. **GOTO_PRESET** requires a full calibration (`ERR_NOT_CALIBRATED`), a valid slot and a
   height inside the soft limits (`ERR_OUT_OF_LIMITS`: refused, not clamped). Aborted by a
   manual MOVE, STOP, a stall, a stuck leg, a 30 s timeout, or loss of the link.
6. **Limits session.** `LIMITS_CONFIG{1}` opens a session (bypass flags are cleared).
   `BYPASS_GRANT` is valid only inside the session and per direction. The session ends with
   `LIMITS_CONFIG{0}` or when the link drops. When the desk stops at a mm limit during the
   session, the driver sends `EVT_LIMIT_HIT`. A rejected `SET_LIMITS` (outside the envelope)
   is NAKed **and immediately followed by a corrective `EVT_LIMITS`** with the valid values:
   the panel edits locally (Save button) and the echo is the only truth on the display.
7. **Envelope re-sync.** Finishing a calibration, `CALIBRATE` and `SET_REAL_HEIGHT` all change
   the mm envelope, so the driver sends a full sync on its own (an unsolicited `RSP_HELLO`
   with the new mech_min/max + `EVT_LIMITS` + presets + status). After a calibration
   finishes, the soft limits **default to the full calibrated envelope** (and are saved to
   NVS).
8. **Height in mm.** The driver maps encoder ticks to mm using the calibrated stroke and
   `desk::MECH_MIN/MAX_MM` (620–1270 mm; adjust for the real installation). Without a
   calibration it reports 0 mm and the flags lack `CALIBRATED`.

## Faults

In `EVT_STATUS`, `fault_mask` names the legs involved, `fault_reason` says why the desk refuses
to move and `cooldown_s` how long that will probably last. `DUTY_REST` (duty-cycle budget:
2 minutes of motion, then a rest), `OVERHEAT` (OTW / TSD) and `SUPPLY` (UVLO / CPUV) clear by
themselves. Codes from `HATBUS_FAULT_FIRST_HALT` on are halts: the outputs stay off until a
power-cycle, but the driver keeps the link up (a status every second with `motor_state`
FAULT), so the panel can show the reason. Motion commands are refused with `ERR_FAULT` while
any reason is set.

## Preset slots

Slots are numbered 0–7 on the bus. The MQTT interface numbers the same slots 1–8.

## ACK status codes

`OK=0, BAD_SLOT, EMPTY_SLOT, NOT_CALIBRATED, OUT_OF_LIMITS, BUSY, UNSUPPORTED, FAULT,
BAD_ARG`: see `hatbus_status_code_t`.

## Open points

- Multi-frame transfers for config export / import (the panel firmware transfer already has
  acknowledged block transfer and can serve as a template).
- `EVT_STATUS` doesn't say which end stop has already been captured during calibration, so
  the setup guide just waits for `CALIBRATED`.
- `CALIBRATE` as autonomous homing (the desk finding its ends without the user driving it).
- The slot 0 > slot 1 invariant (for button panels) isn't enforced in `SAVE_PRESET` yet.

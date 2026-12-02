# MQTT interface

The HAT Driver (ESP32-P4, with the ESP32-C6 as its Wi-Fi co-processor) is the only part of the
desk on the network. The panel's ESP32-S3 has Wi-Fi and Bluetooth, but the panel firmware does not
use them: what the panel shows about the network, and its firmware updates, go through the driver
over HAT Bus.

> **Status.** Implemented in the `hat_net` component and still being tested. Home Assistant
> discovery is implemented but has not been tried against a real Home Assistant yet.

The topic layout follows the pattern Zigbee2MQTT uses (one retained state topic per device,
`/set`, `/get`, availability), so tools that know that pattern can read the desk without a
custom integration. MQTT is optional: the desk works the same without a broker.

## Identity

| | Value | Example |
|---|---|---|
| `{site}` | setting `site`, 2–8 characters `a-z0-9`; the topic prefix. MQTT itself allows much longer topic levels; the short limit is our own naming convention, so that topics stay short and the prefix works as a simple boundary for broker access rules | `home` |
| `{id}` | `hat-` + last 3 bytes of the base MAC, lowercase hex; never changes | `hat-3fa2c1` |
| MQTT client id, DHCP hostname, mDNS | `{id}` | `hat-3fa2c1.local` |
| `meta.name` | setting `name`, empty = `{id}` | `Office desk` |
| `meta.model` / `vendor` / `hw` | `HAT` / `VASLO` / `driver-v2.0` | |
| `meta.fw` | driver release version (semver, `version.txt`) | `0.2.0` |
| `meta.fw_build` / `diag.fw_build` | git short hash of the build, `-dirty` with local changes | `c70c5f1-dirty` |

## Topics

| Topic | Direction | QoS / retained | Payload |
|---|---|---|---|
| `{site}/{id}` | device → | 1 / yes | state, one flat JSON object ([State](#state)) |
| `{site}/{id}/set` | → device | 1 / no | an action ([Actions](#actions)) or light keys ([Light](#light)) |
| `{site}/{id}/get` | → device | 1 / no | `{"height": ""}`: asks for the state to be published again |
| `{site}/{id}/availability` | device → | 1 / yes | `{"state": "online"}` or `{"state": "offline"}` (set as last will) |
| `{site}/{id}/meta` | device → | 1 / yes | device description: name, model, firmware, list of state keys and actions |
| `{site}/{id}/diag` | device → | 0 / yes | health telemetry, every 60 s ([Diag](#diag)) |
| `{site}/{id}/event` | device → | 1 / no | one-shot events: rejects, update progress |
| `{site}/{id}/x/log` | device → | 0 / no | one log line, plain text (off by default) |
| `homeassistant/device/{id}/config` | device → | 1 / yes | Home Assistant device discovery, when enabled |

General rules:

- **State is a full snapshot.** Every state message carries every key. A value the device does
  not know yet is `null`, never left out.
- **A command is a request.** A `set` message is applied whole or not at all. Accepted: the next
  state message follows. Refused: nothing changes and an event
  `{"type": "reject", "req": "…", "reason": "…"}` is published.
- **`req`** is an optional client id (a string of up to 8 characters) in a `set` message. The
  device copies the last processed `req` into its next state message, so a client can tell its
  own confirmation from a change made by someone else.
- `meta` describes the state keys in the Zigbee2MQTT "exposes" format (type, unit, access).
  Every state key of the desk is read-only (access 1), except the light keys (access 3:
  published and settable).
- Remote logs on `x/log` are off after every boot; `action: "log_level"` turns them on. After
  a crash, a one-line summary is published there once even with logs off.

## State

Topic `{site}/{id}`, retained.

| Key | Type | Unit / values | Notes |
|---|---|---|---|
| `height` | number | mm | height of the desk top (real-height corrected); `null` while uncalibrated |
| `moving` | boolean | | any motion: manual, preset, calibration |
| `motion` | enum | `idle`, `up`, `down`, `calibrating`, `fault` | |
| `calibrated` | boolean | | |
| `limit_min`, `limit_max` | number | mm | soft limits |
| `presets` | list | `[{"slot": 1, "name": "Stand", "height": 1100}, …]` | only stored slots; `slot` is 1–8 (HAT Bus numbers the same slots 0–7) |
| `fault` | boolean | | a motor driver reports a fault |
| `fault_reason` | enum | `none`, `duty_rest`, `overheat`, `supply`, `overcurrent`, `recurring`, `chip_lost`, `legs_missing` | why motion is refused. `duty_rest`, `overheat` and `supply` clear by themselves; the rest are halts that need a power-cycle |
| `cooldown` | number | s | estimated wait until motion is allowed again (`duty_rest`, `overheat`), rounded up to 15 s; `0` = none or unknown |

The state is published on every change, at most once every 500 ms while the desk moves (the
last height always goes out when it stops), and every 5 minutes as a heartbeat.

With a light connected the state also carries the light keys, see [Light](#light).

## Light

The driver has two dimmable LED outputs. The setting `light_type` says what is connected, and
the state keys follow it (key names and value ranges as in Zigbee2MQTT):

| `light_type` | State keys | |
|---|---|---|
| `none` (default) | none | no light keys in the state, in `meta` or in Home Assistant |
| `cct` | `light`, `brightness`, `color_temp` | one tunable-white strip |
| `dual` | `light_l1`, `brightness_l1`, `light_l2`, `brightness_l2` | two separate strips (endpoints `l1`, `l2`) |

| Key | Type | Values | Notes |
|---|---|---|---|
| `light`, `light_l1`, `light_l2` | string | `"ON"`, `"OFF"` | `set` also takes `"TOGGLE"` |
| `brightness`, `brightness_l1`, `brightness_l2` | number | 0–254 | the last brightness, also while the light is off. The driver works in whole percent, so a value read back can differ by 1–2 from the one sent |
| `color_temp` | number | 153–370 mired | 6500 K–2700 K (K = 1 000 000 / mired). The two ends are exact; values outside are clamped |

To control the light, publish the keys to `{site}/{id}/set` (no `action`):

```json
{"light": "ON", "brightness": 128, "color_temp": 250, "req": "a1"}
{"light": "OFF"}
{"light_l1": "ON", "brightness_l1": 254, "light_l2": "OFF"}
```

- Only the keys you send change. A `brightness` above 0 without an on/off key also switches
  that light on. `brightness` 0 switches it off, or holds the dimmest level, depending on the
  panel setting "Slider at 0 %".
- A message is applied whole or not at all. Reject reasons: `unknown_key` (a light key that
  the current `light_type` does not have, including every light key with `none`),
  `invalid_args` (a value of the wrong type or out of range), `busy`, `timeout`.
- The light goes through the same path as the panel's controls and does not depend on desk
  motion: it also works during a fault, the duty-cycle rest and a firmware update.
- After a restart the light is off; brightness and colour temperature are kept.
- Changing `light_type` (action `light_type`, the panel, or `config set light_type …` on the
  console) switches the light off, and `meta` and the Home Assistant discovery are published
  again with the new keys. `diag` carries the current `light_type`.

Example state with `light_type` = `cct` (other keys left out):

```json
{"height": 780, "moving": false, "light": "ON", "brightness": 178, "color_temp": 250}
```

## Actions

Topic `{site}/{id}/set`, for example `{"action": "goto_preset", "preset": 2, "req": "a1"}`.

| Action | Arguments | Effect |
|---|---|---|
| `goto_preset` | `preset` 1–8 | drive to a stored preset |
| `stop` | none | stop any motion |
| `reboot` | none | restart the driver |
| `portal` | none | open the Wi-Fi setup access point for 15 minutes; refused while the access point still has its default password |
| `ota` | `url`, `sha256`, optional `version`, `force`, `target` | firmware update ([below](#firmware-updates)) |
| `log_level` | `level`: `off`, `error`, `warn`, `info`, `debug` | remote logs on `x/log` |
| `light_type` | `type`: `none`, `cct`, `dual` | what is connected to the light outputs ([Light](#light)); stored as the setting `light_type`, the light goes off |

Motion commands go through the same path as the panel's buttons, so every safety rule (limits,
faults, update interlock) is the same. Motion over MQTT is not refused because no panel is
connected. As with a preset started from the panel, a running preset move is stopped when a
*connected* panel's link drops mid-ride; with no panel connected at all it runs to the end.

There is no "hold to move" over MQTT. Manual up/down needs a dead-man signal every 100 ms
(see the [HAT Bus protocol](hatbus_protocol.md#key-rules)), which a broker cannot guarantee.

Reject reasons:

- `portal`: `default_ap_pass` (the setup access point still has the default password;
  open it from the panel or the USB console and set a new one first).
- `goto_preset`: `empty_slot`, `not_calibrated`, `busy` (a button is held, an update is
  running, or more than 4 motion commands are waiting), `fault`, `out_of_limits`,
  `bad_preset`, `timeout` (no answer from the control loop within 3 s).
- any `set`: `invalid_json`, `invalid_req`, `empty_set`, `unknown_action`, `unknown_key`,
  `read_only` (a state key was sent), `invalid_args`, `unsupported`, `bad_level`.

## Firmware updates

`{"action": "ota", "url": "http://host:8000/hat_driver.bin", "sha256": "<64 hex>", "version": "0.2.1"}`

- `url` is http or https. `sha256` is the hash of the `.bin` file and is required.
- `version` is optional. When given, it must match the version inside the image.
- `target` is `"driver"` (default) or `"panel"`. A panel image is downloaded by the driver,
  checked, and relayed to the panel over HAT Bus; the panel verifies it and restarts.
- **Version policy.** Versions are `X.Y.Z`. The same version, an older version, a version that
  rolled back before, and an unknown version are refused; `"force": true` overrides that.
- **Checks before anything is written.** The image must be an ESP-IDF application of the right
  project (`hat_driver` or `hat_panel`), so the two cannot be mixed up.
- **Motion interlock.** The desk must be idle. While an update runs, held buttons and preset
  moves are refused; if the desk does not go idle within 2 minutes the update fails with `busy`.
- **Progress** arrives on `/event`:
  `{"type": "ota", "target": "driver", "phase": "download", "pct": 40, "version": "0.2.1"}`,
  with `phase` one of `download`, `verify`, `reboot`, `failed` (with `reason`), `rolled_back`.
- **Confirmation and rollback.** A new driver image confirms itself after a healthy start: the
  motor control loop has run for 60 s without a fault halt and, when MQTT is configured, the
  broker has been reached. An image that is not confirmed within 180 s is rolled back as soon
  as the desk is idle, never during a move. A panel image is confirmed when the driver answers
  its first `HELLO`; otherwise the panel rolls back after 90 s.
- A panel image can also be loaded over the driver's USB with `tools/flash_panel.sh` (see the
  [driver README](../../hat-driver-v2/README.md#panel-firmware-through-the-driver)). Its
  events carry `"source": "usb"`.

Reject reasons for `ota`: `busy`, `unconfirmed_image`, `bad_url`, `bad_sha256`, `bad_version`,
`bad_target`, `invalid_args`, `same_version`, `downgrade`, `rolled_back_version`,
`unknown_version`, `panel_not_connected`.

## Diag

Topic `{site}/{id}/diag`, retained, every 60 s: `uptime`, `heap`, `min_heap`, `reset` (reason
of the last reset), `ip`, `rssi`, `wifi`, `ssid`, `fw`, `fw_build`, `fw_elf`, `boot_count`,
`ts`, and after a crash the crash details.

Desk-specific keys:

| Key | Meaning |
|---|---|
| `panel` | `connected` / `disconnected` |
| `panel_fw` | firmware version the panel reported |
| `coproc_fw` | ESP-Hosted version running on the ESP32-C6 |
| `hatbus_crc_errors` | frames dropped on the panel link |
| `ota`, `ota_bad`, `ota_pct` | last driver update: `ok`, `verifying`, `rolled_back`, `failed:<reason>`; the version that rolled back; progress |
| `panel_ota`, `panel_ota_bad` | the same for the panel |
| `ota_unconfirmed` | `true` while a fresh image has not confirmed itself yet |
| `last_fault` | the last recorded fault, kept across the power-cycle a halt needs |

`last_fault` looks like `{"reason": "overheat", "legs": [3], "detail": "L3: OTW", "boot": 42,
"uptime": 1830, "ts": 1764412345}`. `reason` uses the `fault_reason` values (never
`duty_rest`, which is normal operation), `boot` is the `boot_count` of the boot the fault
happened in, and `ts` is present only when the clock was synced.

## Home Assistant

With discovery enabled (setting `ha_disc`), the driver announces one device with:

- sensors `height`, `motion`, `limit_min`, `limit_max`,
- binary sensors `moving`, `calibrated`, `fault`,
- buttons `stop` and `reboot`,
- diagnostic sensors `rssi`, `ip`, `uptime` (and `heap`, `reset`, `boot_count`, disabled by
  default).

With a light connected there is also:

- `light_type` = `cct`: one light entity "Light" with brightness and colour temperature,
- `light_type` = `dual`: two light entities "Light 1" and "Light 2" with brightness.

They are MQTT lights with the template schema on the shared state and `set` topics. When
`light_type` changes, the entities of the other kind are announced with an empty
configuration, which removes them from Home Assistant.

Presets are not announced as entities. To drive to a preset from Home Assistant, publish the
`goto_preset` action to `{site}/{id}/set` from an automation or a script.

## Settings

Stored in the driver (NVS namespace `hat_net`). They can be set from the setup page of the
Wi-Fi access point, from the USB console, and (name, Wi-Fi and light type only) from the
panel.

| Key | Meaning |
|---|---|
| `name` | human-readable name of the desk |
| `site` | topic prefix |
| `tz`, `ntp` | time zone (POSIX TZ string), fallback NTP server |
| `wifi_ssid`, `wifi_pass`, `wifi_cc` | Wi-Fi network, password, country code |
| `wifi_noip_h` | restart after this many hours without an IP address (0 = never) |
| `mqtt_uri`, `mqtt_user`, `mqtt_pass` | broker (empty = MQTT off) and its credentials |
| `ha_disc` | Home Assistant discovery on/off |
| `light_type` | what is connected to the light outputs: `none` (default), `cct` (one tunable-white strip: cold white on channel 1, warm white on channel 2) or `dual` (two separate strips). Not on the setup page; set it from the panel (Settings → Light), the console (`config set light_type cct`) or MQTT (action `light_type`). Changing it switches the light off. Wiring: [pinout.md](../../docs/pinout.md#light--cct-3-pin-35-mm) |
| `ap_pass` | password of the setup access point. The default is `yaw-setup`. The access point opens only on a desk that has no Wi-Fi configured yet, or on request, and closes after 15 minutes. The setup page asks for a new access point password on the first save and does not accept the default as the new one |

Passwords are write-only: they are never printed, published or sent back to the setup page.

## Console

The driver's USB port (ESP32-P4 USB-Serial-JTAG) has a text console with the prompt `{id}> `.
Commands: `help`, `status`, `config list|schema|get|set|reset`, `factory yes`, `reboot`,
`wifi scan`, `ping`, `portal`, `portal close`, `ota <url> <sha256> [force] [panel]`.
`status` also prints `light_type` and, with a light connected, its state.
Output is `key=value` lines, so it is easy to script. Anyone with physical access to the USB
port has full control; there is no login.

// hat_net internals — shared between the component's modules only.
#pragma once

#include <cstddef>
#include <cstdint>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "esp_err.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "hat_net.hpp"
#include "hat_net_config.hpp"
#include "net_ota_logic.hpp"
#include "net_mqtt_payload.hpp"

struct cJSON;

namespace hat::net {

// All hat_net tasks run on CPU1 — CPU0 belongs to the motor control loop.
constexpr int NET_CORE = 1;

inline int64_t now_ms() { return esp_timer_get_time() / 1000; }

// ---- Net task wake-up bits (set from event handlers / other tasks) ----
enum : EventBits_t {
    EV_STA_CONNECTED    = BIT0,
    EV_STA_DISCONNECTED = BIT1,
    EV_GOT_IP           = BIT2,
    EV_LOST_IP          = BIT3,
    EV_SNTP_SYNC        = BIT4,
    EV_MQTT_UP          = BIT5,
    EV_MQTT_DOWN        = BIT6,
    EV_PAIRING_REQ      = BIT7,
    EV_PORTAL_TRY       = BIT8,    // portal /api/apply: test credentials
    EV_PING_OK          = BIT9,
    EV_PANEL_HELLO      = BIT10,
    EV_WIFI_SCAN_REQ    = BIT11,   // panel asked for a network list
    EV_SCAN_DONE        = BIT12,   // WIFI_EVENT_SCAN_DONE
    EV_WIFI_JOIN_REQ    = BIT13,   // panel sent SSID + password
    EV_CONFIG_CHANGED   = BIT14,   // settings committed (config::on_change)
    EV_CONSOLE_SCAN     = BIT15,   // console `wifi scan` (wifi::scan_blocking)
    EV_PORTAL_OPEN_REQ  = BIT16,   // console `portal`
    EV_PORTAL_CLOSE_REQ = BIT17,   // console `portal close`
    EV_ALL              = 0x3FFFF,
};
extern EventGroupHandle_t g_events;

// ---------------------------------------------------------------------
// bridge — state shared with the control loop (net_bridge.cpp)
// ---------------------------------------------------------------------
namespace bridge {
void init();
void set_net(uint8_t wifi, uint8_t mqtt, int8_t rssi);
void set_clock(const hatbus_clock_t &c);
void set_pairing(bool active, const char *text);   // always re-announced
void post_ota_status(uint8_t device, uint8_t state, uint8_t progress, bool active);
// Panel firmware version from the last HELLO, and a counter of HELLOs.
void panel_version(char *buf, size_t len);
uint32_t panel_hello_count();
bool panel_link_alive();
// Interlock (update side).
void request_lock(bool on);
bool lock_granted();
// Health of the control loop.
uint32_t loop_ticks();
uint32_t last_tick_ms();   // ms, 32-bit wrapping
bool     desk_moving();
bool     outputs_disabled();
// Pairing request from the panel: -1 none, 0 stop, 1 start (consumed).
int take_pairing_request();
// Wi-Fi set-up from the panel display.
// Scan result for the panel (sorted, deduplicated, at most
// HATBUS_WIFI_SCAN_MAX entries); replaces the previous one.
void set_wifi_scan(uint8_t status, const hatbus_wifi_ap_t *aps, int count);
void set_wifi_join(uint8_t state, uint8_t reason, const char *ssid);
// Join request (consumed). The password is wiped from the bridge here.
bool take_wifi_join_request(hatbus_wifi_join_t *out);
// Panel OTA frame plumbing (update side, may block up to `wait_ms`).
bool panel_tx_push(const BusFrame &f, int wait_ms);
void panel_tx_flush();
bool panel_ack_wait(hatbus_ota_ack_t *out, int wait_ms);
void panel_ack_flush();
// EVT_NET v2: station IPv4 (network order, 0.0.0.0 = none). Re-announced
// to the panel on change.
void set_net_ip(const uint8_t ip4[4]);
// Re-read id + `name` from the settings into EVT_NET (re-announced on
// change). Not for the control loop (reads NVS).
void refresh_identity();
// ---- desk mirror for MQTT (filled by the control loop, see hat_net.hpp) ----
void desk_snapshot(DeskState *out);
uint32_t hatbus_crc_errors();
// Remote (MQTT) motion command into the control loop's command path.
// Returns the frame's SEQ (token for the answer) or -1 when the queue is
// full. Never blocks.
int post_remote_command(uint8_t type, const void *payload, uint8_t len);
// Answer of the control loop to a remote command (consumed, never blocks).
bool take_remote_ack(hatbus_ack_t *out);
// Name from CMD_SET_NAME (consumed).
bool take_set_name(char *out, size_t len);
// Light type from CMD_SET_LIGHT_TYPE (consumed).
bool take_set_light_type(uint8_t *out);
// Re-read the setting `light_type` (after it changed). Not for the control
// loop (reads NVS).
void refresh_light_type();
} // namespace bridge

namespace prov { struct Pending; }   // net_portal_form.hpp

// ---------------------------------------------------------------------
// wifi / net task (net_wifi.cpp)
// ---------------------------------------------------------------------
namespace wifi {
void task(void *);
bool link_up();          // associated, IP and proven by real traffic
bool ever_got_ip();      // since boot
bool configured();       // an SSID is configured
bool time_synced();      // SNTP answered at least once
const config::Settings &settings();   // net task's copy (net task only)

// ---- status snapshot for the console (any task, never blocks) ----
// One of "unconfigured" | "connecting" | "connected" | "backoff" (the same
// words the console `status` and the MQTT diag `wifi` field use).
const char *status_state();
void status_ssid(char *buf, size_t len);   // configured SSID ("" = none)
bool status_rssi(int *rssi);               // false = not associated
bool status_ip(char *buf, size_t len);     // false = no IPv4 address
bool portal_open();                        // provisioning AP + portal up
// Raw reason of the last STA disconnect (wifi_err_reason_t), 0 = none yet.
int  status_reason();

// ---- console requests (handled by the net task, which owns esp_wifi) ----
struct ScanAp {
    char    ssid[33];
    int8_t  rssi;
    uint8_t channel;
    bool    secure;
    uint8_t bssid[6];
};
// Blocking scan for the console: up to `max` APs, strongest first, one
// entry per BSSID. Runs on the net task; the caller waits up to
// `timeout_ms`. ESP_ERR_INVALID_STATE = Wi-Fi not up / join or portal test
// running, ESP_ERR_TIMEOUT = no result in time. Callers are serialised
// (console, portal). Never call from the net task.
esp_err_t scan_blocking(ScanAp *out, size_t max, size_t *n, int timeout_ms);
// Open (true) or close (false) the provisioning portal; returns at once,
// poll portal_open() for the outcome. Console `portal`, MQTT action `portal`.
void request_portal(bool open);

// ---- portal credential test (httpd task -> net task) ----
// Phase of the last test, kept on the device (the phone may drop while the
// AP follows the STA channel).
enum class TryPhase : uint8_t { Idle, Trying, Saved, Failed };
struct TryStatus {
    TryPhase phase;
    char     reason[20];   // Failed: wrong_password | network_not_found | timeout | ...
    char     ip[16];       // Saved: the new STA address
};
// Test `pending`'s credentials in RAM (APSTA); on success the net task
// commits everything in it in one transaction (prov::commit_pending), on
// failure nothing is stored and the previous network comes back.
// Takes ownership of *pending (heap, freed by the net task). ESP_OK =
// queued; ESP_ERR_INVALID_STATE = portal closed or a test runs (pending is
// then left to the caller).
esp_err_t portal_try(prov::Pending *pending);
void portal_try_status(TryStatus *out);

// ---- ICMP echo without esp_ping (which spawns an unpinned task) ----
// Raw ICMP socket, used from the calling task. -1 = failed.
int  icmp_open();
void icmp_close(int sock);
// Send echo request `seq` to `ip4` (network order). False = send failed.
bool icmp_send(int sock, uint32_t ip4, uint16_t id, uint16_t seq);
// Wait up to `wait_ms` (0 = poll) for an echo reply from `ip4` with `id`;
// true -> *seq = its sequence number.
bool icmp_recv(int sock, uint32_t ip4, uint16_t id, int wait_ms, uint16_t *seq);
} // namespace wifi

// ---------------------------------------------------------------------
// provisioning portal (net_prov.cpp)
// ---------------------------------------------------------------------
namespace prov {
esp_err_t start();       // HTTP server + captive DNS on the SoftAP
void stop();
} // namespace prov

// ---------------------------------------------------------------------
// Wi-Fi co-processor (C6) firmware update (net_coproc.cpp)
// ---------------------------------------------------------------------
namespace coproc {
// Staging region for the C6 image inside `storage` (its tail; the panel
// OTA staging uses the start and must stay below REGION_OFFSET).
constexpr size_t REGION_OFFSET = 0x600000;
constexpr size_t REGION_SIZE   = 0x1C0000;
} // namespace coproc

// Flash above 16 MB is NOT reachable on this module (24-bit addressing,
// writes wrap onto the app - see partitions.csv). True if [offset, offset
// + len) of the partition lies below 16 MB; logs an error otherwise.
bool flash_range_safe(const esp_partition_t *p, size_t offset, size_t len);

namespace coproc {
// Once, after the first successful Wi-Fi bring-up. May restart the chip.
void maybe_update();
// True once maybe_update() returned this boot (C6 checked / updated / no
// image). The USB-staged panel image waits for it: C6 first, then panel.
bool check_done();
// C6 firmware version ("2.12.7") read once by maybe_update(); false = unknown.
bool fw_version(char *buf, size_t len);
} // namespace coproc

// ---------------------------------------------------------------------
// MQTT (net_mqtt.cpp)
// ---------------------------------------------------------------------
namespace mqtt {
// Own task on NET_CORE (always running; it also stores names from the
// panel). Call once from hat::net::start().
void init();
// Connect with these settings (net task, at GOT_IP / after a settings
// change). Returns at once; no-op when nothing changed. Empty mqtt_uri =
// MQTT off.
void start(const config::Settings &s);
// Publish availability "offline", then disconnect. Returns at once.
void stop();
bool configured();
bool connected();
// True once the current connection's connect sequence (availability, meta,
// discovery, state, diag, subscribe) completed.
bool ready();
// Called on the MQTT task after every completed connect sequence (up to 4).
void on_ready(void (*cb)());
// One-shot event on {site}/{id}/event, QoS 1. Takes ownership of `obj`
// (always freed), adds `ts` when the time is synced and hands it to the
// MQTT task; dropped with a warning when offline or the queue is full.
// Never blocks; any task except the control loop.
bool publish_event(cJSON *obj);
// Republish state (coalesced) / meta + discovery. Bit set only: safe from
// any task, including the control loop.
void state_changed();
void meta_changed();
// Republish diag now (e.g. a new fault record). Bit set only.
void diag_changed();
// One line on {site}/{id}/x/log, QoS 0, not retained. False = not sent.
bool publish_log(const char *line, size_t len);
// Console status: "disabled" (no mqtt_uri) | "connected" | "connecting".
const char *state_name();
// Broker URI from the settings; false when MQTT is disabled.
bool broker(char *buf, size_t len);
// Called by sys::restart() right before the chip resets: publish
// availability "offline" (retained) and wait for it (at most ~1 s).
void before_restart();
} // namespace mqtt

// ---------------------------------------------------------------------
// last desk fault record (net_fault.cpp, hat_net.hpp record_fault())
// ---------------------------------------------------------------------
namespace fault {
void log_at_boot();               // one warning line if a record exists
void print_status();              // console `status` lines
void fill_diag(cJSON *d);         // MQTT diag `last_fault` object
} // namespace fault

// ---------------------------------------------------------------------
// remote logs (net_log.cpp)
// ---------------------------------------------------------------------
namespace rlog {
void init();                                  // vprintf hook + publisher task
void note_mqtt_task(TaskHandle_t t);          // its lines are never captured
// `log_level` action: "off" | "error" | "warn" | "info" | "debug".
// False = unknown level (nothing changed).
bool set_level(const char *name);
} // namespace rlog

// ---------------------------------------------------------------------
// OTA (net_ota.cpp, net_panel_ota.cpp)
// ---------------------------------------------------------------------
namespace ota {
void init();                               // boot-time image state, core dump
void start_worker();
// Once per second from the net task: confirm or roll back a fresh image,
// erase a reported core dump, notice a hand-flashed panel, start the
// relay of a panel image staged over USB.
void rollback_tick();
// The stored core dump was reported: erase it once the desk is idle.
void erase_coredump_when_idle();
bool busy();

// MQTT `set` with action "ota" (shared/docs/hat-mqtt.md "Firmware
// updates"). Validates
// synchronously; nullptr = accepted and queued to the worker, else the
// reject reason (busy, unconfirmed_image, invalid_args, bad_target,
// panel_not_connected, bad_url, bad_sha256, bad_version, downgrade,
// same_version, rolled_back_version, unknown_version).
const char *start_from_mqtt(const cJSON *msg);
// Console `ota <url> <sha256> [force] [panel]`. `target` nullptr/"driver"
// or "panel". ESP_OK = started; otherwise `err` holds the reason.
esp_err_t request_from_console(const char *url, const char *sha256, bool force,
                               const char *target, char *err, size_t err_len);
// diag keys: ota, ota_pct, ota_bad, ota_unconfirmed, panel_fw, panel_ota,
// panel_ota_bad, coproc_fw.
void fill_diag(cJSON *diag);
// Console status `ota=`: "running" while an update runs, else the last
// driver result (none|verifying|ok|rolled_back|failed:<reason>).
const char *status_str();

constexpr const char *DEV_DRIVER = "hat-driver";
constexpr const char *DEV_PANEL  = "hat-panel";

// ---- internals shared by net_ota.cpp / net_panel_ota.cpp / net_coproc.cpp ----
struct Job {
    logic::Target target;
    char          url[logic::URL_MAX];
    uint8_t       sha256[32];
    char          version[logic::VERSION_MAX];   // "" = not given
    bool          force;
    bool          usb;    // panel image staged over USB (tools/flash_panel.sh), no url
};

// Panel display only (HAT Bus OTA status overlay); MQTT goes via emit().
void report(const char *device, hatbus_ota_state_t state, int progress,
            const char *version, const char *error);
// MQTT `event` {"type":"ota","target",...}; progress throttling is the
// caller's job (logic::Throttle). `stage` / `source` optional extra keys
// (`source` "usb" = image staged over USB, see tools/flash_panel.sh).
void emit(logic::Target t, const char *phase, int pct, const char *version,
          const char *reason, const char *stage = nullptr, const char *source = nullptr);
// Panel bookkeeping (net_ota.cpp owns the state + NVS).
void panel_bad(char *buf, size_t len);
// result: "ok" | "rolled_back" | "failed:<reason>"; `bad` != nullptr marks
// that version as refused (rolled back). Also publishes rolled_back.
void panel_set_result(const char *result, const char *bad);
// Wait until the control loop granted the motion interlock.
bool acquire_motion_lock(int timeout_ms);
void release_motion_lock();
// SHA-256 over the first `len` bytes of a partition, read back from flash
// (i.e. of what was really written). Yields periodically.
esp_err_t sha256_of_partition(const esp_partition_t *part, size_t len, uint8_t out[32]);
// The same over [off, off + len).
esp_err_t sha256_of_range(const esp_partition_t *part, size_t off, size_t len, uint8_t out[32]);
// Panel image relay (net_panel_ota.cpp); runs on the OTA worker task.
// nullptr = finished (ok or rolled_back, already recorded), else the reason;
// `ver` gets the image version once known.
// Dispatches on j.usb: HTTP download or the image staged over USB.
const char *run_panel_update(const Job &j, char *ver, size_t ver_len);
// A panel image staged over USB (header magic HATPNFW1 at `storage` + 0)
// waits to be relayed. Reads 8 bytes of flash.
bool panel_usb_pending();
// Claim the staged image for this boot. nullptr = armed; else it was left
// over from an earlier boot and is discarded (reason: stale_image,
// relay_interrupted, no_staging).
const char *panel_usb_arm();
// Drop the staged image (no panel connected in time).
void panel_usb_discard();
const char *state_name(hatbus_ota_state_t s);
} // namespace ota

// ---------------------------------------------------------------------
// system: boot counter, reset reason, restart (net_console.cpp)
// ---------------------------------------------------------------------
namespace sys {
void init();                       // bumps the boot counter (NVS "hat_sys")
uint32_t boot_count();
const char *reset_reason();        // "poweron" | "sw" | "panic" | ...
// Log the reason, give MQTT its last word, flush the console, restart.
[[noreturn]] void restart(const char *why);
} // namespace sys

// ---------------------------------------------------------------------
// serial console (net_console.cpp)
// ---------------------------------------------------------------------
namespace console {
// USB-Serial-JTAG REPL task on CPU1 + the log redraw hook. Call once,
// after rlog::init() (the hook chains to the previous vprintf).
void start();
} // namespace console

} // namespace hat::net

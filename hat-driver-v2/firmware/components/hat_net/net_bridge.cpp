// Control loop <-> network tasks hand-over.
//
// The control loop side (functions in hat_net.hpp) must never block:
// scalars are atomics, small structs are copied under a spinlock (a few
// dozen bytes, microseconds), queues are accessed with zero timeout.
// The "last seen" generation counters below the control-loop marker are
// touched by the control loop task only.

#include <atomic>
#include <cstring>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "net_internal.hpp"

namespace hat::net {

EventGroupHandle_t g_events = nullptr;

namespace {

portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

// Shared state (guarded by s_mux). s_net's link fields are set in init().
hatbus_net_t   s_net        = {};
uint32_t       s_net_gen    = 1;
hatbus_clock_t s_clock      = {};
uint32_t       s_clock_gen  = 1;
bool           s_pair_active = false;
char           s_pair_text[HATBUS_PAIRING_MAX] = "";
uint32_t       s_pair_gen   = 0;
char           s_panel_ver[HATBUS_VERSION_MAX] = "";
hatbus_ota_status_t s_ota_latest = {};
bool           s_ota_active = false;

std::atomic<uint32_t> s_hello_count{0};
std::atomic<bool>     s_lock_req{false};
std::atomic<bool>     s_lock_granted{false};
std::atomic<uint32_t> s_ticks{0};
std::atomic<uint32_t> s_last_tick_ms{0};   // ms, wraps after 49 days
std::atomic<bool>     s_moving{false};
std::atomic<bool>     s_panel_link{false};
std::atomic<bool>     s_outputs_off{false};
std::atomic<int>      s_pair_req{-1};

// Wi-Fi set-up from the panel (guarded by s_mux).
hatbus_wifi_ap_t s_scan_aps[HATBUS_WIFI_SCAN_MAX];
int              s_scan_count = 0;
uint8_t          s_scan_status = HATBUS_WIFI_SCAN_OK;
uint32_t         s_scan_gen   = 0;
hatbus_wifi_join_state_t s_join = {};
uint32_t         s_join_gen   = 1;
hatbus_wifi_join_t s_join_req = {};
bool             s_join_req_pending = false;

// Desk mirror for MQTT (guarded by s_mux).
DeskState      s_desk       = {};
std::atomic<uint32_t> s_crc_errors{0};

// Name from CMD_SET_NAME (guarded by s_mux).
char           s_set_name[HATBUS_DEV_NAME_MAX] = "";
bool           s_set_name_pending = false;

// Setting `light_type` (HATBUS_LIGHT_TYPE_*) and a request from the panel
// to change it (-1 = none).
std::atomic<uint8_t> s_light_type{HATBUS_LIGHT_TYPE_NONE};
std::atomic<int>     s_set_light_type{-1};

// Remote (MQTT) commands: hat_net -> control loop and the answers back.
QueueHandle_t  s_rcmd_q = nullptr;   // hatbus_frame_t
QueueHandle_t  s_rack_q = nullptr;   // hatbus_ack_t
std::atomic<uint8_t> s_rcmd_seq{0x80};

QueueHandle_t s_ota_q   = nullptr;   // hatbus_ota_status_t, to the panel
QueueHandle_t s_ptx_q   = nullptr;   // BusFrame, panel OTA frames
QueueHandle_t s_pack_q  = nullptr;   // hatbus_ota_ack_t, panel answers

// Control-loop-only bookkeeping.
uint32_t s_seen_net_gen   = 0;
uint32_t s_seen_clock_gen = 0;
uint32_t s_seen_pair_gen  = 0;
uint32_t s_seen_scan_gen  = 0;
int      s_scan_next_page = -1;    // -1 = nothing left to send
uint32_t s_seen_join_gen  = 0;

} // namespace

// ---------------------------------------------------------------------
// Update / network side
// ---------------------------------------------------------------------
namespace bridge {

void init()
{
    if (!g_events) g_events = xEventGroupCreate();
    if (!s_ota_q)  s_ota_q  = xQueueCreate(16, sizeof(hatbus_ota_status_t));
    if (!s_ptx_q)  s_ptx_q  = xQueueCreate(6, sizeof(BusFrame));
    if (!s_pack_q) s_pack_q = xQueueCreate(16, sizeof(hatbus_ota_ack_t));
    if (!s_rcmd_q) s_rcmd_q = xQueueCreate(4, sizeof(hatbus_frame_t));
    if (!s_rack_q) s_rack_q = xQueueCreate(8, sizeof(hatbus_ack_t));
    taskENTER_CRITICAL(&s_mux);
    s_net.wifi = HATBUS_LINK_DOWN;
    s_net.bt   = HATBUS_LINK_UNUSED;
    s_net.mqtt = HATBUS_LINK_UNUSED;
    s_net_gen++;
    taskEXIT_CRITICAL(&s_mux);
}

void set_net_ip(const uint8_t ip4[4])
{
    taskENTER_CRITICAL(&s_mux);
    if (memcmp(s_net.ip4, ip4, sizeof(s_net.ip4)) != 0) {
        memcpy(s_net.ip4, ip4, sizeof(s_net.ip4));
        s_net_gen++;
    }
    taskEXIT_CRITICAL(&s_mux);
}

void refresh_identity()
{
    char id[HATBUS_DEV_ID_MAX];
    char name[HATBUS_DEV_NAME_MAX];
    strlcpy(id, config::device_id(), sizeof(id));
    if (config::get_str("name", name, sizeof(name)) != ESP_OK) name[0] = '\0';
    taskENTER_CRITICAL(&s_mux);
    if (strncmp(s_net.dev_id, id, sizeof(id)) != 0 ||
        strncmp(s_net.name, name, sizeof(name)) != 0) {
        memcpy(s_net.dev_id, id, sizeof(id));
        memcpy(s_net.name, name, sizeof(name));
        s_net_gen++;
    }
    taskEXIT_CRITICAL(&s_mux);
}

void desk_snapshot(DeskState *out)
{
    taskENTER_CRITICAL(&s_mux);
    *out = s_desk;
    taskEXIT_CRITICAL(&s_mux);
}

uint32_t hatbus_crc_errors() { return s_crc_errors.load(); }

int post_remote_command(uint8_t type, const void *payload, uint8_t len)
{
    if (!s_rcmd_q || len > HATBUS_MAX_PAYLOAD) return -1;
    hatbus_frame_t f = {};
    f.type = type;
    f.seq  = s_rcmd_seq.fetch_add(1);
    f.len  = len;
    if (len) memcpy(f.payload, payload, len);
    if (xQueueSend(s_rcmd_q, &f, 0) != pdTRUE) return -1;
    return f.seq;
}

bool take_remote_ack(hatbus_ack_t *out)
{
    return s_rack_q && xQueueReceive(s_rack_q, out, 0) == pdTRUE;
}

bool take_set_name(char *out, size_t len)
{
    taskENTER_CRITICAL(&s_mux);
    const bool pending = s_set_name_pending;
    if (pending) {
        strlcpy(out, s_set_name, len);
        s_set_name_pending = false;
    }
    taskEXIT_CRITICAL(&s_mux);
    return pending;
}

bool take_set_light_type(uint8_t *out)
{
    const int t = s_set_light_type.exchange(-1);
    if (t < 0) return false;
    *out = (uint8_t)t;
    return true;
}

void refresh_light_type()
{
    char v[8] = "";
    config::get_str("light_type", v, sizeof(v));
    const int t = payload::light_type_from_name(v);
    s_light_type.store(t < 0 ? (uint8_t)HATBUS_LIGHT_TYPE_NONE : (uint8_t)t);
}

void set_net(uint8_t wifi, uint8_t mqtt, int8_t rssi)
{
    taskENTER_CRITICAL(&s_mux);
    if (s_net.wifi != wifi || s_net.mqtt != mqtt || s_net.rssi_dbm != rssi) {
        s_net.wifi     = wifi;
        s_net.bt       = HATBUS_LINK_UNUSED;
        s_net.mqtt     = mqtt;
        s_net.rssi_dbm = rssi;
        s_net_gen++;
    }
    taskEXIT_CRITICAL(&s_mux);
}

void set_clock(const hatbus_clock_t &c)
{
    taskENTER_CRITICAL(&s_mux);
    if (memcmp(&c, &s_clock, sizeof(c)) != 0) {
        s_clock = c;
        s_clock_gen++;
    }
    taskEXIT_CRITICAL(&s_mux);
}

void set_pairing(bool active, const char *text)
{
    taskENTER_CRITICAL(&s_mux);
    s_pair_active = active;
    strncpy(s_pair_text, text ? text : "", sizeof(s_pair_text) - 1);
    s_pair_text[sizeof(s_pair_text) - 1] = '\0';
    s_pair_gen++;
    taskEXIT_CRITICAL(&s_mux);
}

void post_ota_status(uint8_t device, uint8_t state, uint8_t progress, bool active)
{
    hatbus_ota_status_t st = { device, state, progress };
    taskENTER_CRITICAL(&s_mux);
    s_ota_latest = st;
    s_ota_active = active;
    taskEXIT_CRITICAL(&s_mux);
    if (!s_ota_q) return;
    if (xQueueSend(s_ota_q, &st, 0) != pdTRUE) {
        // Panel is slow or gone: keep the newest, drop the oldest.
        hatbus_ota_status_t old;
        xQueueReceive(s_ota_q, &old, 0);
        xQueueSend(s_ota_q, &st, 0);
    }
}

void panel_version(char *buf, size_t len)
{
    taskENTER_CRITICAL(&s_mux);
    strncpy(buf, s_panel_ver, len - 1);
    taskEXIT_CRITICAL(&s_mux);
    buf[len - 1] = '\0';
}

uint32_t panel_hello_count() { return s_hello_count.load(); }
bool panel_link_alive()      { return s_panel_link.load(); }

void request_lock(bool on)
{
    s_lock_req.store(on);
}

bool lock_granted()      { return s_lock_granted.load(); }
uint32_t loop_ticks()    { return s_ticks.load(); }
uint32_t last_tick_ms()  { return s_last_tick_ms.load(); }
bool desk_moving()       { return s_moving.load(); }
bool outputs_disabled()  { return s_outputs_off.load(); }

int take_pairing_request()
{
    return s_pair_req.exchange(-1);
}

void set_wifi_scan(uint8_t status, const hatbus_wifi_ap_t *aps, int count)
{
    if (count < 0) count = 0;
    if (count > HATBUS_WIFI_SCAN_MAX) count = HATBUS_WIFI_SCAN_MAX;
    taskENTER_CRITICAL(&s_mux);
    s_scan_status = status;
    s_scan_count  = count;
    if (count > 0) memcpy(s_scan_aps, aps, (size_t)count * sizeof(hatbus_wifi_ap_t));
    s_scan_gen++;
    taskEXIT_CRITICAL(&s_mux);
}

void set_wifi_join(uint8_t state, uint8_t reason, const char *ssid)
{
    taskENTER_CRITICAL(&s_mux);
    s_join.state  = state;
    s_join.reason = reason;
    strncpy(s_join.ssid, ssid ? ssid : "", sizeof(s_join.ssid) - 1);
    s_join.ssid[sizeof(s_join.ssid) - 1] = '\0';
    s_join_gen++;
    taskEXIT_CRITICAL(&s_mux);
}

bool take_wifi_join_request(hatbus_wifi_join_t *out)
{
    taskENTER_CRITICAL(&s_mux);
    const bool pending = s_join_req_pending;
    if (pending) {
        *out = s_join_req;
        memset(&s_join_req, 0, sizeof(s_join_req));   // no password left behind
        s_join_req_pending = false;
    }
    taskEXIT_CRITICAL(&s_mux);
    return pending;
}

bool panel_tx_push(const BusFrame &f, int wait_ms)
{
    if (!s_ptx_q) return false;
    return xQueueSend(s_ptx_q, &f, pdMS_TO_TICKS(wait_ms)) == pdTRUE;
}

void panel_tx_flush()
{
    if (s_ptx_q) xQueueReset(s_ptx_q);
}

bool panel_ack_wait(hatbus_ota_ack_t *out, int wait_ms)
{
    if (!s_pack_q) return false;
    return xQueueReceive(s_pack_q, out, pdMS_TO_TICKS(wait_ms)) == pdTRUE;
}

void panel_ack_flush()
{
    if (s_pack_q) xQueueReset(s_pack_q);
}

} // namespace bridge

void start()
{
    static bool started = false;
    if (started) return;
    started = true;
    bridge::init();
    config::init();        // one-time settings migration, before anyone reads them
    bridge::refresh_light_type();
    sys::init();           // boot counter
    fault::log_at_boot();  // reason of the last halt / hold, if any
    bridge::refresh_identity();   // id + name for EVT_NET
    rlog::init();
    console::start();      // after rlog: its log hook chains to rlog's
    mqtt::init();          // MQTT task (idle until the net task starts a client)
    // Priority 4 on CPU1: above the position-save task, below lwIP and the
    // ESP-Hosted transport; CPU0 (control loop) is never used.
    xTaskCreatePinnedToCore(wifi::task, "net", 6144, nullptr, 4, nullptr, NET_CORE);
}

// ---------------------------------------------------------------------
// Control loop side (hat_net.hpp) — never blocks
// ---------------------------------------------------------------------

void control_tick(bool desk_moving, bool panel_link)
{
    s_moving.store(desk_moving);
    s_panel_link.store(panel_link);
    s_last_tick_ms.store((uint32_t)(esp_timer_get_time() / 1000));
    s_ticks.fetch_add(1);
}

void notify_outputs_disabled()
{
    s_moving.store(false);
    s_outputs_off.store(true);
}

void on_panel_hello(const char *fw_version)
{
    const char *v = fw_version ? fw_version : "";
    taskENTER_CRITICAL(&s_mux);
    const bool changed = strncmp(s_panel_ver, v, sizeof(s_panel_ver) - 1) != 0;
    strncpy(s_panel_ver, v, sizeof(s_panel_ver) - 1);
    s_panel_ver[sizeof(s_panel_ver) - 1] = '\0';
    taskEXIT_CRITICAL(&s_mux);
    s_hello_count.fetch_add(1);
    if (g_events) xEventGroupSetBits(g_events, EV_PANEL_HELLO);
    if (changed) mqtt::meta_changed();          // meta.parts carries it
}

bool valid_device_name(const char *name, size_t cap)
{
    return name && payload::name_valid(name, cap);
}

void on_set_name(const char *name)
{
    taskENTER_CRITICAL(&s_mux);
    strlcpy(s_set_name, name ? name : "", sizeof(s_set_name));
    s_set_name_pending = true;
    taskEXIT_CRITICAL(&s_mux);
    mqtt::state_changed();   // wakes the MQTT task, which stores the name
}

void desk_status(const hatbus_status_t &st, uint32_t hatbus_crc_errors)
{
    s_crc_errors.store(hatbus_crc_errors, std::memory_order_relaxed);
    taskENTER_CRITICAL(&s_mux);
    const bool changed = !s_desk.status_valid ||
                         memcmp(&s_desk.status, &st, sizeof(st)) != 0;
    s_desk.status       = st;
    s_desk.status_valid = true;
    taskEXIT_CRITICAL(&s_mux);
    if (changed) mqtt::state_changed();
}

void desk_limits(uint16_t min_mm, uint16_t max_mm)
{
    taskENTER_CRITICAL(&s_mux);
    const bool changed = !s_desk.limits_valid || s_desk.limit_min != min_mm ||
                         s_desk.limit_max != max_mm;
    s_desk.limit_min    = min_mm;
    s_desk.limit_max    = max_mm;
    s_desk.limits_valid = true;
    taskEXIT_CRITICAL(&s_mux);
    if (changed) mqtt::state_changed();
}

void desk_light(const hatbus_light_t &light)
{
    taskENTER_CRITICAL(&s_mux);
    const bool type_changed = !s_desk.light_valid || s_desk.light.type != light.type;
    const bool changed = type_changed ||
                         memcmp(&s_desk.light, &light, sizeof(light)) != 0;
    s_desk.light       = light;
    s_desk.light_valid = true;
    taskEXIT_CRITICAL(&s_mux);
    if (type_changed) mqtt::meta_changed();     // exposes and HA entities follow the type
    if (changed) mqtt::state_changed();
}

uint8_t light_type() { return s_light_type.load(std::memory_order_relaxed); }

void on_set_light_type(uint8_t type)
{
    s_set_light_type.store(type);
    mqtt::state_changed();   // wakes the MQTT task, which stores the setting
}

void desk_preset(uint8_t slot, bool valid, uint16_t height_mm, const char *label)
{
    if (slot >= HATBUS_PRESET_COUNT) return;
    DeskState::Preset p = {};
    p.valid  = valid ? 1 : 0;
    p.height = valid ? height_mm : 0;
    if (valid && label) strlcpy(p.label, label, sizeof(p.label));
    taskENTER_CRITICAL(&s_mux);
    DeskState::Preset &cur = s_desk.presets[slot];
    const bool changed = !((s_desk.presets_seen >> slot) & 1) || cur.valid != p.valid ||
                         cur.height != p.height ||
                         strncmp(cur.label, p.label, sizeof(p.label)) != 0;
    cur = p;
    s_desk.presets_seen |= (uint8_t)(1u << slot);
    taskEXIT_CRITICAL(&s_mux);
    if (changed) mqtt::state_changed();
}

bool take_remote_command(hatbus_frame_t *out)
{
    return s_rcmd_q && xQueueReceive(s_rcmd_q, out, 0) == pdTRUE;
}

void remote_command_done(uint8_t cmd_type, uint8_t cmd_seq, uint8_t status)
{
    if (!s_rack_q) return;
    const hatbus_ack_t a = { cmd_type, cmd_seq, status };
    if (xQueueSend(s_rack_q, &a, 0) == pdTRUE) mqtt::state_changed();
}

void on_pairing_cmd(bool start)
{
    s_pair_req.store(start ? 1 : 0);
    if (g_events) xEventGroupSetBits(g_events, EV_PAIRING_REQ);
}

void on_wifi_scan_cmd()
{
    if (g_events) xEventGroupSetBits(g_events, EV_WIFI_SCAN_REQ);
}

void on_wifi_join_cmd(const hatbus_wifi_join_t &req)
{
    taskENTER_CRITICAL(&s_mux);
    s_join_req = req;
    s_join_req_pending = true;
    taskEXIT_CRITICAL(&s_mux);
    if (g_events) xEventGroupSetBits(g_events, EV_WIFI_JOIN_REQ);
}

void on_panel_ota_ack(const hatbus_ota_ack_t &ack)
{
    if (s_pack_q) xQueueSend(s_pack_q, &ack, 0);
}

bool motion_lock_requested()
{
    return s_lock_req.load();
}

void set_motion_lock_granted(bool granted)
{
    s_lock_granted.store(granted);
}

bool update_in_progress()
{
    return s_lock_req.load() || s_lock_granted.load();
}

bool take_net(hatbus_net_t *out, bool force)
{
    taskENTER_CRITICAL(&s_mux);
    const uint32_t gen = s_net_gen;
    *out = s_net;
    taskEXIT_CRITICAL(&s_mux);
    if (!force && gen == s_seen_net_gen) return false;
    s_seen_net_gen = gen;
    return true;
}

bool take_clock(hatbus_clock_t *out, bool force)
{
    taskENTER_CRITICAL(&s_mux);
    const uint32_t gen = s_clock_gen;
    *out = s_clock;
    taskEXIT_CRITICAL(&s_mux);
    if (!force && gen == s_seen_clock_gen) return false;
    s_seen_clock_gen = gen;
    return true;
}

bool take_pairing(bool *active, char *text, size_t text_len, bool force)
{
    taskENTER_CRITICAL(&s_mux);
    const uint32_t gen = s_pair_gen;
    *active = s_pair_active;
    strncpy(text, s_pair_text, text_len - 1);
    taskEXIT_CRITICAL(&s_mux);
    text[text_len - 1] = '\0';
    const bool changed = gen != s_seen_pair_gen;
    s_seen_pair_gen = gen;
    return changed || (force && *active);
}

bool take_wifi_scan_page(hatbus_wifi_scan_t *out, uint8_t *len)
{
    taskENTER_CRITICAL(&s_mux);
    if (s_scan_gen != s_seen_scan_gen) {      // a new result: start over
        s_seen_scan_gen  = s_scan_gen;
        s_scan_next_page = 0;
    }
    const int page  = s_scan_next_page;
    const int count = s_scan_count;
    const int pages = (count + HATBUS_WIFI_AP_PER_PAGE - 1) / HATBUS_WIFI_AP_PER_PAGE;
    int n = 0;
    if (page >= 0) {
        out->status = s_scan_status;
        out->page   = (uint8_t)page;
        out->pages  = (uint8_t)pages;
        const int first = page * HATBUS_WIFI_AP_PER_PAGE;
        n = count - first;
        if (n > HATBUS_WIFI_AP_PER_PAGE) n = HATBUS_WIFI_AP_PER_PAGE;
        if (n < 0) n = 0;
        if (n > 0) memcpy(out->ap, &s_scan_aps[first], (size_t)n * sizeof(hatbus_wifi_ap_t));
        out->count = (uint8_t)n;
        // pages == 0 (empty / failed result) is still one frame.
        s_scan_next_page = (page + 1 < pages) ? page + 1 : -1;
    }
    taskEXIT_CRITICAL(&s_mux);
    if (page < 0) return false;
    *len = (uint8_t)(HATBUS_WIFI_SCAN_HDR_LEN + n * sizeof(hatbus_wifi_ap_t));
    return true;
}

bool take_wifi_join(hatbus_wifi_join_state_t *out, bool force)
{
    taskENTER_CRITICAL(&s_mux);
    const uint32_t gen = s_join_gen;
    *out = s_join;
    taskEXIT_CRITICAL(&s_mux);
    if (!force && gen == s_seen_join_gen) return false;
    s_seen_join_gen = gen;
    return true;
}

bool take_ota_status(hatbus_ota_status_t *out)
{
    if (!s_ota_q) return false;
    return xQueueReceive(s_ota_q, out, 0) == pdTRUE;
}

bool current_ota_status(hatbus_ota_status_t *out)
{
    taskENTER_CRITICAL(&s_mux);
    *out = s_ota_latest;
    const bool active = s_ota_active;
    taskEXIT_CRITICAL(&s_mux);
    return active;
}

bool take_panel_frame(BusFrame *out)
{
    if (!s_ptx_q) return false;
    return xQueueReceive(s_ptx_q, out, 0) == pdTRUE;
}

} // namespace hat::net

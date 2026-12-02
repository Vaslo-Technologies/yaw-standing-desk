// MQTT client. The interface (topics, payloads, actions) is specified in
// shared/docs/hat-mqtt.md.
//
//   {site}/{id}                       retained  state (QoS 1)
//   {site}/{id}/set, /get             ->        partial set / actions, get
//   {site}/{id}/availability          retained  {"state":"online|offline"} (LWT)
//   {site}/{id}/meta                  retained  device info + Z2M exposes
//   {site}/{id}/diag                  retained  health, QoS 0, every 60 s
//   {site}/{id}/event                 ->        reject / ota events, QoS 1
//   {site}/{id}/x/log                 ->        remote log lines, QoS 0
//   homeassistant/device/{id}/config  retained  HA device discovery
//
// Threading: one "mqtt" task on NET_CORE owns the esp-mqtt client and does
// every publish of the protocol itself (esp_mqtt_client_publish writes the
// socket directly; nothing goes through esp-mqtt's outbox queue, whose
// enqueue path adds latency). Other tasks only set event bits or
// hand over heap strings through queues; esp-mqtt's own task (event
// handler) only copies incoming messages and sets bits. Exceptions, both
// guarded by s_cmx (client lifetime): remote log lines from the net_log
// task, and the last-word "offline" from sys::restart().
//
// The control loop (CPU0) never calls in here except state_changed() /
// meta_changed(), which set an event bit.

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <strings.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_system.h"
#include "mqtt_client.h"
#include "net_internal.hpp"
#include "net_portal_form.hpp"

namespace hat::net::mqtt {

static const char *TAG = "mqtt";

namespace {

// ---- task / client ----
constexpr int      TASK_STACK    = 7168;
constexpr int      TASK_PRIO     = 3;      // below the net task and esp-mqtt (4)
constexpr int      CLIENT_PRIO   = 4;
constexpr int      CLIENT_STACK  = 6144;   // TLS handshake
constexpr int      IN_MAX        = 2048;   // larger incoming messages are dropped
constexpr int      OUTBOX_LIMIT  = 32 * 1024;

// ---- timing ----
constexpr int64_t  STATE_GAP_IDLE_MS   = 100;     // coalescing at rest
constexpr int64_t  STATE_GAP_MOVING_MS = 500;     // while the desk moves
constexpr int64_t  REQ_STATE_DELAY_MS  = 60;      // let the loop's status catch up
constexpr int64_t  HEARTBEAT_MS        = 5 * 60 * 1000;
constexpr int64_t  DIAG_PERIOD_MS      = 60 * 1000;
constexpr int64_t  REMOTE_TIMEOUT_MS   = 3000;    // control loop answer
constexpr int      BACKOFF_MIN_MS      = 1000;
constexpr int      BACKOFF_MAX_MS      = 60000;
constexpr int      OFFLINE_WAIT_MS     = 1000;

constexpr size_t   REQ_MAX       = 8;
constexpr int      PENDING_MAX   = 4;
constexpr int      READY_CBS_MAX = 4;

enum : EventBits_t {
    B_CONNECTED    = BIT0,
    B_DISCONNECTED = BIT1,
    B_STATE        = BIT2,
    B_META         = BIT3,
    B_OP           = BIT4,
    B_IN           = BIT5,
    B_EVENT        = BIT6,
    B_DIAG         = BIT7,
    B_ALL          = 0xFF,
};

struct Conn {
    char uri[136];
    char user[64];
    char pass[64];
    char site[9];
};

struct InMsg {
    char *topic;
    char *data;
    int   data_len;
};

struct Pending {
    bool    used;
    uint8_t seq;
    uint8_t type;
    int64_t deadline;
    char    req[REQ_MAX + 1];
};

// ---- shared with other tasks ----
EventGroupHandle_t s_ev       = nullptr;
QueueHandle_t      s_in_q     = nullptr;   // InMsg *
QueueHandle_t      s_event_q  = nullptr;   // char * (event payload)
SemaphoreHandle_t  s_want_mx  = nullptr;   // guards s_want / s_want_on
SemaphoreHandle_t  s_cmx      = nullptr;   // recursive; client lifetime + topics
Conn               s_want     = {};
bool               s_want_on  = false;

std::atomic<bool>     s_uri_set{false};     // mqtt_uri configured (settings)
std::atomic<bool>     s_active{false};      // a client should run
std::atomic<bool>     s_connected{false};
std::atomic<bool>     s_ready{false};
std::atomic<bool>     s_restarting{false};
std::atomic<int>      s_last_puback{-1};
std::atomic<uint32_t> s_client_gen{0};

void (*s_ready_cbs[READY_CBS_MAX])() = {};
std::atomic<int> s_n_ready_cbs{0};

// ---- MQTT task only (topics also read under s_cmx) ----
esp_mqtt_client_handle_t s_client = nullptr;
Conn     s_cur      = {};
char     s_id[HATBUS_DEV_ID_MAX] = "";
char     s_prev_site[9] = "";            // site of the last completed connection
char     s_t_base[48], s_t_set[52], s_t_get[52], s_t_avail[64], s_t_meta[56],
         s_t_diag[56], s_t_event[56], s_t_log[56], s_t_ha[64];
constexpr const char *T_HA_STATUS = "homeassistant/status";
bool     s_ha_subscribed = false;
int      s_backoff_ms    = BACKOFF_MIN_MS;
int64_t  s_reconnect_at  = 0;            // 0 = none scheduled
int64_t  s_last_state_ms = 0;
int64_t  s_last_diag_ms  = 0;
int64_t  s_req_due_ms    = 0;
bool     s_state_force   = false;
char     s_req[REQ_MAX + 1] = "";
DeskState s_pub_desk     = {};
bool     s_pub_desk_valid = false;
Pending  s_pending[PENDING_MAX] = {};
char     s_coproc_fw[24] = "";

// ---------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------
int64_t unix_ts()
{
    if (!wifi::time_synced()) return 0;
    const time_t t = time(nullptr);
    return t > 1600000000 ? (int64_t)t : 0;
}

void set_bits(EventBits_t b)
{
    if (s_ev) xEventGroupSetBits(s_ev, b);
}

const char *fw_version() { return esp_app_get_description()->version; }

const char *fw_build()
{
#ifdef HAT_FW_BUILD
    return HAT_FW_BUILD;
#else
    return nullptr;
#endif
}

// Publish on the MQTT task. QoS 1 retained for state/meta/availability/
// discovery, as the caller says. Returns the msg id (< 0 = not sent).
int pub(const char *topic, const char *payload, int qos, bool retain)
{
    if (!s_client || !s_connected.load()) return -1;
    const int id = esp_mqtt_client_publish(s_client, topic, payload, 0, qos, retain ? 1 : 0);
    if (id < 0) ESP_LOGW(TAG, "publish to %s failed (%d)", topic, id);
    return id;
}

int pub_json(const char *topic, cJSON *obj, int qos, bool retain)
{
    char *txt = cJSON_PrintUnformatted(obj);
    cJSON_Delete(obj);
    if (!txt) {
        ESP_LOGE(TAG, "no memory for %s", topic);
        return -1;
    }
    const int id = pub(topic, txt, qos, retain);
    cJSON_free(txt);
    return id;
}

// Empty retained payload = delete a retained topic.
void pub_clear(const char *topic)
{
    if (s_client && s_connected.load()) {
        esp_mqtt_client_publish(s_client, topic, "", 0, 1, 1);
    }
}

bool wait_puback(int msg_id, int timeout_ms)
{
    if (msg_id <= 0) return msg_id == 0;      // QoS 0: nothing to wait for
    for (int t = 0; t < timeout_ms; t += 20) {
        if (s_last_puback.load() == msg_id) return true;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return false;
}

void make_topics(const char *site)
{
    snprintf(s_t_base, sizeof(s_t_base), "%s/%s", site, s_id);
    snprintf(s_t_set, sizeof(s_t_set), "%s/set", s_t_base);
    snprintf(s_t_get, sizeof(s_t_get), "%s/get", s_t_base);
    snprintf(s_t_avail, sizeof(s_t_avail), "%s/availability", s_t_base);
    snprintf(s_t_meta, sizeof(s_t_meta), "%s/meta", s_t_base);
    snprintf(s_t_diag, sizeof(s_t_diag), "%s/diag", s_t_base);
    snprintf(s_t_event, sizeof(s_t_event), "%s/event", s_t_base);
    snprintf(s_t_log, sizeof(s_t_log), "%s/x/log", s_t_base);
    snprintf(s_t_ha, sizeof(s_t_ha), "homeassistant/device/%s/config", s_id);
}

void identity(payload::Identity *id, char *name, size_t name_len, char *panel, size_t panel_len)
{
    config::device_name(name, name_len);
    bridge::panel_version(panel, panel_len);
    if (s_coproc_fw[0] == '\0') coproc::fw_version(s_coproc_fw, sizeof(s_coproc_fw));
    id->id        = s_id;
    id->name      = name;
    id->fw        = fw_version();
    id->fw_build  = fw_build();
    id->panel_fw  = panel;
    id->coproc_fw = s_coproc_fw;
}

// ---------------------------------------------------------------------
// publishers (MQTT task)
// ---------------------------------------------------------------------
void publish_meta_and_discovery()
{
    char name[HATBUS_DEV_NAME_MAX + 16];
    char panel[HATBUS_VERSION_MAX];
    payload::Identity id = {};
    identity(&id, name, sizeof(name), panel, sizeof(panel));
    // The light keys follow what the control loop runs (the same snapshot
    // the state is built from), not the stored setting.
    DeskState d;
    bridge::desk_snapshot(&d);
    const uint8_t light = payload::desk_light_type(d);
    pub_json(s_t_meta, payload::build_meta(id, light), 1, true);

    if (config::ha_disc_effective()) {
        pub_json(s_t_ha, payload::build_discovery(id, s_t_base, true, light), 1, true);
        if (!s_ha_subscribed && s_client) {
            esp_mqtt_client_subscribe(s_client, T_HA_STATUS, 1);
            s_ha_subscribed = true;
        }
    } else {
        pub_clear(s_t_ha);                    // ha_disc 0: remove from HA
        if (s_ha_subscribed && s_client) {
            esp_mqtt_client_unsubscribe(s_client, T_HA_STATUS);
            s_ha_subscribed = false;
        }
    }
}

uint8_t bridge_light_type()
{
    DeskState d;
    bridge::desk_snapshot(&d);
    return payload::desk_light_type(d);
}

void publish_state()
{
    DeskState d;
    bridge::desk_snapshot(&d);
    pub_json(s_t_base, payload::build_state(d, s_req, unix_ts()), 1, true);
    s_pub_desk       = d;
    s_pub_desk_valid = true;
    s_last_state_ms  = now_ms();
    s_req[0]         = '\0';
    s_req_due_ms     = 0;
    s_state_force    = false;
}

void publish_diag()
{
    payload::DiagInfo g = {};
    char ip[16], ssid[33], elf[17];
    int rssi = 0;
    g.uptime_s   = esp_timer_get_time() / 1000000;
    g.heap       = esp_get_free_heap_size();
    g.min_heap   = esp_get_minimum_free_heap_size();
    g.reset      = sys::reset_reason();
    g.ip         = wifi::status_ip(ip, sizeof(ip)) ? ip : nullptr;
    g.fw         = fw_version();
    g.fw_build   = fw_build();
    g.fw_elf     = esp_app_get_elf_sha256(elf, 9) > 0 ? elf : nullptr;
    g.boot_count = sys::boot_count();
    g.has_rssi   = wifi::status_rssi(&rssi);
    g.rssi       = rssi;
    g.wifi       = wifi::status_state();
    wifi::status_ssid(ssid, sizeof(ssid));
    g.ssid       = ssid;
    g.panel_connected   = bridge::panel_link_alive();
    g.hatbus_crc_errors = bridge::hatbus_crc_errors();
    g.ts         = unix_ts();
    cJSON *d = payload::build_diag(g);
    cJSON_AddStringToObject(d, "light_type", payload::light_type_name(bridge_light_type()));
    ota::fill_diag(d);
    fault::fill_diag(d);
    pub_json(s_t_diag, d, 0, true);
    s_last_diag_ms = now_ms();
}

void publish_reject(const char *req, const char *reason)
{
    ESP_LOGW(TAG, "set rejected: %s%s%s", reason, req && req[0] ? ", req " : "",
             req ? req : "");
    cJSON *e = payload::build_reject(req, reason);
    const int64_t ts = unix_ts();
    if (ts > 0) cJSON_AddNumberToObject(e, "ts", (double)ts);
    pub_json(s_t_event, e, 1, false);
}

// Accepted: the next state carries `req` (after `delay_ms`).
void accept(const char *req, int64_t delay_ms)
{
    strlcpy(s_req, req ? req : "", sizeof(s_req));
    s_req_due_ms  = now_ms() + delay_ms;
    s_state_force = true;
}

// ---------------------------------------------------------------------
// connect sequence
// ---------------------------------------------------------------------
void connect_sequence()
{
    s_ha_subscribed = false;
    // Moved to another site: delete what we left retained under the old one.
    if (s_prev_site[0] && strcmp(s_prev_site, s_cur.site) != 0) {
        char t[64];
        static const char *const SUF[] = { "", "/availability", "/meta", "/diag" };
        for (const char *suf : SUF) {
            snprintf(t, sizeof(t), "%s/%s%s", s_prev_site, s_id, suf);
            pub_clear(t);
        }
        ESP_LOGI(TAG, "cleared retained topics under old site \"%s\"", s_prev_site);
    }
    pub(s_t_avail, payload::AVAIL_ONLINE, 1, true);
    publish_meta_and_discovery();
    publish_state();
    publish_diag();
    esp_mqtt_client_subscribe(s_client, s_t_set, 1);
    esp_mqtt_client_subscribe(s_client, s_t_get, 1);
    if (!s_connected.load()) return;          // dropped in the middle
    strlcpy(s_prev_site, s_cur.site, sizeof(s_prev_site));
    s_ready.store(true);
    ESP_LOGI(TAG, "connected, topics under \"%s\"", s_t_base);
    const int n = s_n_ready_cbs.load();
    for (int i = 0; i < n; ++i) {
        if (s_ready_cbs[i]) s_ready_cbs[i]();
    }
    static bool stack_logged = false;
    if (!stack_logged) {
        stack_logged = true;
        ESP_LOGI(TAG, "stack: mqtt %u B free",
                 (unsigned)uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t));
    }
}

// ---------------------------------------------------------------------
// esp-mqtt event handler (esp-mqtt task): copy and signal only.
// ---------------------------------------------------------------------
void on_event(void *arg, esp_event_base_t, int32_t id, void *data)
{
    if ((uint32_t)(uintptr_t)arg != s_client_gen.load()) return;   // stale client
    auto *ev = static_cast<esp_mqtt_event_handle_t>(data);
    rlog::note_mqtt_task(xTaskGetCurrentTaskHandle());
    switch (static_cast<esp_mqtt_event_id_t>(id)) {
    case MQTT_EVENT_CONNECTED:
        s_connected.store(true);
        set_bits(B_CONNECTED);
        if (g_events) xEventGroupSetBits(g_events, EV_MQTT_UP);
        break;
    case MQTT_EVENT_DISCONNECTED:
        s_connected.store(false);
        s_ready.store(false);
        set_bits(B_DISCONNECTED);
        if (g_events) xEventGroupSetBits(g_events, EV_MQTT_DOWN);
        break;
    case MQTT_EVENT_PUBLISHED:
        s_last_puback.store(ev->msg_id);
        break;
    case MQTT_EVENT_DATA: {
        if (ev->current_data_offset != 0 || ev->data_len != ev->total_data_len ||
            ev->total_data_len > IN_MAX || ev->topic_len <= 0) {
            if (ev->current_data_offset == 0) {
                ESP_LOGW(TAG, "incoming message too large (%d B) - dropped",
                         ev->total_data_len);
            }
            break;
        }
        const size_t sz = sizeof(InMsg) + ev->topic_len + 1 + ev->data_len + 1;
        auto *m = static_cast<InMsg *>(malloc(sz));
        if (!m) break;
        m->topic = reinterpret_cast<char *>(m + 1);
        memcpy(m->topic, ev->topic, ev->topic_len);
        m->topic[ev->topic_len] = '\0';
        m->data = m->topic + ev->topic_len + 1;
        memcpy(m->data, ev->data, ev->data_len);
        m->data[ev->data_len] = '\0';
        m->data_len = ev->data_len;
        if (xQueueSend(s_in_q, &m, 0) != pdTRUE) {
            free(m);
            ESP_LOGW(TAG, "incoming queue full - message dropped");
        } else {
            set_bits(B_IN);
        }
        break;
    }
    case MQTT_EVENT_ERROR:
        if (ev->error_handle &&
            ev->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
            ESP_LOGW(TAG, "broker refused the connection (code %d)",
                     (int)ev->error_handle->connect_return_code);
        }
        break;
    default:
        break;
    }
}

// ---------------------------------------------------------------------
// client lifetime (MQTT task)
// ---------------------------------------------------------------------
void teardown(bool say_offline)
{
    if (!s_client) return;
    if (say_offline && s_connected.load()) {
        // A clean DISCONNECT suppresses the LWT: say it ourselves.
        const int id = pub(s_t_avail, payload::AVAIL_OFFLINE, 1, true);
        wait_puback(id, OFFLINE_WAIT_MS);
    }
    xSemaphoreTakeRecursive(s_cmx, portMAX_DELAY);
    s_client_gen.fetch_add(1);                 // events of the old client are ignored
    s_ready.store(false);
    s_connected.store(false);
    esp_mqtt_client_handle_t c = s_client;
    s_client = nullptr;
    xSemaphoreGiveRecursive(s_cmx);
    esp_mqtt_client_stop(c);                    // sends DISCONNECT when connected
    esp_mqtt_client_destroy(c);
    memset(s_cur.pass, 0, sizeof(s_cur.pass));
    s_reconnect_at = 0;
    if (g_events) xEventGroupSetBits(g_events, EV_MQTT_DOWN);
}

void create(const Conn &c)
{
    s_cur = c;
    char uri[sizeof(c.uri) + 8];
    if (strstr(c.uri, "://")) strlcpy(uri, c.uri, sizeof(uri));
    else                      snprintf(uri, sizeof(uri), "mqtt://%s", c.uri);

    xSemaphoreTakeRecursive(s_cmx, portMAX_DELAY);
    make_topics(c.site);
    xSemaphoreGiveRecursive(s_cmx);

    esp_mqtt_client_config_t mc = {};
    mc.broker.address.uri = uri;
    if (strncmp(uri, "mqtts://", 8) == 0 || strncmp(uri, "wss://", 6) == 0) {
        mc.broker.verification.crt_bundle_attach = esp_crt_bundle_attach;
    }
    if (c.user[0]) mc.credentials.username = c.user;
    if (c.pass[0]) mc.credentials.authentication.password = c.pass;
    mc.credentials.client_id            = s_id;
    mc.session.keepalive                = 30;
    mc.session.disable_clean_session    = false;
    mc.session.last_will.topic          = s_t_avail;
    mc.session.last_will.msg            = payload::AVAIL_OFFLINE;
    mc.session.last_will.qos            = 1;
    mc.session.last_will.retain         = 1;
    mc.network.disable_auto_reconnect   = true;   // our own 1 -> 60 s backoff
    mc.network.timeout_ms               = 10000;
    mc.task.priority                    = CLIENT_PRIO;
    mc.task.stack_size                  = CLIENT_STACK;
    mc.buffer.size                      = IN_MAX;
    mc.buffer.out_size                  = 4096;
    mc.outbox.limit                     = OUTBOX_LIMIT;

    esp_mqtt_client_handle_t cl = esp_mqtt_client_init(&mc);   // copies every string
    if (!cl) {
        ESP_LOGE(TAG, "client init failed (uri \"%s\")", uri);
        return;
    }
    const uint32_t gen = s_client_gen.fetch_add(1) + 1;
    esp_mqtt_client_register_event(cl, MQTT_EVENT_ANY, on_event,
                                   reinterpret_cast<void *>((uintptr_t)gen));
    xSemaphoreTakeRecursive(s_cmx, portMAX_DELAY);
    s_client = cl;
    xSemaphoreGiveRecursive(s_cmx);
    s_backoff_ms   = BACKOFF_MIN_MS;
    s_reconnect_at = 0;
    if (esp_mqtt_client_start(cl) != ESP_OK) {
        ESP_LOGE(TAG, "client start failed");
        teardown(false);
        return;
    }
    ESP_LOGI(TAG, "connecting to %s as %s", uri, s_id);
}

bool same_conn(const Conn &a, const Conn &b)
{
    return strcmp(a.uri, b.uri) == 0 && strcmp(a.user, b.user) == 0 &&
           strcmp(a.pass, b.pass) == 0 && strcmp(a.site, b.site) == 0;
}

void apply_op()
{
    Conn want;
    bool on;
    xSemaphoreTake(s_want_mx, portMAX_DELAY);
    want = s_want;
    on   = s_want_on;
    xSemaphoreGive(s_want_mx);
    if (!on) {
        if (s_client) ESP_LOGI(TAG, "stopping");
        teardown(true);
    } else if (!s_client || !same_conn(want, s_cur)) {
        teardown(true);
        create(want);
    }
    memset(want.pass, 0, sizeof(want.pass));
}

// ---------------------------------------------------------------------
// incoming (MQTT task)
// ---------------------------------------------------------------------
int pending_alloc()
{
    for (int i = 0; i < PENDING_MAX; ++i) {
        if (!s_pending[i].used) return i;
    }
    return -1;
}

// goto_preset / stop: through the control loop's command switch.
void remote_command(uint8_t type, const void *pl, uint8_t len, const char *req)
{
    const int slot = pending_alloc();
    if (slot < 0) {
        publish_reject(req, "busy");
        return;
    }
    const int seq = bridge::post_remote_command(type, pl, len);
    if (seq < 0) {
        publish_reject(req, "busy");
        return;
    }
    Pending &p = s_pending[slot];
    p.used     = true;
    p.seq      = (uint8_t)seq;
    p.type     = type;
    p.deadline = now_ms() + REMOTE_TIMEOUT_MS;
    strlcpy(p.req, req, sizeof(p.req));
}

const char *ack_reason(uint8_t status)
{
    switch (status) {
    case HATBUS_ERR_BAD_SLOT:       return "bad_preset";
    case HATBUS_ERR_EMPTY_SLOT:     return "empty_slot";
    case HATBUS_ERR_NOT_CALIBRATED: return "not_calibrated";
    case HATBUS_ERR_OUT_OF_LIMITS:  return "out_of_limits";
    case HATBUS_ERR_BUSY:           return "busy";
    case HATBUS_ERR_UNSUPPORTED:    return "unsupported";
    case HATBUS_ERR_FAULT:          return "fault";
    case HATBUS_ERR_BAD_ARG:        return "invalid_args";
    default:                        return "failed";
    }
}

void handle_remote_acks()
{
    hatbus_ack_t a;
    while (bridge::take_remote_ack(&a)) {
        for (Pending &p : s_pending) {
            if (!p.used || p.seq != a.cmd_seq || p.type != a.cmd_type) continue;
            p.used = false;
            if (a.status == HATBUS_OK) accept(p.req, REQ_STATE_DELAY_MS);
            else                       publish_reject(p.req, ack_reason(a.status));
            break;
        }
    }
    const int64_t now = now_ms();
    for (Pending &p : s_pending) {
        if (p.used && now >= p.deadline) {
            p.used = false;
            publish_reject(p.req, bridge::outputs_disabled() ? "fault" : "timeout");
        }
    }
}

bool is_state_key(const char *k)
{
    static const char *const KEYS[] = { "height", "moving", "motion", "calibrated",
                                        "limit_min", "limit_max", "presets", "fault",
                                        "fault_reason", "cooldown" };
    for (const char *s : KEYS) {
        if (strcmp(k, s) == 0) return true;
    }
    return false;
}

// ---- light keys (a `set` without an action) ----
bool is_light_key(const char *k)
{
    static const char *const KEYS[] = { "light", "brightness", "color_temp",
                                        "light_l1", "brightness_l1",
                                        "light_l2", "brightness_l2" };
    for (const char *s : KEYS) {
        if (strcmp(k, s) == 0) return true;
    }
    return false;
}

// "ON" / "OFF" / "TOGGLE" (any case) or a JSON boolean -> 1 / 0, -1 = bad.
int parse_onoff(const cJSON *v, bool now_on)
{
    if (cJSON_IsBool(v)) return cJSON_IsTrue(v) ? 1 : 0;
    if (!cJSON_IsString(v) || !v->valuestring) return -1;
    if (strcasecmp(v->valuestring, "ON") == 0)     return 1;
    if (strcasecmp(v->valuestring, "OFF") == 0)    return 0;
    if (strcasecmp(v->valuestring, "TOGGLE") == 0) return now_on ? 0 : 1;
    return -1;
}

// 0..254 -> percent, -1 = bad.
int parse_brightness(const cJSON *v)
{
    if (!cJSON_IsNumber(v) || v->valuedouble < 0 || v->valuedouble > payload::LIGHT_BRI_MAX) {
        return -1;
    }
    return payload::light_bri_to_pct((int)(v->valuedouble + 0.5));
}

// `{"light":"ON","brightness":128,"color_temp":250}` and the `_l1` / `_l2`
// forms. Turned into one CMD_SET_LIGHT, which the control loop applies
// like the panel's. A brightness above 0 without an on/off key switches
// the light on (as Zigbee2MQTT lights do).
void handle_light_set(const cJSON *j, const char *req)
{
    DeskState d;
    bridge::desk_snapshot(&d);
    const uint8_t type = payload::desk_light_type(d);
    hatbus_light_t l = {};
    bool on_given[2] = { false, false };
    bool bri_on[2]   = { false, false };
    const char *why = nullptr;

    for (const cJSON *it = j->child; it && !why; it = it->next) {
        const char *k = it->string ? it->string : "";
        int ch = -1;                           // 0 / 1 = channel, 2 = colour temperature
        bool is_bri = false;
        if (type == HATBUS_LIGHT_TYPE_CCT) {
            if      (strcmp(k, "light") == 0)      ch = 0;
            else if (strcmp(k, "brightness") == 0) { ch = 0; is_bri = true; }
            else if (strcmp(k, "color_temp") == 0) ch = 2;
        } else if (type == HATBUS_LIGHT_TYPE_DUAL) {
            if      (strcmp(k, "light_l1") == 0)      ch = 0;
            else if (strcmp(k, "brightness_l1") == 0) { ch = 0; is_bri = true; }
            else if (strcmp(k, "light_l2") == 0)      ch = 1;
            else if (strcmp(k, "brightness_l2") == 0) { ch = 1; is_bri = true; }
        }
        if (ch < 0) {
            // A light key of another light type does not exist here.
            why = is_state_key(k) ? "read_only" : "unknown_key";
        } else if (ch == 2) {
            if (!cJSON_IsNumber(it) || it->valuedouble < 100 || it->valuedouble > 1000) {
                why = "invalid_args";
            } else {
                l.cct_k = (uint16_t)payload::light_mired_to_k((int)(it->valuedouble + 0.5));
                l.set  |= HATBUS_LIGHT_SET_CCT;
            }
        } else if (is_bri) {
            const int pct = parse_brightness(it);
            if (pct < 0) {
                why = "invalid_args";
            } else {
                if (ch == 0) { l.brightness  = (uint8_t)pct; l.set |= HATBUS_LIGHT_SET_BRIGHTNESS; }
                else         { l.brightness2 = (uint8_t)pct; l.set |= HATBUS_LIGHT_SET_BRIGHTNESS2; }
                bri_on[ch] = pct > 0;
            }
        } else {
            const int on = parse_onoff(it, ch == 0 ? d.light.on != 0 : d.light.on2 != 0);
            if (on < 0) {
                why = "invalid_args";
            } else {
                if (ch == 0) { l.on  = (uint8_t)on; l.set |= HATBUS_LIGHT_SET_ON; }
                else         { l.on2 = (uint8_t)on; l.set |= HATBUS_LIGHT_SET_ON2; }
                on_given[ch] = true;
            }
        }
    }
    if (why) {
        publish_reject(req, why);
        return;
    }
    if (bri_on[0] && !on_given[0]) { l.on  = 1; l.set |= HATBUS_LIGHT_SET_ON; }
    if (bri_on[1] && !on_given[1]) { l.on2 = 1; l.set |= HATBUS_LIGHT_SET_ON2; }
    remote_command(HATBUS_CMD_SET_LIGHT, &l, sizeof(l), req);
}

void handle_set(const char *data, int len)
{
    cJSON *j = cJSON_ParseWithLength(data, len);
    if (!j || !cJSON_IsObject(j)) {
        cJSON_Delete(j);
        publish_reject(nullptr, "invalid_json");
        return;
    }
    char req[REQ_MAX + 1] = "";
    const cJSON *r = cJSON_GetObjectItemCaseSensitive(j, "req");
    if (r) {
        if (!cJSON_IsString(r) || !r->valuestring || strlen(r->valuestring) > REQ_MAX) {
            cJSON_Delete(j);
            publish_reject(nullptr, "invalid_req");
            return;
        }
        strlcpy(req, r->valuestring, sizeof(req));
    }
    cJSON_DeleteItemFromObjectCaseSensitive(j, "req");
    cJSON_DeleteItemFromObjectCaseSensitive(j, "ts");

    const cJSON *act = cJSON_GetObjectItemCaseSensitive(j, "action");
    if (!j->child) {
        publish_reject(req, "empty_set");
    } else if (!act && is_light_key(j->child->string) &&
               bridge_light_type() != HATBUS_LIGHT_TYPE_NONE) {
        handle_light_set(j, req);
    } else if (!act) {
        // Every other state key is read-only (access 1).
        publish_reject(req, is_state_key(j->child->string) ? "read_only" : "unknown_key");
    } else if (!cJSON_IsString(act) || !act->valuestring) {
        publish_reject(req, "unknown_action");
    } else {
        const char *a = act->valuestring;
        ESP_LOGI(TAG, "action %s%s%s", a, req[0] ? ", req " : "", req);
        if (strcmp(a, "goto_preset") == 0) {
            const cJSON *p = cJSON_GetObjectItemCaseSensitive(j, "preset");
            const double v = cJSON_IsNumber(p) ? p->valuedouble : -1;
            if (v < 1 || v > HATBUS_PRESET_COUNT || v != (double)(int)v) {
                publish_reject(req, "bad_preset");
            } else {
                const hatbus_slot_t s = { (uint8_t)((int)v - 1) };
                remote_command(HATBUS_CMD_GOTO_PRESET, &s, sizeof(s), req);
            }
        } else if (strcmp(a, "stop") == 0) {
            remote_command(HATBUS_CMD_STOP, nullptr, 0, req);
        } else if (strcmp(a, "reboot") == 0) {
            accept(req, 0);
            publish_state();
            cJSON_Delete(j);
            sys::restart("mqtt reboot");
        } else if (strcmp(a, "portal") == 0) {
            // Never open the AP from the network while its password is
            // still the shared default (anyone on the LAN could expose it).
            if (prov::ap_pass_is_default()) {
                publish_reject(req, "default_ap_pass");
            } else {
                wifi::request_portal(true);
                accept(req, 0);
            }
        } else if (strcmp(a, "ota") == 0) {
            const char *why = ota::start_from_mqtt(j);
            if (why) publish_reject(req, why);
            else     accept(req, 0);
        } else if (strcmp(a, "log_level") == 0) {
            const cJSON *l = cJSON_GetObjectItemCaseSensitive(j, "level");
            if (cJSON_IsString(l) && l->valuestring && rlog::set_level(l->valuestring)) {
                accept(req, 0);
            } else {
                publish_reject(req, "bad_level");
            }
        } else if (strcmp(a, "light_type") == 0) {
            // Stored like any setting; the control loop then switches the
            // light over (and off), and meta / discovery follow.
            const cJSON *t = cJSON_GetObjectItemCaseSensitive(j, "type");
            if (cJSON_IsString(t) && t->valuestring &&
                payload::light_type_from_name(t->valuestring) >= 0 &&
                config::set("light_type", t->valuestring) == ESP_OK) {
                accept(req, REQ_STATE_DELAY_MS);
            } else {
                publish_reject(req, "invalid_args");
            }
        } else {
            publish_reject(req, "unknown_action");
        }
    }
    cJSON_Delete(j);
}

void handle_in(InMsg *m)
{
    if (strcmp(m->topic, s_t_set) == 0) {
        handle_set(m->data, m->data_len);
    } else if (strcmp(m->topic, s_t_get) == 0) {
        s_state_force = true;                  // Z2M style: any get republishes
    } else if (strcmp(m->topic, T_HA_STATUS) == 0) {
        if (m->data_len == 6 && strncmp(m->data, "online", 6) == 0 &&
            config::ha_disc_effective()) {
            ESP_LOGI(TAG, "Home Assistant online - rediscovery");
            publish_meta_and_discovery();
            s_state_force = true;
        }
    }
}

// ---------------------------------------------------------------------
// state scheduling
// ---------------------------------------------------------------------
void maybe_publish_state(int64_t now)
{
    DeskState d;
    bridge::desk_snapshot(&d);
    const bool changed = !s_pub_desk_valid || memcmp(&d, &s_pub_desk, sizeof(d)) != 0;
    const bool heartbeat = now - s_last_state_ms >= HEARTBEAT_MS;
    if (!changed && !s_state_force && !heartbeat) return;
    const int64_t gap = payload::desk_moving(d) ? STATE_GAP_MOVING_MS : STATE_GAP_IDLE_MS;
    int64_t due = s_last_state_ms + gap;
    if (s_req_due_ms > due) due = s_req_due_ms;
    if (now >= due) publish_state();
}

// Next moment the task has something time-based to do.
int64_t next_wake(int64_t now)
{
    int64_t w = now + 1000;
    if (s_ready.load()) {
        DeskState d;
        bridge::desk_snapshot(&d);
        if (!s_pub_desk_valid || s_state_force || memcmp(&d, &s_pub_desk, sizeof(d)) != 0) {
            const int64_t gap = payload::desk_moving(d) ? STATE_GAP_MOVING_MS
                                                        : STATE_GAP_IDLE_MS;
            int64_t due = s_last_state_ms + gap;
            if (s_req_due_ms > due) due = s_req_due_ms;
            if (due < w) w = due;
        }
    }
    for (const Pending &p : s_pending) {
        if (p.used && p.deadline < w) w = p.deadline;
    }
    if (s_reconnect_at && s_reconnect_at < w) w = s_reconnect_at;
    return w;
}

void store_name_from_panel()
{
    char name[HATBUS_DEV_NAME_MAX];
    if (!bridge::take_set_name(name, sizeof(name))) return;
    const esp_err_t e = config::set("name", name);
    if (e == ESP_OK) ESP_LOGI(TAG, "name set from the panel: \"%s\"", name);
    else             ESP_LOGW(TAG, "storing the name failed: %s", config::err_str(e));
}

void store_light_type_from_panel()
{
    uint8_t t;
    if (!bridge::take_set_light_type(&t)) return;
    const char *v = payload::light_type_name(t);
    const esp_err_t e = config::set("light_type", v);
    if (e == ESP_OK) ESP_LOGI(TAG, "light type set from the panel: %s", v);
    else             ESP_LOGW(TAG, "storing the light type failed: %s", config::err_str(e));
}

// config::on_change (committing task): only bits and small copies.
void on_config_change(const char *key)
{
    if (strcmp(key, "light_type") == 0) {
        bridge::refresh_light_type();          // the control loop picks it up
    } else if (strcmp(key, "name") == 0) {
        bridge::refresh_identity();            // EVT_NET to the panel
        meta_changed();
    } else if (strcmp(key, "ha_disc") == 0 || strcmp(key, "site") == 0) {
        meta_changed();
    } else if (strcmp(key, "mqtt_uri") == 0) {
        char uri[8];
        config::get_str("mqtt_uri", uri, sizeof(uri));
        s_uri_set.store(uri[0] != '\0');
    }
}

void drain_events()
{
    char *txt;
    while (xQueueReceive(s_event_q, &txt, 0) == pdTRUE) {
        if (s_connected.load()) pub(s_t_event, txt, 1, false);
        cJSON_free(txt);
    }
}

void task(void *)
{
    for (;;) {
        const int64_t now0 = now_ms();
        const int64_t wake = next_wake(now0);
        const TickType_t wait = wake > now0 ? pdMS_TO_TICKS(wake - now0) : 0;
        const EventBits_t b = xEventGroupWaitBits(s_ev, B_ALL, pdTRUE, pdFALSE,
                                                  wait > 0 ? wait : 1);
        if (s_restarting.load()) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        if (b & B_OP) apply_op();

        // Name from the panel (works with MQTT off, too).
        store_name_from_panel();
        store_light_type_from_panel();

        if (b & B_DISCONNECTED) {
            if (s_client && !s_connected.load()) {
                ESP_LOGW(TAG, "disconnected - retry in %d s", s_backoff_ms / 1000);
                s_reconnect_at = now_ms() + s_backoff_ms;
                s_backoff_ms   = s_backoff_ms * 2 > BACKOFF_MAX_MS ? BACKOFF_MAX_MS
                                                                   : s_backoff_ms * 2;
                // Commands waiting for the control loop: their answer has
                // nowhere to go; the timeout path drops them quietly.
            }
        }
        if (s_client && !s_connected.load() && s_reconnect_at &&
            now_ms() >= s_reconnect_at) {
            s_reconnect_at = esp_mqtt_client_reconnect(s_client) == ESP_OK
                                 ? 0 : now_ms() + 1000;
        }
        if ((b & B_CONNECTED) && s_client && s_connected.load()) {
            s_backoff_ms = BACKOFF_MIN_MS;
            connect_sequence();
        }

        InMsg *m;
        while (xQueueReceive(s_in_q, &m, 0) == pdTRUE) {
            if (s_ready.load()) handle_in(m);
            free(m);
        }
        handle_remote_acks();
        if (!s_ready.load()) {
            // Nothing to send; drop events (the connect sequence republishes
            // everything that matters).
            char *txt;
            while (xQueueReceive(s_event_q, &txt, 0) == pdTRUE) cJSON_free(txt);
            continue;
        }
        if (b & B_META) publish_meta_and_discovery();
        drain_events();
        const int64_t now = now_ms();
        maybe_publish_state(now);
        if ((b & B_DIAG) || now - s_last_diag_ms >= DIAG_PERIOD_MS) publish_diag();
    }
}

} // namespace

// ---------------------------------------------------------------------
// API
// ---------------------------------------------------------------------
void init()
{
    static bool done = false;
    if (done) return;
    done = true;
    s_ev        = xEventGroupCreate();
    s_in_q      = xQueueCreate(8, sizeof(InMsg *));
    s_event_q   = xQueueCreate(16, sizeof(char *));
    s_want_mx   = xSemaphoreCreateMutex();
    s_cmx       = xSemaphoreCreateRecursiveMutex();
    strlcpy(s_id, config::device_id(), sizeof(s_id));
    make_topics("");
    char uri[8];
    config::get_str("mqtt_uri", uri, sizeof(uri));
    s_uri_set.store(uri[0] != '\0');
    config::on_change(on_config_change);
    xTaskCreatePinnedToCore(task, "mqtt", TASK_STACK, nullptr, TASK_PRIO, nullptr, NET_CORE);
}

void start(const config::Settings &s)
{
    if (!s_want_mx) return;
    xSemaphoreTake(s_want_mx, portMAX_DELAY);
    strlcpy(s_want.uri, s.mqtt_uri, sizeof(s_want.uri));
    strlcpy(s_want.user, s.mqtt_user, sizeof(s_want.user));
    strlcpy(s_want.pass, s.mqtt_pass, sizeof(s_want.pass));
    strlcpy(s_want.site, s.site, sizeof(s_want.site));
    s_want_on = s.mqtt_uri[0] != '\0';
    s_active.store(s_want_on);
    xSemaphoreGive(s_want_mx);
    set_bits(B_OP);
}

void stop()
{
    if (!s_want_mx) return;
    xSemaphoreTake(s_want_mx, portMAX_DELAY);
    s_want_on = false;
    memset(s_want.pass, 0, sizeof(s_want.pass));
    s_active.store(false);
    xSemaphoreGive(s_want_mx);
    set_bits(B_OP);
}

bool configured() { return s_uri_set.load(); }
bool connected()  { return s_active.load() && s_connected.load(); }
bool ready()      { return s_active.load() && s_ready.load(); }

void on_ready(void (*cb)())
{
    if (!cb) return;
    const int n = s_n_ready_cbs.load();
    if (n >= READY_CBS_MAX) {
        ESP_LOGE(TAG, "too many on_ready callbacks");
        return;
    }
    s_ready_cbs[n] = cb;
    s_n_ready_cbs.store(n + 1);
}

bool publish_event(cJSON *obj)
{
    if (!obj) return false;
    if (!s_event_q || !s_connected.load()) {
        cJSON_Delete(obj);
        ESP_LOGW(TAG, "event dropped (offline)");
        return false;
    }
    const int64_t ts = unix_ts();
    if (ts > 0 && !cJSON_GetObjectItemCaseSensitive(obj, "ts")) {
        cJSON_AddNumberToObject(obj, "ts", (double)ts);
    }
    char *txt = cJSON_PrintUnformatted(obj);
    cJSON_Delete(obj);
    if (!txt) return false;
    if (xQueueSend(s_event_q, &txt, 0) != pdTRUE) {
        cJSON_free(txt);
        ESP_LOGW(TAG, "event dropped (queue full)");
        return false;
    }
    set_bits(B_EVENT);
    return true;
}

void state_changed() { set_bits(B_STATE); }
void meta_changed()  { set_bits(B_META); }
void diag_changed()  { set_bits(B_DIAG); }

bool publish_log(const char *line, size_t len)
{
    if (!connected() || len == 0 || !s_cmx) return false;
    if (xSemaphoreTakeRecursive(s_cmx, pdMS_TO_TICKS(100)) != pdTRUE) return false;
    int id = -1;
    if (s_client && s_connected.load()) {
        id = esp_mqtt_client_publish(s_client, s_t_log, line, (int)len, 0, 0);
    }
    xSemaphoreGiveRecursive(s_cmx);
    return id >= 0;
}

const char *state_name()
{
    if (!s_uri_set.load()) return "disabled";
    return connected() ? "connected" : "connecting";
}

bool broker(char *buf, size_t len)
{
    config::get_str("mqtt_uri", buf, len);
    return buf[0] != '\0';
}

void before_restart()
{
    s_restarting.store(true);          // the MQTT task publishes nothing more
    if (!connected() || !s_cmx) return;
    if (xSemaphoreTakeRecursive(s_cmx, pdMS_TO_TICKS(300)) != pdTRUE) return;
    int id = -1;
    if (s_client && s_connected.load()) {
        id = esp_mqtt_client_publish(s_client, s_t_avail, payload::AVAIL_OFFLINE, 0, 1, 1);
    }
    xSemaphoreGiveRecursive(s_cmx);
    if (wait_puback(id, OFFLINE_WAIT_MS)) ESP_LOGI(TAG, "offline announced");
}

} // namespace hat::net::mqtt

// Net task: Wi-Fi STA through the ESP32-C6, link proof, SNTP + wall clock,
// pairing (SoftAP) orchestration, MQTT lifecycle, periodic update checks.
//
// Rules this module lives by (all bench-learned on this hardware family):
//  * esp_event handlers run on sys_evt (2304 B stack): they only set
//    event-group bits / atomics. All logging and esp_wifi_* reads happen
//    here, on the net task.
//  * WIFI_FAST_SCAN joins the first matching AP, not the strongest:
//    ALL_CHANNEL_SCAN + CONNECT_AP_BY_SIGNAL.
//  * HT40 on a crowded 2.4 GHz band collapses bulk transfers: force HT20
//    before esp_wifi_start(). WIFI_PS_NONE only sticks when set after
//    GOT_IP, so it is (re)asserted there and read back.
//  * "associated + IP" is not "network works" (stale AP session after a
//    hard reset drops IP traffic for minutes): the link counts as UP only
//    after a gateway ping reply, an SNTP answer or a broker connect;
//    otherwise disconnect (the deauth clears the AP's stale session) and
//    reconnect. The gateway ping is our own raw ICMP socket polled by this
//    task: esp_ping creates an unpinned task (xTaskCreate, priority 2) that
//    could preempt the control loop on CPU0.
//  * Reconnect forever with backoff. Nothing here ever touches motion.
//  * Wi-Fi set-up from the panel display: the panel asks for a scan, the
//    user picks a network and types the password there; the join is tried
//    with the new credentials and they are stored only once an IP arrives.
//    On failure the previous network is restored. The password is never
//    logged.
//  * Settings changed elsewhere (console, portal) arrive as
//    EV_CONFIG_CHANGED: the net task reloads them and reconnects Wi-Fi or
//    restarts MQTT only when their values really changed.
//  * The console asks for scans and the portal through event bits; esp_wifi
//    is only ever driven from this task.
//  * Identity: DHCP hostname and mDNS host = device id
//    ({id}.local), mDNS instance = `name`. mDNS starts with the first IP
//    (STA or setup AP).
//  * Setup portal: SoftAP SSID = id, WPA2, 2 clients,
//    password `ap_pass` or the shared default. APSTA: the STA keeps its
//    configured network while the AP is up (the AP follows the STA channel).
//    Opens by itself only at boot of an unconfigured desk - silently, i.e.
//    not announced to the panel, so it neither wakes nor holds the display;
//    the panel's "Use phone" announces it (QR with SSID + password).
//    15 min window, pushed out while a phone is connected or a test runs,
//    closed 30 s after a successful save. Credentials from the portal are
//    tested in RAM first; only a working network commits the whole form.

#include <atomic>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_wifi.h"
#include "lwip/inet_chksum.h"
#include "lwip/ip_addr.h"
#include "lwip/prot/icmp.h"
#include "lwip/prot/ip4.h"
#include "lwip/sockets.h"
#include "mdns.h"
#include "net_internal.hpp"
#include "net_portal_form.hpp"

namespace hat::net::wifi {

static const char *TAG = "net";

namespace {

// ---- Timing ----
constexpr int64_t CONNECT_TIMEOUT_MS  = 30000;   // esp_wifi_connect -> CONNECTED
constexpr int64_t IP_TIMEOUT_MS       = 20000;   // CONNECTED -> GOT_IP
constexpr int64_t PROOF_TIMEOUT_MS    = 8000;    // GOT_IP -> real traffic
constexpr int     BACKOFF_MIN_MS      = 2000;
constexpr int     BACKOFF_MAX_MS      = 60000;
constexpr int64_t INIT_RETRY_MS       = 10000;   // esp_wifi_init (C6 not up yet)
// Portal window: 15 minutes. While a phone
// is connected or a test runs it does not expire; afterwards at least
// PORTAL_GRACE_MS remain.
constexpr int64_t PORTAL_WINDOW_MS    = 15LL * 60 * 1000;
constexpr int64_t PORTAL_GRACE_MS     = 2LL * 60 * 1000;
constexpr int64_t PORTAL_CLOSE_DELAY_MS = 30000; // after a successful save
constexpr uint8_t AP_MAX_CLIENTS      = 2;
constexpr int     GW_PINGS            = 8;       // link proof: echo requests ...
constexpr int64_t GW_PING_INTERVAL_MS = 700;     // ... this far apart
constexpr uint16_t GW_PING_ID         = 0x4854;  // ICMP id of the link proof
constexpr int64_t RSSI_PERIOD_MS      = 10000;
constexpr int     RSSI_REPORT_STEP_DB = 5;       // EVT_NET only on real change
constexpr uint8_t AP_CHANNEL          = 6;
constexpr int64_t SCAN_TIMEOUT_MS     = 15000;   // esp_wifi_scan_start -> SCAN_DONE
constexpr uint16_t SCAN_RECORDS_MAX   = 40;      // read before dedupe / trimming
constexpr int64_t HOLD                = INT64_MAX;  // "no deadline"

enum class Sta { Idle, Connecting, WaitIp, Proving, Up, Backoff };

config::Settings  s_cfg;
esp_netif_t      *s_sta_netif = nullptr;
esp_netif_t      *s_ap_netif  = nullptr;
bool              s_wifi_ready = false;
bool              s_configured = false;
Sta               s_state      = Sta::Idle;
int64_t           s_deadline   = 0;
int               s_backoff_ms = BACKOFF_MIN_MS;
int               s_proof_failures = 0;
bool              s_pairing    = false;      // setup AP + portal up
bool              s_portal_announced = false; // the panel shows the QR
bool              s_auto_portal_done = false; // boot-time auto-open happened
int64_t           s_pair_deadline = 0;
int64_t           s_portal_close_at = 0;
int               s_gw_sock    = -1;         // link proof: raw ICMP socket
uint32_t          s_gw_ip      = 0;
int               s_gw_sent    = 0;
int64_t           s_gw_next    = 0;
bool              s_mdns       = false;      // mDNS responder running
uint32_t          s_ip_reported = UINT32_MAX; // last address given to the bridge
int8_t            s_rssi       = 0;
int64_t           s_next_rssi  = 0;
bool              s_sntp_started = false;
int64_t           s_last_ip_ms = 0;          // last time an IP was held (wifi_noip_h)
uint32_t          s_ip4        = 0;          // STA address while Proving/Up
config::Settings  s_cfg_new;                 // scratch for reloads (keeps it off the stack)

// Panel-driven scan / join.
bool              s_scanning   = false;
bool              s_scan_panel = false;      // the running scan answers the panel
bool              s_scan_console = false;    // ... and/or the console
int64_t           s_scan_deadline = 0;
bool              s_scan_held_sta = false;   // reconnect attempt paused by the scan
bool              s_joining    = false;
enum class JoinSrc { Panel, Portal };
JoinSrc           s_join_src   = JoinSrc::Panel;
prov::Pending    *s_pending    = nullptr;    // portal test: what to commit on success
char              s_prev_ssid[sizeof(config::Settings::wifi_ssid)] = "";
char              s_prev_pass[sizeof(config::Settings::wifi_pass)] = "";

std::atomic<bool> s_link_up{false};
std::atomic<bool> s_ever_ip{false};
std::atomic<int>  s_disc_reason{0};
std::atomic<bool> s_time_synced{false};
std::atomic<int>  s_ap_clients{0};           // phones on the setup AP

// Portal test hand-over (httpd task <-> net task), guarded by s_try_mux.
portMUX_TYPE      s_try_mux = portMUX_INITIALIZER_UNLOCKED;
prov::Pending    *s_try_req = nullptr;       // queued, not yet taken
TryStatus         s_try_st  = { TryPhase::Idle, "", "" };

// Status snapshot for the console (written by the net task, read anywhere).
struct Status {
    const char *state;
    char        ssid[33];
    bool        assoc;
    int         rssi;
    uint32_t    ip4;
    bool        portal;
};
portMUX_TYPE s_st_mux = portMUX_INITIALIZER_UNLOCKED;
Status       s_st = { "unconfigured", "", false, 0, 0, false };

// Console scan hand-over (console task <-> net task), guarded by s_cscan_mux.
portMUX_TYPE      s_cscan_mux = portMUX_INITIALIZER_UNLOCKED;
SemaphoreHandle_t s_cscan_done = nullptr;
SemaphoreHandle_t s_cscan_lock = nullptr;    // one waiting caller at a time
ScanAp           *s_cscan_out = nullptr;    // nullptr = nobody waiting
size_t            s_cscan_max = 0;
size_t            s_cscan_n = 0;
esp_err_t         s_cscan_err = ESP_OK;

const char *state_name(Sta s)
{
    switch (s) {
    case Sta::Idle:       return "idle";
    case Sta::Connecting: return "connecting";
    case Sta::WaitIp:     return "wait-ip";
    case Sta::Proving:    return "proving";
    case Sta::Up:         return "up";
    case Sta::Backoff:    return "backoff";
    }
    return "?";
}

// ---- sys_evt context: bits only, no logging ----
void on_event(void *, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT) {
        switch (id) {
        case WIFI_EVENT_STA_CONNECTED:
            xEventGroupSetBits(g_events, EV_STA_CONNECTED);
            break;
        case WIFI_EVENT_SCAN_DONE:
            xEventGroupSetBits(g_events, EV_SCAN_DONE);
            break;
        case WIFI_EVENT_STA_DISCONNECTED:
            if (data) {
                s_disc_reason.store(
                    static_cast<wifi_event_sta_disconnected_t *>(data)->reason);
            }
            xEventGroupSetBits(g_events, EV_STA_DISCONNECTED);
            break;
        case WIFI_EVENT_AP_STACONNECTED:
            s_ap_clients.fetch_add(1);
            break;
        case WIFI_EVENT_AP_STADISCONNECTED:
            if (s_ap_clients.fetch_sub(1) <= 0) s_ap_clients.store(0);
            break;
        default:
            break;
        }
    } else if (base == IP_EVENT) {
        if (id == IP_EVENT_STA_GOT_IP)  xEventGroupSetBits(g_events, EV_GOT_IP);
        if (id == IP_EVENT_STA_LOST_IP) xEventGroupSetBits(g_events, EV_LOST_IP);
    }
}

// lwIP / ping task contexts: bits only.
void on_sntp_sync(struct timeval *)
{
    s_time_synced.store(true);
    xEventGroupSetBits(g_events, EV_SNTP_SYNC);
}

// ---- helpers (net task) ----
void publish_net()
{
    const bool up = s_link_up.load();
    const uint8_t w = up ? HATBUS_LINK_UP : HATBUS_LINK_DOWN;
    const uint8_t m = s_cfg.mqtt_uri[0] == '\0' ? HATBUS_LINK_UNUSED
                    : mqtt::connected()   ? HATBUS_LINK_UP
                                          : HATBUS_LINK_DOWN;
    bridge::set_net(w, m, up ? s_rssi : 0);
}

void apply_tz()
{
    setenv("TZ", s_cfg.tz, 1);
    tzset();
}

void apply_country()
{
    // MANUAL policy, 802.11d off: the configured country wins over
    // whatever an AP advertises.
    const esp_err_t e = esp_wifi_set_country_code(s_cfg.wifi_cc, false);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "country code %s: %s", s_cfg.wifi_cc, esp_err_to_name(e));
    }
}

// Days since 1970-01-01 of a civil date (H. Hinnant's algorithm).
int days_from_civil(int y, unsigned m, unsigned d)
{
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int)doe - 719468;
}

void update_clock()
{
    hatbus_clock_t c = {};
    const time_t t = time(nullptr);
    if (s_time_synced.load() && t > 1700000000) {
        struct tm lt;
        localtime_r(&t, &lt);
        c.valid  = 1;
        c.hour   = (uint8_t)lt.tm_hour;
        c.minute = (uint8_t)lt.tm_min;
        c.day    = (uint16_t)days_from_civil(lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday);
    }
    bridge::set_clock(c);
}

// ---- link proof: gateway ping, polled from the net task ----
void ping_stop()
{
    if (s_gw_sock >= 0) {
        icmp_close(s_gw_sock);
        s_gw_sock = -1;
    }
}

void ping_gateway()
{
    ping_stop();
    esp_netif_ip_info_t ip;
    if (esp_netif_get_ip_info(s_sta_netif, &ip) != ESP_OK || ip.gw.addr == 0) return;
    s_gw_sock = icmp_open();
    if (s_gw_sock < 0) {
        ESP_LOGW(TAG, "gateway ping: no socket (SNTP / broker still prove the link)");
        return;
    }
    s_gw_ip   = ip.gw.addr;
    s_gw_sent = 0;
    s_gw_next = now_ms();
}

void on_link_proven(const char *by);

// Each loop pass: collect replies, send the next request when due.
void ping_tick(int64_t now)
{
    if (s_gw_sock < 0) return;
    uint16_t seq = 0;
    if (icmp_recv(s_gw_sock, s_gw_ip, GW_PING_ID, 0, &seq)) {
        ping_stop();
        on_link_proven("gateway ping");
        return;
    }
    if (s_gw_sent < GW_PINGS && now >= s_gw_next) {
        icmp_send(s_gw_sock, s_gw_ip, GW_PING_ID, (uint16_t)++s_gw_sent);
        s_gw_next = now + GW_PING_INTERVAL_MS;
    }
}

// ---- identity: mDNS + the address shown on the panel ----
void mdns_up(const char *why)
{
    if (s_mdns) return;
    esp_err_t e = mdns_init();
    if (e == ESP_OK) e = mdns_hostname_set(config::device_id());
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "mDNS not started: %s", esp_err_to_name(e));
        mdns_free();
        return;
    }
    char name[sizeof(s_cfg.name) + 16];
    config::device_name(name, sizeof(name));
    mdns_instance_name_set(name);
    s_mdns = true;
    ESP_LOGI(TAG, "mDNS: %s.local, instance \"%s\" (%s)", config::device_id(), name, why);
}

void mdns_rename()
{
    if (!s_mdns) return;
    char name[sizeof(s_cfg.name) + 16];
    config::device_name(name, sizeof(name));
    const esp_err_t e = mdns_instance_name_set(name);
    ESP_LOGI(TAG, "mDNS instance \"%s\"%s", name, e == ESP_OK ? "" : " (failed)");
}

// Station address for the panel (EVT_NET); 0 = none. Only on change.
void report_ip(uint32_t ip4)
{
    if (ip4 == s_ip_reported) return;
    s_ip_reported = ip4;
    uint8_t b[4];
    memcpy(b, &ip4, sizeof(b));            // network order = a.b.c.d
    bridge::set_net_ip(b);
}

void set_bw_ht20(wifi_interface_t ifx, const char *when)
{
    const esp_err_t e = esp_wifi_set_bandwidth(ifx, WIFI_BW_HT20);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "set_bandwidth(HT20, %s) %s: %s",
                 ifx == WIFI_IF_STA ? "STA" : "AP", when, esp_err_to_name(e));
    }
}

bool wifi_bringup()
{
    wifi_init_config_t wc = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t e = esp_wifi_init(&wc);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "esp_wifi_init: %s — C6 not reachable yet, retry in %d s",
                 esp_err_to_name(e), (int)(INIT_RETRY_MS / 1000));
        return false;
    }
    // Credentials live in OUR NVS; don't let the C6 keep its own copy.
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    e = esp_wifi_set_mode(WIFI_MODE_STA);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_set_mode(STA): %s", esp_err_to_name(e));
        esp_wifi_deinit();
        return false;
    }
    const bool bw_ok = esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW_HT20) == ESP_OK;
    e = esp_wifi_start();
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_start: %s", esp_err_to_name(e));
        esp_wifi_deinit();
        return false;
    }
    if (!bw_ok) set_bw_ht20(WIFI_IF_STA, "after start");
    apply_country();
    wifi_bandwidth_t bw = WIFI_BW_HT40;
    if (esp_wifi_get_bandwidth(WIFI_IF_STA, &bw) == ESP_OK) {
        ESP_LOGI(TAG, "Wi-Fi up (C6), STA bandwidth %s",
                 bw == WIFI_BW_HT20 ? "HT20" : "HT40 (HT20 refused!)");
    }
    s_wifi_ready = true;
    return true;
}

void link_down(const char *why)
{
    ping_stop();
    if (s_link_up.exchange(false)) {
        ESP_LOGW(TAG, "link DOWN (%s)", why);
    }
    report_ip(0);
    publish_net();
}

void schedule_reconnect(const char *why)
{
    s_state    = Sta::Backoff;
    s_deadline = now_ms() + s_backoff_ms;
    ESP_LOGI(TAG, "reconnect in %d s (%s)", s_backoff_ms / 1000, why);
    s_backoff_ms *= 2;
    if (s_backoff_ms > BACKOFF_MAX_MS) s_backoff_ms = BACKOFF_MAX_MS;
}

// ---- Wi-Fi set-up from the panel or the portal: join / credential test ----
void wipe(char *buf, size_t len)
{
    volatile char *p = buf;
    while (len--) *p++ = 0;
}

void publish_join_idle()
{
    bridge::set_wifi_join(HATBUS_WIFI_JOIN_IDLE, HATBUS_WIFI_FAIL_NONE, s_cfg.wifi_ssid);
}

uint8_t join_reason(int disc_reason)
{
    switch (disc_reason) {
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE:
        return HATBUS_WIFI_FAIL_PASSWORD;
    case WIFI_REASON_NO_AP_FOUND:
        return HATBUS_WIFI_FAIL_NOT_FOUND;
    default:
        return HATBUS_WIFI_FAIL_OTHER;
    }
}

// Portal credential-test failure reasons (GET /api/status `reason`).
const char *portal_reason(uint8_t r)
{
    switch (r) {
    case HATBUS_WIFI_FAIL_PASSWORD:  return "wrong_password";
    case HATBUS_WIFI_FAIL_NOT_FOUND: return "network_not_found";
    case HATBUS_WIFI_FAIL_TIMEOUT:   return "timeout";
    default:                         return "failed";
    }
}

void set_try_status(TryPhase phase, const char *reason, uint32_t ip4)
{
    TryStatus st = {};
    st.phase = phase;
    strlcpy(st.reason, reason ? reason : "", sizeof(st.reason));
    if (ip4) {
        const uint8_t *b = reinterpret_cast<const uint8_t *>(&ip4);
        snprintf(st.ip, sizeof(st.ip), "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    }
    portENTER_CRITICAL(&s_try_mux);
    s_try_st = st;
    portEXIT_CRITICAL(&s_try_mux);
}

void free_pending()
{
    if (!s_pending) return;
    prov::wipe_pending(s_pending);
    free(s_pending);
    s_pending = nullptr;
}

void apply_config_change();

// The portal's test worked: commit the whole form in one transaction.
// False = the commit failed (caller treats it as a failed test).
bool portal_commit(uint32_t ip4)
{
    const char *bad = nullptr;
    const esp_err_t e = s_pending ? prov::commit_pending(*s_pending, &bad)
                                  : ESP_ERR_INVALID_STATE;
    free_pending();
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "portal: saving failed: %s%s%s", config::err_str(e),
                 bad ? " key=" : "", bad ? bad : "");
        return false;
    }
    // Adopt the rest of the form now (MQTT restarts with the new values,
    // name -> mDNS); the Wi-Fi credentials are the ones in use already.
    apply_config_change();
    set_try_status(TryPhase::Saved, "", ip4);
    s_portal_close_at = now_ms() + PORTAL_CLOSE_DELAY_MS;
    ESP_LOGI(TAG, "portal: \"%s\" works - settings saved, portal closes in %d s",
             s_cfg.wifi_ssid, (int)(PORTAL_CLOSE_DELAY_MS / 1000));
    return true;
}

// The attempt with new credentials failed: report it, go back to the
// network that was configured before (if any).
void join_failed(uint8_t reason, const char *why)
{
    ESP_LOGW(TAG, "join \"%s\" failed: %s", s_cfg.wifi_ssid, why);
    if (s_join_src == JoinSrc::Portal) {
        free_pending();
        set_try_status(TryPhase::Failed, portal_reason(reason), 0);
        // Give the user time to correct the form.
        if (s_pairing && s_pair_deadline < now_ms() + PORTAL_GRACE_MS) {
            s_pair_deadline = now_ms() + PORTAL_GRACE_MS;
        }
    } else {
        bridge::set_wifi_join(HATBUS_WIFI_JOIN_FAILED, reason, s_cfg.wifi_ssid);
    }
    s_joining = false;
    strcpy(s_cfg.wifi_ssid, s_prev_ssid);
    strcpy(s_cfg.wifi_pass, s_prev_pass);
    wipe(s_prev_pass, sizeof(s_prev_pass));
    s_prev_ssid[0] = '\0';
    s_configured = s_cfg.wifi_ssid[0] != '\0';
    link_down("join failed");
    esp_wifi_disconnect();
    s_backoff_ms = BACKOFF_MIN_MS;
    if (s_configured) {
        s_state    = Sta::Backoff;
        s_deadline = now_ms() + 500;
        ESP_LOGI(TAG, "back to \"%s\"", s_cfg.wifi_ssid);
    } else {
        s_state = Sta::Idle;
    }
}

// GOT_IP while a join runs. False = the join was rolled back.
bool join_succeeded(uint32_t ip4)
{
    s_joining = false;
    if (s_join_src == JoinSrc::Portal) {
        if (!portal_commit(ip4)) {
            s_joining = true;                 // join_failed restores the previous network
            join_failed(HATBUS_WIFI_FAIL_OTHER, "saving failed");
            set_try_status(TryPhase::Failed, "storage_error", 0);
            return false;
        }
    } else {
        esp_err_t e = config::begin();
        if (e == ESP_OK) {
            e = config::set("wifi_ssid", s_cfg.wifi_ssid);
            if (e == ESP_OK) e = config::set("wifi_pass", s_cfg.wifi_pass);
            if (e == ESP_OK) e = config::commit();
            else config::abort();
        }
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "joined \"%s\" but saving it failed: %s — lost at reboot",
                     s_cfg.wifi_ssid, config::err_str(e));
        } else {
            ESP_LOGI(TAG, "joined \"%s\" — saved", s_cfg.wifi_ssid);
        }
        bridge::set_wifi_join(HATBUS_WIFI_JOIN_OK, HATBUS_WIFI_FAIL_NONE, s_cfg.wifi_ssid);
    }
    wipe(s_prev_pass, sizeof(s_prev_pass));
    s_prev_ssid[0] = '\0';
    return true;
}

void sta_connect()
{
    wifi_config_t wc = {};
    strncpy((char *)wc.sta.ssid, s_cfg.wifi_ssid, sizeof(wc.sta.ssid));
    // 64 characters (raw hex PSK) fill the field without a NUL - accepted.
    memcpy(wc.sta.password, s_cfg.wifi_pass,
           strnlen(s_cfg.wifi_pass, sizeof(wc.sta.password)));
    wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    wc.sta.threshold.authmode = s_cfg.wifi_pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wc.sta.pmf_cfg.capable  = true;
    wc.sta.pmf_cfg.required = false;
    esp_err_t e = esp_wifi_set_config(WIFI_IF_STA, &wc);
    wipe(reinterpret_cast<char *>(wc.sta.password), sizeof(wc.sta.password));
    if (e == ESP_OK) e = esp_wifi_connect();
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "connect to \"%s\" failed to start: %s",
                 s_cfg.wifi_ssid, esp_err_to_name(e));
        if (s_joining) join_failed(HATBUS_WIFI_FAIL_OTHER, "connect error");
        else schedule_reconnect("connect error");
        return;
    }
    ESP_LOGI(TAG, "connecting to \"%s\" (all-channel scan, strongest AP)",
             s_cfg.wifi_ssid);
    s_state    = Sta::Connecting;
    s_deadline = now_ms() + CONNECT_TIMEOUT_MS;
}

void on_got_ip()
{
    s_ever_ip.store(true);
    esp_netif_ip_info_t ip = {};
    esp_netif_get_ip_info(s_sta_netif, &ip);
    if (s_joining && !join_succeeded(ip.ip.addr)) return;
    // Power save off — only sticks after association.
    esp_wifi_set_ps(WIFI_PS_NONE);
    wifi_ps_type_t ps = WIFI_PS_MIN_MODEM;
    const bool ps_ok = esp_wifi_get_ps(&ps) == ESP_OK && ps == WIFI_PS_NONE;

    s_ip4 = ip.ip.addr;
    wifi_ap_record_t ap = {};
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        s_rssi = ap.rssi;
        ESP_LOGI(TAG, "GOT_IP " IPSTR " gw " IPSTR "  AP %02x:%02x:%02x:%02x:%02x:%02x "
                      "ch %u rssi %d  ps=%s",
                 IP2STR(&ip.ip), IP2STR(&ip.gw),
                 ap.bssid[0], ap.bssid[1], ap.bssid[2],
                 ap.bssid[3], ap.bssid[4], ap.bssid[5],
                 ap.primary, ap.rssi, ps_ok ? "NONE" : "NOT NONE");
    } else {
        ESP_LOGI(TAG, "GOT_IP " IPSTR " gw " IPSTR " ps=%s",
                 IP2STR(&ip.ip), IP2STR(&ip.gw), ps_ok ? "NONE" : "NOT NONE");
    }

    s_state    = Sta::Proving;
    s_deadline = now_ms() + PROOF_TIMEOUT_MS;
    ping_gateway();
    mdns_up("first IP");

    if (!s_sntp_started && s_cfg.ntp[0]) {
        esp_sntp_config_t sc = ESP_NETIF_SNTP_DEFAULT_CONFIG(s_cfg.ntp);
        sc.sync_cb = on_sntp_sync;
        if (esp_netif_sntp_init(&sc) == ESP_OK) {
            s_sntp_started = true;
        } else {
            ESP_LOGW(TAG, "SNTP init failed");
        }
    }
    mqtt::start(s_cfg);
}

void on_link_proven(const char *by)
{
    if (s_state != Sta::Proving) return;
    s_state = Sta::Up;
    s_backoff_ms = BACKOFF_MIN_MS;
    s_proof_failures = 0;
    ping_stop();
    s_link_up.store(true);
    ESP_LOGI(TAG, "link UP (proven by %s)", by);
    report_ip(s_ip4);
    publish_net();
}

void scan_failed(const char *why);

// Start trying `ssid` / `pass` (RAM only until it works).
void join_begin(const char *ssid, const char *pass, JoinSrc src)
{
    if (s_scanning) {
        esp_wifi_scan_stop();
        s_scanning      = false;
        s_scan_held_sta = false;
        scan_failed("superseded by a join");
    }
    if (s_joining && s_join_src == JoinSrc::Portal && src == JoinSrc::Panel) {
        // The panel wins over a running portal test.
        free_pending();
        set_try_status(TryPhase::Failed, "aborted", 0);
    }
    // A second join while one runs replaces it; the network to fall back
    // to stays the one from before the first.
    if (!s_joining) {
        strcpy(s_prev_ssid, s_cfg.wifi_ssid);
        strcpy(s_prev_pass, s_cfg.wifi_pass);
    }
    snprintf(s_cfg.wifi_ssid, sizeof(s_cfg.wifi_ssid), "%s", ssid);
    snprintf(s_cfg.wifi_pass, sizeof(s_cfg.wifi_pass), "%s", pass);
    s_joining    = true;
    s_join_src   = src;
    s_configured = true;

    link_down("joining");
    mqtt::stop();                       // restarted at GOT_IP
    esp_wifi_disconnect();
    s_backoff_ms = BACKOFF_MIN_MS;
    // Our own disconnect event lands while still in Backoff (ignored), the
    // attempt starts right after.
    s_state    = Sta::Backoff;
    s_deadline = now_ms() + 300;
    ESP_LOGI(TAG, "joining \"%s\" (%s, from the %s)", s_cfg.wifi_ssid,
             s_cfg.wifi_pass[0] ? "password set" : "open",
             src == JoinSrc::Portal ? "portal" : "panel");
}

void apply_config_change();

// ---- setup portal (SoftAP) ----
// QR for the panel: join the setup AP (WIFI: syntax, password included -
// the panel is the device's own display).
void announce_portal()
{
    wifi_config_t ap = {};
    esp_wifi_get_config(WIFI_IF_AP, &ap);
    char ssid[33];
    char pass[65];
    snprintf(ssid, sizeof(ssid), "%.32s", (const char *)ap.ap.ssid);
    snprintf(pass, sizeof(pass), "%.64s", (const char *)ap.ap.password);
    char qr[HATBUS_PAIRING_MAX];
    if (!prov::wifi_qr(qr, sizeof(qr), ssid, pass)) {
        ESP_LOGW(TAG, "setup AP password too long for the QR - the phone will ask for it");
    }
    wipe(pass, sizeof(pass));
    wipe(reinterpret_cast<char *>(ap.ap.password), sizeof(ap.ap.password));
    bridge::set_pairing(true, qr);
    wipe(qr, sizeof(qr));
    s_portal_announced = true;
}

void pairing_stop(const char *why)
{
    if (!s_pairing) return;
    if (s_joining && s_join_src == JoinSrc::Portal) {
        join_failed(HATBUS_WIFI_FAIL_OTHER, "portal closed");
        set_try_status(TryPhase::Failed, "portal_closed", 0);
    }
    prov::stop();
    s_pairing = false;
    s_portal_announced = false;
    s_portal_close_at = 0;
    s_ap_clients.store(0);
    // The STA keeps its link: leaving APSTA does not disconnect it.
    esp_wifi_set_mode(WIFI_MODE_STA);
    set_bw_ht20(WIFI_IF_STA, "after AP");
    bridge::set_pairing(false, "");
    ESP_LOGI(TAG, "portal closed (%s)", why);
}

// Open the setup AP + portal. `announce` = show the QR on the panel.
void pairing_start(bool announce, const char *why)
{
    const int64_t now = now_ms();
    if (s_pairing) {
        // Re-announce (the panel may have missed it) and extend.
        if (s_pair_deadline < now + PORTAL_WINDOW_MS) s_pair_deadline = now + PORTAL_WINDOW_MS;
        if (announce) announce_portal();
        return;
    }
    if (!s_wifi_ready) {
        ESP_LOGW(TAG, "portal refused — Wi-Fi (C6) not up");
        if (announce) bridge::set_pairing(false, "");
        return;
    }

    const char *id = config::device_id();
    char pass[65];
    config::ap_password(pass, sizeof(pass));
    wifi_config_t ap = {};
    strlcpy(reinterpret_cast<char *>(ap.ap.ssid), id, sizeof(ap.ap.ssid));
    ap.ap.ssid_len = (uint8_t)strlen(id);
    memcpy(ap.ap.password, pass, strnlen(pass, sizeof(ap.ap.password)));
    wipe(pass, sizeof(pass));
    // In APSTA the AP moves to the STA's channel once the STA associates.
    ap.ap.channel         = AP_CHANNEL;
    ap.ap.authmode        = WIFI_AUTH_WPA2_PSK;
    ap.ap.max_connection  = AP_MAX_CLIENTS;
    ap.ap.beacon_interval = 100;
    ap.ap.pmf_cfg.required = false;

    s_ap_clients.store(0);
    esp_err_t e = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (e == ESP_OK) e = esp_wifi_set_config(WIFI_IF_AP, &ap);
    wipe(reinterpret_cast<char *>(ap.ap.password), sizeof(ap.ap.password));
    if (e == ESP_OK) set_bw_ht20(WIFI_IF_AP, "AP");
    if (e == ESP_OK) e = prov::start();
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "portal AP failed: %s", esp_err_to_name(e));
        prov::stop();
        esp_wifi_set_mode(WIFI_MODE_STA);
        set_bw_ht20(WIFI_IF_STA, "after AP");
        if (announce) bridge::set_pairing(false, "");
        return;
    }
    s_pairing         = true;
    s_pair_deadline   = now + PORTAL_WINDOW_MS;
    s_portal_close_at = 0;
    set_try_status(TryPhase::Idle, "", 0);
    if (announce) announce_portal();
    mdns_up("setup AP");
    ESP_LOGI(TAG, "portal open (%s): AP \"%s\" WPA2, http://192.168.4.1/ or %s.local, "
                  "closes in %d min%s", why, id, id, (int)(PORTAL_WINDOW_MS / 60000),
             announce ? "" : " (not shown on the panel)");
}

// ---- Wi-Fi set-up from the panel: scan ----
void scan_release_sta()
{
    if (!s_scan_held_sta) return;
    s_scan_held_sta = false;
    if (s_state == Sta::Backoff) s_deadline = now_ms() + 200;
}

// Hand a scan result (or an error) to a waiting console. `rec` sorted.
void console_scan_deliver(esp_err_t err, const wifi_ap_record_t *rec, uint16_t n)
{
    bool give = false;
    portENTER_CRITICAL(&s_cscan_mux);
    if (s_cscan_out) {
        size_t k = 0;
        for (; err == ESP_OK && k < n && k < s_cscan_max; ++k) {
            ScanAp &o = s_cscan_out[k];
            memcpy(o.ssid, rec[k].ssid, sizeof(o.ssid) - 1);
            o.ssid[sizeof(o.ssid) - 1] = '\0';
            o.rssi    = rec[k].rssi;
            o.channel = rec[k].primary;
            o.secure  = rec[k].authmode != WIFI_AUTH_OPEN;
            memcpy(o.bssid, rec[k].bssid, sizeof(o.bssid));
        }
        s_cscan_n   = k;
        s_cscan_err = err;
        s_cscan_out = nullptr;
        give = true;
    }
    portEXIT_CRITICAL(&s_cscan_mux);
    if (give) xSemaphoreGive(s_cscan_done);
}

void scan_failed(const char *why)
{
    ESP_LOGW(TAG, "Wi-Fi scan failed: %s", why);
    if (s_scan_panel) bridge::set_wifi_scan(HATBUS_WIFI_SCAN_FAILED, nullptr, 0);
    if (s_scan_console) console_scan_deliver(ESP_FAIL, nullptr, 0);
    s_scan_panel = s_scan_console = false;
}

uint8_t auth_class(wifi_auth_mode_t a)
{
    switch (a) {
    case WIFI_AUTH_OPEN:
    case WIFI_AUTH_OWE:
        return HATBUS_WIFI_AUTH_OPEN;
    case WIFI_AUTH_ENTERPRISE:
    case WIFI_AUTH_WPA3_ENT_192:
    case WIFI_AUTH_WPA3_ENTERPRISE:
    case WIFI_AUTH_WPA2_WPA3_ENTERPRISE:
        return HATBUS_WIFI_AUTH_ENTERPRISE;
    default:
        return HATBUS_WIFI_AUTH_PSK;
    }
}

void scan_start(bool for_console)
{
    if (for_console) {
        // Console / portal scans never interrupt a join or a portal test.
        // (APSTA: scanning with the setup AP up works.)
        if (!s_wifi_ready || s_joining) {
            console_scan_deliver(ESP_ERR_INVALID_STATE, nullptr, 0);
            return;
        }
        s_scan_console = true;
        if (s_scanning) return;            // the running scan answers this one too
    } else {
        if (s_scanning) { s_scan_panel = true; return; }
        s_scan_panel = true;
        if (!s_wifi_ready) { scan_failed("Wi-Fi (C6) not up"); return; }
        if (s_joining)     { scan_failed("join in progress"); return; }
    }

    // A connection attempt in progress and a scan exclude each other: hold
    // the attempt, resume it when the scan is done. A working link stays
    // up (the scan only hops channels briefly).
    if (s_state == Sta::Connecting || s_state == Sta::WaitIp) {
        esp_wifi_disconnect();
        s_state         = Sta::Backoff;
        s_deadline      = HOLD;
        s_scan_held_sta = true;
    } else if (s_state == Sta::Backoff) {
        s_deadline      = HOLD;
        s_scan_held_sta = true;
    }

    wifi_scan_config_t sc = {};
    sc.show_hidden = false;
    sc.scan_type   = WIFI_SCAN_TYPE_ACTIVE;
    const esp_err_t e = esp_wifi_scan_start(&sc, false);
    if (e != ESP_OK) {
        scan_failed(esp_err_to_name(e));
        scan_release_sta();
        return;
    }
    s_scanning      = true;
    s_scan_deadline = now_ms() + SCAN_TIMEOUT_MS;
    ESP_LOGI(TAG, "Wi-Fi scan started (%s)", for_console ? "console/portal" : "panel");
}

void scan_finish()
{
    s_scanning = false;
    uint16_t n = SCAN_RECORDS_MAX;
    auto *rec = static_cast<wifi_ap_record_t *>(calloc(n, sizeof(wifi_ap_record_t)));
    if (!rec) {
        esp_wifi_clear_ap_list();
        scan_failed("no memory");
        scan_release_sta();
        return;
    }
    // Also frees the driver's result list (records beyond `n` are dropped).
    esp_err_t e = esp_wifi_scan_get_ap_records(&n, rec);
    if (e != ESP_OK) {
        free(rec);
        esp_wifi_clear_ap_list();
        scan_failed(esp_err_to_name(e));
        scan_release_sta();
        return;
    }

    // Strongest first (insertion sort, at most SCAN_RECORDS_MAX records).
    for (int i = 1; i < n; i++) {
        const wifi_ap_record_t t = rec[i];
        int j = i - 1;
        while (j >= 0 && rec[j].rssi < t.rssi) { rec[j + 1] = rec[j]; j--; }
        rec[j + 1] = t;
    }
    if (s_scan_console) {
        console_scan_deliver(ESP_OK, rec, n);
        s_scan_console = false;
    }
    if (!s_scan_panel) {
        free(rec);
        ESP_LOGI(TAG, "Wi-Fi scan: %u APs", (unsigned)n);
        scan_release_sta();
        return;
    }
    s_scan_panel = false;

    // One entry per SSID (mesh / multi-AP networks repeat it), strongest
    // AP wins; keep the HATBUS_WIFI_SCAN_MAX strongest networks.
    static hatbus_wifi_ap_t out[HATBUS_WIFI_SCAN_MAX];
    int cnt = 0;
    for (int i = 0; i < n; i++) {
        const char *ssid = reinterpret_cast<const char *>(rec[i].ssid);
        if (ssid[0] == '\0') continue;                          // hidden
        const int8_t rssi = rec[i].rssi;
        int at = -1;
        for (int k = 0; k < cnt; k++) {
            if (strncmp(out[k].ssid, ssid, HATBUS_WIFI_SSID_MAX - 1) == 0) { at = k; break; }
        }
        if (at >= 0) {
            if (rssi > out[at].rssi_dbm) {
                out[at].rssi_dbm = rssi;
                out[at].auth     = auth_class(rec[i].authmode);
            }
            continue;
        }
        if (cnt < HATBUS_WIFI_SCAN_MAX) {
            at = cnt++;
        } else {
            int weakest = 0;
            for (int k = 1; k < cnt; k++) {
                if (out[k].rssi_dbm < out[weakest].rssi_dbm) weakest = k;
            }
            if (rssi <= out[weakest].rssi_dbm) continue;
            at = weakest;
        }
        memset(&out[at], 0, sizeof(out[at]));
        strncpy(out[at].ssid, ssid, HATBUS_WIFI_SSID_MAX - 1);
        out[at].rssi_dbm = rssi;
        out[at].auth     = auth_class(rec[i].authmode);
    }
    free(rec);
    // Strongest first (insertion sort, at most HATBUS_WIFI_SCAN_MAX entries).
    for (int i = 1; i < cnt; i++) {
        const hatbus_wifi_ap_t t = out[i];
        int j = i - 1;
        while (j >= 0 && out[j].rssi_dbm < t.rssi_dbm) { out[j + 1] = out[j]; j--; }
        out[j + 1] = t;
    }
    bridge::set_wifi_scan(HATBUS_WIFI_SCAN_OK, out, cnt);
    ESP_LOGI(TAG, "Wi-Fi scan: %u APs, %d networks reported", (unsigned)n, cnt);
    scan_release_sta();
}

void join_start(const hatbus_wifi_join_t &req)
{
    if (!s_wifi_ready) {
        bridge::set_wifi_join(HATBUS_WIFI_JOIN_FAILED, HATBUS_WIFI_FAIL_OTHER, req.ssid);
        ESP_LOGW(TAG, "join refused — Wi-Fi (C6) not up");
        return;
    }
    if (s_pairing) pairing_stop("join from the panel");
    join_begin(req.ssid, req.pass, JoinSrc::Panel);
    bridge::set_wifi_join(HATBUS_WIFI_JOIN_CONNECTING, HATBUS_WIFI_FAIL_NONE, s_cfg.wifi_ssid);
}

// Portal /api/apply handed over a validated form (EV_PORTAL_TRY).
void portal_try_take()
{
    portENTER_CRITICAL(&s_try_mux);
    prov::Pending *p = s_try_req;
    s_try_req = nullptr;
    portEXIT_CRITICAL(&s_try_mux);
    if (!p) return;
    if (!s_pairing || !s_wifi_ready) {
        prov::wipe_pending(p);
        free(p);
        set_try_status(TryPhase::Failed, "portal_closed", 0);
        return;
    }
    if (s_joining && s_join_src == JoinSrc::Panel) {
        // A panel join is running: its result decides; refuse the test.
        prov::wipe_pending(p);
        free(p);
        set_try_status(TryPhase::Failed, "busy", 0);
        return;
    }
    free_pending();
    s_pending = p;
    if (!s_joining && (s_state == Sta::Proving || s_state == Sta::Up) &&
        strcmp(p->ssid, s_cfg.wifi_ssid) == 0 && strcmp(p->pass, s_cfg.wifi_pass) == 0) {
        // The network in use already works with these credentials.
        if (!portal_commit(s_ip4)) set_try_status(TryPhase::Failed, "storage_error", 0);
        return;
    }
    join_begin(p->ssid, p->pass, JoinSrc::Portal);
}

// Settings committed by the console / portal / MQTT (EV_CONFIG_CHANGED):
// reload, and touch Wi-Fi or MQTT only when their values really changed.
// tz is applied by the on_change callback itself.
void apply_config_change()
{
    config::Settings &n = s_cfg_new;
    config::load(&n);
    if (s_joining) {               // a join is being tried: keep its credentials
        strcpy(n.wifi_ssid, s_cfg.wifi_ssid);
        strcpy(n.wifi_pass, s_cfg.wifi_pass);
    }
    const bool wifi_chg = strcmp(n.wifi_ssid, s_cfg.wifi_ssid) != 0 ||
                          strcmp(n.wifi_pass, s_cfg.wifi_pass) != 0;
    const bool mqtt_chg = strcmp(n.mqtt_uri, s_cfg.mqtt_uri) != 0 ||
                          strcmp(n.mqtt_user, s_cfg.mqtt_user) != 0 ||
                          strcmp(n.mqtt_pass, s_cfg.mqtt_pass) != 0 ||
                          strcmp(n.site, s_cfg.site) != 0 ||
                          strcmp(n.name, s_cfg.name) != 0 ||
                          n.ha_disc != s_cfg.ha_disc;
    const bool cc_chg = strcmp(n.wifi_cc, s_cfg.wifi_cc) != 0;
    const bool name_chg = strcmp(n.name, s_cfg.name) != 0;
    s_cfg = n;
    wipe(n.wifi_pass, sizeof(n.wifi_pass));
    wipe(n.mqtt_pass, sizeof(n.mqtt_pass));
    wipe(n.ap_pass, sizeof(n.ap_pass));

    if (cc_chg && s_wifi_ready) apply_country();
    if (name_chg) mdns_rename();
    if (wifi_chg) {
        s_configured = s_cfg.wifi_ssid[0] != '\0';
        ESP_LOGI(TAG, "Wi-Fi settings changed: %s", s_configured ? "reconnecting" : "now idle");
        link_down("settings changed");
        mqtt::stop();              // restarted at GOT_IP
        s_state      = Sta::Backoff;   // our own disconnect event is expected
        s_backoff_ms = BACKOFF_MIN_MS;
        if (s_wifi_ready) esp_wifi_disconnect();
        if (!s_configured)        s_state = Sta::Idle;
        else if (s_scan_held_sta) s_deadline = HOLD;   // the scan resumes it
        else                      s_deadline = now_ms() + 300;
        publish_join_idle();
    } else if (mqtt_chg) {
        ESP_LOGI(TAG, "MQTT settings changed: restarting the client");
        mqtt::stop();
        if (s_state == Sta::Proving || s_state == Sta::Up) mqtt::start(s_cfg);
    }
    publish_net();
}

// config::on_change callback - runs on the committing task.
void on_config_change(const char *key)
{
    if (strcmp(key, "tz") == 0) {
        char tz[64];
        config::get_str("tz", tz, sizeof(tz));
        setenv("TZ", tz, 1);
        tzset();
    }
    xEventGroupSetBits(g_events, EV_CONFIG_CHANGED);
}

const char *kit_state()
{
    if (!s_configured) return "unconfigured";
    switch (s_state) {
    case Sta::Up:      return "connected";
    case Sta::Backoff: return "backoff";
    case Sta::Idle:    return "backoff";       // C6 not up yet
    default:           return "connecting";
    }
}

void update_status()
{
    const bool has_ip = s_state == Sta::Proving || s_state == Sta::Up;
    Status st = {};
    st.state  = kit_state();
    strlcpy(st.ssid, s_cfg.wifi_ssid, sizeof(st.ssid));
    st.assoc  = has_ip;
    st.rssi   = s_rssi;
    st.ip4    = has_ip ? s_ip4 : 0;
    st.portal = s_pairing;
    portENTER_CRITICAL(&s_st_mux);
    s_st = st;
    portEXIT_CRITICAL(&s_st_mux);
}

void handle_disconnect()
{
    const int reason = s_disc_reason.load();
    switch (s_state) {
    case Sta::Connecting:
    case Sta::WaitIp:
        if (s_joining) {
            char why[24];
            snprintf(why, sizeof(why), "reason %d", reason);
            join_failed(join_reason(reason), why);
            break;
        }
        [[fallthrough]];
    case Sta::Proving:
    case Sta::Up:
        ESP_LOGW(TAG, "disconnected (reason %d) in state %s", reason, state_name(s_state));
        link_down("disconnected");
        schedule_reconnect("disconnected");
        break;
    default:
        break;   // our own disconnect (backoff, join start) — already handled
    }
}

void check_deadlines(int64_t now)
{
    if (s_scanning && now >= s_scan_deadline) {
        esp_wifi_scan_stop();
        s_scanning = false;
        scan_failed("timeout");
        scan_release_sta();
    }
    if (s_pairing) {
        // Not while a phone is on the AP or a test runs.
        const bool busy = s_ap_clients.load() > 0 ||
                          (s_joining && s_join_src == JoinSrc::Portal);
        if (busy && s_pair_deadline < now + PORTAL_GRACE_MS) {
            s_pair_deadline = now + PORTAL_GRACE_MS;
        }
        if (s_portal_close_at && now >= s_portal_close_at) {
            pairing_stop("settings saved");
        } else if (now >= s_pair_deadline) {
            pairing_stop("timeout");
        }
    }
    if (now < s_deadline) return;
    switch (s_state) {
    case Sta::Connecting:
        if (s_joining) { join_failed(HATBUS_WIFI_FAIL_TIMEOUT, "association timeout"); break; }
        ESP_LOGW(TAG, "association timeout");
        esp_wifi_disconnect();
        schedule_reconnect("association timeout");
        break;
    case Sta::WaitIp:
        if (s_joining) { join_failed(HATBUS_WIFI_FAIL_TIMEOUT, "no DHCP lease"); break; }
        ESP_LOGW(TAG, "no DHCP lease");
        esp_wifi_disconnect();
        schedule_reconnect("no IP");
        break;
    case Sta::Proving:
        s_proof_failures++;
        ESP_LOGW(TAG, "associated + IP but no traffic for %d s (gateway, SNTP, "
                      "broker all silent) — stale AP session? forcing a fresh "
                      "association (%d)", (int)(PROOF_TIMEOUT_MS / 1000),
                 s_proof_failures);
        link_down("unproven");
        s_state = Sta::Backoff;           // our disconnect is expected
        esp_wifi_disconnect();
        schedule_reconnect("unproven link");
        break;
    case Sta::Backoff:
        if (s_configured && s_wifi_ready) sta_connect();
        else s_state = Sta::Idle;
        break;
    default:
        break;
    }
}

void periodic(int64_t now)
{
    update_clock();
    ota::rollback_tick();

    if (s_link_up.load() && now >= s_next_rssi) {
        s_next_rssi = now + RSSI_PERIOD_MS;
        int rssi = 0;
        if (esp_wifi_sta_get_rssi(&rssi) == ESP_OK && rssi != 0) {
            const int d = rssi - s_rssi;
            if (d >= RSSI_REPORT_STEP_DB || d <= -RSSI_REPORT_STEP_DB) {
                s_rssi = (int8_t)rssi;
                publish_net();
            }
        }
    }
    // wifi_noip_h: restart after that many hours without an IP - only
    // while nothing moves and no update runs.
    if (!s_configured || s_pairing || s_state == Sta::Proving || s_state == Sta::Up) {
        s_last_ip_ms = now;
    }
    const int32_t noip_h = s_cfg.wifi_noip_h;
    if (noip_h > 0 && now - s_last_ip_ms >= (int64_t)noip_h * 3600 * 1000 &&
        !bridge::desk_moving() && !ota::busy()) {
        char why[24];
        snprintf(why, sizeof(why), "no ip for %d h", (int)noip_h);
        sys::restart(why);
    }
}

} // namespace

bool link_up()     { return s_link_up.load(); }
bool ever_got_ip() { return s_ever_ip.load(); }
bool configured()  { return s_configured; }
bool time_synced() { return s_time_synced.load(); }
const config::Settings &settings() { return s_cfg; }

const char *status_state()
{
    portENTER_CRITICAL(&s_st_mux);
    const char *s = s_st.state;
    portEXIT_CRITICAL(&s_st_mux);
    return s;
}

void status_ssid(char *buf, size_t len)
{
    portENTER_CRITICAL(&s_st_mux);
    strlcpy(buf, s_st.ssid, len);
    portEXIT_CRITICAL(&s_st_mux);
}

bool status_rssi(int *rssi)
{
    portENTER_CRITICAL(&s_st_mux);
    const bool ok = s_st.assoc;
    *rssi = s_st.rssi;
    portEXIT_CRITICAL(&s_st_mux);
    return ok;
}

bool status_ip(char *buf, size_t len)
{
    portENTER_CRITICAL(&s_st_mux);
    const uint32_t ip = s_st.ip4;
    portEXIT_CRITICAL(&s_st_mux);
    if (ip == 0) return false;
    const uint8_t *b = reinterpret_cast<const uint8_t *>(&ip);   // network order
    snprintf(buf, len, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    return true;
}

bool portal_open()
{
    portENTER_CRITICAL(&s_st_mux);
    const bool open = s_st.portal;
    portEXIT_CRITICAL(&s_st_mux);
    return open;
}

int status_reason() { return s_disc_reason.load(); }

esp_err_t portal_try(prov::Pending *pending)
{
    if (!g_events || !pending) return ESP_ERR_INVALID_STATE;
    esp_err_t e = ESP_OK;
    portENTER_CRITICAL(&s_try_mux);
    if (s_try_req || s_try_st.phase == TryPhase::Trying) {
        e = ESP_ERR_INVALID_STATE;
    } else {
        s_try_req = pending;
        s_try_st  = { TryPhase::Trying, "", "" };
    }
    portEXIT_CRITICAL(&s_try_mux);
    if (e == ESP_OK) xEventGroupSetBits(g_events, EV_PORTAL_TRY);
    return e;
}

void portal_try_status(TryStatus *out)
{
    portENTER_CRITICAL(&s_try_mux);
    *out = s_try_st;
    portEXIT_CRITICAL(&s_try_mux);
}

// ---- ICMP echo ----
int icmp_open()
{
    return socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
}

void icmp_close(int sock)
{
    if (sock >= 0) close(sock);
}

bool icmp_send(int sock, uint32_t ip4, uint16_t id, uint16_t seq)
{
    uint8_t buf[sizeof(icmp_echo_hdr) + 32];
    auto *h = reinterpret_cast<icmp_echo_hdr *>(buf);
    memset(buf, 0, sizeof(buf));
    ICMPH_TYPE_SET(h, ICMP_ECHO);
    ICMPH_CODE_SET(h, 0);
    h->id    = lwip_htons(id);
    h->seqno = lwip_htons(seq);
    for (size_t i = sizeof(icmp_echo_hdr); i < sizeof(buf); ++i) buf[i] = (uint8_t)i;
    h->chksum = inet_chksum(buf, sizeof(buf));
    sockaddr_in to = {};
    to.sin_family      = AF_INET;
    to.sin_addr.s_addr = ip4;
    return sendto(sock, buf, sizeof(buf), 0, reinterpret_cast<sockaddr *>(&to),
                  sizeof(to)) == (int)sizeof(buf);
}

bool icmp_recv(int sock, uint32_t ip4, uint16_t id, int wait_ms, uint16_t *seq)
{
    const int64_t end = now_ms() + wait_ms;
    uint8_t buf[128];
    while (true) {
        int flags = 0;
        const int64_t left = end - now_ms();
        if (left <= 0) {
            flags = MSG_DONTWAIT;
        } else {
            timeval tv = { .tv_sec = (time_t)(left / 1000),
                           .tv_usec = (suseconds_t)((left % 1000) * 1000) };
            setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        }
        sockaddr_in from = {};
        socklen_t flen = sizeof(from);
        const int n = recvfrom(sock, buf, sizeof(buf), flags,
                               reinterpret_cast<sockaddr *>(&from), &flen);
        if (n <= 0) return false;            // nothing (more) / timeout
        if (from.sin_addr.s_addr != ip4) continue;
        // Raw IPv4 sockets deliver the IP header too.
        const auto *iph = reinterpret_cast<const ip_hdr *>(buf);
        const int hl = IPH_HL(iph) * 4;
        if (n < hl + (int)sizeof(icmp_echo_hdr)) continue;
        const auto *e = reinterpret_cast<const icmp_echo_hdr *>(buf + hl);
        if (ICMPH_TYPE(e) != ICMP_ER || lwip_ntohs(e->id) != id) continue;
        *seq = lwip_ntohs(e->seqno);
        return true;
    }
}

esp_err_t scan_blocking(ScanAp *out, size_t max, size_t *n, int timeout_ms)
{
    *n = 0;
    if (!g_events || !out || max == 0 || !s_cscan_done || !s_cscan_lock) {
        return ESP_ERR_INVALID_STATE;
    }
    // Console and portal may both ask: one hand-over at a time.
    if (xSemaphoreTake(s_cscan_lock, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    xSemaphoreTake(s_cscan_done, 0);                // drop a stale hand-over
    portENTER_CRITICAL(&s_cscan_mux);
    s_cscan_out = out;
    s_cscan_max = max;
    s_cscan_n   = 0;
    s_cscan_err = ESP_ERR_TIMEOUT;
    portEXIT_CRITICAL(&s_cscan_mux);
    xEventGroupSetBits(g_events, EV_CONSOLE_SCAN);
    const bool got = xSemaphoreTake(s_cscan_done, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
    portENTER_CRITICAL(&s_cscan_mux);
    esp_err_t e = ESP_ERR_TIMEOUT;
    if (got) {
        *n = s_cscan_n;
        e  = s_cscan_err;
    }
    s_cscan_out = nullptr;                          // the net task must not write any more
    portEXIT_CRITICAL(&s_cscan_mux);
    xSemaphoreGive(s_cscan_lock);
    return e;
}

void request_portal(bool open)
{
    if (g_events) xEventGroupSetBits(g_events, open ? EV_PORTAL_OPEN_REQ : EV_PORTAL_CLOSE_REQ);
}

void task(void *)
{
    s_cscan_done = xSemaphoreCreateBinary();
    s_cscan_lock = xSemaphoreCreateMutex();
    config::load(&s_cfg);
    s_configured = s_cfg.wifi_ssid[0] != '\0';
    apply_tz();
    publish_join_idle();
    config::on_change(on_config_change);
    s_last_ip_ms = now_ms();

    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_netif_init());
    esp_err_t e = esp_event_loop_create_default();
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "event loop: %s — network disabled", esp_err_to_name(e));
        vTaskDelete(nullptr);
        return;
    }
    s_sta_netif = esp_netif_create_default_wifi_sta();
    s_ap_netif  = esp_netif_create_default_wifi_ap();
    // DHCP hostname = device id, before any connect.
    if (s_sta_netif) {
        e = esp_netif_set_hostname(s_sta_netif, config::device_id());
        if (e != ESP_OK) ESP_LOGW(TAG, "DHCP hostname: %s", esp_err_to_name(e));
    }
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, nullptr);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, nullptr);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_LOST_IP, on_event, nullptr);

    ota::init();
    ota::start_worker();
    publish_net();
    update_clock();

    ESP_LOGI(TAG, "hat_net: wifi=%s mqtt=%s id=%s site=%s tz=%s",
             s_configured ? "configured" : "not configured",
             s_cfg.mqtt_uri[0] ? "configured" : "unused",
             config::device_id(), s_cfg.site, s_cfg.tz);

    int64_t next_init  = 0;
    int64_t next_tick  = 0;
    while (true) {
        const EventBits_t b = xEventGroupWaitBits(g_events, EV_ALL, pdTRUE, pdFALSE,
                                                  pdMS_TO_TICKS(250));
        const int64_t now = now_ms();

        if (!s_wifi_ready && now >= next_init) {
            if (wifi_bringup()) {
                // The C6 answers RPCs now: bring its firmware up to the
                // host's ESP-Hosted version if an image is staged (may
                // restart the chip; returns at once when nothing to do).
                coproc::maybe_update();
                if (s_configured) { s_state = Sta::Backoff; s_deadline = now; }
                // The portal opens by itself only on an unconfigured desk,
                // once per boot, without showing it on the panel.
                if (!s_configured && !s_auto_portal_done) {
                    s_auto_portal_done = true;
                    pairing_start(false, "unconfigured");
                }
            } else {
                next_init = now + INIT_RETRY_MS;
            }
        }

        if (b & EV_PAIRING_REQ) {
            const int r = bridge::take_pairing_request();
            if (r == 1) pairing_start(true, "panel");
            else if (r == 0) pairing_stop("panel");
        }
        if (b & EV_PORTAL_TRY) portal_try_take();
        if (b & EV_WIFI_JOIN_REQ) {
            hatbus_wifi_join_t req;
            if (bridge::take_wifi_join_request(&req)) join_start(req);
            wipe(req.pass, sizeof(req.pass));
        }
        if (b & EV_WIFI_SCAN_REQ) scan_start(false);
        if (b & EV_CONSOLE_SCAN)  scan_start(true);
        if ((b & EV_SCAN_DONE) && s_scanning) scan_finish();
        // Console `portal` / MQTT action `portal`: shown on the panel too.
        if (b & EV_PORTAL_OPEN_REQ)  pairing_start(true, "request");
        if (b & EV_PORTAL_CLOSE_REQ) pairing_stop("request");
        if (b & EV_CONFIG_CHANGED)   apply_config_change();

        // The STA runs on while the portal is up (APSTA).
        if (b & EV_STA_DISCONNECTED) handle_disconnect();
        if ((b & EV_STA_CONNECTED) && s_state == Sta::Connecting) {
            s_state    = Sta::WaitIp;
            s_deadline = now + IP_TIMEOUT_MS;
        }
        if ((b & EV_GOT_IP) &&
            (s_state == Sta::Connecting || s_state == Sta::WaitIp)) {
            on_got_ip();
        }
        if ((b & EV_LOST_IP) && (s_state == Sta::Up || s_state == Sta::Proving)) {
            link_down("lost IP");
            s_state = Sta::Backoff;
            esp_wifi_disconnect();
            schedule_reconnect("lost IP");
        }
        if (b & EV_SNTP_SYNC)  on_link_proven("SNTP");
        if (b & EV_MQTT_UP)    on_link_proven("MQTT broker");
        ping_tick(now);
        if (b & EV_SNTP_SYNC) {
            ESP_LOGI(TAG, "time synced (SNTP)");
            update_clock();
        }
        // Announcements after a connect / a panel HELLO are the MQTT
        // module's own (mqtt::on_ready, bridge -> mqtt::meta_changed).
        if (b & (EV_MQTT_UP | EV_MQTT_DOWN)) publish_net();

        check_deadlines(now);
        if (now >= next_tick) {
            next_tick = now + 1000;
            periodic(now);
        }
        update_status();
    }
}

} // namespace hat::net::wifi

#include "hatbus_link.h"

#include <string.h>

#include "driver/uart.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_lvgl_port.h"

#include "bsp/pins.h"
#include "hatbus_proto.h"
#include "panel_log.h"
#include "panel_ota.h"
#include "panel_prefs.h"
#include "scr_ota.h"
#include "standing.h"
#include "ui/state/ui_state.h"

static const char *TAG = "hatbus";

static hatbus_decoder_t s_dec;
static SemaphoreHandle_t s_tx_mutex;      // serializes seq++ and uart writes
static uint8_t           s_tx_seq;

// Held direction for the MOVE keepalive. Written by the LVGL task (event
// handler), read by the link task — guarded by a spinlock since it's a
// single byte + we want the pairing with the immediate first send.
static portMUX_TYPE s_move_mux = portMUX_INITIALIZER_UNLOCKED;
static uint8_t      s_move_dir = HATBUS_MOVE_STOP;

// Link-task-local state.
static int64_t s_last_rx_ms    = -1;
static bool    s_connected     = false;
static bool    s_synced        = false;   // HELLO answered since (re)connect
// The driver answers HELLO with a full snapshot (RSP_HELLO, limits, presets,
// net, ...) and closes it with a forced status frame (height, calibration).
// That status frame is what makes ui_state.driver_synced true.
static bool    s_snapshot_open = false;

// Light preferences last sent to the driver; 0xFF = not sent since the
// last (re)connect. Touched from the LVGL task and the link task, always
// under the LVGL lock.
static uint8_t s_light_flags_sent = 0xFF;

// Wi-Fi set-up from the display: the panel gives up waiting after these
// (the driver normally answers well before). 0 = not waiting. Written on
// the LVGL task, checked on the link task — guarded by s_move_mux.
#define WIFI_SCAN_WAIT_MS   20000
#define WIFI_JOIN_WAIT_MS   60000
static int64_t s_wifi_scan_until = 0;
static int64_t s_wifi_join_until = 0;

// Scan pages being assembled (link task only).
static ui_wifi_ap_t s_scan_aps[UI_WIFI_SCAN_MAX];
static uint8_t      s_scan_count = 0;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void send_frame(uint8_t type, const void *payload, uint8_t len)
{
    uint8_t buf[HATBUS_MAX_FRAME];
    xSemaphoreTake(s_tx_mutex, portMAX_DELAY);
    size_t n = hatbus_encode(buf, sizeof(buf), type, s_tx_seq++, payload, len);
    if (n > 0) {
        uart_write_bytes(HATBUS_UART_NUM, buf, n);
    } else {
        ESP_LOGE(TAG, "encode failed for type 0x%02X", type);
    }
    if (type == HATBUS_CMD_WIFI_JOIN) {
        // Carries the Wi-Fi password: leave no copy on the stack.
        volatile uint8_t *p = buf;
        for (size_t i = 0; i < sizeof(buf); i++) p[i] = 0;
    }
    xSemaphoreGive(s_tx_mutex);
}

// Send the light preferences if the driver does not have the current
// ones yet. Call with the LVGL lock held.
static void sync_light_prefs(void)
{
    const uint8_t flags = panel_prefs_light_flags();
    if (flags == s_light_flags_sent) return;
    s_light_flags_sent = flags;
    hatbus_flag_t f = { .value = flags };
    send_frame(HATBUS_CMD_LIGHT_PREFS, &f, sizeof(f));
}

// Theme "Auto" has no ambient light sensor to follow yet, so it follows
// the clock: dark in the evening and at night.
static bool is_dark_hour(uint8_t hour)
{
    return hour >= 19 || hour < 7;
}

static void send_move(uint8_t dir)
{
    hatbus_move_t mv = { .dir = dir };
    send_frame(HATBUS_CMD_MOVE, &mv, sizeof(mv));
}

// ---------------------------------------------------------------------------
// RX: driver frame -> ui_state (under lvgl_port_lock)
// ---------------------------------------------------------------------------

static void handle_frame(const hatbus_frame_t *f)
{
    s_last_rx_ms = now_ms();

    switch (f->type) {
    case HATBUS_RSP_HELLO: {
        if (f->len < HATBUS_HELLO_RSP_V1_LEN) break;
        // A v1 driver sends the short form: no version string.
        hatbus_hello_rsp_t r = { 0 };
        memcpy(&r, f->payload, f->len < sizeof(r) ? f->len : sizeof(r));
        r.fw_version[sizeof(r.fw_version) - 1] = '\0';
        ESP_LOGI(TAG, "driver hello: proto v%u fw %u.%u '%s' mech %u..%u mm",
                 r.proto_version, r.fw_major, r.fw_minor, r.fw_version,
                 r.mech_min_mm, r.mech_max_mm);
        if (r.proto_version != HATBUS_PROTO_VERSION) {
            ESP_LOGW(TAG, "protocol version mismatch (panel v%u)",
                     HATBUS_PROTO_VERSION);
        }
        const bool first = !s_synced;
        s_synced = true;
        s_snapshot_open = true;
        // A panel image that got this far can be updated again: confirm it.
        // Confirming writes flash, and the rest of the snapshot that the
        // driver is sending right now (limits, presets, net, ...) is lost
        // meanwhile (UART ISR not in IRAM, the 128 B FIFO overflows). Ask
        // for the whole snapshot again once the write is done.
        if (panel_ota_link_up()) {
            ESP_LOGI(TAG, "image confirmed - re-requesting the driver state");
            send_frame(HATBUS_CMD_GET_STATE, NULL, 0);
        }
        lvgl_port_lock(0);
        ui_state_publish_mech(r.mech_min_mm, r.mech_max_mm);
        ui_state_publish_versions(esp_app_get_description()->version,
                                  r.fw_version);
        // Hand the driver the light preferences after every (re)connect -
        // it may be a different or freshly erased board.
        if (first) s_light_flags_sent = 0xFF;
        sync_light_prefs();
        lvgl_port_unlock();
        break;
    }

    case HATBUS_EVT_STATUS: {
        // v1 drivers send the short form (no fault_reason / cooldown_s).
        if (f->len < HATBUS_STATUS_V1_LEN) break;
        hatbus_status_t st = {0};
        memcpy(&st, f->payload, f->len < sizeof(st) ? f->len : sizeof(st));
        // Passed through as is; Home shows unknown (newer) codes as a
        // generic halt.
        ui_fault_t fault = (ui_fault_t)st.fault_reason;
        // Wire values match ui_motor_state_t 1:1 by design.
        ui_motor_state_t m = (st.motor_state <= HATBUS_MOTOR_CALIBRATING)
                                 ? (ui_motor_state_t)st.motor_state
                                 : UI_MOTOR_FAULT;
        lvgl_port_lock(0);
        ui_state_publish_height(st.height_mm);
        ui_state_publish_motor(m);
        ui_state_publish_calibrated((st.flags & HATBUS_FLAG_CALIBRATED) != 0);
        ui_state_publish_fault(fault, st.fault_mask, st.cooldown_s);
        if (s_snapshot_open) {
            s_snapshot_open = false;
            ui_state_publish_driver_synced(true);
        }
        lvgl_port_unlock();
        break;
    }

    case HATBUS_EVT_LIMITS: {
        if (f->len < sizeof(hatbus_limits_t)) break;
        hatbus_limits_t l;
        memcpy(&l, f->payload, sizeof(l));
        lvgl_port_lock(0);
        ui_state_publish_limits(l.min_mm, l.max_mm);
        lvgl_port_unlock();
        break;
    }

    case HATBUS_EVT_PRESET: {
        if (f->len < sizeof(hatbus_preset_t)) break;
        hatbus_preset_t p;
        memcpy(&p, f->payload, sizeof(p));
        if (p.slot >= UI_PRESET_COUNT) break;
        ui_preset_t up = { .valid = p.valid != 0, .height_mm = p.height_mm };
        memcpy(up.label, p.label, sizeof(up.label) < sizeof(p.label)
                                      ? sizeof(up.label) : sizeof(p.label));
        up.label[sizeof(up.label) - 1] = '\0';
        lvgl_port_lock(0);
        ui_state_publish_preset(p.slot, &up);
        lvgl_port_unlock();
        break;
    }

    case HATBUS_EVT_LIMIT_HIT: {
        if (f->len < 1) break;
        lvgl_port_lock(0);
        ui_state_publish_limits_hit((ui_limit_hit_t)f->payload[0]);
        lvgl_port_unlock();
        break;
    }

    case HATBUS_EVT_NET: {
        // v1 drivers send only the link states + RSSI (HATBUS_NET_V1_LEN);
        // the IP and the identity follow in v2. A short frame leaves them
        // zeroed = unknown.
        if (f->len < HATBUS_NET_V1_LEN) break;
        hatbus_net_t n;
        memset(&n, 0, sizeof(n));
        const bool v2 = f->len >= sizeof(hatbus_net_t);
        memcpy(&n, f->payload, v2 ? sizeof(n) : HATBUS_NET_V1_LEN);
        if (n.wifi > HATBUS_LINK_UP || n.bt > HATBUS_LINK_UP ||
            n.mqtt > HATBUS_LINK_UP) break;
        n.dev_id[sizeof(n.dev_id) - 1] = '\0';
        n.name[sizeof(n.name) - 1]     = '\0';
        // Wire values match ui_link_t 1:1 by design.
        lvgl_port_lock(0);
        ui_state_publish_net((ui_link_t)n.wifi, (ui_link_t)n.bt,
                             (ui_link_t)n.mqtt);
        ui_state_publish_net_info(n.ip4, n.dev_id, n.name);
        lvgl_port_unlock();
        break;
    }

    case HATBUS_EVT_CLOCK: {
        if (f->len < sizeof(hatbus_clock_t)) break;
        hatbus_clock_t c;
        memcpy(&c, f->payload, sizeof(c));
        const bool valid = c.valid != 0 && c.hour < 24 && c.minute < 60;
        lvgl_port_lock(0);
        ui_state_publish_clock(valid, valid ? c.hour : 0, valid ? c.minute : 0);
        if (valid) ui_state_publish_ambient_dark(is_dark_hour(c.hour));
        standing_on_clock(valid, c.day);
        lvgl_port_unlock();
        break;
    }

    case HATBUS_EVT_PAIRING: {
        if (f->len < 1) break;
        char text[UI_PAIRING_PAYLOAD_MAX] = { 0 };
        size_t n = (size_t)f->len - 1;
        if (n > sizeof(text) - 1) n = sizeof(text) - 1;
        memcpy(text, f->payload + 1, n);
        lvgl_port_lock(0);
        ui_state_publish_pairing(f->payload[0] != 0, text);
        lvgl_port_unlock();
        break;
    }

    case HATBUS_EVT_WIFI_SCAN: {
        if (f->len < HATBUS_WIFI_SCAN_HDR_LEN) break;
        hatbus_wifi_scan_t ws = { 0 };
        memcpy(&ws, f->payload, f->len > sizeof(ws) ? sizeof(ws) : f->len);
        if (ws.status != HATBUS_WIFI_SCAN_OK) {
            taskENTER_CRITICAL(&s_move_mux);
            s_wifi_scan_until = 0;
            taskEXIT_CRITICAL(&s_move_mux);
            s_scan_count = 0;
            lvgl_port_lock(0);
            ui_state_publish_wifi_scan(UI_WIFI_SCAN_FAILED, NULL, 0);
            lvgl_port_unlock();
            break;
        }
        if (ws.page == 0) s_scan_count = 0;
        const size_t have = (f->len - HATBUS_WIFI_SCAN_HDR_LEN) / sizeof(hatbus_wifi_ap_t);
        uint8_t cnt = ws.count;
        if (cnt > have) cnt = (uint8_t)have;
        if (cnt > HATBUS_WIFI_AP_PER_PAGE) cnt = HATBUS_WIFI_AP_PER_PAGE;
        for (uint8_t i = 0; i < cnt && s_scan_count < UI_WIFI_SCAN_MAX; i++) {
            ui_wifi_ap_t *a = &s_scan_aps[s_scan_count++];
            memcpy(a->ssid, ws.ap[i].ssid, sizeof(a->ssid));
            a->ssid[sizeof(a->ssid) - 1] = '\0';
            a->rssi_dbm = ws.ap[i].rssi_dbm;
            a->sec = ws.ap[i].auth == HATBUS_WIFI_AUTH_OPEN ? UI_WIFI_SEC_OPEN
                   : ws.ap[i].auth == HATBUS_WIFI_AUTH_PSK  ? UI_WIFI_SEC_PSK
                                                            : UI_WIFI_SEC_ENTERPRISE;
        }
        if (ws.pages == 0 || ws.page + 1 >= ws.pages) {     // last page
            taskENTER_CRITICAL(&s_move_mux);
            s_wifi_scan_until = 0;
            taskEXIT_CRITICAL(&s_move_mux);
            lvgl_port_lock(0);
            ui_state_publish_wifi_scan(UI_WIFI_SCAN_DONE, s_scan_aps, s_scan_count);
            lvgl_port_unlock();
        }
        break;
    }

    case HATBUS_EVT_WIFI_JOIN: {
        if (f->len < sizeof(hatbus_wifi_join_state_t)) break;
        hatbus_wifi_join_state_t j;
        memcpy(&j, f->payload, sizeof(j));
        j.ssid[sizeof(j.ssid) - 1] = '\0';
        ui_wifi_join_t st = UI_WIFI_JOIN_IDLE;
        switch (j.state) {
        case HATBUS_WIFI_JOIN_CONNECTING: st = UI_WIFI_JOIN_CONNECTING; break;
        case HATBUS_WIFI_JOIN_OK:         st = UI_WIFI_JOIN_OK;         break;
        case HATBUS_WIFI_JOIN_FAILED:     st = UI_WIFI_JOIN_FAILED;     break;
        default:                          st = UI_WIFI_JOIN_IDLE;       break;
        }
        ui_wifi_fail_t fail = UI_WIFI_FAIL_NONE;
        switch (j.reason) {
        case HATBUS_WIFI_FAIL_NONE:      fail = UI_WIFI_FAIL_NONE;      break;
        case HATBUS_WIFI_FAIL_PASSWORD:  fail = UI_WIFI_FAIL_PASSWORD;  break;
        case HATBUS_WIFI_FAIL_NOT_FOUND: fail = UI_WIFI_FAIL_NOT_FOUND; break;
        case HATBUS_WIFI_FAIL_TIMEOUT:   fail = UI_WIFI_FAIL_TIMEOUT;   break;
        default:                         fail = UI_WIFI_FAIL_OTHER;     break;
        }
        if (st != UI_WIFI_JOIN_CONNECTING) {
            taskENTER_CRITICAL(&s_move_mux);
            s_wifi_join_until = 0;
            taskEXIT_CRITICAL(&s_move_mux);
        }
        lvgl_port_lock(0);
        ui_state_publish_wifi_join(st, fail, j.ssid);
        lvgl_port_unlock();
        break;
    }

    case HATBUS_EVT_ENV: {
        if (f->len < sizeof(hatbus_env_t)) break;
        hatbus_env_t e;
        memcpy(&e, f->payload, sizeof(e));
        lvgl_port_lock(0);
        ui_state_publish_env(e.valid != 0, e.temp_c10, e.co2_ppm);
        lvgl_port_unlock();
        break;
    }

    case HATBUS_EVT_PRESENCE: {
        if (f->len < sizeof(hatbus_presence_t)) break;
        hatbus_presence_t pr;
        memcpy(&pr, f->payload, sizeof(pr));
        lvgl_port_lock(0);
        ui_state_publish_presence(pr.valid != 0, pr.present != 0);
        lvgl_port_unlock();
        break;
    }

    case HATBUS_EVT_LIGHT: {
        // Light type and state. A short frame has no type: no light.
        if (f->len < HATBUS_LIGHT_V2_LEN) break;
        hatbus_light_t l = {0};
        memcpy(&l, f->payload, f->len < sizeof(l) ? f->len : sizeof(l));
        if (l.mode > HATBUS_LIGHT_MODE_CIRCADIAN) break;
        const ui_light_t ul = {
            .type        = l.type <= HATBUS_LIGHT_TYPE_DUAL ? (ui_light_type_t)l.type
                                                             : UI_LIGHT_TYPE_NONE,
            .on          = l.on != 0,
            .brightness  = l.brightness,
            .cct_k       = l.cct_k,
            .mode        = (ui_light_mode_t)l.mode,
            .on2         = l.on2 != 0,
            .brightness2 = l.brightness2,
            .modes       = l.modes,
        };
        lvgl_port_lock(0);
        ui_state_publish_light(&ul);
        lvgl_port_unlock();
        break;
    }

    case HATBUS_EVT_OTA_STATUS: {
        if (f->len < sizeof(hatbus_ota_status_t)) break;
        hatbus_ota_status_t o;
        memcpy(&o, f->payload, sizeof(o));
        // While this panel is itself writing an image it shows its own,
        // more precise progress.
        if (o.device == HATBUS_OTA_DEV_PANEL && panel_ota_busy()) break;
        lvgl_port_lock(0);
        scr_ota_update(o.device, o.state, o.progress);
        lvgl_port_unlock();
        break;
    }

    case HATBUS_OTA_BEGIN:
    case HATBUS_OTA_DATA:
    case HATBUS_OTA_END:
    case HATBUS_OTA_ABORT: {
        hatbus_ota_ack_t ack;
        if (panel_ota_handle_frame(f, s_last_rx_ms, &ack)) {
            send_frame(HATBUS_CMD_OTA_ACK, &ack, sizeof(ack));
        }
        break;
    }

    case HATBUS_LOG_CTRL:
        if (f->len < sizeof(hatbus_flag_t)) break;
        panel_log_set_level(f->payload[0]);
        break;

    case HATBUS_RSP_ACK: {
        if (f->len < sizeof(hatbus_ack_t)) break;
        hatbus_ack_t a;
        memcpy(&a, f->payload, sizeof(a));
        if (a.status != HATBUS_OK) {
            ESP_LOGW(TAG, "driver NAK: cmd 0x%02X seq %u status %u",
                     a.cmd_type, a.cmd_seq, a.status);
            // Wi-Fi set-up: a refusal ends the wait on the screen at once.
            if (a.cmd_type == HATBUS_CMD_WIFI_SCAN) {
                taskENTER_CRITICAL(&s_move_mux);
                s_wifi_scan_until = 0;
                taskEXIT_CRITICAL(&s_move_mux);
                lvgl_port_lock(0);
                ui_state_publish_wifi_scan(UI_WIFI_SCAN_FAILED, NULL, 0);
                lvgl_port_unlock();
            } else if (a.cmd_type == HATBUS_CMD_WIFI_JOIN) {
                taskENTER_CRITICAL(&s_move_mux);
                s_wifi_join_until = 0;
                taskEXIT_CRITICAL(&s_move_mux);
                lvgl_port_lock(0);
                ui_state_publish_wifi_join(UI_WIFI_JOIN_FAILED, UI_WIFI_FAIL_OTHER,
                                           ui_state_get()->wifi_ssid);
                lvgl_port_unlock();
            }
            // CMD_SET_NAME refused: nothing to undo, the shown name only
            // ever changes when the driver echoes it in EVT_NET. The same
            // holds for CMD_SET_LIGHT and CMD_SET_LIGHT_TYPE: the light
            // controls only ever show what EVT_LIGHT reported.
        }
        break;
    }

    default:
        ESP_LOGW(TAG, "unknown driver frame 0x%02X", f->type);
        break;
    }

    if (!s_connected) {
        s_connected = true;
        ESP_LOGI(TAG, "driver link up");
        lvgl_port_lock(0);
        ui_state_publish_connected(true);
        lvgl_port_unlock();
    }
}

static void link_task(void *arg)
{
    (void)arg;
    int64_t last_hello_ms     = 0;
    int64_t last_keepalive_ms = 0;
    int64_t last_ping_ms      = 0;
    static uint8_t rx[256];
    static hatbus_frame_t f;            // 200-byte payload: keep it off the stack

    for (;;) {
        // Wait for the first byte, then take whatever else has already
        // arrived without waiting for a full buffer. A fixed-size blocking
        // read would sit out its timeout on the tail of every frame, which
        // is what limits the throughput of an image transfer.
        int n = uart_read_bytes(HATBUS_UART_NUM, rx, 1, pdMS_TO_TICKS(20));
        if (n == 1) {
            size_t more = 0;
            uart_get_buffered_data_len(HATBUS_UART_NUM, &more);
            if (more > sizeof(rx) - 1) more = sizeof(rx) - 1;
            if (more > 0) {
                int m = uart_read_bytes(HATBUS_UART_NUM, rx + 1, more, 0);
                if (m > 0) n += m;
            }
        }
        if (n <= 0) {
            // 20 ms of silence: whatever was half-received is not a frame.
            hatbus_decoder_idle(&s_dec);
        }
        for (int i = 0; i < n; i++) {
            if (hatbus_decoder_feed(&s_dec, rx[i], &f)) {
                handle_frame(&f);
            }
        }

        const int64_t now = now_ms();

        // Driver watchdog: no frame for HATBUS_LINK_TIMEOUT_MS = gone.
        if (s_connected &&
            (s_last_rx_ms < 0 || now - s_last_rx_ms > HATBUS_LINK_TIMEOUT_MS)) {
            s_connected = false;
            s_synced    = false;
            s_snapshot_open = false;     // publish_connected(false) clears driver_synced
            ESP_LOGW(TAG, "driver link lost (crc_errors=%lu resyncs=%lu)",
                     (unsigned long)s_dec.crc_errors,
                     (unsigned long)s_dec.resyncs);
            lvgl_port_lock(0);
            ui_state_publish_connected(false);
            // Everything the driver was feeding is now stale. Hide it
            // rather than show a frozen clock or a link that may be gone.
            ui_state_publish_clock(false, 0, 0);
            ui_state_publish_net(UI_LINK_UNUSED, UI_LINK_UNUSED, UI_LINK_UNUSED);
            ui_state_publish_net_info(NULL, NULL, NULL);
            ui_state_publish_pairing(false, "");
            // No driver, no light: the next one says what it has (one
            // without the light output never does, and the controls stay
            // hidden).
            {
                ui_light_t none = {0};
                none.brightness  = ui_state_get()->light_brightness;
                none.brightness2 = ui_state_get()->light2_brightness;
                none.cct_k = ui_state_get()->light_cct_k;
                ui_state_publish_light(&none);
            }
            // A scan or join the driver can no longer answer.
            if (ui_state_get()->wifi_scan == UI_WIFI_SCAN_BUSY) {
                ui_state_publish_wifi_scan(UI_WIFI_SCAN_FAILED, NULL, 0);
            }
            if (ui_state_get()->wifi_join == UI_WIFI_JOIN_CONNECTING) {
                ui_state_publish_wifi_join(UI_WIFI_JOIN_FAILED, UI_WIFI_FAIL_OTHER,
                                           ui_state_get()->wifi_ssid);
            }
            taskENTER_CRITICAL(&s_move_mux);
            s_wifi_scan_until = 0;
            s_wifi_join_until = 0;
            taskEXIT_CRITICAL(&s_move_mux);
            if (!panel_ota_busy()) scr_ota_update(0, HATBUS_OTA_IDLE, 0);
            s_light_flags_sent = 0xFF;
            lvgl_port_unlock();
            panel_log_set_level(0);     // nobody is listening any more
        }

        panel_ota_tick(now);

        // Wi-Fi set-up: stop waiting for a driver that does not answer.
        taskENTER_CRITICAL(&s_move_mux);
        const bool scan_late = s_wifi_scan_until && now > s_wifi_scan_until;
        const bool join_late = s_wifi_join_until && now > s_wifi_join_until;
        if (scan_late) s_wifi_scan_until = 0;
        if (join_late) s_wifi_join_until = 0;
        taskEXIT_CRITICAL(&s_move_mux);
        if (scan_late || join_late) {
            lvgl_port_lock(0);
            if (scan_late) ui_state_publish_wifi_scan(UI_WIFI_SCAN_FAILED, NULL, 0);
            if (join_late) ui_state_publish_wifi_join(UI_WIFI_JOIN_FAILED, UI_WIFI_FAIL_TIMEOUT,
                                                      ui_state_get()->wifi_ssid);
            lvgl_port_unlock();
        }

        // Forwarded log lines: a few per pass, so a log burst cannot crowd
        // out the keepalive, and none while an image is being received.
        if (s_synced && !panel_ota_busy()) {
            char line[HATBUS_MAX_PAYLOAD];
            for (int k = 0; k < 3; k++) {
                size_t len = panel_log_pop(line, sizeof(line));
                if (len == 0) break;
                send_frame(HATBUS_CMD_LOG, line, (uint8_t)len);
            }
        }

        // HELLO handshake — repeats until the driver answers, and again
        // after every reconnect (driver reboot loses its session state,
        // panel reboot loses the mirror; full sync fixes both).
        if (!s_synced && now - last_hello_ms >= HATBUS_HELLO_RETRY_MS) {
            hatbus_hello_t h = { .proto_version = HATBUS_PROTO_VERSION };
            strncpy(h.fw_version, esp_app_get_description()->version,
                    sizeof(h.fw_version) - 1);
            send_frame(HATBUS_CMD_HELLO, &h, sizeof(h));
            last_hello_ms = now;
        }

        // MOVE keepalive — the dead-man refresh while a control is held.
        taskENTER_CRITICAL(&s_move_mux);
        const uint8_t dir = s_move_dir;
        taskEXIT_CRITICAL(&s_move_mux);
        if (now - last_keepalive_ms >= HATBUS_MOVE_KEEPALIVE_MS) {
            if (dir != HATBUS_MOVE_STOP) {
                send_move(dir);
                last_ping_ms = now;   // MOVE traffic doubles as heartbeat
            }
            last_keepalive_ms = now;
        }

        // Idle heartbeat. Without it the panel is completely silent when
        // no control is held, the driver's link watchdog times out after
        // 1.5 s and an autonomous goto-preset move gets aborted as
        // "link lost".
        if (dir == HATBUS_MOVE_STOP && s_synced &&
            now - last_ping_ms >= HATBUS_PANEL_PING_MS) {
            send_frame(HATBUS_CMD_PING, NULL, 0);
            last_ping_ms = now;
        }
    }
}

// ---------------------------------------------------------------------------
// TX: ui_events -> command frames (runs on the LVGL task)
// ---------------------------------------------------------------------------

static void set_move_dir(uint8_t dir)
{
    taskENTER_CRITICAL(&s_move_mux);
    s_move_dir = dir;
    taskEXIT_CRITICAL(&s_move_mux);
    send_move(dir);
}

void hatbus_link_send_event(const ui_event_t *evt)
{
    if (!evt) return;
    switch (evt->id) {
    case UI_EVENT_BUTTON_UP_PRESSED:    set_move_dir(HATBUS_MOVE_UP);   break;
    case UI_EVENT_BUTTON_DOWN_PRESSED:  set_move_dir(HATBUS_MOVE_DOWN); break;
    case UI_EVENT_BUTTON_UP_RELEASED:
    case UI_EVENT_BUTTON_DOWN_RELEASED: set_move_dir(HATBUS_MOVE_STOP); break;

    case UI_EVENT_STOP:
        // Abort everything, including an in-flight goto.
        set_move_dir(HATBUS_MOVE_STOP);
        send_frame(HATBUS_CMD_STOP, NULL, 0);
        break;

    case UI_EVENT_GOTO_PRESET: {
        hatbus_slot_t s = { .slot = evt->payload.u8 };
        send_frame(HATBUS_CMD_GOTO_PRESET, &s, sizeof(s));
        break;
    }

    case UI_EVENT_SAVE_PRESET: {
        hatbus_preset_t p = { 0 };
        p.slot      = evt->payload.preset.slot;
        p.valid     = 1;
        p.height_mm = evt->payload.preset.height_mm;
        strncpy(p.label, evt->payload.preset.label, sizeof(p.label) - 1);
        send_frame(HATBUS_CMD_SAVE_PRESET, &p, sizeof(p));
        break;
    }

    case UI_EVENT_DELETE_PRESET: {
        hatbus_slot_t s = { .slot = evt->payload.u8 };
        send_frame(HATBUS_CMD_DELETE_PRESET, &s, sizeof(s));
        break;
    }

    case UI_EVENT_SET_LIMITS: {
        hatbus_limits_t l = { .min_mm = evt->payload.limits.min_mm,
                              .max_mm = evt->payload.limits.max_mm };
        send_frame(HATBUS_CMD_SET_LIMITS, &l, sizeof(l));
        break;
    }

    case UI_EVENT_LIMITS_CONFIG_ENTER:
    case UI_EVENT_LIMITS_CONFIG_EXIT: {
        hatbus_flag_t f = { .value =
            (evt->id == UI_EVENT_LIMITS_CONFIG_ENTER) ? 1 : 0 };
        send_frame(HATBUS_CMD_LIMITS_CONFIG, &f, sizeof(f));
        break;
    }

    case UI_EVENT_START_DESK_CALIBRATION:
        send_frame(HATBUS_CMD_CALIBRATE, NULL, 0);
        break;

    case UI_EVENT_SET_REAL_HEIGHT: {
        hatbus_real_height_t rh = { .measured_mm = evt->payload.u16 };
        send_frame(HATBUS_CMD_SET_REAL_HEIGHT, &rh, sizeof(rh));
        break;
    }

    case UI_EVENT_BYPASS_GRANTED: {
        hatbus_flag_t f = { .value = evt->payload.u8 };
        send_frame(HATBUS_CMD_BYPASS_GRANT, &f, sizeof(f));
        break;
    }

    case UI_EVENT_SET_LIGHT: {
        // The UI's field mask is the wire's.
        _Static_assert(UI_LIGHT_SET_ON == HATBUS_LIGHT_SET_ON &&
                       UI_LIGHT_SET_BRIGHTNESS == HATBUS_LIGHT_SET_BRIGHTNESS &&
                       UI_LIGHT_SET_CCT == HATBUS_LIGHT_SET_CCT &&
                       UI_LIGHT_SET_MODE == HATBUS_LIGHT_SET_MODE &&
                       UI_LIGHT_SET_ON2 == HATBUS_LIGHT_SET_ON2 &&
                       UI_LIGHT_SET_BRIGHTNESS2 == HATBUS_LIGHT_SET_BRIGHTNESS2,
                       "UI_LIGHT_SET_* must match HATBUS_LIGHT_SET_*");
        hatbus_light_t l = { .on          = evt->payload.light.on ? 1 : 0,
                             .brightness  = evt->payload.light.brightness,
                             .cct_k       = evt->payload.light.cct_k,
                             .mode        = evt->payload.light.mode,
                             .on2         = evt->payload.light.on2 ? 1 : 0,
                             .brightness2 = evt->payload.light.brightness2,
                             .set         = evt->payload.light.set };
        send_frame(HATBUS_CMD_SET_LIGHT, &l, sizeof(l));
        break;
    }

    case UI_EVENT_SET_LIGHT_TYPE: {
        _Static_assert(UI_LIGHT_TYPE_NONE == HATBUS_LIGHT_TYPE_NONE &&
                       UI_LIGHT_TYPE_CCT == HATBUS_LIGHT_TYPE_CCT &&
                       UI_LIGHT_TYPE_DUAL == HATBUS_LIGHT_TYPE_DUAL,
                       "ui_light_type_t must match HATBUS_LIGHT_TYPE_*");
        hatbus_flag_t f = { .value = evt->payload.u8 };
        send_frame(HATBUS_CMD_SET_LIGHT_TYPE, &f, sizeof(f));
        break;
    }

    case UI_EVENT_PAIRING_START:
    case UI_EVENT_PAIRING_STOP: {
        hatbus_flag_t f = { .value =
            (evt->id == UI_EVENT_PAIRING_START) ? 1 : 0 };
        send_frame(HATBUS_CMD_PAIRING, &f, sizeof(f));
        break;
    }

    case UI_EVENT_WIFI_SCAN: {
        // Runs on the LVGL task (lock held): publish directly.
        if (!s_synced) {
            ui_state_publish_wifi_scan(UI_WIFI_SCAN_FAILED, NULL, 0);
            break;
        }
        const ui_state_t *st = ui_state_get();
        ui_state_publish_wifi_scan(UI_WIFI_SCAN_BUSY, st->wifi_aps, st->wifi_ap_count);
        taskENTER_CRITICAL(&s_move_mux);
        s_wifi_scan_until = now_ms() + WIFI_SCAN_WAIT_MS;
        taskEXIT_CRITICAL(&s_move_mux);
        send_frame(HATBUS_CMD_WIFI_SCAN, NULL, 0);
        break;
    }

    case UI_EVENT_WIFI_JOIN: {
        // The password lives here only for the send; never logged.
        hatbus_wifi_join_t j;
        memset(&j, 0, sizeof(j));
        memcpy(j.ssid, evt->payload.wifi.ssid, sizeof(j.ssid) - 1);
        memcpy(j.pass, evt->payload.wifi.pass, sizeof(j.pass) - 1);
        if (!s_synced) {
            ui_state_publish_wifi_join(UI_WIFI_JOIN_FAILED, UI_WIFI_FAIL_OTHER, j.ssid);
        } else {
            ui_state_publish_wifi_join(UI_WIFI_JOIN_CONNECTING, UI_WIFI_FAIL_NONE, j.ssid);
            taskENTER_CRITICAL(&s_move_mux);
            s_wifi_join_until = now_ms() + WIFI_JOIN_WAIT_MS;
            taskEXIT_CRITICAL(&s_move_mux);
            send_frame(HATBUS_CMD_WIFI_JOIN, &j, sizeof(j));
        }
        volatile uint8_t *p = (volatile uint8_t *)&j;
        for (size_t i = 0; i < sizeof(j); i++) p[i] = 0;
        break;
    }

    case UI_EVENT_SET_DEVICE_NAME: {
        if (!s_synced) {
            ESP_LOGW(TAG, "set name: driver not synced, dropped");
            break;
        }
        hatbus_set_name_t n;
        memset(&n, 0, sizeof(n));
        strncpy(n.name, evt->payload.name, sizeof(n.name) - 1);
        send_frame(HATBUS_CMD_SET_NAME, &n, sizeof(n));
        break;
    }

    case UI_EVENT_UI_PREFS_CHANGED:
        // Saving is panel_prefs' business; the driver only needs to hear
        // about the light preferences, which it applies.
        if (s_synced) sync_light_prefs();
        break;

    default:
        // THEME_CHANGED, START_CALIBRATION, ... — panel-local, not ours.
        break;
    }
}

esp_err_t hatbus_link_start(void)
{
    s_tx_mutex = xSemaphoreCreateMutex();
    if (!s_tx_mutex) return ESP_ERR_NO_MEM;
    hatbus_decoder_init(&s_dec);

    uart_config_t cfg = {
        .baud_rate  = HATBUS_BAUD,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    esp_err_t e = uart_driver_install(HATBUS_UART_NUM, 4096, 1024, 0, NULL, 0);
    if (e != ESP_OK) return e;
    e = uart_param_config(HATBUS_UART_NUM, &cfg);
    if (e != ESP_OK) return e;
    e = uart_set_pin(HATBUS_UART_NUM, HATBUS_PIN_TX, HATBUS_PIN_RX,
                     UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (e != ESP_OK) return e;

    // CPU 0 — LVGL owns CPU 1 (see lvgl_port task_affinity in main.c).
    BaseType_t ok = xTaskCreatePinnedToCore(link_task, "hatbus", 6144,
                                            NULL, 5, NULL, 0);
    if (ok != pdPASS) return ESP_ERR_NO_MEM;

    ESP_LOGI(TAG, "link task up: UART%d TX=GPIO%d RX=GPIO%d @%d",
             HATBUS_UART_NUM, HATBUS_PIN_TX, HATBUS_PIN_RX, HATBUS_BAUD);
    return ESP_OK;
}

#include "hatbus_link.hpp"

#include <cstring>
#include "driver/uart.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "hat_net.hpp"

namespace hatlink {

static const char *TAG = "hatlink";

static uart_port_t      s_uart      = UART_NUM_MAX;   // invalid until init
static hatbus_decoder_t s_dec;
static uint8_t          s_tx_seq    = 0;

// UART driver ring buffers. TX is sized for a v2 full sync (~450 B) plus
// a few panel-OTA data frames in flight; uart_write_bytes() only blocks
// when this ring is full, so callers that stream (panel OTA) check
// tx_free() first and the control loop never waits on the wire.
static constexpr int RX_BUF_SIZE = 2048;
static constexpr int TX_BUF_SIZE = 4096;

// The driver moves bytes from the hardware FIFO into the RX ring when the
// FIFO reaches this many bytes or when the line has been quiet for the RX
// timeout (10 symbols ~ 0.9 ms). The 120-byte default means up to 10.4 ms
// of a frame in flight can sit invisible in the FIFO; 32 bytes = 2.8 ms
// keeps every gap seen by poll() far below LINE_IDLE_MS.
static constexpr int RX_FIFO_FULL_THRESH = 32;

// Silence on the line for this long while the decoder is inside a frame
// means that frame is dead (noise SOF, truncated sender) — resync. A full
// 206-byte frame takes 18 ms on the wire but arrives in <= 2.8 ms pieces,
// and senders write a frame in one burst.
static constexpr int64_t LINE_IDLE_MS = 20;

// Virtual-button state, refreshed by MOVE keepalives.
static uint8_t s_move_dir     = HATBUS_MOVE_STOP;
static int64_t s_last_move_ms = 0;
static int64_t s_last_rx_ms   = -1;      // last complete valid frame
static int64_t s_last_byte_ms = -1;      // last byte of any kind
static bool    s_idle_signalled = true;

// Action-frame FIFO. poll() and fetch_command() both run on the control
// loop task, so plain indices are enough. 16 deep: during a panel update
// the panel answers every OTA frame with CMD_OTA_ACK.
static constexpr int QUEUE_LEN = 16;
// Heap, allocated in init(): static RAM is scarce before the scheduler
// starts (see the note above app_main in main.cpp), heap is not.
static hatbus_frame_t *s_queue = nullptr;
static int s_q_head = 0;
static int s_q_count = 0;

// The command last returned by fetch_command() came from hat_net (MQTT),
// not from the UART: its RSP_ACK goes back to hat_net instead of the wire.
static bool    s_cur_remote = false;
static uint8_t s_cur_type   = 0;
static uint8_t s_cur_seq    = 0;

esp_err_t init(int uart_num, int tx_gpio, int rx_gpio)
{
    if (!s_queue) {
        s_queue = static_cast<hatbus_frame_t *>(
            heap_caps_calloc(QUEUE_LEN, sizeof(hatbus_frame_t),
                             MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        if (!s_queue) return ESP_ERR_NO_MEM;
    }
    const uart_port_t port = static_cast<uart_port_t>(uart_num);
    uart_config_t cfg = {};
    cfg.baud_rate  = HATBUS_BAUD;
    cfg.data_bits  = UART_DATA_8_BITS;
    cfg.parity     = UART_PARITY_DISABLE;
    cfg.stop_bits  = UART_STOP_BITS_1;
    cfg.flow_ctrl  = UART_HW_FLOWCTRL_DISABLE;
    cfg.source_clk = UART_SCLK_DEFAULT;

    esp_err_t e = uart_driver_install(port, RX_BUF_SIZE, TX_BUF_SIZE, 0, nullptr, 0);
    if (e != ESP_OK) return e;
    e = uart_param_config(port, &cfg);
    if (e != ESP_OK) return e;
    e = uart_set_pin(port, tx_gpio, rx_gpio,
                     UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (e != ESP_OK) return e;
    e = uart_set_rx_full_threshold(port, RX_FIFO_FULL_THRESH);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "uart_set_rx_full_threshold failed: %s", esp_err_to_name(e));
    }

    s_uart = port;
    hatbus_decoder_init(&s_dec);
    ESP_LOGI(TAG, "UART%d up: TX=GPIO%d RX=GPIO%d @%d", uart_num,
             tx_gpio, rx_gpio, HATBUS_BAUD);
    return ESP_OK;
}

static void handle_frame(const hatbus_frame_t &f, int64_t now_ms)
{
    s_last_rx_ms = now_ms;

    if (f.type == HATBUS_CMD_MOVE) {
        if (f.len >= sizeof(hatbus_move_t)) {
            hatbus_move_t mv;
            memcpy(&mv, f.payload, sizeof(mv));
            if (mv.dir <= HATBUS_MOVE_DOWN) {
                if (mv.dir != s_move_dir) {
                    ESP_LOGI(TAG, "MOVE %s",
                             mv.dir == HATBUS_MOVE_UP   ? "UP" :
                             mv.dir == HATBUS_MOVE_DOWN ? "DOWN" : "STOP");
                }
                s_move_dir     = mv.dir;
                s_last_move_ms = now_ms;
            }
        }
        return;
    }

    if (s_q_count >= QUEUE_LEN) {
        ESP_LOGW(TAG, "command queue full — dropping frame type 0x%02X", f.type);
        return;
    }
    s_queue[(s_q_head + s_q_count) % QUEUE_LEN] = f;
    s_q_count++;
}

void poll(int64_t now_ms)
{
    if (s_uart >= UART_NUM_MAX) return;
    uint8_t chunk[64];
    bool got_bytes = false;
    for (;;) {
        int n = uart_read_bytes(s_uart, chunk, sizeof(chunk), 0);
        if (n <= 0) break;
        got_bytes = true;
        for (int i = 0; i < n; i++) {
            hatbus_frame_t f;
            if (hatbus_decoder_feed(&s_dec, chunk[i], &f)) {
                handle_frame(f, now_ms);
            }
        }
    }

    // Line-idle resync. Only a poll that read nothing can declare
    // silence: after a stalled tick the backlog is read (and fed) first,
    // so a frame that kept arriving during the stall is never cut.
    if (got_bytes) {
        s_last_byte_ms   = now_ms;
        s_idle_signalled = false;
    } else if (!s_idle_signalled && s_last_byte_ms >= 0 &&
               (now_ms - s_last_byte_ms) >= LINE_IDLE_MS) {
        hatbus_decoder_idle(&s_dec);
        s_idle_signalled = true;
    }
}

bool fetch_command(hatbus_frame_t *out)
{
    s_cur_remote = false;
    if (s_q_count == 0) {
        // Panel commands first; then remote (MQTT) ones, zero-timeout.
        if (!hat::net::take_remote_command(out)) return false;
        s_cur_remote = true;
        s_cur_type   = out->type;
        s_cur_seq    = out->seq;
        return true;
    }
    *out = s_queue[s_q_head];
    // Frames may carry a Wi-Fi password: leave no copy in the queue.
    memset(&s_queue[s_q_head], 0, sizeof(s_queue[s_q_head]));
    s_q_head = (s_q_head + 1) % QUEUE_LEN;
    s_q_count--;
    return true;
}

bool command_is_remote(void)
{
    return s_cur_remote;
}

static bool move_fresh(int64_t now_ms)
{
    return (now_ms - s_last_move_ms) < HATBUS_MOVE_DEADMAN_MS;
}

bool up_held(int64_t now_ms)
{
    return s_move_dir == HATBUS_MOVE_UP && move_fresh(now_ms);
}

bool down_held(int64_t now_ms)
{
    return s_move_dir == HATBUS_MOVE_DOWN && move_fresh(now_ms);
}

void clear_move(void)
{
    s_move_dir = HATBUS_MOVE_STOP;
}

int64_t ms_since_rx(int64_t now_ms)
{
    if (s_last_rx_ms < 0) return INT64_MAX;
    return now_ms - s_last_rx_ms;
}

static void send_frame(uint8_t type, const void *payload, uint8_t len)
{
    if (s_uart >= UART_NUM_MAX) return;
    uint8_t buf[HATBUS_MAX_FRAME];
    size_t n = hatbus_encode(buf, sizeof(buf), type, s_tx_seq++, payload, len);
    if (n == 0) {
        ESP_LOGE(TAG, "encode failed for type 0x%02X", type);
        return;
    }
    uart_write_bytes(s_uart, buf, n);
}

void send_hello_rsp(uint16_t mech_min_mm, uint16_t mech_max_mm,
                    uint8_t fw_major, uint8_t fw_minor, const char *fw_version)
{
    hatbus_hello_rsp_t r = {};
    r.proto_version = HATBUS_PROTO_VERSION;
    r.fw_major      = fw_major;
    r.fw_minor      = fw_minor;
    r.mech_min_mm   = mech_min_mm;
    r.mech_max_mm   = mech_max_mm;
    if (fw_version) {
        strncpy(r.fw_version, fw_version, sizeof(r.fw_version) - 1);
    }
    send_frame(HATBUS_RSP_HELLO, &r, sizeof(r));
}

void send_status(const hatbus_status_t &st)
{
    hat::net::desk_status(st, s_dec.crc_errors);   // MQTT state mirror
    send_frame(HATBUS_EVT_STATUS, &st, sizeof(st));
}

void send_limits(uint16_t soft_min_mm, uint16_t soft_max_mm)
{
    hat::net::desk_limits(soft_min_mm, soft_max_mm);
    hatbus_limits_t l = { .min_mm = soft_min_mm, .max_mm = soft_max_mm };
    send_frame(HATBUS_EVT_LIMITS, &l, sizeof(l));
}

void send_preset(uint8_t slot, bool valid, uint16_t height_mm, const char *label)
{
    hat::net::desk_preset(slot, valid, height_mm, label);
    hatbus_preset_t p = {};
    p.slot      = slot;
    p.valid     = valid ? 1 : 0;
    p.height_mm = height_mm;
    if (label) {
        strncpy(p.label, label, sizeof(p.label) - 1);
    }
    send_frame(HATBUS_EVT_PRESET, &p, sizeof(p));
}

void send_light(const hatbus_light_t &l)
{
    hat::net::desk_light(l);
    send_frame(HATBUS_EVT_LIGHT, &l, sizeof(l));
}

void send_limit_hit(uint8_t which)
{
    hatbus_flag_t f = { .value = which };
    send_frame(HATBUS_EVT_LIMIT_HIT, &f, sizeof(f));
}

void send_ack(uint8_t cmd_type, uint8_t cmd_seq, uint8_t status)
{
    if (s_cur_remote && cmd_type == s_cur_type && cmd_seq == s_cur_seq) {
        s_cur_remote = false;              // one answer per command
        hat::net::remote_command_done(cmd_type, cmd_seq, status);
        return;
    }
    hatbus_ack_t a = { .cmd_type = cmd_type, .cmd_seq = cmd_seq, .status = status };
    send_frame(HATBUS_RSP_ACK, &a, sizeof(a));
}

void send_net(const hatbus_net_t &n)
{
    send_frame(HATBUS_EVT_NET, &n, sizeof(n));
}

void send_clock(const hatbus_clock_t &c)
{
    send_frame(HATBUS_EVT_CLOCK, &c, sizeof(c));
}

void send_pairing(bool active, const char *text)
{
    hatbus_pairing_t p = {};
    p.active = active ? 1 : 0;
    if (text) {
        strncpy(p.payload, text, sizeof(p.payload) - 1);
    }
    // Variable length on the wire: active + string + NUL.
    const size_t len = 1 + strlen(p.payload) + 1;
    send_frame(HATBUS_EVT_PAIRING, &p, (uint8_t)len);
}

void send_ota_status(const hatbus_ota_status_t &s)
{
    send_frame(HATBUS_EVT_OTA_STATUS, &s, sizeof(s));
}

void send_raw(uint8_t type, const void *payload, uint8_t len)
{
    send_frame(type, payload, len);
}

size_t tx_free(void)
{
    if (s_uart >= UART_NUM_MAX) return 0;
    size_t free_b = 0;
    if (uart_get_tx_buffer_free_size(s_uart, &free_b) != ESP_OK) return 0;
    return free_b;
}

uint32_t crc_errors(void)
{
    return s_dec.crc_errors;
}

uint32_t resyncs(void)
{
    return s_dec.resyncs;
}

} // namespace hatlink

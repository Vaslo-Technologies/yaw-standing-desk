#include "panel_ota.h"

#include <string.h>

#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "mbedtls/sha256.h"

#include "esp_lvgl_port.h"

#include "scr_ota.h"

static const char *TAG = "ota";

// First boot of a new image: how long the driver has to answer HELLO
// before the panel gives up and returns to the previous image. The driver
// powers the panel, so it is always there; 90 s also covers a driver that
// is restarting itself at the same moment.
#define VERIFY_TIMEOUT_MS   90000
// Time between the final ACK and the restart, so the ACK leaves the UART.
#define RESTART_DELAY_MS    800

typedef enum {
    RX_IDLE = 0,
    RX_RECEIVING,
    RX_DONE,        // image accepted, restart scheduled
} rx_state_t;

static rx_state_t             s_state;
static const esp_partition_t *s_part;
static esp_ota_handle_t       s_handle;
static uint32_t               s_size;
static uint32_t               s_received;
static uint8_t                s_sha_expected[32];
static mbedtls_sha256_context s_sha;
static bool                   s_sha_open;
static int64_t                s_last_rx_ms;
static int64_t                s_restart_at_ms;
static uint8_t                s_last_pct = 0xFF;

static bool    s_pending_verify;
static int64_t s_verify_deadline_ms;

static void show(hatbus_ota_state_t state, uint8_t pct)
{
    lvgl_port_lock(0);
    scr_ota_update(HATBUS_OTA_DEV_PANEL, (uint8_t)state, pct);
    lvgl_port_unlock();
}

void panel_ota_init(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    esp_ota_get_state_partition(running, &st);
    ESP_LOGI(TAG, "running from '%s', image state %d",
             running ? running->label : "?", (int)st);
    if (st == ESP_OTA_IMG_PENDING_VERIFY) {
        s_pending_verify     = true;
        s_verify_deadline_ms = esp_timer_get_time() / 1000 + VERIFY_TIMEOUT_MS;
        ESP_LOGW(TAG, "first boot after update - waiting for the driver "
                      "to confirm (%d s)", VERIFY_TIMEOUT_MS / 1000);
    }
}

bool panel_ota_link_up(void)
{
    if (!s_pending_verify) return false;
    s_pending_verify = false;
    esp_err_t e = esp_ota_mark_app_valid_cancel_rollback();
    ESP_LOGI(TAG, "driver link up - image confirmed (%s)", esp_err_to_name(e));
    return true;
}

static void drop_transfer(void)
{
    if (s_state == RX_RECEIVING) esp_ota_abort(s_handle);
    if (s_sha_open) {
        mbedtls_sha256_free(&s_sha);
        s_sha_open = false;
    }
    s_state    = RX_IDLE;
    s_received = 0;
    s_size     = 0;
}

static void fail(hatbus_ota_ack_t *ack, hatbus_ota_ack_status_t why)
{
    ESP_LOGE(TAG, "transfer failed at %u/%u: status %d",
             (unsigned)s_received, (unsigned)s_size, (int)why);
    drop_transfer();
    ack->status      = (uint8_t)why;
    ack->next_offset = 0;
    show(HATBUS_OTA_FAILED, 0);
}

static void on_begin(const hatbus_frame_t *f, hatbus_ota_ack_t *ack)
{
    if (f->len < sizeof(hatbus_ota_begin_t)) {
        ack->status = HATBUS_OTA_ACK_BAD_SIZE;
        return;
    }
    hatbus_ota_begin_t b;
    memcpy(&b, f->payload, sizeof(b));
    b.version[sizeof(b.version) - 1] = '\0';

    if (s_state == RX_DONE) {
        // Restart is already scheduled; nothing more to accept.
        ack->status = HATBUS_OTA_ACK_BAD_STATE;
        return;
    }

    // A repeated BEGIN for the image already in flight (lost ACK, driver
    // retry) resumes instead of erasing and starting over.
    if (s_state == RX_RECEIVING && b.size == s_size &&
        memcmp(b.sha256, s_sha_expected, sizeof(s_sha_expected)) == 0) {
        ack->next_offset = s_received;
        return;
    }
    drop_transfer();

    s_part = esp_ota_get_next_update_partition(NULL);
    if (!s_part || b.size == 0 || b.size > s_part->size) {
        ESP_LOGE(TAG, "image of %u bytes does not fit the update slot",
                 (unsigned)b.size);
        ack->status = HATBUS_OTA_ACK_BAD_SIZE;
        return;
    }
    // Sequential mode erases flash as the write position advances, so
    // BEGIN returns at once instead of blocking the link for the seconds
    // a full-slot erase takes.
    esp_err_t e = esp_ota_begin(s_part, OTA_WITH_SEQUENTIAL_WRITES, &s_handle);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin: %s", esp_err_to_name(e));
        ack->status = HATBUS_OTA_ACK_FLASH;
        return;
    }
    mbedtls_sha256_init(&s_sha);
    mbedtls_sha256_starts(&s_sha, 0);
    s_sha_open = true;
    memcpy(s_sha_expected, b.sha256, sizeof(s_sha_expected));
    s_size     = b.size;
    s_received = 0;
    s_last_pct = 0xFF;
    s_state    = RX_RECEIVING;
    ESP_LOGI(TAG, "receiving '%s', %u bytes -> '%s'",
             b.version, (unsigned)b.size, s_part->label);
    show(HATBUS_OTA_FLASHING, 0);
}

static void on_data(const hatbus_frame_t *f, hatbus_ota_ack_t *ack)
{
    if (s_state != RX_RECEIVING) {
        ack->status = HATBUS_OTA_ACK_BAD_STATE;
        return;
    }
    if (f->len <= sizeof(hatbus_ota_data_hdr_t)) {
        ack->next_offset = s_received;      // empty chunk: just re-state the position
        return;
    }
    hatbus_ota_data_hdr_t hdr;
    memcpy(&hdr, f->payload, sizeof(hdr));
    const uint8_t *data = f->payload + sizeof(hdr);
    const uint32_t n    = (uint32_t)f->len - sizeof(hdr);

    if (hdr.offset != s_received) {
        // Duplicate or a chunk sent ahead of a lost one. Not an error:
        // tell the driver where to continue.
        ack->next_offset = s_received;
        return;
    }
    if (n > s_size - s_received) {
        fail(ack, HATBUS_OTA_ACK_BAD_SIZE);
        return;
    }
    esp_err_t e = esp_ota_write(s_handle, data, n);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_write: %s", esp_err_to_name(e));
        fail(ack, HATBUS_OTA_ACK_FLASH);
        return;
    }
    mbedtls_sha256_update(&s_sha, data, n);
    s_received += n;
    ack->next_offset = s_received;

    const uint8_t pct = (uint8_t)(((uint64_t)s_received * 100u) / s_size);
    if (pct != s_last_pct) {
        s_last_pct = pct;
        show(HATBUS_OTA_FLASHING, pct);
    }
}

static void on_end(hatbus_ota_ack_t *ack, int64_t now_ms)
{
    if (s_state == RX_DONE) return;         // repeated END after a lost ACK: OK again
    if (s_state != RX_RECEIVING) {
        ack->status = HATBUS_OTA_ACK_BAD_STATE;
        return;
    }
    if (s_received != s_size) {
        // Keep the transfer open - the driver can still send the rest.
        ack->status      = HATBUS_OTA_ACK_SHORT;
        ack->next_offset = s_received;
        return;
    }
    show(HATBUS_OTA_VERIFYING, 100);

    uint8_t digest[32];
    mbedtls_sha256_finish(&s_sha, digest);
    mbedtls_sha256_free(&s_sha);
    s_sha_open = false;
    if (memcmp(digest, s_sha_expected, sizeof(digest)) != 0) {
        fail(ack, HATBUS_OTA_ACK_SHA);
        return;
    }
    // esp_ota_end() runs the bootloader's own image checks (header,
    // chip id, appended hash). It frees the handle whatever the result.
    esp_err_t e = esp_ota_end(s_handle);
    s_state = RX_IDLE;
    if (e == ESP_OK) e = esp_ota_set_boot_partition(s_part);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "image rejected: %s", esp_err_to_name(e));
        fail(ack, HATBUS_OTA_ACK_IMAGE);
        return;
    }
    s_state         = RX_DONE;
    s_restart_at_ms = now_ms + RESTART_DELAY_MS;
    ack->next_offset = s_size;
    ESP_LOGI(TAG, "image verified - restarting into '%s'", s_part->label);
    show(HATBUS_OTA_REBOOTING, 100);
}

bool panel_ota_handle_frame(const hatbus_frame_t *f, int64_t now_ms,
                            hatbus_ota_ack_t *ack)
{
    memset(ack, 0, sizeof(*ack));
    ack->phase  = f->type;
    ack->status = HATBUS_OTA_ACK_OK;

    switch (f->type) {
    case HATBUS_OTA_BEGIN: on_begin(f, ack);     break;
    case HATBUS_OTA_DATA:  on_data(f, ack);      break;
    case HATBUS_OTA_END:   on_end(ack, now_ms);  break;
    case HATBUS_OTA_ABORT:
        if (s_state == RX_RECEIVING) {
            ESP_LOGW(TAG, "transfer aborted by the driver");
            drop_transfer();
            show(HATBUS_OTA_FAILED, 0);
        }
        break;
    default:
        return false;
    }
    s_last_rx_ms = now_ms;
    return true;
}

void panel_ota_tick(int64_t now_ms)
{
    if (s_state == RX_RECEIVING &&
        now_ms - s_last_rx_ms > HATBUS_OTA_IDLE_ABORT_MS) {
        ESP_LOGW(TAG, "transfer went quiet at %u/%u - dropped",
                 (unsigned)s_received, (unsigned)s_size);
        drop_transfer();
        show(HATBUS_OTA_FAILED, 0);
    }

    if (s_state == RX_DONE && now_ms >= s_restart_at_ms) {
        esp_restart();
    }

    if (s_pending_verify && s_state == RX_IDLE &&
        now_ms >= s_verify_deadline_ms) {
        ESP_LOGE(TAG, "driver never answered - rolling back to the previous image");
        esp_ota_mark_app_invalid_rollback_and_reboot();
        // Only reached if there is no other bootable image.
        s_pending_verify = false;
    }
}

bool panel_ota_busy(void)
{
    return s_state != RX_IDLE;
}

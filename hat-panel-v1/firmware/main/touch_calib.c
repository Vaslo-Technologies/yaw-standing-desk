#include "touch_calib.h"

#include <stdlib.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "tcalib";

static const char *NVS_NS  = "panel";
static const char *NVS_KEY = "tcalib";

void touch_calib_apply(uint16_t *x, uint16_t *y,
                       const touch_calib_t *c,
                       uint16_t x_max, uint16_t y_max)
{
    uint16_t px = *x, py = *y;
    if (c->swap_xy) { uint16_t t = px; px = py; py = t; }
    if (c->mirror_x && x_max) {
        px = (px < x_max) ? (uint16_t)(x_max - 1 - px) : 0;
    }
    if (c->mirror_y && y_max) {
        py = (py < y_max) ? (uint16_t)(y_max - 1 - py) : 0;
    }
    *x = px;
    *y = py;
}

void touch_calib_compute(const uint16_t corners[4][2],
                         uint16_t lcd_w, uint16_t lcd_h,
                         touch_calib_t *out)
{
    (void)lcd_w;
    (void)lcd_h;

    // TL -> TR: motion across LCD's long axis. Dominant chip-axis change
    // tells us whether the chip's natural X/Y match the LCD (no swap)
    // or are rotated (swap).
    int dx_h = (int)corners[1][0] - (int)corners[0][0];
    int dy_h = (int)corners[1][1] - (int)corners[0][1];
    // TL -> BL: motion down LCD's short axis.
    int dx_v = (int)corners[3][0] - (int)corners[0][0];
    int dy_v = (int)corners[3][1] - (int)corners[0][1];

    bool swap = abs(dy_h) > abs(dx_h);
    int post_swap_dx = swap ? dy_h : dx_h;
    int post_swap_dy = swap ? dx_v : dy_v;

    out->swap_xy  = swap;
    out->mirror_x = (post_swap_dx < 0);
    out->mirror_y = (post_swap_dy < 0);

    ESP_LOGI(TAG, "raw corners TL=(%u,%u) TR=(%u,%u) BR=(%u,%u) BL=(%u,%u)",
             (unsigned)corners[0][0], (unsigned)corners[0][1],
             (unsigned)corners[1][0], (unsigned)corners[1][1],
             (unsigned)corners[2][0], (unsigned)corners[2][1],
             (unsigned)corners[3][0], (unsigned)corners[3][1]);
    ESP_LOGI(TAG, "deltas: dx_h=%d dy_h=%d dx_v=%d dy_v=%d", dx_h, dy_h, dx_v, dy_v);
    ESP_LOGI(TAG, "result: swap_xy=%d mirror_x=%d mirror_y=%d",
             (int)out->swap_xy, (int)out->mirror_x, (int)out->mirror_y);
}

bool touch_calib_load(touch_calib_t *out)
{
    if (!out) return false;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return false;
    size_t sz = sizeof(*out);
    esp_err_t err = nvs_get_blob(h, NVS_KEY, out, &sz);
    nvs_close(h);
    return err == ESP_OK && sz == sizeof(*out);
}

void touch_calib_save(const touch_calib_t *c)
{
    if (!c) return;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "nvs_open RW failed - calibration not persisted");
        return;
    }
    esp_err_t err = nvs_set_blob(h, NVS_KEY, c, sizeof(*c));
    if (err == ESP_OK) {
        nvs_commit(h);
        ESP_LOGI(TAG, "saved to NVS");
    } else {
        ESP_LOGW(TAG, "nvs_set_blob failed: %s", esp_err_to_name(err));
    }
    nvs_close(h);
}

void touch_calib_clear(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_erase_key(h, NVS_KEY);
    nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "cleared NVS entry");
}

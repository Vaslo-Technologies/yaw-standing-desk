// Minimal ILI9488 panel driver for esp_lcd, RGB565 over 8-bit i80.
//
// Modeled on IDF's components/esp_lcd/src/esp_lcd_panel_st7789.c.
// Only what we need to bring the panel up + draw pixels via LVGL.

#include <stdlib.h>
#include <string.h>
#include <sys/cdefs.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_lcd_panel_interface.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_commands.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"

#include "lcd_panel_ili9488.h"

static const char *TAG = "ili9488";

typedef struct {
    esp_lcd_panel_t base;
    esp_lcd_panel_io_handle_t io;
    int reset_gpio_num;
    bool reset_level;
    int x_gap;
    int y_gap;
    uint8_t fb_bits_per_pixel;
    uint8_t madctl_val;     // MX/MY/MV/BGR bits
    uint8_t colmod_val;     // pixel format
    bool invert_color;
} ili9488_panel_t;

static esp_err_t panel_ili9488_del(esp_lcd_panel_t *panel);
static esp_err_t panel_ili9488_reset(esp_lcd_panel_t *panel);
static esp_err_t panel_ili9488_init(esp_lcd_panel_t *panel);
static esp_err_t panel_ili9488_draw_bitmap(esp_lcd_panel_t *panel, int x_start, int y_start, int x_end, int y_end, const void *color_data);
static esp_err_t panel_ili9488_invert_color(esp_lcd_panel_t *panel, bool invert);
static esp_err_t panel_ili9488_mirror(esp_lcd_panel_t *panel, bool mirror_x, bool mirror_y);
static esp_err_t panel_ili9488_swap_xy(esp_lcd_panel_t *panel, bool swap);
static esp_err_t panel_ili9488_set_gap(esp_lcd_panel_t *panel, int x_gap, int y_gap);
static esp_err_t panel_ili9488_disp_on_off(esp_lcd_panel_t *panel, bool on);

esp_err_t esp_lcd_new_panel_ili9488(esp_lcd_panel_io_handle_t io,
                                    const ili9488_vendor_config_t *cfg,
                                    esp_lcd_panel_handle_t *ret_panel)
{
    ESP_RETURN_ON_FALSE(io && cfg && ret_panel, ESP_ERR_INVALID_ARG, TAG, "args");
    ESP_RETURN_ON_FALSE(cfg->bits_per_pixel == 16, ESP_ERR_INVALID_ARG, TAG,
                        "only 16bpp supported (RGB565)");

    ili9488_panel_t *p = calloc(1, sizeof(*p));
    ESP_RETURN_ON_FALSE(p, ESP_ERR_NO_MEM, TAG, "no mem");

    if (cfg->reset_gpio_num >= 0) {
        gpio_config_t io_conf = {
            .mode = GPIO_MODE_OUTPUT,
            .pin_bit_mask = 1ULL << cfg->reset_gpio_num,
        };
        ESP_ERROR_CHECK(gpio_config(&io_conf));
    }

    p->io = io;
    p->reset_gpio_num = cfg->reset_gpio_num;
    p->reset_level = 0;                 // active low
    p->fb_bits_per_pixel = cfg->bits_per_pixel;
    p->invert_color = cfg->invert_color;
    p->colmod_val = 0x55;               // RGB565

    // MADCTL: bit 3 = BGR (ILI9488 panels are typically wired BGR).
    p->madctl_val = (1 << 3);
    if (cfg->flags.mirror_x) p->madctl_val |= (1 << 6); // MX
    if (cfg->flags.mirror_y) p->madctl_val |= (1 << 7); // MY
    if (cfg->flags.swap_xy)  p->madctl_val |= (1 << 5); // MV

    p->base.del = panel_ili9488_del;
    p->base.reset = panel_ili9488_reset;
    p->base.init = panel_ili9488_init;
    p->base.draw_bitmap = panel_ili9488_draw_bitmap;
    p->base.invert_color = panel_ili9488_invert_color;
    p->base.mirror = panel_ili9488_mirror;
    p->base.swap_xy = panel_ili9488_swap_xy;
    p->base.set_gap = panel_ili9488_set_gap;
    p->base.disp_on_off = panel_ili9488_disp_on_off;

    *ret_panel = &p->base;
    return ESP_OK;
}

static esp_err_t panel_ili9488_del(esp_lcd_panel_t *panel)
{
    ili9488_panel_t *p = __containerof(panel, ili9488_panel_t, base);
    if (p->reset_gpio_num >= 0) gpio_reset_pin(p->reset_gpio_num);
    free(p);
    return ESP_OK;
}

static esp_err_t panel_ili9488_reset(esp_lcd_panel_t *panel)
{
    ili9488_panel_t *p = __containerof(panel, ili9488_panel_t, base);
    if (p->reset_gpio_num >= 0) {
        gpio_set_level(p->reset_gpio_num, p->reset_level);
        vTaskDelay(pdMS_TO_TICKS(10));
        gpio_set_level(p->reset_gpio_num, !p->reset_level);
        vTaskDelay(pdMS_TO_TICKS(120));
    } else {
        esp_lcd_panel_io_tx_param(p->io, LCD_CMD_SWRESET, NULL, 0);
        vTaskDelay(pdMS_TO_TICKS(120));
    }
    return ESP_OK;
}

// ILI9488 init sequence — vendor-recommended values from the
// AdaFruit/LovyanGFX reference set. Works for both SPI and 8080 modes
// because the registers being written are the chip-side analog/gamma
// settings, not the host-side interface mode.
typedef struct {
    uint8_t cmd;
    uint8_t data[16];
    uint8_t len;        // 0xFF = end of table, else number of data bytes
} ili_init_cmd_t;

static const ili_init_cmd_t s_init[] = {
    {0xE0, {0x00, 0x03, 0x09, 0x08, 0x16, 0x0A, 0x3F, 0x78,
            0x4C, 0x09, 0x0A, 0x08, 0x16, 0x1A, 0x0F}, 15},      // PGAMCTRL
    {0xE1, {0x00, 0x16, 0x19, 0x03, 0x0F, 0x05, 0x32, 0x45,
            0x46, 0x04, 0x0E, 0x0D, 0x35, 0x37, 0x0F}, 15},      // NGAMCTRL
    {0xC0, {0x17, 0x15}, 2},        // Power Control 1
    {0xC1, {0x41}, 1},              // Power Control 2
    {0xC5, {0x00, 0x12, 0x80}, 3},  // VCOM Control
    {0x36, {0x00 /* MADCTL overwritten later */}, 1},
    {0x3A, {0x55}, 1},              // COLMOD = 16bpp/RGB565
    {0xB0, {0x00}, 1},              // Interface Mode Control
    {0xB1, {0xA0}, 1},              // Frame rate control (60Hz)
    {0xB4, {0x02}, 1},              // Display Inversion Control
    {0xB6, {0x02, 0x02, 0x3B}, 3},  // Display Function Control
    {0xB7, {0xC6}, 1},              // Entry mode
    {0xF7, {0xA9, 0x51, 0x2C, 0x82}, 4}, // Adjust Control 3
    {0x11, {0}, 0x80},              // Sleep OUT, then delay
    {0x29, {0}, 0x80},              // Display ON, then delay
    {0x00, {0}, 0xFF},              // sentinel
};

static esp_err_t panel_ili9488_init(esp_lcd_panel_t *panel)
{
    ili9488_panel_t *p = __containerof(panel, ili9488_panel_t, base);

    for (const ili_init_cmd_t *e = s_init; e->len != 0xFF; e++) {
        uint8_t len = e->len & 0x1F;
        if (e->cmd == 0x36) {
            // patched MADCTL based on cfg
            ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(p->io, 0x36, &p->madctl_val, 1));
        } else {
            ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(p->io, e->cmd, e->data, len));
        }
        if (e->len & 0x80) vTaskDelay(pdMS_TO_TICKS(120));
    }

    if (p->invert_color) {
        ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(p->io, LCD_CMD_INVON, NULL, 0));
    }

    return ESP_OK;
}

static esp_err_t panel_ili9488_draw_bitmap(esp_lcd_panel_t *panel,
                                           int x_start, int y_start,
                                           int x_end, int y_end,
                                           const void *color_data)
{
    ili9488_panel_t *p = __containerof(panel, ili9488_panel_t, base);
    x_start += p->x_gap;  x_end += p->x_gap;
    y_start += p->y_gap;  y_end += p->y_gap;

    uint8_t ca[4] = { (x_start >> 8) & 0xFF, x_start & 0xFF,
                      ((x_end - 1) >> 8) & 0xFF, (x_end - 1) & 0xFF };
    uint8_t ra[4] = { (y_start >> 8) & 0xFF, y_start & 0xFF,
                      ((y_end - 1) >> 8) & 0xFF, (y_end - 1) & 0xFF };

    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(p->io, LCD_CMD_CASET, ca, 4));
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(p->io, LCD_CMD_RASET, ra, 4));

    size_t len = (x_end - x_start) * (y_end - y_start) * p->fb_bits_per_pixel / 8;
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_color(p->io, LCD_CMD_RAMWR, color_data, len));
    return ESP_OK;
}

static esp_err_t panel_ili9488_invert_color(esp_lcd_panel_t *panel, bool invert)
{
    ili9488_panel_t *p = __containerof(panel, ili9488_panel_t, base);
    return esp_lcd_panel_io_tx_param(p->io,
                                     invert ? LCD_CMD_INVON : LCD_CMD_INVOFF,
                                     NULL, 0);
}

static esp_err_t panel_ili9488_mirror(esp_lcd_panel_t *panel, bool mx, bool my)
{
    ili9488_panel_t *p = __containerof(panel, ili9488_panel_t, base);
    if (mx) p->madctl_val |= (1 << 6); else p->madctl_val &= ~(1 << 6);
    if (my) p->madctl_val |= (1 << 7); else p->madctl_val &= ~(1 << 7);
    return esp_lcd_panel_io_tx_param(p->io, 0x36, &p->madctl_val, 1);
}

static esp_err_t panel_ili9488_swap_xy(esp_lcd_panel_t *panel, bool swap)
{
    ili9488_panel_t *p = __containerof(panel, ili9488_panel_t, base);
    if (swap) p->madctl_val |= (1 << 5); else p->madctl_val &= ~(1 << 5);
    return esp_lcd_panel_io_tx_param(p->io, 0x36, &p->madctl_val, 1);
}

static esp_err_t panel_ili9488_set_gap(esp_lcd_panel_t *panel, int x, int y)
{
    ili9488_panel_t *p = __containerof(panel, ili9488_panel_t, base);
    p->x_gap = x;  p->y_gap = y;
    return ESP_OK;
}

static esp_err_t panel_ili9488_disp_on_off(esp_lcd_panel_t *panel, bool on)
{
    ili9488_panel_t *p = __containerof(panel, ili9488_panel_t, base);
    return esp_lcd_panel_io_tx_param(p->io,
                                     on ? LCD_CMD_DISPON : LCD_CMD_DISPOFF,
                                     NULL, 0);
}

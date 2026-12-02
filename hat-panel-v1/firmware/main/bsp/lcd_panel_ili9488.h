#pragma once

#include "esp_err.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int reset_gpio_num;             // -1 if not connected
    bool invert_color;              // ILI9488 INVON
    struct {
        unsigned int mirror_x: 1;
        unsigned int mirror_y: 1;
        unsigned int swap_xy: 1;
    } flags;
    uint8_t bits_per_pixel;         // 16 = RGB565 (COLMOD 0x55)
} ili9488_vendor_config_t;

esp_err_t esp_lcd_new_panel_ili9488(esp_lcd_panel_io_handle_t io,
                                    const ili9488_vendor_config_t *vendor_cfg,
                                    esp_lcd_panel_handle_t *ret_panel);

#ifdef __cplusplus
}
#endif

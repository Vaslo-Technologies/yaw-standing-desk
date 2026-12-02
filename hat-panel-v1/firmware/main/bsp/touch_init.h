#pragma once

#include "esp_err.h"
#include "esp_lcd_touch.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    TOUCH_CHIP_NONE = 0,
    TOUCH_CHIP_FT5X06,      // FT6236 and family (addr 0x38)
    TOUCH_CHIP_GT911,       // addr 0x5D / 0x14
} touch_chip_t;

esp_err_t touch_init(uint16_t h_res, uint16_t v_res,
                     bool swap_xy, bool mirror_x, bool mirror_y,
                     esp_lcd_touch_handle_t *out_tp,
                     touch_chip_t *out_chip);

#ifdef __cplusplus
}
#endif

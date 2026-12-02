// Touch bring-up. Probes I2C for FT6236 (0x38) and GT911 (0x5D, fallback
// 0x14). The first chip that ACKs gets its matching driver attached.

#include "touch_init.h"

#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_touch_ft5x06.h"
#include "esp_lcd_touch_gt911.h"

#include "pins.h"

static const char *TAG = "touch";

static i2c_master_bus_handle_t s_bus;

static esp_err_t probe_addr(uint8_t addr, bool *present)
{
    *present = (i2c_master_probe(s_bus, addr, 50) == ESP_OK);
    return ESP_OK;
}

esp_err_t touch_init(uint16_t h_res, uint16_t v_res,
                     bool swap_xy, bool mirror_x, bool mirror_y,
                     esp_lcd_touch_handle_t *out_tp,
                     touch_chip_t *out_chip)
{
    *out_tp = NULL;
    *out_chip = TOUCH_CHIP_NONE;

    i2c_master_bus_config_t bus_cfg = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = I2C_NUM_0,
        .scl_io_num = TOUCH_PIN_SCL,
        .sda_io_num = TOUCH_PIN_SDA,
        .glitch_ignore_cnt = 7,
        .flags = { .enable_internal_pullup = true },
    };
    esp_err_t err = i2c_new_master_bus(&bus_cfg, &s_bus);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2c bus init failed: %s", esp_err_to_name(err));
        return err;
    }

    bool ft_present = false, gt_5d = false, gt_14 = false;
    probe_addr(0x38, &ft_present);
    probe_addr(0x5D, &gt_5d);
    probe_addr(0x14, &gt_14);
    ESP_LOGI(TAG, "i2c probe - FT(0x38)=%d  GT(0x5D)=%d  GT(0x14)=%d",
             ft_present, gt_5d, gt_14);

    esp_lcd_panel_io_handle_t tp_io = NULL;
    esp_lcd_touch_config_t tp_cfg = {
        .x_max = h_res,
        .y_max = v_res,
        .rst_gpio_num = TOUCH_PIN_RST,
        .int_gpio_num = TOUCH_PIN_INT,
        .flags = {
            .swap_xy = swap_xy,
            .mirror_x = mirror_x,
            .mirror_y = mirror_y,
        },
    };

    if (ft_present) {
        esp_lcd_panel_io_i2c_config_t io_cfg = ESP_LCD_TOUCH_IO_I2C_FT5x06_CONFIG();
        ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(s_bus, &io_cfg, &tp_io),
                            TAG, "ft io");
        ESP_RETURN_ON_ERROR(esp_lcd_touch_new_i2c_ft5x06(tp_io, &tp_cfg, out_tp),
                            TAG, "ft new");
        *out_chip = TOUCH_CHIP_FT5X06;

        // esp_lcd_touch_ft5x06 leaves register 0xA4 (G_MODE) untouched,
        // so the chip stays in Polling Mode and the INT line barely
        // moves. Write Trigger Mode (0x01) directly over I2C so each
        // new touch report pulls INT low. Cheap clones ACK the write
        // but don't honor it (readback = 0x00) - harmless either way.
        i2c_master_dev_handle_t ft_dev = NULL;
        i2c_device_config_t ft_devcfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address  = 0x38,
            .scl_speed_hz    = TOUCH_I2C_HZ,
        };
        if (i2c_master_bus_add_device(s_bus, &ft_devcfg, &ft_dev) == ESP_OK) {
            uint8_t set_trigger[2] = { 0xA4, 0x01 };
            esp_err_t we = i2c_master_transmit(ft_dev, set_trigger,
                                               sizeof(set_trigger), 100);
            ESP_LOGI(TAG, "G_MODE=Trigger write: %s", esp_err_to_name(we));
            uint8_t reg = 0xA4, val = 0xFF;
            i2c_master_transmit_receive(ft_dev, &reg, 1, &val, 1, 100);
            ESP_LOGI(TAG, "G_MODE readback = 0x%02X", val);
            i2c_master_bus_rm_device(ft_dev);
        }

        if (TOUCH_PIN_INT >= 0) {
            gpio_set_pull_mode(TOUCH_PIN_INT, GPIO_PULLUP_ONLY);
            ESP_LOGI(TAG, "INT internal pull-up enabled");
        }
        ESP_LOGI(TAG, "touch = FT5x06/FT6236");
        return ESP_OK;
    }

    if (gt_5d || gt_14) {
        esp_lcd_panel_io_i2c_config_t io_cfg = ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG();
        if (!gt_5d && gt_14) io_cfg.dev_addr = 0x14;
        ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(s_bus, &io_cfg, &tp_io),
                            TAG, "gt io");
        ESP_RETURN_ON_ERROR(esp_lcd_touch_new_i2c_gt911(tp_io, &tp_cfg, out_tp),
                            TAG, "gt new");
        *out_chip = TOUCH_CHIP_GT911;
        if (TOUCH_PIN_INT >= 0) {
            gpio_set_pull_mode(TOUCH_PIN_INT, GPIO_PULLUP_ONLY);
            ESP_LOGI(TAG, "INT internal pull-up enabled");
        }
        ESP_LOGI(TAG, "touch = GT911 (addr 0x%02X)", (unsigned)io_cfg.dev_addr);
        return ESP_OK;
    }

    ESP_LOGW(TAG, "no known touch controller answered - no touch indev");
    return ESP_ERR_NOT_FOUND;
}

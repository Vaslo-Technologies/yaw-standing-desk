#include "scr_calib.h"

#include <stdio.h>

#include "esp_log.h"

#include "bsp/pins.h"

static const char *TAG = "scr_calib";

#define BOX_INSET    8
#define BOX_SIZE     56

static const lv_point_t s_box_pos[4] = {
    { BOX_INSET,                        BOX_INSET                        }, // 1 TL
    { LCD_H_RES - BOX_INSET - BOX_SIZE, BOX_INSET                        }, // 2 TR
    { LCD_H_RES - BOX_INSET - BOX_SIZE, LCD_V_RES - BOX_INSET - BOX_SIZE }, // 3 BR
    { BOX_INSET,                        LCD_V_RES - BOX_INSET - BOX_SIZE }, // 4 BL
};

static const char *s_box_text[4] = { "1", "2", "3", "4" };

static uint16_t s_collected[4][2];
static int s_step;
static bool s_active;
static scr_calib_done_cb s_cb;
static void *s_cb_user;
static lv_obj_t *s_box[4];
static lv_obj_t *s_title;
static lv_obj_t *s_hint;

static void style_box(int idx, bool active)
{
    lv_color_t bg = active ? lv_color_hex(0xDC2626) : lv_color_hex(0xE2E8F0);
    lv_color_t fg = active ? lv_color_hex(0xFFFFFF) : lv_color_hex(0x64748B);
    lv_obj_set_style_bg_color(s_box[idx], bg, 0);
    lv_obj_set_style_text_color(s_box[idx], fg, 0);
}

static void refresh_active_box(void)
{
    for (int i = 0; i < 4; i++) {
        style_box(i, i == s_step);
    }
    char buf[32];
    snprintf(buf, sizeof(buf), "Tap %d / 4", s_step + 1);
    lv_label_set_text(s_title, buf);
    lv_label_set_text(s_hint, "Tap the red number");
}

void scr_calib_feed_raw_press(uint16_t raw_x, uint16_t raw_y)
{
    if (!s_active || s_step >= 4) return;

    s_collected[s_step][0] = raw_x;
    s_collected[s_step][1] = raw_y;
    ESP_LOGI(TAG, "tap %d -> raw=(%u, %u)", s_step + 1,
             (unsigned)raw_x, (unsigned)raw_y);
    s_step++;

    if (s_step >= 4) {
        s_active = false;
        scr_calib_done_cb cb = s_cb;
        void *user = s_cb_user;
        s_cb = NULL;
        if (cb) cb(s_collected, user);
    } else {
        refresh_active_box();
    }
}

void scr_calib_show(scr_calib_done_cb cb, void *user)
{
    s_cb = cb;
    s_cb_user = user;
    s_step = 0;
    s_active = true;

    lv_obj_t *scr = lv_screen_active();
    lv_obj_clean(scr);

    lv_obj_set_style_bg_color(scr, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    s_title = lv_label_create(scr);
    lv_obj_align(s_title, LV_ALIGN_CENTER, 0, -16);
    lv_obj_set_style_text_color(s_title, lv_color_hex(0x101820), 0);

    s_hint = lv_label_create(scr);
    lv_obj_align(s_hint, LV_ALIGN_CENTER, 0, 16);
    lv_obj_set_style_text_color(s_hint, lv_color_hex(0x4A5563), 0);

    for (int i = 0; i < 4; i++) {
        s_box[i] = lv_obj_create(scr);
        lv_obj_remove_style_all(s_box[i]);
        lv_obj_set_size(s_box[i], BOX_SIZE, BOX_SIZE);
        lv_obj_set_pos(s_box[i], s_box_pos[i].x, s_box_pos[i].y);
        lv_obj_set_style_radius(s_box[i], 8, 0);
        lv_obj_set_style_bg_opa(s_box[i], LV_OPA_COVER, 0);
        lv_obj_set_style_text_align(s_box[i], LV_TEXT_ALIGN_CENTER, 0);

        lv_obj_t *lbl = lv_label_create(s_box[i]);
        lv_label_set_text(lbl, s_box_text[i]);
        lv_obj_center(lbl);
    }

    refresh_active_box();
    ESP_LOGI(TAG, "calibration screen shown - waiting for taps 1..4");
}

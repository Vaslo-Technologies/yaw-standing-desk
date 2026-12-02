#include "scr_ota.h"

#include "lvgl.h"

#include "display_power.h"
#include "hatbus_proto.h"

#define RESULT_SHOW_MS  4000

static lv_obj_t   *s_root;
static lv_obj_t   *s_title;
static lv_obj_t   *s_detail;
static lv_obj_t   *s_bar;
static lv_timer_t *s_hide_timer;

static void hide(void)
{
    if (s_hide_timer) {
        lv_timer_delete(s_hide_timer);
        s_hide_timer = NULL;
    }
    if (s_root) {
        lv_obj_delete(s_root);
        s_root = s_title = s_detail = s_bar = NULL;
    }
    display_power_set_hold(false);
}

static void hide_timer_cb(lv_timer_t *t)
{
    (void)t;
    s_hide_timer = NULL;        // one-shot: LVGL deletes it after this call
    hide();
}

static void ensure_built(void)
{
    if (s_root) return;

    s_root = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_root);
    lv_obj_set_size(s_root, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_root, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_root, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_CLICKABLE);      // swallow touches
    lv_obj_remove_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);

    s_title = lv_label_create(s_root);
    lv_obj_set_style_text_font(s_title, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(s_title, lv_color_white(), 0);
    lv_obj_align(s_title, LV_ALIGN_CENTER, 0, -56);

    s_bar = lv_bar_create(s_root);
    lv_obj_set_size(s_bar, 320, 12);
    lv_obj_align(s_bar, LV_ALIGN_CENTER, 0, 0);
    lv_bar_set_range(s_bar, 0, 100);

    s_detail = lv_label_create(s_root);
    lv_obj_set_style_text_font(s_detail, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_detail, lv_color_hex(0xB0B0B0), 0);
    lv_obj_align(s_detail, LV_ALIGN_CENTER, 0, 44);
}

void scr_ota_update(uint8_t device, uint8_t state, uint8_t pct)
{
    if (state == HATBUS_OTA_IDLE) {
        hide();
        return;
    }
    if (pct > 100) pct = 100;

    ensure_built();
    display_power_set_hold(true);       // an update is never left in the dark
    if (s_hide_timer) {
        lv_timer_delete(s_hide_timer);
        s_hide_timer = NULL;
    }

    const bool finished = (state == HATBUS_OTA_OK || state == HATBUS_OTA_FAILED ||
                           state == HATBUS_OTA_ROLLED_BACK);
    const char *what = (device == HATBUS_OTA_DEV_PANEL) ? "Updating panel"
                                                        : "Updating desk controller";
    const char *detail;
    switch (state) {
    case HATBUS_OTA_DOWNLOADING: detail = "Downloading";                   break;
    case HATBUS_OTA_VERIFYING:   detail = "Checking";                      break;
    case HATBUS_OTA_FLASHING:    detail = "Installing";                    break;
    case HATBUS_OTA_REBOOTING:   detail = "Restarting";                    break;
    case HATBUS_OTA_OK:          what = "Update installed";  detail = "";  break;
    case HATBUS_OTA_FAILED:      what = "Update failed";
                                 detail = "Nothing was changed";           break;
    case HATBUS_OTA_ROLLED_BACK: what = "Update failed";
                                 detail = "Previous version restored";     break;
    default:                     detail = "";                              break;
    }

    lv_label_set_text(s_title, what);
    if (finished || state == HATBUS_OTA_REBOOTING || state == HATBUS_OTA_VERIFYING) {
        lv_label_set_text(s_detail, detail);
    } else {
        lv_label_set_text_fmt(s_detail, "%s  %u %%", detail, (unsigned)pct);
    }
    if (finished) {
        lv_obj_add_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
        lv_bar_set_value(s_bar, pct, LV_ANIM_OFF);
    }
    // Labels are aligned once at creation; re-centre after a text change.
    lv_obj_align(s_title, LV_ALIGN_CENTER, 0, -56);
    lv_obj_align(s_detail, LV_ALIGN_CENTER, 0, 44);

    if (finished) {
        s_hide_timer = lv_timer_create(hide_timer_cb, RESULT_SHOW_MS, NULL);
        lv_timer_set_repeat_count(s_hide_timer, 1);
    }
}

#include "cmp_app_bar.h"

#include "../theme/theme.h"
#include "../navigation.h"

static void style_bar(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_SURFACE), 0);
    lv_obj_set_style_border_side(o, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_BORDER_SUBTLE), 0);
    lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
}

static void style_back(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_RAISED), LV_STATE_PRESSED);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_ACCENT_PRIMARY), LV_STATE_PRESSED);
}

static void style_title(lv_obj_t *o)
{
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
}

static void cb_back(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    nav_back();
}

lv_obj_t *cmp_app_bar_create(lv_obj_t *parent, const char *title)
{
    lv_obj_t *bar = lv_obj_create(parent);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, SCREEN_W, CMP_APP_BAR_H);
    lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    theme_attach_refresh(bar, style_bar);
    style_bar(bar);

    // Back target is wider than the bar is tall — easier to hit in the corner.
    lv_obj_t *back = lv_button_create(bar);
    lv_obj_remove_style_all(back);
    lv_obj_set_size(back, MIN_TOUCH_TARGET, CMP_APP_BAR_H);
    lv_obj_align(back, LV_ALIGN_LEFT_MID, 0, 0);
    theme_attach_refresh(back, style_back);
    style_back(back);
    lv_obj_t *icon = lv_label_create(back);
    lv_label_set_text(icon, LV_SYMBOL_LEFT);
    lv_obj_set_style_text_font(icon, theme_font(THEME_FONT_HEADING), 0);
    lv_obj_center(icon);
    lv_obj_add_event_cb(back, cb_back, LV_EVENT_CLICKED, NULL);

    lv_obj_t *lbl = lv_label_create(bar);
    lv_label_set_text(lbl, title);
    lv_obj_set_style_text_font(lbl, theme_font(THEME_FONT_TITLE), 0);
    lv_obj_align(lbl, LV_ALIGN_CENTER, 0, 0);
    theme_attach_refresh(lbl, style_title);
    style_title(lbl);

    return bar;
}

void cmp_app_bar_set_back(lv_obj_t *bar, lv_event_cb_t cb)
{
    lv_obj_t *back = bar ? lv_obj_get_child(bar, 0) : NULL;
    if (!back || !cb) return;
    lv_obj_remove_event_cb(back, cb_back);
    lv_obj_add_event_cb(back, cb, LV_EVENT_CLICKED, NULL);
}

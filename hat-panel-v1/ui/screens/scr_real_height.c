// Real height screen — see scr_real_height.h for the layout sketch.

#include "scr_real_height.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../theme/theme.h"
#include "../state/ui_state.h"
#include "../state/ui_events.h"
#include "../navigation.h"
#include "../components/cmp_app_bar.h"
#include "../components/cmp_numpad.h"

#define LEFT_RAIL_W        56
#define BODY_Y             CMP_APP_BAR_H
#define BODY_H             (SCREEN_H - CMP_APP_BAR_H)
#define PANE_X             (LEFT_RAIL_W + SPACE_MD)
#define PANE_W             (SCREEN_W - PANE_X - SPACE_MD)
#define BTN_H              52
#define BTN_Y              (SCREEN_H - SPACE_MD - BTN_H)

#define REAL_MIN_MM        300     // driver accepts 300..2000
#define REAL_MAX_MM        2000
#define MIN_MOVE_MM        200     // second point at least this far away
#define ACCEPT_TOL_MM      3       // reported height within this = accepted
#define ACCEPT_TIMEOUT_MS  2500
#define DONE_SHOW_MS       1500

typedef enum {
    STEP_FIRST = 0,     // enter point 1
    STEP_SECOND,        // move, enter point 2 or Finish
    STEP_DONE,          // "Scale corrected", then back
} step_t;

static step_t     s_step;
static uint16_t   s_point1_mm;       // measured value of point 1
static uint16_t   s_point1_desk_mm;  // desk height when point 1 was taken
static uint16_t   s_wait_mm;         // entered value awaiting the echo, 0 = none
static bool       s_rejected;        // last entry did not land

static lv_obj_t  *s_body;            // rebuilt per step
static lv_obj_t  *s_step_lbl;
static lv_obj_t  *s_height_lbl;
static lv_obj_t  *s_moved_lbl;
static lv_obj_t  *s_hint_lbl;
static lv_obj_t  *s_primary;
static lv_timer_t *s_timer;          // accept timeout, or done -> back

static void rebuild(void);
static void rebuild_async(void *unused) { (void)unused; rebuild(); }
static void back_async(void *unused)    { (void)unused; nav_back(); }

// ---------------------------------------------------------------------------
// Styles
// ---------------------------------------------------------------------------

static void style_screen(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_BASE), 0);
}

static void style_left_rail(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_SURFACE), 0);
    lv_obj_set_style_border_side(o, LV_BORDER_SIDE_RIGHT, 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_BORDER_SUBTLE), 0);
}

static void style_arrow_btn(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_RAISED), LV_STATE_PRESSED);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_ACCENT_PRIMARY), LV_STATE_PRESSED);
}

static void style_primary_btn(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_ACCENT_PRIMARY), 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_ACCENT_PRIMARY_PRESS), LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_RAISED), LV_STATE_DISABLED);
    lv_obj_set_style_radius(o, RADIUS_SM, 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_ON_ACCENT), 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_MUTED), LV_STATE_DISABLED);
}

static void style_secondary_btn(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_RAISED), 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BORDER_SUBTLE), LV_STATE_PRESSED);
    lv_obj_set_style_radius(o, RADIUS_SM, 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
}

static void style_text_primary(lv_obj_t *o)
{
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
}

static void style_text_secondary(lv_obj_t *o)
{
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_SECONDARY), 0);
}

static void style_text_success(lv_obj_t *o)
{
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_ACCENT_SUCCESS), 0);
}

static void style_text_danger(lv_obj_t *o)
{
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_ACCENT_DANGER), 0);
}

static void label_set(lv_obj_t *l, const char *txt)
{
    if (!l) return;
    const char *cur = lv_label_get_text(l);
    if (cur && strcmp(cur, txt) == 0) return;
    lv_label_set_text(l, txt);
}

static void fmt_len(char *buf, size_t n, int mm, bool sign)
{
    const ui_state_t *s = ui_state_get();
    char num[12];
    ui_units_format_value(num, sizeof(num), (uint16_t)abs(mm), s->units);
    snprintf(buf, n, "%s%s %s", sign ? (mm < 0 ? "-" : "+") : "", num,
             ui_units_suffix(s->units));
}

static uint8_t units_decimals(ui_units_t u)
{
    switch (u) {
        case UI_UNITS_CM: return 1;
        case UI_UNITS_IN: return 1;
        case UI_UNITS_FT: return 2;
        default:          return 0;
    }
}

// ---------------------------------------------------------------------------
// Live values
// ---------------------------------------------------------------------------

static int moved_mm(void)
{
    return (int)ui_state_get()->height_mm - (int)s_point1_desk_mm;
}

static void refresh_live(void)
{
    const ui_state_t *s = ui_state_get();
    char buf[32];
    if (s_height_lbl) {
        // Numerals face holds digits only; the unit is its own label.
        char num[12];
        ui_units_format_value(num, sizeof(num), s->height_mm, s->units);
        label_set(s_height_lbl, num);
    }
    if (s_moved_lbl) {
        char d[20];
        fmt_len(d, sizeof(d), moved_mm(), true);
        snprintf(buf, sizeof(buf), "Moved %s", d);
        label_set(s_moved_lbl, buf);
    }
    if (s_primary && s_step == STEP_SECOND) {
        const bool far = abs(moved_mm()) >= MIN_MOVE_MM;
        lv_obj_set_state(s_primary, LV_STATE_DISABLED, !far || s_wait_mm);
    }
}

// ---------------------------------------------------------------------------
// Entering a point and waiting for the driver
// ---------------------------------------------------------------------------

static void timer_stop(void)
{
    if (s_timer) lv_timer_delete(s_timer);
    s_timer = NULL;
}

static void accept_timeout(lv_timer_t *t)
{
    (void)t;
    s_timer = NULL;
    s_wait_mm = 0;
    s_rejected = true;     // driver refused (implausible value, desk moving)
    lv_async_call(rebuild_async, NULL);
}

static void done_back(lv_timer_t *t)
{
    (void)t;
    s_timer = NULL;
    nav_back();
}

static void on_value(int minor, void *user)
{
    (void)user;
    const ui_state_t *s = ui_state_get();
    const uint16_t mm = ui_units_from_minor(minor, s->units);
    s_wait_mm = mm;
    s_rejected = false;
    if (s_step == STEP_FIRST) s_point1_desk_mm = s->height_mm;
    // Arm the timeout first: the echo may arrive synchronously (simulator)
    // and check_accepted() then replaces this timer.
    timer_stop();
    s_timer = lv_timer_create(accept_timeout, ACCEPT_TIMEOUT_MS, NULL);
    lv_timer_set_repeat_count(s_timer, 1);
    lv_async_call(rebuild_async, NULL);
    ui_event_set_real_height(mm);
}

// The driver re-syncs heights after a point; landing on the entered value
// means it took it.
static void check_accepted(void)
{
    if (!s_wait_mm) return;
    const int d = (int)ui_state_get()->height_mm - (int)s_wait_mm;
    if (abs(d) > ACCEPT_TOL_MM) return;
    timer_stop();
    if (s_step == STEP_FIRST) {
        s_point1_mm = s_wait_mm;
        s_point1_desk_mm = ui_state_get()->height_mm;
        s_step = STEP_SECOND;
    } else {
        s_step = STEP_DONE;
        s_timer = lv_timer_create(done_back, DONE_SHOW_MS, NULL);
        lv_timer_set_repeat_count(s_timer, 1);
    }
    s_wait_mm = 0;
    lv_async_call(rebuild_async, NULL);
}

static void cb_enter(lv_event_t *e)
{
    (void)e;
    const ui_units_t u = ui_state_get()->units;
    cmp_numpad_show(s_step == STEP_FIRST ? "Measured height" : "Second height",
                    "Measure from the floor to the top of the desk.",
                    ui_units_suffix(u), units_decimals(u),
                    ui_units_to_minor(REAL_MIN_MM, u), ui_units_to_minor(REAL_MAX_MM, u),
                    -1, "Set", on_value, NULL);
}

static void cb_finish(lv_event_t *e)
{
    (void)e;
    lv_async_call(back_async, NULL);
}

static void cb_arrow(lv_event_t *e)
{
    const bool up = (bool)(uintptr_t)lv_event_get_user_data(e);
    const lv_event_code_t c = lv_event_get_code(e);
    bool pressed;
    if (c == LV_EVENT_PRESSED) pressed = true;
    else if (c == LV_EVENT_RELEASED || c == LV_EVENT_PRESS_LOST) pressed = false;
    else return;
    if (up) ui_event_button_up(pressed); else ui_event_button_down(pressed);
}

// ---------------------------------------------------------------------------
// Builders
// ---------------------------------------------------------------------------

static lv_obj_t *text(lv_obj_t *parent, const char *t, theme_font_id_t f,
                      void (*style)(lv_obj_t *))
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, t);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(l, PANE_W);
    lv_obj_set_style_text_font(l, theme_font(f), 0);
    theme_attach_refresh(l, style);
    style(l);
    return l;
}

static lv_obj_t *button(lv_obj_t *parent, const char *t, bool primary, int w,
                        lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, w, BTN_H);
    void (*style)(lv_obj_t *) = primary ? style_primary_btn : style_secondary_btn;
    theme_attach_refresh(b, style);
    style(b);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, t);
    lv_obj_set_style_text_font(l, theme_font(THEME_FONT_BODY), 0);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    return b;
}

// "Desk shows" + big live height (numerals face) with the unit next to it.
static void build_height(lv_obj_t *col, const char *caption)
{
    text(col, caption, THEME_FONT_LABEL, style_text_secondary);
    lv_obj_t *row = lv_obj_create(col);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, PANE_W, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(row, 6, 0);
    s_height_lbl = lv_label_create(row);
    lv_label_set_text(s_height_lbl, "");
    lv_obj_set_style_text_font(s_height_lbl, theme_font(THEME_FONT_NUM_LG), 0);
    theme_attach_refresh(s_height_lbl, style_text_primary);
    style_text_primary(s_height_lbl);
    lv_obj_t *u = lv_label_create(row);
    lv_label_set_text(u, ui_units_suffix(ui_state_get()->units));
    lv_obj_set_style_text_font(u, theme_font(THEME_FONT_LABEL), 0);
    lv_obj_set_style_pad_bottom(u, 4, 0);
    theme_attach_refresh(u, style_text_secondary);
    style_text_secondary(u);
}

static void rebuild(void)
{
    if (!s_body) return;
    lv_obj_clean(s_body);
    s_height_lbl = s_moved_lbl = s_hint_lbl = s_primary = NULL;
    char buf[64], len[20];

    label_set(s_step_lbl, s_step == STEP_FIRST ? "1 / 2" : "2 / 2");

    lv_obj_t *col = lv_obj_create(s_body);
    lv_obj_remove_style_all(col);
    lv_obj_set_size(col, PANE_W, BTN_Y - BODY_Y - 2 * SPACE_SM);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, SPACE_SM, 0);
    lv_obj_remove_flag(col, LV_OBJ_FLAG_SCROLLABLE);

    if (s_step == STEP_DONE) {
        lv_obj_t *ok = text(col, LV_SYMBOL_OK, THEME_FONT_TITLE, style_text_success);
        lv_obj_set_style_pad_top(ok, SPACE_LG, 0);
        text(col, "Scale corrected", THEME_FONT_HEADING, style_text_primary);
        refresh_live();
        return;
    }

    if (s_step == STEP_FIRST) {
        build_height(col, "Desk shows");
        text(col, "Measure from the floor to the desk top and enter it.",
             THEME_FONT_BODY, style_text_secondary);
    } else {
        fmt_len(len, sizeof(len), s_point1_mm, false);
        snprintf(buf, sizeof(buf), LV_SYMBOL_OK "  Point 1: %s", len);
        text(col, buf, THEME_FONT_BODY, style_text_success);
        fmt_len(len, sizeof(len), MIN_MOVE_MM, false);
        snprintf(buf, sizeof(buf), "Move the desk at least %s, then measure again.", len);
        text(col, buf, THEME_FONT_BODY, style_text_secondary);
        build_height(col, "Desk shows");
        s_moved_lbl = text(col, "", THEME_FONT_LABEL, style_text_secondary);
    }
    if (s_rejected) {
        s_hint_lbl = text(col, "Not accepted - check the value",
                          THEME_FONT_LABEL, style_text_danger);
    }

    // Footer: [Finish] [primary] on step 2, primary alone on step 1.
    const bool second = s_step == STEP_SECOND;
    const int prim_w = second ? 220 : 260;
    s_primary = button(s_body, s_wait_mm ? LV_SYMBOL_REFRESH
                               : second ? "Enter second height" : "Enter measured height",
                       true, prim_w, cb_enter);
    lv_obj_align(s_primary, LV_ALIGN_TOP_RIGHT, 0, BTN_Y - BODY_Y - SPACE_SM);
    if (s_wait_mm) lv_obj_add_state(s_primary, LV_STATE_DISABLED);
    if (second) {
        lv_obj_t *fin = button(s_body, "Finish", false, 120, cb_finish);
        lv_obj_align_to(fin, s_primary, LV_ALIGN_OUT_LEFT_MID, -SPACE_SM, 0);
    }
    refresh_live();
}

static void on_state_change(ui_state_field_t changed, void *user)
{
    (void)user;
    if (changed & UI_STATE_FIELD_CALIB && !ui_state_get()->calibrated) {
        // Heights mean nothing without calibration.
        lv_async_call(back_async, NULL);
        return;
    }
    if (changed & (UI_STATE_FIELD_HEIGHT | UI_STATE_FIELD_UNITS)) {
        refresh_live();
        check_accepted();
    }
}

static void on_scr_delete(lv_event_t *e)
{
    (void)e;
    ui_state_unsubscribe(on_state_change, NULL);
    cmp_numpad_dismiss();
    timer_stop();
    lv_async_call_cancel(rebuild_async, NULL);
    s_body = s_step_lbl = s_height_lbl = s_moved_lbl = s_hint_lbl = s_primary = NULL;
}

static void build_left_rail(lv_obj_t *parent)
{
    lv_obj_t *rail = lv_obj_create(parent);
    lv_obj_remove_style_all(rail);
    lv_obj_set_size(rail, LEFT_RAIL_W, BODY_H);
    lv_obj_align(rail, LV_ALIGN_TOP_LEFT, 0, BODY_Y);
    lv_obj_remove_flag(rail, LV_OBJ_FLAG_SCROLLABLE);
    theme_attach_refresh(rail, style_left_rail);
    style_left_rail(rail);
    for (int i = 0; i < 2; i++) {
        const bool up = i == 0;
        lv_obj_t *b = lv_button_create(rail);
        lv_obj_remove_style_all(b);
        lv_obj_set_size(b, LEFT_RAIL_W, BODY_H / 2);
        lv_obj_align(b, up ? LV_ALIGN_TOP_LEFT : LV_ALIGN_BOTTOM_LEFT, 0, 0);
        theme_attach_refresh(b, style_arrow_btn);
        style_arrow_btn(b);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, up ? LV_SYMBOL_UP : LV_SYMBOL_DOWN);
        lv_obj_set_style_text_font(l, theme_font(THEME_FONT_TITLE), 0);
        lv_obj_center(l);
        lv_obj_add_event_cb(b, cb_arrow, LV_EVENT_PRESSED,    (void *)(uintptr_t)up);
        lv_obj_add_event_cb(b, cb_arrow, LV_EVENT_RELEASED,   (void *)(uintptr_t)up);
        lv_obj_add_event_cb(b, cb_arrow, LV_EVENT_PRESS_LOST, (void *)(uintptr_t)up);
    }
}

void scr_real_height_create(lv_obj_t *parent)
{
    if (!parent) return;
    lv_obj_clean(parent);
    lv_obj_remove_flag(parent, LV_OBJ_FLAG_SCROLLABLE);
    theme_attach_refresh(parent, style_screen);
    style_screen(parent);
    lv_obj_add_event_cb(parent, on_scr_delete, LV_EVENT_DELETE, NULL);

    s_step = STEP_FIRST;
    s_wait_mm = 0;
    s_rejected = false;
    s_timer = NULL;

    lv_obj_t *bar = cmp_app_bar_create(parent, "Real height");
    s_step_lbl = lv_label_create(bar);
    lv_label_set_text(s_step_lbl, "");
    lv_obj_set_style_text_font(s_step_lbl, theme_font(THEME_FONT_LABEL), 0);
    lv_obj_align(s_step_lbl, LV_ALIGN_RIGHT_MID, -SPACE_MD, 0);
    theme_attach_refresh(s_step_lbl, style_text_secondary);
    style_text_secondary(s_step_lbl);

    build_left_rail(parent);

    s_body = lv_obj_create(parent);
    lv_obj_remove_style_all(s_body);
    lv_obj_set_size(s_body, PANE_W, BODY_H - SPACE_SM);
    lv_obj_align(s_body, LV_ALIGN_TOP_LEFT, PANE_X, BODY_Y + SPACE_SM);
    lv_obj_remove_flag(s_body, LV_OBJ_FLAG_SCROLLABLE);

    ui_state_subscribe(UI_STATE_FIELD_HEIGHT | UI_STATE_FIELD_UNITS | UI_STATE_FIELD_CALIB,
                       on_state_change, NULL);
    rebuild();
}

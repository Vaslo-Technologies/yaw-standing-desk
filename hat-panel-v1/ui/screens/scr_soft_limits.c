// Soft limits screen — see scr_soft_limits.h for the layout sketch.

#include "scr_soft_limits.h"

#include <stdio.h>
#include <string.h>

#include "../theme/theme.h"
#include "../state/ui_state.h"
#include "../state/ui_events.h"
#include "../navigation.h"
#include "../components/cmp_app_bar.h"
#include "../components/cmp_numpad.h"

// ---------------------------------------------------------------------------
// Geometry
// ---------------------------------------------------------------------------

#define LEFT_RAIL_W          56
#define BODY_Y               CMP_APP_BAR_H
#define BODY_H               (SCREEN_H - CMP_APP_BAR_H)
#define PANE_X               (LEFT_RAIL_W + 12)
#define PANE_W               (SCREEN_W - PANE_X - 12)
#define CARD_GAP             12
#define CARD_W               ((PANE_W - CARD_GAP) / 2)
#define CARD_H               200
#define CARD_Y               (BODY_Y + 10)
#define CARD_PAD             12
#define CARD_INNER_W         (CARD_W - 2 * CARD_PAD)
#define VALUE_H              48
#define PM_H                 48
#define USE_H                42
#define FOOT_H               48
#define FOOT_Y               (CARD_Y + CARD_H + 10)
#define SAVE_W               140
#define DIALOG_BTN_H         52

// The driver resets limits closer than 50 mm at boot, so never allow it.
#define SOFT_LIMITS_MIN_GAP  50
#define REJECT_FLASH_MS      400

// Hold-to-accelerate: steps (in minor units) after N repeats (~100 ms each).
#define ACCEL_SLOW_REPEATS   10    // first second: 1 minor unit per repeat
#define ACCEL_MID_REPEATS    25    // then 10 per repeat, then 50

// ---------------------------------------------------------------------------
// Module state
// ---------------------------------------------------------------------------

typedef struct {
    lv_obj_t *value_btn;   // tap -> numpad; flashes red on reject
    lv_obj_t *value_num;
    lv_obj_t *value_unit;
    lv_obj_t *minus;
    lv_obj_t *plus;
} limit_card_t;

static limit_card_t s_upper;
static limit_card_t s_lower;
static lv_obj_t *s_desk_now_lbl;
static lv_obj_t *s_travel_lbl;
static lv_obj_t *s_save_btn;
static lv_obj_t *s_save_lbl;
static lv_obj_t *s_dialog;          // leave-confirm or drive-past warning
static ui_limit_hit_t s_warn_direction = UI_LIMIT_HIT_NONE;
static int       s_repeat;          // repeats of the held -/+ button
static bool      s_leave_pending;

// Pending (unsaved) edits; nothing reaches the driver until Save.
static uint16_t s_pending_min;
static uint16_t s_pending_max;
static bool     s_dirty;

static void refresh_values(void);
static void refresh_save_btn(void);

// ---------------------------------------------------------------------------
// Styles (all through theme_color + theme_attach_refresh)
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

static void style_card(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_SURFACE), 0);
    lv_obj_set_style_radius(o, RADIUS_MD, 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_BORDER_SUBTLE), 0);
}

static void style_value_btn(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_RAISED), 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BORDER_SUBTLE), LV_STATE_PRESSED);
    lv_obj_set_style_radius(o, RADIUS_SM, 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_BORDER_SUBTLE), 0);
}

static void style_secondary_btn(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_RAISED), 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BORDER_SUBTLE), LV_STATE_PRESSED);
    lv_obj_set_style_radius(o, RADIUS_SM, 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_MUTED), LV_STATE_DISABLED);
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

static void style_danger_btn(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_ACCENT_DANGER), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_80, LV_STATE_PRESSED);
    lv_obj_set_style_radius(o, RADIUS_SM, 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_ON_ACCENT), 0);
}

static void style_text_primary(lv_obj_t *o)
{
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
}

static void style_text_secondary(lv_obj_t *o)
{
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_SECONDARY), 0);
}

static void label_set(lv_obj_t *l, const char *txt)
{
    if (!l) return;
    const char *cur = lv_label_get_text(l);
    if (cur && strcmp(cur, txt) == 0) return;
    lv_label_set_text(l, txt);
}

// ---------------------------------------------------------------------------
// Validation + apply
// ---------------------------------------------------------------------------

static uint16_t clamp_to_mech(int v)
{
    const ui_state_t *s = ui_state_get();
    if (v < (int)s->mech_min_mm) v = (int)s->mech_min_mm;
    if (v > (int)s->mech_max_mm) v = (int)s->mech_max_mm;
    return (uint16_t)v;
}

static bool limits_valid(uint16_t lo, uint16_t hi)
{
    return hi > lo && (hi - lo) >= SOFT_LIMITS_MIN_GAP;
}

static void reject_anim_done(lv_anim_t *a)
{
    lv_obj_t *box = (lv_obj_t *)a->var;
    if (box) style_value_btn(box);
}

static void flash_reject(lv_obj_t *box)
{
    if (!box) return;
    lv_obj_set_style_border_color(box, theme_color(THEME_COLOR_ACCENT_DANGER), 0);
    lv_obj_set_style_border_width(box, 2, 0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, box);
    lv_anim_set_duration(&a, REJECT_FLASH_MS);
    lv_anim_set_values(&a, 0, 1);
    lv_anim_set_completed_cb(&a, reject_anim_done);
    lv_anim_start(&a);
}

static void set_pending(bool upper, uint16_t mm)
{
    mm = clamp_to_mech(mm);
    const bool ok = upper ? limits_valid(s_pending_min, mm)
                          : limits_valid(mm, s_pending_max);
    if (!ok) { flash_reject(upper ? s_upper.value_btn : s_lower.value_btn); return; }
    if (upper) s_pending_max = mm; else s_pending_min = mm;
    const ui_state_t *s = ui_state_get();
    s_dirty = s_pending_min != s->soft_min_mm || s_pending_max != s->soft_max_mm;
    refresh_values();
    refresh_save_btn();
}

// ---------------------------------------------------------------------------
// Refresh
// ---------------------------------------------------------------------------

static void fmt_len(char *buf, size_t n, uint16_t mm)
{
    const ui_state_t *s = ui_state_get();
    char num[12];
    ui_units_format_value(num, sizeof(num), mm, s->units);
    snprintf(buf, n, "%s %s", num, ui_units_suffix(s->units));
}

static void refresh_card(limit_card_t *c, uint16_t mm, bool at_min, bool at_max)
{
    const ui_state_t *s = ui_state_get();
    char num[12];
    ui_units_format_value(num, sizeof(num), mm, s->units);
    label_set(c->value_num, num);
    label_set(c->value_unit, ui_units_suffix(s->units));
    // Ends of the reachable range: the button that cannot move goes muted.
    if (c->minus) lv_obj_set_state(c->minus, LV_STATE_DISABLED, at_min);
    if (c->plus)  lv_obj_set_state(c->plus,  LV_STATE_DISABLED, at_max);
}

static void refresh_values(void)
{
    const ui_state_t *s = ui_state_get();
    char buf[64], a[16], b[16];

    if (s_desk_now_lbl) {
        fmt_len(a, sizeof(a), s->height_mm);
        snprintf(buf, sizeof(buf), "Now %s", a);   // leaves room for the title
        label_set(s_desk_now_lbl, buf);
    }
    refresh_card(&s_upper, s_pending_max,
                 s_pending_max <= s_pending_min + SOFT_LIMITS_MIN_GAP,
                 s_pending_max >= s->mech_max_mm);
    refresh_card(&s_lower, s_pending_min,
                 s_pending_min <= s->mech_min_mm,
                 s_pending_min + SOFT_LIMITS_MIN_GAP >= s_pending_max);
    if (s_travel_lbl) {
        char num[12];
        ui_units_format_value(a, sizeof(a), s->mech_min_mm, s->units);
        ui_units_format_value(num, sizeof(num), s->mech_max_mm, s->units);
        snprintf(b, sizeof(b), "%s", num);
        snprintf(buf, sizeof(buf), "Desk travel %s - %s %s", a, b, ui_units_suffix(s->units));
        label_set(s_travel_lbl, buf);
    }
}

static void refresh_save_btn(void)
{
    if (s_save_btn) lv_obj_set_state(s_save_btn, LV_STATE_DISABLED, !s_dirty);
}

// ---------------------------------------------------------------------------
// Dialogs: drive past a limit (warning) and leave with unsaved changes
// ---------------------------------------------------------------------------

static void dialog_close(void)
{
    if (s_dialog) lv_obj_delete(s_dialog);
    s_dialog = NULL;
}

static void dialog_close_async(void *unused)
{
    (void)unused;
    dialog_close();
}

typedef enum { BTN_SECONDARY, BTN_PRIMARY, BTN_DANGER } btn_kind_t;

static lv_obj_t *dialog_button(lv_obj_t *row, const char *text, btn_kind_t kind,
                               lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(row);
    lv_obj_remove_style_all(b);
    lv_obj_set_height(b, DIALOG_BTN_H);
    lv_obj_set_flex_grow(b, 1);
    void (*style)(lv_obj_t *) = kind == BTN_PRIMARY ? style_primary_btn
                              : kind == BTN_DANGER  ? style_danger_btn
                                                    : style_secondary_btn;
    theme_attach_refresh(b, style);
    style(b);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, theme_font(THEME_FONT_BODY), 0);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    return b;
}

// Centred dialog: icon, title, 1-2 sentences, Cancel + primary on the right.
static void dialog_show(const char *icon, theme_color_id_t icon_col,
                        const char *title, const char *body,
                        const char *cancel_text, lv_event_cb_t on_cancel,
                        const char *ok_text, lv_event_cb_t on_ok, btn_kind_t ok_kind,
                        bool tap_outside_cancels)
{
    dialog_close();
    lv_obj_t *ov = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(ov);
    lv_obj_set_size(ov, SCREEN_W, SCREEN_H);
    lv_obj_set_style_bg_color(ov, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(ov, LV_OPA_60, 0);
    lv_obj_add_flag(ov, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(ov, LV_OBJ_FLAG_SCROLLABLE);
    if (tap_outside_cancels) lv_obj_add_event_cb(ov, on_cancel, LV_EVENT_CLICKED, NULL);
    s_dialog = ov;

    lv_obj_t *card = lv_obj_create(ov);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, 380, LV_SIZE_CONTENT);
    lv_obj_center(card);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);   // taps inside never cancel
    lv_obj_set_style_bg_color(card, theme_color(THEME_COLOR_BG_SURFACE), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, RADIUS_LG, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, theme_color(THEME_COLOR_BORDER_SUBTLE), 0);
    lv_obj_set_style_pad_all(card, SPACE_MD, 0);
    lv_obj_set_style_pad_row(card, SPACE_SM, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    if (icon) {
        lv_obj_t *i = lv_label_create(card);
        lv_label_set_text(i, icon);
        lv_obj_set_style_text_font(i, theme_font(THEME_FONT_TITLE), 0);
        lv_obj_set_style_text_color(i, theme_color(icon_col), 0);
    }
    lv_obj_t *t = lv_label_create(card);
    lv_label_set_text(t, title);
    lv_obj_set_style_text_font(t, theme_font(THEME_FONT_HEADING), 0);
    lv_obj_set_style_text_color(t, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
    if (body) {
        lv_obj_t *b = lv_label_create(card);
        lv_label_set_text(b, body);
        lv_label_set_long_mode(b, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(b, LV_PCT(100));
        lv_obj_set_style_text_align(b, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(b, theme_font(THEME_FONT_LABEL), 0);
        lv_obj_set_style_text_color(b, theme_color(THEME_COLOR_TEXT_SECONDARY), 0);
    }
    lv_obj_t *row = lv_obj_create(card);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), DIALOG_BTN_H);
    lv_obj_set_style_pad_top(row, 0, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, SPACE_SM, 0);
    dialog_button(row, cancel_text, BTN_SECONDARY, on_cancel);
    dialog_button(row, ok_text, ok_kind, on_ok);
}

static void on_warn_continue(lv_event_t *e)
{
    (void)e;
    ui_limit_hit_t which = s_warn_direction;
    lv_async_call(dialog_close_async, NULL);
    ui_state_publish_limits_hit(UI_LIMIT_HIT_NONE);
    // Permission is per direction: the other limit still asks the first time.
    ui_event_bypass_granted(which == UI_LIMIT_HIT_UPPER);
}

static void on_warn_cancel(lv_event_t *e)
{
    (void)e;
    lv_async_call(dialog_close_async, NULL);
    ui_state_publish_limits_hit(UI_LIMIT_HIT_NONE);
}

static void show_warning(ui_limit_hit_t which)
{
    s_warn_direction = which;
    const bool up = which == UI_LIMIT_HIT_UPPER;
    // A motion warning: tap outside does not dismiss it.
    dialog_show(LV_SYMBOL_WARNING, THEME_COLOR_ACCENT_WARNING,
                up ? "Drive past upper limit?" : "Drive past lower limit?",
                up ? "Holding up drives the desk past the upper limit, up to the top of its travel."
                   : "Holding down drives the desk past the lower limit, down to the bottom of its travel.",
                "Cancel", on_warn_cancel, "Continue", on_warn_continue, BTN_PRIMARY, false);
}

static void leave_async(void *unused)
{
    (void)unused;
    s_dirty = false;
    nav_back();
}

static void on_discard(lv_event_t *e)
{
    (void)e;
    lv_async_call(leave_async, NULL);
}

static void on_keep_editing(lv_event_t *e)
{
    (void)e;
    lv_async_call(dialog_close_async, NULL);
}

static void cb_back(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    if (!s_dirty) { lv_async_call(leave_async, NULL); return; }
    dialog_show(NULL, THEME_COLOR_TEXT_PRIMARY, "Discard changes?",
                "The new limits are not saved yet.",
                "Keep editing", on_keep_editing, "Discard", on_discard, BTN_DANGER, true);
}

// ---------------------------------------------------------------------------
// Observer + lifecycle
// ---------------------------------------------------------------------------

// Calibration vanished: every value here is meaningless now, so leave.
// Deferred - the observer must not tear its own tree down.
static void calib_lost_async(void *unused)
{
    (void)unused;
    if (!s_leave_pending) return;   // the user already left
    s_leave_pending = false;
    s_dirty = false;
    nav_back();
}

static void on_state_change(ui_state_field_t changed, void *user)
{
    (void)user;
    const ui_state_t *s = ui_state_get();
    if ((changed & UI_STATE_FIELD_CALIB) && !s->calibrated && !s_leave_pending) {
        s_leave_pending = true;
        lv_async_call(calib_lost_async, NULL);
        return;
    }
    if ((changed & UI_STATE_FIELD_LIMITS) && !s_dirty) {
        // Driver echo (after Save, a corrective echo, or a reset): adopt it
        // unless the user is in the middle of an edit.
        s_pending_min = s->soft_min_mm;
        s_pending_max = s->soft_max_mm;
    }
    if (changed & (UI_STATE_FIELD_HEIGHT | UI_STATE_FIELD_LIMITS | UI_STATE_FIELD_UNITS)) {
        refresh_values();
    }
    if ((changed & UI_STATE_FIELD_LIMITS_HIT) && s->limits_hit != UI_LIMIT_HIT_NONE
        && !s_dialog) {
        show_warning(s->limits_hit);
    }
}

static void on_scr_delete(lv_event_t *e)
{
    (void)e;
    ui_event_limits_config(false);   // motion clamps to soft limits again
    ui_state_unsubscribe(on_state_change, NULL);
    cmp_numpad_dismiss();
    if (s_dialog) {
        // The overlay lives on the screen layer, not in this tree.
        lv_obj_delete(s_dialog);
        s_dialog = NULL;
    }
    s_upper = (limit_card_t){0};
    s_lower = (limit_card_t){0};
    s_desk_now_lbl = s_travel_lbl = s_save_btn = s_save_lbl = NULL;
    s_leave_pending = false;
    s_dirty = false;
}

// ---------------------------------------------------------------------------
// Callbacks
// ---------------------------------------------------------------------------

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

// -/+ : a tap moves one minor unit, holding speeds up (replaces the old
// 1 / 10 step toggle). user_data: bit0 = plus, bit1 = upper card.
static void cb_step(lv_event_t *e)
{
    const uintptr_t ud = (uintptr_t)lv_event_get_user_data(e);
    const bool plus = ud & 1, upper = ud & 2;
    const lv_event_code_t c = lv_event_get_code(e);
    int step;
    if (c == LV_EVENT_PRESSED) { s_repeat = 0; return; }
    if (c == LV_EVENT_SHORT_CLICKED || c == LV_EVENT_LONG_PRESSED) step = 1;
    else if (c == LV_EVENT_LONG_PRESSED_REPEAT) {
        s_repeat++;
        step = s_repeat < ACCEL_SLOW_REPEATS ? 1 : s_repeat < ACCEL_MID_REPEATS ? 10 : 50;
    } else return;

    const ui_state_t *s = ui_state_get();
    const uint16_t cur = upper ? s_pending_max : s_pending_min;
    int minor = ui_units_to_minor(cur, s->units) + (plus ? step : -step);
    uint16_t mm = ui_units_from_minor(minor < 0 ? 0 : minor, s->units);
    // While held, stop at the edge of the valid range instead of flashing.
    if (upper) {
        if (mm < s_pending_min + SOFT_LIMITS_MIN_GAP) mm = s_pending_min + SOFT_LIMITS_MIN_GAP;
    } else {
        if (mm + SOFT_LIMITS_MIN_GAP > s_pending_max) mm = s_pending_max - SOFT_LIMITS_MIN_GAP;
    }
    mm = clamp_to_mech(mm);
    if (mm == cur) return;
    set_pending(upper, mm);
}

static void cb_use_current(lv_event_t *e)
{
    const bool upper = (bool)(uintptr_t)lv_event_get_user_data(e);
    set_pending(upper, ui_state_get()->height_mm);
}

static void on_numpad_done(int value, void *user)
{
    const bool upper = (bool)(uintptr_t)user;
    set_pending(upper, ui_units_from_minor(value, ui_state_get()->units));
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

static void cb_value(lv_event_t *e)
{
    const bool upper = (bool)(uintptr_t)lv_event_get_user_data(e);
    const ui_state_t *s = ui_state_get();
    const ui_units_t u = s->units;
    // The valid range already respects the other limit and the gap.
    const int lo = upper ? s_pending_min + SOFT_LIMITS_MIN_GAP : s->mech_min_mm;
    const int hi = upper ? s->mech_max_mm : s_pending_max - SOFT_LIMITS_MIN_GAP;
    cmp_numpad_show(upper ? "Upper limit" : "Lower limit",
                    upper ? "The desk never drives above this height."
                          : "The desk never drives below this height.",
                    ui_units_suffix(u), units_decimals(u),
                    ui_units_to_minor((uint16_t)lo, u), ui_units_to_minor((uint16_t)hi, u),
                    -1, "Set", on_numpad_done, (void *)(uintptr_t)upper);
}

static void cb_save(lv_event_t *e)
{
    (void)e;
    if (!s_dirty || !limits_valid(s_pending_min, s_pending_max)) return;
    ui_event_set_limits(s_pending_min, s_pending_max);
    // The driver's EVT_LIMITS echo is adopted by the observer.
    s_dirty = false;
    refresh_save_btn();
}

// ---------------------------------------------------------------------------
// Builders
// ---------------------------------------------------------------------------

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

static lv_obj_t *make_btn(lv_obj_t *parent, int w, int h, const char *text,
                          lv_font_t const *font)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, w, h);
    theme_attach_refresh(b, style_secondary_btn);
    style_secondary_btn(b);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_center(l);
    return b;
}

//   ┌ Upper ─────────────┐
//   │ [   1270 mm     ]  │  value: tap -> numpad
//   │ [  -  ]  [  +  ]   │  hold accelerates
//   │ [  Use current  ]  │
//   └────────────────────┘
static void build_card(lv_obj_t *parent, int x, bool upper, limit_card_t *c)
{
    lv_obj_t *card = lv_obj_create(parent);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, CARD_W, CARD_H);
    lv_obj_set_pos(card, x, CARD_Y);
    lv_obj_set_style_pad_all(card, CARD_PAD, 0);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    theme_attach_refresh(card, style_card);
    style_card(card);

    lv_obj_t *cap = lv_label_create(card);
    lv_label_set_text(cap, upper ? "Upper" : "Lower");
    lv_obj_set_style_text_font(cap, theme_font(THEME_FONT_LABEL), 0);
    lv_obj_align(cap, LV_ALIGN_TOP_LEFT, 0, 0);
    theme_attach_refresh(cap, style_text_secondary);
    style_text_secondary(cap);

    // Value field: number in the numerals face, unit smaller next to it.
    c->value_btn = lv_button_create(card);
    lv_obj_remove_style_all(c->value_btn);
    lv_obj_set_size(c->value_btn, CARD_INNER_W, VALUE_H);
    lv_obj_align(c->value_btn, LV_ALIGN_TOP_LEFT, 0, 22);
    lv_obj_set_flex_flow(c->value_btn, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(c->value_btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(c->value_btn, 6, 0);
    lv_obj_set_style_pad_bottom(c->value_btn, 9, 0);
    lv_obj_add_event_cb(c->value_btn, cb_value, LV_EVENT_CLICKED, (void *)(uintptr_t)upper);
    theme_attach_refresh(c->value_btn, style_value_btn);
    style_value_btn(c->value_btn);
    c->value_num = lv_label_create(c->value_btn);
    lv_label_set_text(c->value_num, "");
    lv_obj_set_style_text_font(c->value_num, theme_font(THEME_FONT_NUM_LG), 0);
    theme_attach_refresh(c->value_num, style_text_primary);
    style_text_primary(c->value_num);
    c->value_unit = lv_label_create(c->value_btn);
    lv_label_set_text(c->value_unit, "");
    lv_obj_set_style_text_font(c->value_unit, theme_font(THEME_FONT_LABEL), 0);
    lv_obj_set_style_pad_bottom(c->value_unit, 2, 0);
    theme_attach_refresh(c->value_unit, style_text_secondary);
    style_text_secondary(c->value_unit);

    const int pm_w = (CARD_INNER_W - SPACE_SM) / 2;
    const int pm_y = 22 + VALUE_H + SPACE_SM;
    c->minus = make_btn(card, pm_w, PM_H, LV_SYMBOL_MINUS, theme_font(THEME_FONT_HEADING));
    lv_obj_align(c->minus, LV_ALIGN_TOP_LEFT, 0, pm_y);
    c->plus = make_btn(card, pm_w, PM_H, LV_SYMBOL_PLUS, theme_font(THEME_FONT_HEADING));
    lv_obj_align(c->plus, LV_ALIGN_TOP_RIGHT, 0, pm_y);
    const lv_event_code_t codes[] = { LV_EVENT_PRESSED, LV_EVENT_SHORT_CLICKED,
                                      LV_EVENT_LONG_PRESSED, LV_EVENT_LONG_PRESSED_REPEAT };
    for (size_t i = 0; i < sizeof(codes) / sizeof(codes[0]); i++) {
        lv_obj_add_event_cb(c->minus, cb_step, codes[i], (void *)(uintptr_t)(upper ? 2 : 0));
        lv_obj_add_event_cb(c->plus,  cb_step, codes[i], (void *)(uintptr_t)(upper ? 3 : 1));
    }
    lv_obj_set_ext_click_area(c->minus, 4);
    lv_obj_set_ext_click_area(c->plus, 4);

    lv_obj_t *use = make_btn(card, CARD_INNER_W, USE_H, "Use current",
                             theme_font(THEME_FONT_BODY));
    lv_obj_align(use, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_set_ext_click_area(use, 8);
    lv_obj_add_event_cb(use, cb_use_current, LV_EVENT_CLICKED, (void *)(uintptr_t)upper);
}

void scr_soft_limits_create(lv_obj_t *parent)
{
    if (!parent) return;
    lv_obj_clean(parent);
    lv_obj_remove_flag(parent, LV_OBJ_FLAG_SCROLLABLE);
    theme_attach_refresh(parent, style_screen);
    style_screen(parent);
    lv_obj_add_event_cb(parent, on_scr_delete, LV_EVENT_DELETE, NULL);

    const ui_state_t *s = ui_state_get();
    s_pending_min = s->soft_min_mm;
    s_pending_max = s->soft_max_mm;
    s_dirty = false;

    lv_obj_t *bar = cmp_app_bar_create(parent, "Soft limits");
    cmp_app_bar_set_back(bar, cb_back);
    s_desk_now_lbl = lv_label_create(bar);
    lv_label_set_text(s_desk_now_lbl, "");
    lv_obj_set_style_text_font(s_desk_now_lbl, theme_font(THEME_FONT_LABEL), 0);
    lv_obj_align(s_desk_now_lbl, LV_ALIGN_RIGHT_MID, -SPACE_MD, 0);
    theme_attach_refresh(s_desk_now_lbl, style_text_secondary);
    style_text_secondary(s_desk_now_lbl);

    build_left_rail(parent);
    build_card(parent, PANE_X, true, &s_upper);
    build_card(parent, PANE_X + CARD_W + CARD_GAP, false, &s_lower);

    s_travel_lbl = lv_label_create(parent);
    lv_label_set_text(s_travel_lbl, "");
    lv_obj_set_style_text_font(s_travel_lbl, theme_font(THEME_FONT_LABEL), 0);
    lv_obj_align(s_travel_lbl, LV_ALIGN_TOP_LEFT, PANE_X, FOOT_Y + (FOOT_H - 16) / 2);
    theme_attach_refresh(s_travel_lbl, style_text_secondary);
    style_text_secondary(s_travel_lbl);

    s_save_btn = lv_button_create(parent);
    lv_obj_remove_style_all(s_save_btn);
    lv_obj_set_size(s_save_btn, SAVE_W, FOOT_H);
    lv_obj_align(s_save_btn, LV_ALIGN_TOP_RIGHT, -12, FOOT_Y);
    lv_obj_set_ext_click_area(s_save_btn, 6);
    theme_attach_refresh(s_save_btn, style_primary_btn);
    style_primary_btn(s_save_btn);
    s_save_lbl = lv_label_create(s_save_btn);
    lv_label_set_text(s_save_lbl, "Save");
    lv_obj_set_style_text_font(s_save_lbl, theme_font(THEME_FONT_BODY), 0);
    lv_obj_center(s_save_lbl);
    lv_obj_add_event_cb(s_save_btn, cb_save, LV_EVENT_CLICKED, NULL);

    ui_state_subscribe(UI_STATE_FIELD_HEIGHT | UI_STATE_FIELD_LIMITS
                     | UI_STATE_FIELD_UNITS | UI_STATE_FIELD_LIMITS_HIT
                     | UI_STATE_FIELD_CALIB,
                       on_state_change, NULL);
    refresh_values();
    refresh_save_btn();

    // Config mode: motion still clamps to the soft limits, but the driver
    // raises limits_hit when a drive gets stuck there (-> warning dialog).
    ui_event_limits_config(true);
}

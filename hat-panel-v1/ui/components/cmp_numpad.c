#include "cmp_numpad.h"

#include <stdio.h>
#include <string.h>

#include "../theme/theme.h"
#include "../theme/theme_tokens.h"

#define NP_BAR_H        44
#define NP_LEFT_X       SPACE_MD
#define NP_LEFT_W       200
#define NP_PAD_X        232
#define NP_PAD_Y        (NP_BAR_H + SPACE_SM)
#define NP_PAD_W        (SCREEN_W - NP_PAD_X - SPACE_SM)
#define NP_PAD_H        (SCREEN_H - NP_PAD_Y - SPACE_SM)
#define NP_KEY_GAP      6
#define NP_OK_H         MIN_TOUCH_TARGET
#define NP_INT_DIGITS   4

#define KEY_DOT         9
#define KEY_BACKSPACE   11

static const char *const s_map[] = {
    "1", "2", "3", "\n",
    "4", "5", "6", "\n",
    "7", "8", "9", "\n",
    ".", "0", LV_SYMBOL_BACKSPACE, "",
};

static lv_obj_t *s_ov, *s_bar, *s_title, *s_close, *s_value, *s_unit;
static lv_obj_t *s_line, *s_hint, *s_msg, *s_pad, *s_ok, *s_ok_lbl;

static char    s_buf[12];
static uint8_t s_dec;
static int     s_min, s_max;
static bool    s_error;
static char    s_unit_txt[8];
static cmp_numpad_done_cb s_cb;
static void   *s_user;

static void format_minor(char *out, size_t n, int v)
{
    if (s_dec == 0) { snprintf(out, n, "%d", v); return; }
    int div = (s_dec == 1) ? 10 : 100;
    snprintf(out, n, s_dec == 1 ? "%d.%01d" : "%d.%02d", v / div, v % div);
}

// "29.5" -> 295 with decimals = 1. Missing fraction digits count as zeros.
static int parse_minor(void)
{
    int whole = 0, frac = 0, frac_digits = 0;
    bool dot = false;
    for (const char *c = s_buf; *c; c++) {
        if (*c == '.') { dot = true; continue; }
        if (!dot) whole = whole * 10 + (*c - '0');
        else    { frac = frac * 10 + (*c - '0'); frac_digits++; }
    }
    for (; frac_digits < s_dec; frac_digits++) frac *= 10;
    int scale = s_dec == 0 ? 1 : (s_dec == 1 ? 10 : 100);
    return whole * scale + frac;
}

static void refresh_value(void)
{
    if (!s_value) return;
    lv_label_set_text(s_value, s_buf[0] ? s_buf : "-");
    theme_color_id_t c = s_error  ? THEME_COLOR_ACCENT_DANGER
                       : s_buf[0] ? THEME_COLOR_TEXT_PRIMARY
                                  : THEME_COLOR_TEXT_MUTED;
    lv_obj_set_style_text_color(s_value, theme_color(c), 0);
    lv_obj_set_style_bg_color(s_line, theme_color(s_error ? THEME_COLOR_ACCENT_DANGER
                                                          : THEME_COLOR_ACCENT_PRIMARY), 0);

    char lo[12], hi[12], msg[72];
    format_minor(lo, sizeof(lo), s_min);
    format_minor(hi, sizeof(hi), s_max);
    if (s_error && parse_minor() < s_min)
        snprintf(msg, sizeof(msg), "Too low - min %s %s", lo, s_unit_txt);
    else if (s_error)
        snprintf(msg, sizeof(msg), "Too high - max %s %s", hi, s_unit_txt);
    else
        snprintf(msg, sizeof(msg), "Allowed %s - %s %s", lo, hi, s_unit_txt);
    lv_label_set_text(s_msg, msg);
    lv_obj_set_style_text_color(s_msg, theme_color(s_error ? THEME_COLOR_ACCENT_DANGER
                                                           : THEME_COLOR_TEXT_MUTED), 0);

    if (s_buf[0]) lv_obj_remove_state(s_ok, LV_STATE_DISABLED);
    else          lv_obj_add_state(s_ok, LV_STATE_DISABLED);
}

static void style_all(lv_obj_t *unused)
{
    (void)unused;
    if (!s_ov) return;
    lv_obj_set_style_bg_color(s_ov, theme_color(THEME_COLOR_BG_BASE), 0);
    lv_obj_set_style_bg_color(s_bar, theme_color(THEME_COLOR_BG_SURFACE), 0);
    lv_obj_set_style_border_color(s_bar, theme_color(THEME_COLOR_BORDER_SUBTLE), 0);
    lv_obj_set_style_text_color(s_title, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
    lv_obj_set_style_text_color(s_close, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
    lv_obj_set_style_bg_color(s_close, theme_color(THEME_COLOR_BG_RAISED), LV_STATE_PRESSED);
    lv_obj_set_style_text_color(s_unit, theme_color(THEME_COLOR_TEXT_SECONDARY), 0);
    lv_obj_set_style_text_color(s_hint, theme_color(THEME_COLOR_TEXT_SECONDARY), 0);

    lv_obj_t *p = s_pad;
    lv_obj_set_style_bg_color(p, theme_color(THEME_COLOR_BG_SURFACE), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(p, theme_color(THEME_COLOR_BG_RAISED),
                              LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_border_color(p, theme_color(THEME_COLOR_BORDER_SUBTLE), LV_PART_ITEMS);
    lv_obj_set_style_text_color(p, theme_color(THEME_COLOR_TEXT_PRIMARY), LV_PART_ITEMS);

    lv_obj_set_style_bg_color(s_ok, theme_color(THEME_COLOR_ACCENT_PRIMARY), 0);
    lv_obj_set_style_bg_color(s_ok, theme_color(THEME_COLOR_ACCENT_PRIMARY_PRESS), LV_STATE_PRESSED);
    lv_obj_set_style_text_color(s_ok_lbl, theme_color(THEME_COLOR_TEXT_ON_ACCENT), 0);
    lv_obj_set_style_bg_color(s_ok, theme_color(THEME_COLOR_BG_RAISED), LV_STATE_DISABLED);
    lv_obj_set_style_text_color(s_ok_lbl, theme_color(THEME_COLOR_TEXT_MUTED), LV_STATE_DISABLED);
    refresh_value();
}

static void on_deleted(lv_event_t *e)
{
    (void)e;
    s_ov = s_bar = s_title = s_close = s_value = s_unit = NULL;
    s_line = s_hint = s_msg = s_pad = s_ok = s_ok_lbl = NULL;
    s_cb = NULL;
    s_user = NULL;
}

static void destroy_async(void *u)
{
    (void)u;
    if (s_ov) lv_obj_delete(s_ov);
}

static void cb_close(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    lv_async_call(destroy_async, NULL);
}

static void cb_ok(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    if (!s_buf[0]) return;
    int v = parse_minor();
    if (v < s_min || v > s_max) {
        s_error = true;
        refresh_value();
        return;
    }
    cmp_numpad_done_cb cb = s_cb;
    void *user = s_user;
    lv_async_call(destroy_async, NULL);
    if (cb) cb(v, user);
}

static void cb_pad(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) return;
    uint32_t id = lv_buttonmatrix_get_selected_button(s_pad);
    if (id == LV_BUTTONMATRIX_BUTTON_NONE) return;
    size_t n = strlen(s_buf);
    const char *dot = strchr(s_buf, '.');
    s_error = false;

    if (id == KEY_BACKSPACE) {
        if (n) s_buf[n - 1] = '\0';
    } else if (id == KEY_DOT) {
        if (s_dec && !dot && n + 2 < sizeof(s_buf)) {
            if (!n) strcpy(s_buf, "0.");
            else    strcat(s_buf, ".");
        }
    } else {
        const char *t = lv_buttonmatrix_get_button_text(s_pad, id);
        bool ok;
        if (dot) ok = (size_t)(s_buf + n - dot - 1) < s_dec;   // fraction digits
        else     ok = n < NP_INT_DIGITS && !(n == 1 && s_buf[0] == '0');
        if (n == 0 && t[0] == '0' && !s_dec) ok = false;      // no leading zero
        if (ok) { s_buf[n] = t[0]; s_buf[n + 1] = '\0'; }
    }
    refresh_value();
}

static lv_obj_t *plain(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    return o;
}

bool cmp_numpad_is_open(void) { return s_ov != NULL; }

void cmp_numpad_dismiss(void)
{
    if (s_ov) lv_obj_delete(s_ov);
}

void cmp_numpad_show(const char *title, const char *hint, const char *unit,
                     uint8_t decimals, int min, int max, int initial,
                     const char *ok_text,
                     cmp_numpad_done_cb on_done, void *user)
{
    cmp_numpad_dismiss();
    s_dec = decimals > 2 ? 2 : decimals;
    s_min = min;
    s_max = max;
    s_cb = on_done;
    s_user = user;
    s_error = false;
    snprintf(s_unit_txt, sizeof(s_unit_txt), "%s", unit ? unit : "");
    if (initial >= 0) format_minor(s_buf, sizeof(s_buf), initial);
    else              s_buf[0] = '\0';

    s_ov = plain(lv_screen_active());
    lv_obj_add_flag(s_ov, LV_OBJ_FLAG_CLICKABLE);   // swallow taps meant for the screen below
    lv_obj_set_size(s_ov, SCREEN_W, SCREEN_H);
    lv_obj_set_style_bg_opa(s_ov, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(s_ov, on_deleted, LV_EVENT_DELETE, NULL);

    s_bar = plain(s_ov);
    lv_obj_set_size(s_bar, SCREEN_W, NP_BAR_H);
    lv_obj_set_style_bg_opa(s_bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(s_bar, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(s_bar, 1, 0);

    s_close = lv_button_create(s_bar);
    lv_obj_remove_style_all(s_close);
    lv_obj_set_size(s_close, MIN_TOUCH_TARGET, NP_BAR_H);
    lv_obj_set_style_bg_opa(s_close, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_t *x = lv_label_create(s_close);
    lv_label_set_text(x, LV_SYMBOL_CLOSE);
    lv_obj_set_style_text_font(x, theme_font(THEME_FONT_HEADING), 0);
    lv_obj_center(x);
    lv_obj_add_event_cb(s_close, cb_close, LV_EVENT_CLICKED, NULL);

    s_title = lv_label_create(s_bar);
    lv_label_set_text(s_title, title ? title : "");
    lv_obj_set_style_text_font(s_title, theme_font(THEME_FONT_TITLE), 0);
    lv_obj_center(s_title);

    // Left column: value + unit, underline, range / error, explanation.
    lv_obj_t *col = plain(s_ov);
    lv_obj_set_pos(col, NP_LEFT_X, NP_PAD_Y + SPACE_XS);
    lv_obj_set_size(col, NP_LEFT_W, NP_PAD_H - NP_OK_H - SPACE_SM);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, SPACE_SM, 0);

    lv_obj_t *vrow = plain(col);
    lv_obj_set_size(vrow, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(vrow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(vrow, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(vrow, SPACE_SM, 0);
    s_value = lv_label_create(vrow);
    lv_obj_set_style_text_font(s_value, theme_font(THEME_FONT_DISPLAY), 0);
    s_unit = lv_label_create(vrow);
    lv_label_set_text(s_unit, s_unit_txt);
    lv_obj_set_style_text_font(s_unit, theme_font(THEME_FONT_HEADING), 0);
    lv_obj_set_style_pad_bottom(s_unit, 8, 0);

    s_line = plain(col);
    lv_obj_set_size(s_line, LV_PCT(100), 2);
    lv_obj_set_style_bg_opa(s_line, LV_OPA_COVER, 0);

    s_msg = lv_label_create(col);
    lv_obj_set_width(s_msg, LV_PCT(100));
    lv_label_set_long_mode(s_msg, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_msg, theme_font(THEME_FONT_LABEL), 0);

    s_hint = lv_label_create(col);
    lv_label_set_text(s_hint, hint ? hint : "");
    lv_obj_set_width(s_hint, LV_PCT(100));
    lv_label_set_long_mode(s_hint, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_hint, theme_font(THEME_FONT_LABEL), 0);
    lv_obj_set_style_pad_top(s_hint, SPACE_XS, 0);

    // Primary action under the column, full column width.
    s_ok = lv_button_create(s_ov);
    lv_obj_remove_style_all(s_ok);
    lv_obj_set_size(s_ok, NP_LEFT_W, NP_OK_H);
    lv_obj_set_pos(s_ok, NP_LEFT_X, SCREEN_H - SPACE_SM - NP_OK_H);
    lv_obj_set_style_radius(s_ok, RADIUS_MD, 0);
    lv_obj_set_style_bg_opa(s_ok, LV_OPA_COVER, 0);
    s_ok_lbl = lv_label_create(s_ok);
    lv_label_set_text(s_ok_lbl, ok_text ? ok_text : "Set");
    lv_obj_set_style_text_font(s_ok_lbl, theme_font(THEME_FONT_HEADING), 0);
    lv_obj_center(s_ok_lbl);
    lv_obj_add_event_cb(s_ok, cb_ok, LV_EVENT_CLICKED, NULL);

    // Right: 3 x 4 keypad, ~76 x 60 keys.
    s_pad = lv_buttonmatrix_create(s_ov);
    lv_obj_remove_style_all(s_pad);
    lv_obj_set_pos(s_pad, NP_PAD_X, NP_PAD_Y);
    lv_obj_set_size(s_pad, NP_PAD_W, NP_PAD_H);
    lv_obj_set_style_pad_row(s_pad, NP_KEY_GAP, 0);
    lv_obj_set_style_pad_column(s_pad, NP_KEY_GAP, 0);
    lv_obj_set_style_bg_opa(s_pad, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_radius(s_pad, RADIUS_MD, LV_PART_ITEMS);
    lv_obj_set_style_border_width(s_pad, 1, LV_PART_ITEMS);
    lv_obj_set_style_text_font(s_pad, theme_font(THEME_FONT_TITLE), LV_PART_ITEMS);
    lv_buttonmatrix_set_map(s_pad, s_map);
    if (!s_dec) lv_buttonmatrix_set_button_ctrl(s_pad, KEY_DOT, LV_BUTTONMATRIX_CTRL_HIDDEN);
    lv_obj_add_event_cb(s_pad, cb_pad, LV_EVENT_VALUE_CHANGED, NULL);

    theme_attach_refresh(s_ov, style_all);
    style_all(NULL);
}

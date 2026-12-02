// Wi-Fi set-up on the display.
//
// One screen, three views:
//
//   LIST       ┌──────────────────────────────────────────────┐
//              │ <              Wi-Fi                    ⟳    │  44 px
//              ├──────────────────────────────────────────────┤
//              │ ▂▄▆█  Home-5G                       ✓        │  60 px rows,
//              │ ▂▄▆_  Office                        🔒       │  strongest
//              │ ▂▄__  Guest                                  │  first
//              │ ▂___  Corp-8021X       Not supported         │  (muted)
//              │ Use phone                          [Start]   │
//              └──────────────────────────────────────────────┘
//
//   PASSWORD   app bar with the network name, password field + show / hide
//              + Connect, one hint line, keyboard in the bottom half. OK on
//              the keyboard connects too.
//
//   RESULT     Connecting: spinner. Connected: green check, then back to
//              the screen that opened us. Failed: red cross + short reason,
//              Back / Try again.
//
// The password goes from the text area straight into ui_event_wifi_join()
// and the field is cleared right after; it is never stored in ui_state and
// never logged. The driver keeps it in its own NVS.
//
// The scan and the join run on the driver; this screen only reads
// ui_state.wifi_* (UI_STATE_FIELD_SETUP) and net_wifi (UI_STATE_FIELD_STATUS).

#include "scr_wifi.h"

#include <stdio.h>
#include <string.h>

#include "../theme/theme.h"
#include "../state/ui_state.h"
#include "../state/ui_events.h"
#include "../navigation.h"
#include "../components/cmp_app_bar.h"
#include "../components/cmp_keyboard.h"
#include "scr_setup.h"

#define ROW_H          60
#define PAD_X          SPACE_MD
#define BAR_W          4
#define BAR_GAP        2
#define BARS           4
#define FIELD_H        48
#define EYE_W          56
#define CONNECT_W      128
#define FOOT_BTN_H     56
#define DONE_RETURN_MS 1500
#define PASS_MIN       8

typedef enum { VIEW_LIST = 0, VIEW_PASSWORD, VIEW_RESULT } wifi_view_t;

static wifi_view_t   s_view;
static nav_screen_t  s_return = NAV_SCREEN_SETTINGS;
static char          s_ssid[UI_WIFI_SSID_MAX];   // network picked in the list
static ui_wifi_sec_t s_sec;
static bool          s_show_pass;
static const char   *s_pass_error;               // hint line override, NULL = none

static lv_obj_t   *s_anchor;     // first child of the live screen (teardown hook)
static lv_obj_t   *s_ta;         // password field (PASSWORD view only)
static lv_obj_t   *s_eye_icon;
static lv_obj_t   *s_connect;
static lv_obj_t   *s_hint;
static lv_timer_t *s_done_timer;
static uint32_t    s_shown;      // state signature the current view was built from

static void rebuild_async(void *unused);

// ---------------------------------------------------------------------------
// Styles
// ---------------------------------------------------------------------------

static void style_screen(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_BASE), 0);
}

static void style_text_primary(lv_obj_t *o)
{ lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), 0); }
static void style_text_secondary(lv_obj_t *o)
{ lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_SECONDARY), 0); }
static void style_text_muted(lv_obj_t *o)
{ lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_MUTED), 0); }
static void style_text_success(lv_obj_t *o)
{ lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_ACCENT_SUCCESS), 0); }
static void style_text_danger(lv_obj_t *o)
{ lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_ACCENT_DANGER), 0); }

static void style_row(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_RAISED), LV_STATE_PRESSED);
    lv_obj_set_style_border_side(o, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_BORDER_SUBTLE), 0);
    lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
}

// Signal bar: lit bars carry LV_STATE_CHECKED.
static void style_bar(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, 1, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BORDER_STRONG), 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), LV_STATE_CHECKED);
}

static void style_pill(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_RAISED), 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_BORDER_STRONG), 0);
    lv_obj_set_style_radius(o, RADIUS_PILL, 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
}

static void style_btn_secondary(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_SURFACE), 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_RAISED), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_BORDER_SUBTLE), 0);
    lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, RADIUS_LG, 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
}

// Primary; LV_STATE_DISABLED greys it out (Connect before a valid password).
static void style_btn_primary(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_ACCENT_PRIMARY), 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_ACCENT_PRIMARY_PRESS), LV_STATE_PRESSED);
    lv_obj_set_style_radius(o, RADIUS_LG, 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_ON_ACCENT), 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_RAISED), LV_STATE_DISABLED);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_MUTED), LV_STATE_DISABLED);
}

static void style_field(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_SURFACE), 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_BORDER_STRONG), 0);
    lv_obj_set_style_radius(o, RADIUS_MD, 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_MUTED), LV_PART_TEXTAREA_PLACEHOLDER);
    // Visible, steady cursor. FOCUSED in the selector: the default theme
    // styles the cursor for that state and would win otherwise.
    const lv_style_selector_t cur = LV_PART_CURSOR | LV_STATE_FOCUSED;
    lv_obj_set_style_border_side(o, LV_BORDER_SIDE_LEFT, cur);
    lv_obj_set_style_border_width(o, 2, cur);
    lv_obj_set_style_border_opa(o, LV_OPA_COVER, cur);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), cur);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, cur);
    lv_obj_set_style_anim_duration(o, 0, cur);
}

// ---------------------------------------------------------------------------
// Small builders
// ---------------------------------------------------------------------------

static lv_obj_t *make_box(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    return o;
}

static lv_obj_t *make_text(lv_obj_t *parent, const char *txt, theme_font_id_t font,
                           theme_refresh_fn styler)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_font(l, theme_font(font), 0);
    theme_attach_refresh(l, styler);
    styler(l);
    return l;
}

static lv_obj_t *make_button(lv_obj_t *parent, const char *txt, bool primary,
                             int w, int h, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, w, h);
    theme_attach_refresh(b, primary ? style_btn_primary : style_btn_secondary);
    if (primary) style_btn_primary(b);
    else         style_btn_secondary(b);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_font(l, theme_font(THEME_FONT_LABEL_STRONG), 0);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    return b;
}

// 1..4 lit bars from the RSSI (phone-like thresholds).
static int signal_level(int8_t rssi)
{
    if (rssi >= -55) return 4;
    if (rssi >= -67) return 3;
    if (rssi >= -75) return 2;
    return 1;
}

static void make_signal(lv_obj_t *parent, int8_t rssi)
{
    const int lvl = signal_level(rssi);
    const int h   = 18;
    lv_obj_t *box = make_box(parent);
    lv_obj_set_size(box, BARS * BAR_W + (BARS - 1) * BAR_GAP, h);
    for (int i = 0; i < BARS; i++) {
        lv_obj_t *b = make_box(box);
        const int bh = 6 + i * 4;
        lv_obj_set_size(b, BAR_W, bh);
        lv_obj_set_pos(b, i * (BAR_W + BAR_GAP), h - bh);
        if (i < lvl) lv_obj_add_state(b, LV_STATE_CHECKED);
        theme_attach_refresh(b, style_bar);
        style_bar(b);
    }
}

// ---------------------------------------------------------------------------
// Navigation inside the screen
// ---------------------------------------------------------------------------

static void set_view(wifi_view_t v)
{
    s_view = v;
    lv_async_call(rebuild_async, NULL);
}

static void leave_async(void *unused)
{
    (void)unused;
    if (nav_current() == NAV_SCREEN_WIFI) nav_goto(s_return);
}

static void cb_back(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    if (s_view == VIEW_LIST) lv_async_call(leave_async, NULL);
    else                     set_view(VIEW_LIST);
}

static void done_timer_cb(lv_timer_t *t)
{
    (void)t;
    s_done_timer = NULL;
    leave_async(NULL);
}

static void cancel_done_timer(void)
{
    if (s_done_timer) {
        lv_timer_delete(s_done_timer);
        s_done_timer = NULL;
    }
}

// ---------------------------------------------------------------------------
// Joining
// ---------------------------------------------------------------------------

static void join(const char *pass)
{
    s_pass_error = NULL;
    ui_event_wifi_join(s_ssid, pass);   // copies, sends, wipes its copy
    set_view(VIEW_RESULT);
}

static bool pass_ok(const char *p)
{
    size_t n = strlen(p);
    return n >= PASS_MIN && n <= UI_WIFI_PASS_MAX - 1;
}

static void connect_from_field(void)
{
    if (!s_ta) return;
    const char *p = lv_textarea_get_text(s_ta);
    if (!pass_ok(p)) {
        lv_label_set_text(s_hint, "At least 8 characters");
        theme_attach_refresh(s_hint, style_text_danger);
        style_text_danger(s_hint);
        return;
    }
    join(p);
    lv_textarea_set_text(s_ta, "");     // the panel keeps no copy
}

static void cb_connect(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    connect_from_field();
}

static void cb_keyboard(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_READY)  connect_from_field();
    if (code == LV_EVENT_CANCEL) {
        if (s_ta) lv_textarea_set_text(s_ta, "");
        set_view(VIEW_LIST);
    }
}

static void cb_field_changed(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED || !s_ta) return;
    const bool ok = pass_ok(lv_textarea_get_text(s_ta));
    if (ok) lv_obj_remove_state(s_connect, LV_STATE_DISABLED);
    else    lv_obj_add_state(s_connect, LV_STATE_DISABLED);
}

static void cb_eye(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED || !s_ta) return;
    s_show_pass = !s_show_pass;
    lv_textarea_set_password_mode(s_ta, !s_show_pass);
    lv_label_set_text(s_eye_icon, s_show_pass ? THEME_SYMBOL_EYE_SLASH : THEME_SYMBOL_EYE);
}

static void cb_pick_network(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    const ui_state_t *s = ui_state_get();
    uintptr_t i = (uintptr_t)lv_event_get_user_data(e);
    if (i >= s->wifi_ap_count) return;
    snprintf(s_ssid, sizeof(s_ssid), "%s", s->wifi_aps[i].ssid);
    s_sec = s->wifi_aps[i].sec;
    if (s_sec == UI_WIFI_SEC_OPEN) {
        join("");
    } else {
        s_pass_error = NULL;
        s_show_pass  = false;
        set_view(VIEW_PASSWORD);
    }
}

static void cb_rescan(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    if (ui_state_get()->wifi_scan != UI_WIFI_SCAN_BUSY) ui_event_wifi_scan();
}

static void open_pairing_async(void *unused)
{
    (void)unused;
    if (nav_current() != NAV_SCREEN_WIFI) return;
    scr_setup_begin_step(UI_SETUP_NETWORK);
    nav_goto(NAV_SCREEN_SETUP);
}

static void cb_use_phone(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    if (s_return == NAV_SCREEN_SETUP) lv_async_call(leave_async, NULL);
    else                              lv_async_call(open_pairing_async, NULL);
}

static void cb_try_again(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    if (s_sec == UI_WIFI_SEC_OPEN) join("");
    else                           set_view(VIEW_PASSWORD);
}

static void cb_to_list(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    set_view(VIEW_LIST);
}

// ---------------------------------------------------------------------------
// State observer
// ---------------------------------------------------------------------------

// Everything a view is built from. The observer also fires for clock / env
// updates; those must not rebuild (and the PASSWORD view never rebuilds on
// its own: that would throw away what the user is typing).
static uint32_t state_signature(void)
{
    const ui_state_t *s = ui_state_get();
    uint32_t h = (uint32_t)s->wifi_scan | ((uint32_t)s->wifi_ap_count << 4) |
                 ((uint32_t)s->wifi_join << 9) | ((uint32_t)s->wifi_join_fail << 12) |
                 ((uint32_t)s->net_wifi << 16) | ((uint32_t)s->driver_connected << 18);
    // The list content itself (a rescan with the same count but new names).
    for (uint8_t i = 0; i < s->wifi_ap_count; i++) {
        for (const char *c = s->wifi_aps[i].ssid; *c; c++) h = h * 31u + (uint8_t)*c;
        h = h * 31u + (uint32_t)signal_level(s->wifi_aps[i].rssi_dbm);
    }
    for (const char *c = s->wifi_ssid; *c; c++) h = h * 31u + (uint8_t)*c;
    return h;
}

static void on_state_change(ui_state_field_t changed, void *user)
{
    (void)changed; (void)user;
    if (s_view == VIEW_PASSWORD) return;
    if (state_signature() == s_shown) return;
    lv_async_call(rebuild_async, NULL);
}

static void on_anchor_deleted(lv_event_t *e)
{
    if (lv_event_get_target(e) != s_anchor) return;
    s_anchor = NULL;
    s_ta = s_eye_icon = s_connect = s_hint = NULL;
    ui_state_unsubscribe(on_state_change, NULL);
}

static void rebuild_async(void *unused)
{
    (void)unused;
    if (nav_current() != NAV_SCREEN_WIFI) return;
    lv_obj_t *scr = lv_screen_active();
    if (scr) scr_wifi_create(scr);
}

// ---------------------------------------------------------------------------
// Views
// ---------------------------------------------------------------------------

static lv_obj_t *make_bar(lv_obj_t *parent, const char *title)
{
    lv_obj_t *bar = cmp_app_bar_create(parent, title);
    cmp_app_bar_set_back(bar, cb_back);
    // Network names can be long: keep the title between the side buttons.
    lv_obj_t *t = lv_obj_get_child(bar, 1);
    if (t) {
        lv_obj_set_width(t, SCREEN_W - 2 * MIN_TOUCH_TARGET);
        lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(t, LV_ALIGN_CENTER, 0, 0);
    }
    return bar;
}

static void make_spinner(lv_obj_t *parent, int d)
{
    lv_obj_t *sp = lv_spinner_create(parent);
    lv_spinner_set_anim_params(sp, 1000, 270);
    lv_obj_set_size(sp, d, d);
    lv_obj_set_style_arc_width(sp, 3, 0);
    lv_obj_set_style_arc_width(sp, 3, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(sp, theme_color(THEME_COLOR_BORDER_SUBTLE), 0);
    lv_obj_set_style_arc_color(sp, theme_color(THEME_COLOR_ACCENT_PRIMARY), LV_PART_INDICATOR);
    lv_obj_remove_flag(sp, LV_OBJ_FLAG_CLICKABLE);
}

static void build_ap_row(lv_obj_t *list, uint8_t idx, bool current)
{
    const ui_wifi_ap_t *ap = &ui_state_get()->wifi_aps[idx];
    const bool usable = ap->sec != UI_WIFI_SEC_ENTERPRISE && !current;

    lv_obj_t *row = lv_button_create(list);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, SCREEN_W, ROW_H);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_pad_hor(row, PAD_X, 0);
    lv_obj_set_style_pad_column(row, SPACE_MD, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    theme_attach_refresh(row, style_row);
    style_row(row);
    if (usable) lv_obj_add_event_cb(row, cb_pick_network, LV_EVENT_CLICKED, (void *)(uintptr_t)idx);
    else        lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);

    make_signal(row, ap->rssi_dbm);

    lv_obj_t *name = make_text(row, ap->ssid, THEME_FONT_BODY,
                               ap->sec == UI_WIFI_SEC_ENTERPRISE ? style_text_muted
                                                                 : style_text_primary);
    lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
    lv_obj_set_flex_grow(name, 1);

    if (ap->sec == UI_WIFI_SEC_ENTERPRISE) {
        make_text(row, "Not supported", THEME_FONT_LABEL, style_text_muted);
    } else if (current) {
        make_text(row, LV_SYMBOL_OK, THEME_FONT_HEADING, style_text_success);
    } else if (ap->sec == UI_WIFI_SEC_PSK) {
        make_text(row, THEME_SYMBOL_LOCK, THEME_FONT_ICON, style_text_secondary);
    }
}

static void build_use_phone_row(lv_obj_t *list)
{
    lv_obj_t *row = lv_button_create(list);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, SCREEN_W, ROW_H);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_pad_hor(row, PAD_X, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    theme_attach_refresh(row, style_row);
    style_row(row);
    lv_obj_add_event_cb(row, cb_use_phone, LV_EVENT_CLICKED, NULL);

    lv_obj_t *l = make_text(row, "Use phone", THEME_FONT_BODY, style_text_primary);
    lv_obj_set_flex_grow(l, 1);
    lv_obj_t *pill = make_box(row);
    lv_obj_set_size(pill, LV_SIZE_CONTENT, 40);
    lv_obj_set_style_pad_hor(pill, SPACE_MD, 0);
    theme_attach_refresh(pill, style_pill);
    style_pill(pill);
    lv_obj_t *t = lv_label_create(pill);
    lv_label_set_text(t, "Start");
    lv_obj_set_style_text_font(t, theme_font(THEME_FONT_LABEL_STRONG), 0);
    lv_obj_center(t);
}

static void build_list(lv_obj_t *parent)
{
    const ui_state_t *s = ui_state_get();
    lv_obj_t *bar = make_bar(parent, "Wi-Fi");

    // Right side of the bar: spinner while scanning, otherwise "search again".
    if (s->wifi_scan == UI_WIFI_SCAN_BUSY) {
        lv_obj_t *box = make_box(bar);
        lv_obj_set_size(box, MIN_TOUCH_TARGET, CMP_APP_BAR_H);
        lv_obj_align(box, LV_ALIGN_RIGHT_MID, 0, 0);
        make_spinner(box, 24);
        lv_obj_center(lv_obj_get_child(box, 0));
    } else if (s->driver_connected) {
        lv_obj_t *b = lv_button_create(bar);
        lv_obj_remove_style_all(b);
        lv_obj_set_size(b, MIN_TOUCH_TARGET, CMP_APP_BAR_H);
        lv_obj_align(b, LV_ALIGN_RIGHT_MID, 0, 0);
        lv_obj_set_style_bg_color(b, theme_color(THEME_COLOR_BG_RAISED), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_t *ic = make_text(b, LV_SYMBOL_REFRESH, THEME_FONT_HEADING, style_text_primary);
        lv_obj_center(ic);
        lv_obj_add_event_cb(b, cb_rescan, LV_EVENT_CLICKED, NULL);
    }

    lv_obj_t *list = lv_obj_create(parent);
    lv_obj_remove_style_all(list);
    lv_obj_set_size(list, SCREEN_W, SCREEN_H - CMP_APP_BAR_H);
    lv_obj_align(list, LV_ALIGN_TOP_MID, 0, CMP_APP_BAR_H);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);

    // The network the desk is on goes first, with a check.
    const bool up = s->net_wifi == UI_LINK_UP && s->wifi_ssid[0];
    int cur = -1;
    if (up) {
        for (uint8_t i = 0; i < s->wifi_ap_count; i++) {
            if (strcmp(s->wifi_aps[i].ssid, s->wifi_ssid) == 0) { cur = i; break; }
        }
    }
    if (cur >= 0) build_ap_row(list, (uint8_t)cur, true);
    for (uint8_t i = 0; i < s->wifi_ap_count; i++) {
        if ((int)i != cur) build_ap_row(list, i, false);
    }

    // Nothing to list: one short line instead of rows.
    if (s->wifi_ap_count == 0) {
        const char *msg = NULL;
        theme_refresh_fn st = style_text_muted;
        if (!s->driver_connected)                     msg = "Desk not connected";
        else if (s->wifi_scan == UI_WIFI_SCAN_FAILED) { msg = "Search failed"; st = style_text_danger; }
        else if (s->wifi_scan == UI_WIFI_SCAN_DONE)   msg = "No networks found";
        if (msg) {
            lv_obj_t *box = make_box(list);
            lv_obj_set_size(box, SCREEN_W, 2 * ROW_H);
            lv_obj_t *l = make_text(box, msg, THEME_FONT_BODY, st);
            lv_obj_center(l);
        } else {
            // Scanning, nothing yet: the bar spinner says it; keep the space calm.
            lv_obj_t *box = make_box(list);
            lv_obj_set_size(box, SCREEN_W, 2 * ROW_H);
        }
    }

    if (s->net_wifi != UI_LINK_UP) build_use_phone_row(list);
}

static void build_password(lv_obj_t *parent)
{
    make_bar(parent, s_ssid);

    const int ta_w = SCREEN_W - 2 * PAD_X - EYE_W - CONNECT_W - 2 * SPACE_SM;
    const int y    = CMP_APP_BAR_H + SPACE_SM;

    s_ta = lv_textarea_create(parent);
    lv_obj_set_size(s_ta, ta_w, FIELD_H);
    lv_obj_set_pos(s_ta, PAD_X, y);
    lv_textarea_set_one_line(s_ta, true);
    lv_textarea_set_max_length(s_ta, UI_WIFI_PASS_MAX - 1);
    lv_textarea_set_placeholder_text(s_ta, "Password");
    lv_textarea_set_password_mode(s_ta, !s_show_pass);
    lv_textarea_set_password_show_time(s_ta, 0);   // no late redraw of the last char
    lv_obj_set_style_text_font(s_ta, theme_font(THEME_FONT_BODY), 0);
    lv_obj_set_style_pad_hor(s_ta, SPACE_SM + 4, 0);
    lv_obj_set_style_pad_ver(s_ta, (FIELD_H - THEME_FONT_SIZE_BODY) / 2 - 2, 0);
    theme_attach_refresh(s_ta, style_field);
    style_field(s_ta);
    lv_obj_add_state(s_ta, LV_STATE_FOCUSED);
    lv_obj_send_event(s_ta, LV_EVENT_FOCUSED, NULL);
    lv_obj_add_event_cb(s_ta, cb_field_changed, LV_EVENT_VALUE_CHANGED, NULL);

    lv_obj_t *eye = make_button(parent, "", false, EYE_W, FIELD_H, cb_eye);
    lv_obj_set_pos(eye, PAD_X + ta_w + SPACE_SM, y);
    lv_obj_set_ext_click_area(eye, (MIN_TOUCH_TARGET - EYE_W) / 2 + 2);
    s_eye_icon = lv_obj_get_child(eye, 0);
    lv_label_set_text(s_eye_icon, s_show_pass ? THEME_SYMBOL_EYE_SLASH : THEME_SYMBOL_EYE);
    lv_obj_set_style_text_font(s_eye_icon, theme_font(THEME_FONT_ICON), 0);

    s_connect = make_button(parent, "Connect", true, CONNECT_W, FIELD_H, cb_connect);
    lv_obj_set_pos(s_connect, SCREEN_W - PAD_X - CONNECT_W, y);
    lv_obj_add_state(s_connect, LV_STATE_DISABLED);

    // One line: the last failure, or the rule.
    s_hint = make_text(parent, s_pass_error ? s_pass_error : "8 to 63 characters",
                       THEME_FONT_LABEL, s_pass_error ? style_text_danger : style_text_muted);
    lv_obj_set_pos(s_hint, PAD_X + 2, y + FIELD_H + SPACE_SM);

    lv_obj_t *kb = lv_keyboard_create(parent);
    lv_keyboard_set_textarea(kb, s_ta);
    lv_keyboard_set_mode(kb, LV_KEYBOARD_MODE_TEXT_LOWER);
    lv_obj_set_size(kb, SCREEN_W, SCREEN_H - (y + FIELD_H + SPACE_SM + 24));
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    cmp_keyboard_highlight_actions(kb);
    lv_obj_add_event_cb(kb, cb_keyboard, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(kb, cb_keyboard, LV_EVENT_CANCEL, NULL);
}

static const char *fail_text(ui_wifi_fail_t f)
{
    switch (f) {
        case UI_WIFI_FAIL_PASSWORD:  return "Wrong password";
        case UI_WIFI_FAIL_NOT_FOUND: return "Network not found";
        case UI_WIFI_FAIL_TIMEOUT:   return "No answer from the network";
        default:                     return "Could not connect";
    }
}

static void build_result(lv_obj_t *parent)
{
    const ui_state_t *s = ui_state_get();
    make_bar(parent, s_ssid);

    lv_obj_t *col = make_box(parent);
    lv_obj_set_size(col, SCREEN_W, SCREEN_H - CMP_APP_BAR_H - FOOT_BTN_H - SPACE_MD);
    lv_obj_align(col, LV_ALIGN_TOP_MID, 0, CMP_APP_BAR_H);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, SPACE_MD, 0);

    const bool mine = strcmp(s->wifi_ssid, s_ssid) == 0;
    const bool ok   = mine && (s->wifi_join == UI_WIFI_JOIN_OK ||
                               (s->wifi_join == UI_WIFI_JOIN_IDLE && s->net_wifi == UI_LINK_UP));
    const bool fail = mine && s->wifi_join == UI_WIFI_JOIN_FAILED;

    if (ok) {
        make_text(col, LV_SYMBOL_OK, THEME_FONT_TITLE, style_text_success);
        cancel_done_timer();
        s_done_timer = lv_timer_create(done_timer_cb, DONE_RETURN_MS, NULL);
        lv_timer_set_repeat_count(s_done_timer, 1);
        return;
    }
    if (fail) {
        make_text(col, LV_SYMBOL_CLOSE, THEME_FONT_TITLE, style_text_danger);
        make_text(col, fail_text(s->wifi_join_fail), THEME_FONT_BODY, style_text_danger);
        // Back to the field with the reason on the hint line.
        s_pass_error = s->wifi_join_fail == UI_WIFI_FAIL_PASSWORD ? "Wrong password" : NULL;

        lv_obj_t *foot = make_box(parent);
        lv_obj_set_size(foot, SCREEN_W, FOOT_BTN_H + SPACE_MD);
        lv_obj_align(foot, LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_obj_set_style_pad_hor(foot, PAD_X, 0);
        lv_obj_t *back = make_button(foot, "Back", false, 120, FOOT_BTN_H, cb_to_list);
        lv_obj_align(back, LV_ALIGN_TOP_LEFT, 0, 0);
        lv_obj_t *again = make_button(foot, "Try again", true, 160, FOOT_BTN_H, cb_try_again);
        lv_obj_align(again, LV_ALIGN_TOP_RIGHT, 0, 0);
        return;
    }
    // Connecting (also the instant before the driver's first answer).
    make_spinner(col, 40);
}

// ---------------------------------------------------------------------------
// Public
// ---------------------------------------------------------------------------

void scr_wifi_open(nav_screen_t return_to)
{
    s_return = return_to;
    s_view   = VIEW_LIST;
    if (ui_state_get()->pairing_active) ui_event_pairing(false);
    if (ui_state_get()->wifi_scan != UI_WIFI_SCAN_BUSY) ui_event_wifi_scan();
    nav_goto(NAV_SCREEN_WIFI);
}

nav_screen_t scr_wifi_return_screen(void)
{
    return s_return;
}

void scr_wifi_create(lv_obj_t *parent)
{
    if (!parent) return;
    cancel_done_timer();
    lv_obj_clean(parent);
    s_ta = s_eye_icon = s_connect = s_hint = NULL;

    theme_attach_refresh(parent, style_screen);
    style_screen(parent);

    s_shown = state_signature();
    switch (s_view) {
        case VIEW_PASSWORD: build_password(parent); break;
        case VIEW_RESULT:   build_result(parent);   break;
        case VIEW_LIST:
        default:            build_list(parent);     break;
    }

    s_anchor = lv_obj_get_child(parent, 0);
    if (s_anchor) lv_obj_add_event_cb(s_anchor, on_anchor_deleted, LV_EVENT_DELETE, NULL);

    ui_state_unsubscribe(on_state_change, NULL);
    ui_state_subscribe(UI_STATE_FIELD_SETUP | UI_STATE_FIELD_STATUS | UI_STATE_FIELD_CONN,
                       on_state_change, NULL);
}

// Setup guide.
//
// Layout (480 x 320), same frame for every step:
//
//   ┌──────────────────────────────────────────────────────────┐
//   │ Calibrate the desk                               1 / 3   │  48 px
//   │                                                          │
//   │ The desk has to find both ends            ┌──────────┐   │
//   │ of its travel. Hold the arrows ...        │    ▲     │   │
//   │                                           ├──────────┤   │
//   │ Waiting for both ends                     │    ▼     │   │
//   │                                           └──────────┘   │
//   │ [ Skip ]                                     [ Next ]    │  56 px
//   └──────────────────────────────────────────────────────────┘
//
// Steps, in this order:
//   1. Calibration  hold-to-move arrows; done when the driver reports
//                   `calibrated`.
//   2. Network      "Start pairing" asks the platform to open its pairing
//                   access point; the screen then shows the QR code the
//                   platform publishes. Passwords are typed on the phone.
//                   Done when Wi-Fi reports UP.
//   3. Soft limits  last, because "Set limits" hands over to the existing
//                   Soft limits screen and the guide ends there.
//
// Which steps a run covers is decided in scr_setup_begin(). "Skip" records the
// step in ui_state.setup_skipped, so the guide never offers it on its own
// again; it stays reachable from Settings and keeps its badge.
//
// The screen only reads ui_state and emits events — the driver / platform (or
// sim/sim_driver.c) does the actual calibration and pairing.

#include "scr_setup.h"

#include <string.h>

#include "../theme/theme.h"
#include "../state/ui_state.h"
#include "../state/ui_events.h"
#include "../navigation.h"
#include "scr_wifi.h"

#define HEADER_H        48
#define FOOTER_BTN_H    56
#define PAD_X           SPACE_MD
#define MOVE_BTN_W      112
#define MOVE_BTN_H      76
#define QR_SIZE         132
#define QR_QUIET        8

static uint8_t s_steps;     // UI_SETUP_* bits this run covers
static uint8_t s_current;   // the UI_SETUP_* bit on screen, 0 = none
static uint8_t s_index;     // 1-based position of s_current in the run
static uint8_t s_total;

static lv_obj_t *s_anchor;  // any widget of the live screen (teardown hook)
static lv_obj_t *s_footer;  // footer of the step on screen (build_frame)

static void rebuild_async(void *unused);

// ---------------------------------------------------------------------------
// Step bookkeeping
// ---------------------------------------------------------------------------

static const uint8_t k_order[] = { UI_SETUP_CALIBRATION, UI_SETUP_NETWORK, UI_SETUP_LIMITS };
#define ORDER_LEN ((int)(sizeof(k_order) / sizeof(k_order[0])))

static int order_pos(uint8_t step)
{
    for (int i = 0; i < ORDER_LEN; i++) if (k_order[i] == step) return i;
    return ORDER_LEN;
}

// Soft limits are mm values: without calibration the step cannot be done.
static bool step_possible(uint8_t step)
{
    if (step == UI_SETUP_LIMITS) return ui_state_get()->calibrated;
    return true;
}

static uint8_t next_step_after(int pos)
{
    for (int i = pos + 1; i < ORDER_LEN; i++) {
        if ((s_steps & k_order[i]) && step_possible(k_order[i])) return k_order[i];
    }
    return 0;
}

void scr_setup_begin(bool include_skipped)
{
    // Take every open step the user may see in this run. Whether a step can
    // be done right now (soft limits need calibration) is decided when the
    // guide gets to it, so calibrating in step 1 unlocks step 3.
    const ui_state_t *s = ui_state_get();
    s_steps = ui_state_setup_open();
    if (!include_skipped) s_steps &= (uint8_t)~s->setup_skipped;
    s_total = 0;
    for (int i = 0; i < ORDER_LEN; i++) if (s_steps & k_order[i]) s_total++;
    s_current = next_step_after(-1);
    s_index   = 1;
}

void scr_setup_begin_step(uint8_t step)
{
    s_steps   = step;
    s_total   = 1;
    s_current = step;
    s_index   = 1;
}

static void stop_pairing_if_running(void)
{
    if (ui_state_get()->pairing_active) ui_event_pairing(false);
}

static void go_home_async(void *unused)
{
    (void)unused;
    if (nav_current() == NAV_SCREEN_SETUP) nav_goto(NAV_SCREEN_HOME);
}

static void advance(void)
{
    stop_pairing_if_running();
    s_current = next_step_after(order_pos(s_current));
    s_index++;
    if (s_current) lv_async_call(rebuild_async, NULL);
    else           lv_async_call(go_home_async, NULL);
}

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
static void style_text_warning(lv_obj_t *o)
{ lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_ACCENT_WARNING), 0); }
static void style_text_success(lv_obj_t *o)
{ lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_ACCENT_SUCCESS), 0); }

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

static void style_btn_primary(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_ACCENT_PRIMARY), 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_ACCENT_PRIMARY_PRESS), LV_STATE_PRESSED);
    lv_obj_set_style_radius(o, RADIUS_LG, 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_ON_ACCENT), 0);
}

// ---------------------------------------------------------------------------
// Callbacks
// ---------------------------------------------------------------------------

static void cb_skip(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    const ui_state_t *s = ui_state_get();
    ui_state_publish_setup(s->setup_todo, (uint8_t)(s->setup_skipped | s_current));
    ui_event_ui_prefs_changed();
    advance();
}

static void cb_next(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    advance();
}

static void cb_move_up(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) ui_event_button_up(true);
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) ui_event_button_up(false);
}

static void cb_move_down(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) ui_event_button_down(true);
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) ui_event_button_down(false);
}

static void cb_start_pairing(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    ui_event_pairing(true);   // the platform answers with ui_state_publish_pairing()
}

static void cb_choose_network(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    scr_wifi_open(NAV_SCREEN_SETUP);
}

static void open_limits_async(void *unused)
{
    (void)unused;
    if (nav_current() == NAV_SCREEN_SETUP) nav_goto(NAV_SCREEN_SOFT_LIMITS);
}

static void cb_set_limits(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    // Opening the editor counts as "done": the user has seen the setting.
    const ui_state_t *s = ui_state_get();
    ui_state_publish_setup((uint8_t)(s->setup_todo & ~UI_SETUP_LIMITS), s->setup_skipped);
    ui_event_ui_prefs_changed();
    lv_async_call(open_limits_async, NULL);
}

// ---------------------------------------------------------------------------
// State observer — the step on screen follows calibration / pairing / Wi-Fi.
// ---------------------------------------------------------------------------

// Everything the current step's layout depends on, packed into one value.
// The observer also fires for clock / env / presence updates; rebuilding on
// those would destroy the arrow button under the user's finger mid-hold.
static uint8_t s_shown;

static uint8_t state_signature(void)
{
    const ui_state_t *s = ui_state_get();
    return (uint8_t)((s->calibrated ? 1 : 0) | (s->driver_connected ? 2 : 0) |
                     (s->net_wifi == UI_LINK_UP ? 4 : 0) |
                     ((s->pairing_active && s->pairing_payload[0]) ? 8 : 0));
}

static void on_state_change(ui_state_field_t changed, void *user)
{
    (void)changed; (void)user;
    if (state_signature() == s_shown) return;
    lv_async_call(rebuild_async, NULL);
}

static void on_anchor_deleted(lv_event_t *e)
{
    // A rebuild creates the new tree before the old one is gone — only the
    // live anchor tears the subscription down.
    if (lv_event_get_target(e) != s_anchor) return;
    s_anchor = NULL;
    ui_state_unsubscribe(on_state_change, NULL);
}

static void rebuild_async(void *unused)
{
    (void)unused;
    if (nav_current() != NAV_SCREEN_SETUP) return;
    lv_obj_t *scr = lv_screen_active();
    if (scr) scr_setup_create(scr);
}

// ---------------------------------------------------------------------------
// Builders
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
                           theme_refresh_fn styler, int width)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_font(l, theme_font(font), 0);
    if (width > 0) {
        lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(l, width);
        lv_obj_set_style_text_line_space(l, 4, 0);
    }
    theme_attach_refresh(l, styler);
    styler(l);
    return l;
}

static lv_obj_t *make_button(lv_obj_t *parent, const char *txt, bool primary,
                             lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_height(b, FOOTER_BTN_H);
    lv_obj_set_style_pad_hor(b, SPACE_LG, 0);
    lv_obj_set_style_min_width(b, 120, 0);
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

// Header + footer. Returns the body container (flex row, vertically centred).
// `primary_txt` NULL = no primary button (the step is still waiting).
static lv_obj_t *build_frame(lv_obj_t *parent, const char *title,
                             const char *primary_txt, lv_event_cb_t primary_cb,
                             bool show_skip)
{
    lv_obj_t *head = make_box(parent);
    lv_obj_set_size(head, SCREEN_W, HEADER_H);
    lv_obj_align(head, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_pad_hor(head, PAD_X, 0);

    lv_obj_t *t = make_text(head, title, THEME_FONT_TITLE, style_text_primary, 0);
    lv_obj_align(t, LV_ALIGN_LEFT_MID, 0, 2);

    if (s_total > 1) {
        char buf[12];
        lv_snprintf(buf, sizeof(buf), "%u / %u", (unsigned)s_index, (unsigned)s_total);
        lv_obj_t *n = make_text(head, buf, THEME_FONT_BODY, style_text_muted, 0);
        lv_obj_align(n, LV_ALIGN_RIGHT_MID, 0, 2);
    }

    lv_obj_t *foot = make_box(parent);
    lv_obj_set_size(foot, SCREEN_W, FOOTER_BTN_H + SPACE_MD);
    lv_obj_align(foot, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_pad_hor(foot, PAD_X, 0);
    s_footer = foot;
    if (show_skip) {
        lv_obj_t *skip = make_button(foot, "Skip", false, cb_skip);
        lv_obj_align(skip, LV_ALIGN_TOP_LEFT, 0, 0);
    }
    if (primary_txt) {
        lv_obj_t *p = make_button(foot, primary_txt, true, primary_cb);
        lv_obj_align(p, LV_ALIGN_TOP_RIGHT, 0, 0);
    }

    lv_obj_t *body = make_box(parent);
    lv_obj_set_size(body, SCREEN_W, SCREEN_H - HEADER_H - FOOTER_BTN_H - SPACE_MD);
    lv_obj_align(body, LV_ALIGN_TOP_MID, 0, HEADER_H);
    lv_obj_set_style_pad_hor(body, PAD_X, 0);
    lv_obj_set_style_pad_bottom(body, SPACE_SM, 0);
    lv_obj_set_style_pad_column(body, SPACE_MD, 0);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(body, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    return body;
}

// Left column of a step: explanation + one status line.
static void build_copy(lv_obj_t *body, int width, const char *text,
                       const char *status, theme_refresh_fn status_styler)
{
    lv_obj_t *col = make_box(body);
    lv_obj_set_size(col, width, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, SPACE_MD, 0);
    make_text(col, text, THEME_FONT_BODY, style_text_secondary, width);
    // A bare check (done) needs a font with the LVGL symbols.
    if (status) make_text(col, status,
                          strcmp(status, LV_SYMBOL_OK) == 0
                              ? THEME_FONT_HEADING : THEME_FONT_LABEL_STRONG,
                          status_styler, width);
}

static lv_obj_t *make_move_button(lv_obj_t *col, const char *symbol, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(col);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, MOVE_BTN_W, MOVE_BTN_H);
    theme_attach_refresh(b, style_btn_secondary);
    style_btn_secondary(b);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, symbol);
    lv_obj_set_style_text_font(l, theme_font(THEME_FONT_TITLE), 0);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(b, cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(b, cb, LV_EVENT_PRESS_LOST, NULL);
    return b;
}

static void build_calibration(lv_obj_t *parent)
{
    const ui_state_t *s = ui_state_get();
    const int copy_w = SCREEN_W - 2 * PAD_X - MOVE_BTN_W - SPACE_MD;

    if (s->calibrated) {
        lv_obj_t *body = build_frame(parent, "Calibrate the desk", "Next", cb_next, false);
        build_copy(body, SCREEN_W - 2 * PAD_X,
                   "The desk knows both ends of its travel. Heights and presets work now.",
                   LV_SYMBOL_OK, style_text_success);
        return;
    }

    lv_obj_t *body = build_frame(parent, "Calibrate the desk", NULL, NULL, true);
    build_copy(body, copy_w,
               "The desk has to find both ends of its travel.\n"
               "Hold " LV_SYMBOL_DOWN " until it stops at the bottom, "
               "then hold " LV_SYMBOL_UP " until it stops at the top.",
               s->driver_connected ? "Waiting for both ends" : "Driver offline",
               style_text_warning);

    lv_obj_t *col = make_box(body);
    lv_obj_set_size(col, MOVE_BTN_W, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, SPACE_SM, 0);
    make_move_button(col, LV_SYMBOL_UP,   cb_move_up);
    make_move_button(col, LV_SYMBOL_DOWN, cb_move_down);
}

static void build_network(lv_obj_t *parent)
{
    const ui_state_t *s = ui_state_get();

    if (s->net_wifi == UI_LINK_UP) {
        lv_obj_t *body = build_frame(parent, "Connect to Wi-Fi", "Next", cb_next, false);
        build_copy(body, SCREEN_W - 2 * PAD_X,
                   "The desk is on your network.",
                   LV_SYMBOL_OK, style_text_success);
        return;
    }

    if (s->pairing_active && s->pairing_payload[0]) {
        lv_obj_t *body = build_frame(parent, "Connect to Wi-Fi", NULL, NULL, true);
        const int box = QR_SIZE + 2 * QR_QUIET;
        build_copy(body, SCREEN_W - 2 * PAD_X - box - SPACE_MD,
                   "Scan the code with your phone and follow the page that opens.",
                   "Waiting for the phone", style_text_warning);

        // Always dark-on-white with a quiet zone, whatever the theme: that is
        // what phone cameras read reliably.
        lv_obj_t *frame = make_box(body);
        lv_obj_set_size(frame, box, box);
        lv_obj_set_style_bg_opa(frame, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(frame, lv_color_white(), 0);
        lv_obj_set_style_radius(frame, RADIUS_SM, 0);
        lv_obj_t *qr = lv_qrcode_create(frame);
        lv_qrcode_set_size(qr, QR_SIZE);
        lv_qrcode_set_dark_color(qr, lv_color_black());
        lv_qrcode_set_light_color(qr, lv_color_white());
        lv_qrcode_update(qr, s->pairing_payload, (uint32_t)strlen(s->pairing_payload));
        lv_obj_center(qr);
        return;
    }

    // Two ways in: pick the network here (primary) or pair with a phone.
    lv_obj_t *body = build_frame(parent, "Connect to Wi-Fi", "Choose network",
                                 cb_choose_network, true);
    lv_obj_t *phone = make_button(s_footer, "Use phone", false, cb_start_pairing);
    lv_obj_set_style_pad_hor(phone, SPACE_MD, 0);     // three buttons share 448 px
    lv_obj_set_style_min_width(phone, 0, 0);
    lv_obj_update_layout(s_footer);
    lv_obj_t *primary = lv_obj_get_child(s_footer, -2);   // before "Use phone"
    lv_obj_align_to(phone, primary, LV_ALIGN_OUT_LEFT_MID, -SPACE_SM, 0);
    build_copy(body, SCREEN_W - 2 * PAD_X,
               "Wi-Fi keeps the clock right and connects the desk to your smart home. "
               "Choose your network here, or pair with your phone.",
               NULL, NULL);
}

static void build_limits(lv_obj_t *parent)
{
    const ui_state_t *s = ui_state_get();
    lv_obj_t *body = build_frame(parent, "Set soft limits", "Set limits",
                                 cb_set_limits, true);
    char status[48], lo[12], hi[12];
    ui_units_format_value(lo, sizeof(lo), s->soft_min_mm, s->units);
    ui_units_format_value(hi, sizeof(hi), s->soft_max_mm, s->units);
    lv_snprintf(status, sizeof(status), "Now: %s - %s %s", lo, hi, ui_units_suffix(s->units));
    build_copy(body, SCREEN_W - 2 * PAD_X,
               "Soft limits stop the desk before it reaches a shelf, a window sill "
               "or the drawer unit underneath. Skip to keep the full travel.",
               status, style_text_muted);
}

void scr_setup_create(lv_obj_t *parent)
{
    if (!parent) return;
    lv_obj_clean(parent);

    theme_attach_refresh(parent, style_screen);
    style_screen(parent);

    // Nothing (left) to do — e.g. entered with every step already settled.
    if (!s_current) {
        s_anchor = NULL;
        lv_async_call(go_home_async, NULL);
        return;
    }

    s_shown = state_signature();
    switch (s_current) {
        case UI_SETUP_CALIBRATION: build_calibration(parent); break;
        case UI_SETUP_NETWORK:     build_network(parent);     break;
        case UI_SETUP_LIMITS:      build_limits(parent);      break;
        default: break;
    }

    s_anchor = lv_obj_get_child(parent, 0);
    if (s_anchor) lv_obj_add_event_cb(s_anchor, on_anchor_deleted, LV_EVENT_DELETE, NULL);

    ui_state_unsubscribe(on_state_change, NULL);
    ui_state_subscribe(UI_STATE_FIELD_CALIB | UI_STATE_FIELD_CONN |
                       UI_STATE_FIELD_STATUS | UI_STATE_FIELD_SETUP,
                       on_state_change, NULL);
}

// Light screen. What it shows depends on what the driver has connected
// (ui_state light_type):
//
//   cct: one tunable-white strip
//   ┌──────────────────────────────────────────────────────────┐
//   │ <            Light                              [ on ]   │  44 px
//   ├──────────────────────────────────────────────────────────┤
//   │ Brightness                                         70 %  │
//   │ [=============================O-----------]              │
//   │ Colour temperature                               4000 K  │
//   │ [warm ---------------O------------------ cool]           │
//   │ [ Manual ]      [ Presence ]      [ Circadian ]          │  only the modes
//   └──────────────────────────────────────────────────────────┘  the driver has
//
//   dual: two separate strips
//   ┌──────────────────────────────────────────────────────────┐
//   │ <            Light                                       │
//   ├──────────────────────────────────────────────────────────┤
//   │ Light 1                                    70 %  [ on ]  │
//   │ [=============================O-----------]              │
//   │ Light 2                                    40 %  [ on ]  │
//   │ [================O------------------------]              │
//   └──────────────────────────────────────────────────────────┘
//
// With no light connected the screen is never opened (Home hides the bulb).
//
// The screen never changes the light itself. Every control emits a request
// (ui_event_set_light / ui_event_set_light_channel); the platform (driver
// link / sim) applies it and publishes the result back through
// ui_state_publish_light(), which is what the widgets render.
//
// The mode buttons are shown only when the driver reports a mode besides
// manual (presence and circadian need sensors the driver does not have yet).

#include "scr_light.h"

#include "../theme/theme.h"
#include "../state/ui_state.h"
#include "../state/ui_events.h"
#include "../navigation.h"
#include "../components/cmp_app_bar.h"

#define BODY_PAD_X      SPACE_MD
#define SLIDER_H        40
#define MODE_BTN_H      48
#define SWITCH_W        56
#define SWITCH_H        30
#define CCT_MIN_K       2700
#define CCT_MAX_K       6500
#define CCT_STEP_K      100

static lv_obj_t       *s_body;          // owner of this instance (teardown hook)
static ui_light_type_t s_built_type;    // layout the widgets below belong to
static lv_obj_t *s_switch[2];           // cct: [0] in the app bar; dual: one per row
static lv_obj_t *s_bri_slider[2];
static lv_obj_t *s_bri_value[2];
static lv_obj_t *s_cct_slider;
static lv_obj_t *s_cct_value;
static lv_obj_t *s_mode_btn[3];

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

static void style_knob(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), LV_PART_KNOB);
    lv_obj_set_style_border_width(o, 3, LV_PART_KNOB);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_BG_BASE), LV_PART_KNOB);
    lv_obj_set_style_border_opa(o, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, LV_PART_KNOB);
}

static void style_bri_slider(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_RAISED), LV_PART_MAIN);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_ACCENT_PRIMARY), LV_PART_INDICATOR);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    style_knob(o);
}

// Track shows the physical warm -> cool range, so it is the same in both themes.
static void style_cct_slider(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(o, lv_color_hex(LIGHT_CCT_WARM), LV_PART_MAIN);
    lv_obj_set_style_bg_grad_color(o, lv_color_hex(LIGHT_CCT_COOL), LV_PART_MAIN);
    lv_obj_set_style_bg_grad_dir(o, LV_GRAD_DIR_HOR, LV_PART_MAIN);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_border_width(o, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_BORDER_SUBTLE), LV_PART_MAIN);
    lv_obj_set_style_border_opa(o, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, LV_PART_INDICATOR);
    style_knob(o);
}

static void style_switch(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_RAISED), LV_PART_MAIN);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_ACCENT_STAND),
                              LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), LV_PART_KNOB);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_pad_all(o, -3, LV_PART_KNOB);
}

static void style_mode_btn(lv_obj_t *o)
{
    bool on = lv_obj_has_state(o, LV_STATE_CHECKED);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(on ? THEME_COLOR_TEXT_PRIMARY
                                                : THEME_COLOR_BG_SURFACE), 0);
    lv_obj_set_style_text_color(o, theme_color(on ? THEME_COLOR_BG_BASE
                                                  : THEME_COLOR_TEXT_PRIMARY), 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, theme_color(on ? THEME_COLOR_TEXT_PRIMARY
                                                    : THEME_COLOR_BORDER_SUBTLE), 0);
    lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, RADIUS_MD, 0);
}

// ---------------------------------------------------------------------------
// State -> widgets
// ---------------------------------------------------------------------------

static void set_checked(lv_obj_t *o, bool on)
{
    if (!o) return;
    if (on) lv_obj_add_state(o, LV_STATE_CHECKED);
    else    lv_obj_remove_state(o, LV_STATE_CHECKED);
}

static void refresh(void)
{
    const ui_state_t *s = ui_state_get();
    const bool    on[2]  = { s->light_on, s->light2_on };
    const uint8_t bri[2] = { s->light_brightness, s->light2_brightness };
    for (int i = 0; i < 2; i++) {
        set_checked(s_switch[i], on[i]);
        if (s_bri_slider[i]) lv_slider_set_value(s_bri_slider[i], bri[i], LV_ANIM_OFF);
        if (s_bri_value[i])  lv_label_set_text_fmt(s_bri_value[i], "%u %%", (unsigned)bri[i]);
    }
    if (s_cct_slider) lv_slider_set_value(s_cct_slider, s->light_cct_k / CCT_STEP_K, LV_ANIM_OFF);
    if (s_cct_value)  lv_label_set_text_fmt(s_cct_value, "%u K", (unsigned)s->light_cct_k);
    for (int i = 0; i < 3; i++) {
        if (!s_mode_btn[i]) continue;
        set_checked(s_mode_btn[i], (int)s->light_mode == i);
        style_mode_btn(s_mode_btn[i]);
    }
}

// The light type changed under the open screen (changed in the driver's
// settings from somewhere else): the layout no longer fits, go back Home.
static void leave_async(void *unused)
{
    (void)unused;
    if (nav_current() == NAV_SCREEN_LIGHT) nav_back();
}

static void on_state_change(ui_state_field_t changed, void *user)
{
    (void)changed; (void)user;
    if (ui_state_get()->light_type != s_built_type) {
        lv_async_call(leave_async, NULL);
        return;
    }
    refresh();
}

static void on_widget_deleted(lv_event_t *e)
{
    // A newer instance of this screen may already own the handles (quick
    // back-and-forth during the slide animation) — only tear down our own.
    if (lv_event_get_target(e) != s_body) return;
    ui_state_unsubscribe(on_state_change, NULL);
    s_body = NULL;
    for (int i = 0; i < 2; i++) s_switch[i] = s_bri_slider[i] = s_bri_value[i] = NULL;
    s_cct_slider = s_cct_value = NULL;
    for (int i = 0; i < 3; i++) s_mode_btn[i] = NULL;
}

// ---------------------------------------------------------------------------
// Widgets -> events
// ---------------------------------------------------------------------------

// Tunable white: every control sends the whole requested state.
static void cb_switch(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) return;
    const ui_state_t *s = ui_state_get();
    bool on = lv_obj_has_state(s_switch[0], LV_STATE_CHECKED);
    ui_event_set_light(on, s->light_brightness, s->light_cct_k, (uint8_t)s->light_mode);
}

static void cb_brightness(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) return;
    const ui_state_t *s = ui_state_get();
    int v = lv_slider_get_value(s_bri_slider[0]);
    // Dragging the brightness up is an obvious "turn it on".
    ui_event_set_light(true, (uint8_t)v, s->light_cct_k, (uint8_t)s->light_mode);
}

static void cb_cct(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) return;
    const ui_state_t *s = ui_state_get();
    int k = lv_slider_get_value(s_cct_slider) * CCT_STEP_K;
    ui_event_set_light(s->light_on, s->light_brightness, (uint16_t)k, (uint8_t)s->light_mode);
}

static void cb_mode(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    const ui_state_t *s = ui_state_get();
    uint8_t mode = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    ui_event_set_light(s->light_on, s->light_brightness, s->light_cct_k, mode);
}

// Two strips: each row sends only its own strip (user data = 0 or 1).
static void cb_ch_switch(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) return;
    const ui_state_t *s = ui_state_get();
    int ch = (int)(uintptr_t)lv_event_get_user_data(e);
    bool on = lv_obj_has_state(s_switch[ch], LV_STATE_CHECKED);
    ui_event_set_light_channel((uint8_t)ch, on,
                               ch == 0 ? s->light_brightness : s->light2_brightness);
}

static void cb_ch_brightness(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) return;
    int ch = (int)(uintptr_t)lv_event_get_user_data(e);
    int v = lv_slider_get_value(s_bri_slider[ch]);
    ui_event_set_light_channel((uint8_t)ch, true, (uint8_t)v);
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

static lv_obj_t *make_switch(lv_obj_t *parent, lv_event_cb_t cb, void *user)
{
    lv_obj_t *sw = lv_switch_create(parent);
    lv_obj_remove_style_all(sw);
    lv_obj_set_size(sw, SWITCH_W, SWITCH_H);
    lv_obj_set_ext_click_area(sw, SPACE_SM);
    theme_attach_refresh(sw, style_switch);
    style_switch(sw);
    lv_obj_add_event_cb(sw, cb, LV_EVENT_VALUE_CHANGED, user);
    return sw;
}

// Caption on the left, live value on the right. Returns the row; *out_val
// is the value label.
static lv_obj_t *make_caption_row(lv_obj_t *parent, const char *caption, lv_obj_t **out_val)
{
    lv_obj_t *row = make_box(parent);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(row, SPACE_MD, 0);

    lv_obj_t *cap = lv_label_create(row);
    lv_label_set_text(cap, caption);
    lv_obj_set_style_text_font(cap, theme_font(THEME_FONT_LABEL), 0);
    lv_obj_set_flex_grow(cap, 1);
    theme_attach_refresh(cap, style_text_secondary);
    style_text_secondary(cap);

    lv_obj_t *val = lv_label_create(row);
    lv_obj_set_style_text_font(val, theme_font(THEME_FONT_HEADING), 0);
    theme_attach_refresh(val, style_text_primary);
    style_text_primary(val);
    *out_val = val;
    return row;
}

static lv_obj_t *make_slider(lv_obj_t *parent, int min, int max,
                             theme_refresh_fn styler, lv_event_cb_t cb, void *user)
{
    lv_obj_t *sl = lv_slider_create(parent);
    lv_obj_remove_style_all(sl);
    // Inset by half the knob so the knob never pokes out of the body column.
    lv_obj_set_size(sl, SCREEN_W - 2 * BODY_PAD_X - SLIDER_H, SLIDER_H);
    lv_obj_set_style_margin_hor(sl, SLIDER_H / 2, 0);
    lv_slider_set_range(sl, min, max);
    theme_attach_refresh(sl, styler);
    styler(sl);
    lv_obj_add_event_cb(sl, cb, LV_EVENT_VALUE_CHANGED, user);
    return sl;
}

static void make_gap(lv_obj_t *body, int h)
{
    lv_obj_t *gap = make_box(body);
    lv_obj_set_size(gap, 1, h);
}

// One tunable-white strip: the switch sits in the app bar.
static void build_cct(lv_obj_t *bar, lv_obj_t *body)
{
    const ui_state_t *s = ui_state_get();

    s_switch[0] = make_switch(bar, cb_switch, NULL);
    lv_obj_align(s_switch[0], LV_ALIGN_RIGHT_MID, -SPACE_MD, 0);

    make_caption_row(body, "Brightness", &s_bri_value[0]);
    s_bri_slider[0] = make_slider(body, 1, 100, style_bri_slider, cb_brightness, NULL);

    make_gap(body, SPACE_XS);

    make_caption_row(body, "Colour temperature", &s_cct_value);
    s_cct_slider = make_slider(body, CCT_MIN_K / CCT_STEP_K, CCT_MAX_K / CCT_STEP_K,
                               style_cct_slider, cb_cct, NULL);

    // Modes: only when the driver has one besides manual.
    if ((s->light_modes & ~(1u << UI_LIGHT_MODE_MANUAL)) == 0) return;

    // Mode row sticks to the bottom of the body.
    lv_obj_t *spacer = make_box(body);
    lv_obj_set_width(spacer, 1);
    lv_obj_set_flex_grow(spacer, 1);

    lv_obj_t *modes = make_box(body);
    lv_obj_set_size(modes, LV_PCT(100), MODE_BTN_H);
    lv_obj_set_flex_flow(modes, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(modes, SPACE_SM, 0);

    static const char *const names[3] = { "Manual", "Presence", "Circadian" };
    for (int i = 0; i < 3; i++) {
        if (!(s->light_modes & (1u << i))) continue;
        lv_obj_t *b = lv_button_create(modes);
        lv_obj_remove_style_all(b);
        lv_obj_set_height(b, MODE_BTN_H);
        lv_obj_set_flex_grow(b, 1);
        theme_attach_refresh(b, style_mode_btn);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, names[i]);
        lv_obj_set_style_text_font(l, theme_font(THEME_FONT_BODY), 0);
        lv_obj_center(l);
        lv_obj_add_event_cb(b, cb_mode, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        s_mode_btn[i] = b;
    }
}

// Two separate strips: a row each, with its own switch and brightness.
static void build_dual(lv_obj_t *body)
{
    static const char *const names[2] = { "Light 1", "Light 2" };
    for (int i = 0; i < 2; i++) {
        if (i) make_gap(body, SPACE_MD);
        lv_obj_t *row = make_caption_row(body, names[i], &s_bri_value[i]);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        s_switch[i] = make_switch(row, cb_ch_switch, (void *)(uintptr_t)i);
        s_bri_slider[i] = make_slider(body, 1, 100, style_bri_slider, cb_ch_brightness,
                                      (void *)(uintptr_t)i);
    }
}

void scr_light_create(lv_obj_t *parent)
{
    if (!parent) return;
    lv_obj_clean(parent);

    theme_attach_refresh(parent, style_screen);
    style_screen(parent);

    lv_obj_t *bar = cmp_app_bar_create(parent, "Light");

    lv_obj_t *body = make_box(parent);
    lv_obj_set_size(body, SCREEN_W, SCREEN_H - CMP_APP_BAR_H);
    lv_obj_align(body, LV_ALIGN_TOP_MID, 0, CMP_APP_BAR_H);
    lv_obj_set_style_pad_hor(body, BODY_PAD_X, 0);
    lv_obj_set_style_pad_ver(body, SPACE_MD, 0);
    lv_obj_set_style_pad_row(body, SPACE_SM, 0);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(body, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_add_event_cb(body, on_widget_deleted, LV_EVENT_DELETE, NULL);

    // lv_obj_clean() above already ran the teardown of an older instance.
    for (int i = 0; i < 2; i++) s_switch[i] = s_bri_slider[i] = s_bri_value[i] = NULL;
    s_cct_slider = s_cct_value = NULL;
    for (int i = 0; i < 3; i++) s_mode_btn[i] = NULL;
    s_body       = body;
    s_built_type = ui_state_get()->light_type;

    if (s_built_type == UI_LIGHT_TYPE_DUAL) build_dual(body);
    else                                    build_cct(bar, body);

    refresh();

    ui_state_unsubscribe(on_state_change, NULL);
    ui_state_subscribe(UI_STATE_FIELD_LIGHT, on_state_change, NULL);
}

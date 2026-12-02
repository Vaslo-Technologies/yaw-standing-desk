// Settings screen.
//
// Root page: six category tiles (icon, title, one-line summary).
//
//   ┌──────────────────────────────────────────────────────────┐
//   │ <                Settings                                │  44 px
//   ├──────────────────────────────────────────────────────────┤
//   │ ┌──────────┐ ┌──────────┐ ┌──────────┐                   │
//   │ │ Display  │ │ Controls │ │ Desk     │                   │
//   │ └──────────┘ └──────────┘ └──────────┘                   │
//   │ ┌──────────┐ ┌──────────┐ ┌──────────┐                   │
//   │ │ Light    │ │ Network  │ │ System   │                   │
//   │ └──────────┘ └──────────┘ └──────────┘                   │
//   └──────────────────────────────────────────────────────────┘
//
// A tile opens its category page: the same app bar with the category name
// and a scrollable list of rows. Back on a category page returns to the
// tiles, back on the tiles returns Home.
//
//   Display   Theme, accents, Home layout, Brightness, Screen off (+ Auto)
//   Controls  Control mode, 2-finger swipe up / down, Preset order
//   Desk      Soft limits, Desk calibration, Real height
//   Light     What is connected (None / Tunable white strip / Two separate
//             strips), then for a connected light: Fade, Slider at 0 %,
//             Swap warm / cool (tunable white only)
//   Network   Wi-Fi > (list + join), Name > (keyboard), Address, IP,
//             Bluetooth, MQTT, Desk link (status)
//   System    Units, Setup guide, Touch calibration, About
//
// One rule per kind of row, so the user can tell what a tap will do:
//   chevron >        opens a list or another screen
//   segmented [a|b]  2-4 short options, picked in place
//   switch           on / off, the whole row toggles it
//   button (Reset)   a one-off action; may ask for confirmation
//   plain value      status only, not tappable

#include "scr_settings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../theme/theme.h"
#include "../state/ui_state.h"
#include "../state/ui_events.h"
#include "../navigation.h"
#include "../components/cmp_keyboard.h"
#include "../components/cmp_numpad.h"
#include "scr_setup.h"
#include "scr_wifi.h"

typedef enum {
    PAGE_ROOT = 0,
    PAGE_DISPLAY,
    PAGE_CONTROLS,
    PAGE_DESK,
    PAGE_NETWORK,
    PAGE_SYSTEM,
    PAGE_LIGHT,
} settings_page_t;

// Which page scr_settings_create() builds. Survives the rebuilds that follow
// every changed setting, and the round trip to the Soft limits screen.
static settings_page_t s_page = PAGE_ROOT;

static void rebuild_settings_async(void *unused);

#define APP_BAR_H   44
#define ROW_H       60
#define TILE_GAP    SPACE_SM
#define TILE_PAD    12
#define SEG_H       48   // segmented control inside a 60 px row
#define SWATCH_D    40
#define SWATCH_GAP  6
#define NET_VALUE_MAX_W 300   // Network page values (names up to 32 chars)
// Sanity range for a tape-measured desk height.

static void style_screen(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_BASE), 0);
}

static void style_text_primary(lv_obj_t *o)
{
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
}

static void style_text_secondary(lv_obj_t *o)
{
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_SECONDARY), 0);
}

static void style_app_bar(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_SURFACE), 0);
    lv_obj_set_style_border_side(o, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_BORDER_SUBTLE), 0);
    lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
}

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

static void style_icon_button(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_RAISED), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_ACCENT_PRIMARY), LV_STATE_PRESSED);
    lv_obj_set_style_radius(o, 0, 0);
}

// ---------------------------------------------------------------------------
// Callbacks
// ---------------------------------------------------------------------------

static void cb_back(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    if (s_page != PAGE_ROOT) {
        s_page = PAGE_ROOT;
        lv_async_call(rebuild_settings_async, NULL);
        return;
    }
    nav_back();
}

// Rebuilding the entire screen tree from inside an event callback is unsafe:
// the widget firing the event would be free()'d before the LVGL event
// dispatcher returns. lv_async_call() defers the work to the next timer tick.
static void rebuild_settings_async(void *unused)
{
    (void)unused;
    lv_obj_t *scr = lv_screen_active();
    if (scr) scr_settings_create(scr);
}

// Accent pickers. Indices map 1:1 to theme_accent_t. Picking the colour the
// other accent already uses swaps the two, so they never end up identical.
static void on_accent_picked(int idx, void *user)
{
    if (idx < 0 || idx >= THEME_ACCENT__COUNT) return;
    const ui_state_t *s = ui_state_get();
    bool    secondary = (user != NULL);
    uint8_t p = s->accent_primary;
    uint8_t q = s->accent_secondary;
    if (secondary) {
        if ((uint8_t)idx == p) p = q;
        q = (uint8_t)idx;
    } else {
        if ((uint8_t)idx == q) q = p;
        p = (uint8_t)idx;
    }
    ui_state_publish_accents(p, q);
    ui_event_ui_prefs_changed();
    lv_async_call(rebuild_settings_async, NULL);
}

// Restore identity permutation — display order matches slot id again, so the
// preset row reads as it did before any drag-reorder. Driver state is not
// touched (the order lives only on the panel).
static void cb_restore_preset_order(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    uint8_t identity[UI_PRESET_COUNT];
    for (uint8_t i = 0; i < UI_PRESET_COUNT; i++) identity[i] = i;
    ui_state_publish_preset_order(identity);
    lv_async_call(rebuild_settings_async, NULL);
}

// Emit a "recalibrate touch" event. The firmware handler clears the stored
// calibration in NVS and reboots; on the next boot the calibration screen
// runs before the home UI is built.
static void cb_recalibrate_touch(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    ui_event_start_calibration();
}

static void cb_open_soft_limits(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    // Soft limits are mm values — meaningless (and driver-rejected)
    // until the endstop calibration exists.
    const ui_state_t *s = ui_state_get();
    if (!s->calibrated) return;
    // Opening the editor settles the setup guide's "soft limits" step.
    if (s->setup_todo & UI_SETUP_LIMITS) {
        ui_state_publish_setup((uint8_t)(s->setup_todo & ~UI_SETUP_LIMITS), s->setup_skipped);
        ui_event_ui_prefs_changed();
    }
    nav_goto(NAV_SCREEN_SOFT_LIMITS);
}

// ---------------------------------------------------------------------------
// "Desk calibration" — confirm + reset the driver's endstop calibration.
// The driver forgets both travel ends and zeroes its encoders; the user
// then drives the desk all the way down and up to recapture them.
// ---------------------------------------------------------------------------

static lv_obj_t *s_dc_overlay;   // NULL when closed

static void dc_on_overlay_deleted(lv_event_t *e)
{
    (void)e;
    s_dc_overlay = NULL;
}

static void dc_destroy_async(void *unused)
{
    (void)unused;
    if (s_dc_overlay) lv_obj_delete(s_dc_overlay);
}

static void dc_close(void)
{
    lv_async_call(dc_destroy_async, NULL);
}

static void cb_dc_cancel(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    dc_close();
}

static void cb_dc_confirm(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    ui_event_start_desk_calibration();
    dc_close();
    lv_async_call(rebuild_settings_async, NULL);
}

static void cb_desk_calibration(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    if (s_dc_overlay) return;
    if (!ui_state_get()->calibrated) {
        scr_setup_begin(true);
        nav_goto(NAV_SCREEN_SETUP);
        return;
    }

    lv_obj_t *ov = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(ov);
    lv_obj_set_size(ov, SCREEN_W, SCREEN_H);
    lv_obj_set_style_bg_color(ov, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(ov, LV_OPA_60, 0);
    lv_obj_add_flag(ov, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(ov, dc_on_overlay_deleted, LV_EVENT_DELETE, NULL);
    lv_obj_add_event_cb(ov, cb_dc_cancel, LV_EVENT_CLICKED, NULL);
    s_dc_overlay = ov;

    lv_obj_t *card = lv_obj_create(ov);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, SCREEN_W - 2 * SPACE_LG, LV_SIZE_CONTENT);
    lv_obj_align(card, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(card, theme_color(THEME_COLOR_BG_SURFACE), 0);
    lv_obj_set_style_radius(card, RADIUS_MD, 0);
    lv_obj_set_style_pad_all(card, SPACE_MD, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(card, SPACE_MD, 0);

    lv_obj_t *title = lv_label_create(card);
    lv_label_set_text(title, "Recalibrate desk?");
    lv_obj_set_style_text_font(title, theme_font(THEME_FONT_TITLE), 0);
    style_text_primary(title);

    lv_obj_t *hint = lv_label_create(card);
    lv_label_set_text(hint,
        "The desk will forget its travel ends. After confirming,\n"
        "drive it all the way DOWN and all the way UP so it can\n"
        "capture them again. Presets stay saved.");
    lv_obj_set_style_text_font(hint, theme_font(THEME_FONT_LABEL), 0);
    lv_obj_set_width(hint, LV_PCT(100));
    lv_label_set_long_mode(hint, LV_LABEL_LONG_WRAP);
    style_text_secondary(hint);

    lv_obj_t *btn_row = lv_obj_create(card);
    lv_obj_remove_style_all(btn_row);
    lv_obj_set_size(btn_row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(btn_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btn_row, LV_FLEX_ALIGN_END,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(btn_row, SPACE_MD, 0);

    lv_obj_t *cancel = lv_button_create(btn_row);
    lv_obj_remove_style_all(cancel);
    lv_obj_set_style_pad_all(cancel, SPACE_SM + 4, 0);
    lv_obj_set_style_radius(cancel, RADIUS_SM, 0);
    lv_obj_set_style_bg_opa(cancel, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(cancel, theme_color(THEME_COLOR_BG_RAISED), 0);
    lv_obj_t *cl = lv_label_create(cancel);
    lv_label_set_text(cl, "Cancel");
    lv_obj_set_style_text_font(cl, theme_font(THEME_FONT_BODY), 0);
    style_text_primary(cl);
    lv_obj_add_event_cb(cancel, cb_dc_cancel, LV_EVENT_CLICKED, NULL);

    lv_obj_t *ok = lv_button_create(btn_row);
    lv_obj_remove_style_all(ok);
    lv_obj_set_style_pad_all(ok, SPACE_SM + 4, 0);
    lv_obj_set_style_radius(ok, RADIUS_SM, 0);
    lv_obj_set_style_bg_opa(ok, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(ok, theme_color(THEME_COLOR_ACCENT_DANGER), 0);
    lv_obj_t *okl = lv_label_create(ok);
    lv_label_set_text(okl, "Recalibrate");
    lv_obj_set_style_text_font(okl, theme_font(THEME_FONT_BODY), 0);
    lv_obj_set_style_text_color(okl, theme_color(THEME_COLOR_TEXT_ON_ACCENT), 0);
    lv_obj_add_event_cb(ok, cb_dc_confirm, LV_EVENT_CLICKED, NULL);
}

// "Real height" row: the two-step measurement lives on its own screen
// (scr_real_height.c) so the desk can be moved between the two points.
static void cb_add_real_height(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    if (!ui_state_get()->calibrated) return;
    nav_goto(NAV_SCREEN_REAL_HEIGHT);
}

static void cb_gestures(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    nav_goto(NAV_SCREEN_GESTURES);
}

// ---------------------------------------------------------------------------
// Builders — shared
// ---------------------------------------------------------------------------

static const char *page_title(void)
{
    switch (s_page) {
        case PAGE_DISPLAY:  return "Display";
        case PAGE_CONTROLS: return "Controls";
        case PAGE_DESK:     return "Desk";
        case PAGE_NETWORK:  return "Network";
        case PAGE_SYSTEM:   return "System";
        case PAGE_LIGHT:    return "Light";
        case PAGE_ROOT:
        default:            return "Settings";
    }
}

static void build_app_bar(lv_obj_t *parent)
{
    lv_obj_t *bar = lv_obj_create(parent);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, SCREEN_W, APP_BAR_H);
    lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    theme_attach_refresh(bar, style_app_bar);
    style_app_bar(bar);

    // Back button (left). Wider than the bar is tall — easier to hit.
    lv_obj_t *back = lv_button_create(bar);
    lv_obj_remove_style_all(back);
    lv_obj_set_size(back, MIN_TOUCH_TARGET, APP_BAR_H);
    lv_obj_align(back, LV_ALIGN_LEFT_MID, 0, 0);
    theme_attach_refresh(back, style_icon_button);
    style_icon_button(back);
    lv_obj_t *back_icon = lv_label_create(back);
    lv_label_set_text(back_icon, LV_SYMBOL_LEFT);
    lv_obj_set_style_text_font(back_icon, theme_font(THEME_FONT_HEADING), 0);
    lv_obj_center(back_icon);
    lv_obj_add_event_cb(back, cb_back, LV_EVENT_CLICKED, NULL);

    // Title
    lv_obj_t *title = lv_label_create(bar);
    lv_label_set_text(title, page_title());
    lv_obj_set_style_text_font(title, theme_font(THEME_FONT_TITLE), 0);
    lv_obj_align(title, LV_ALIGN_CENTER, 0, 0);
    theme_attach_refresh(title, style_text_primary);
    style_text_primary(title);
}

// Make one settings row: label on left, value on right. Rows with a handler
// are tappable and get a chevron; rows without one are plain status lines.
static void make_row(lv_obj_t *parent, const char *label, const char *value,
                     lv_event_cb_t on_click)
{
    lv_obj_t *row = lv_button_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, SCREEN_W, ROW_H);
    theme_attach_refresh(row, style_row);
    style_row(row);
    lv_obj_set_style_pad_left(row, SPACE_MD, 0);
    lv_obj_set_style_pad_right(row, SPACE_MD, 0);

    lv_obj_t *lbl = lv_label_create(row);
    lv_label_set_text(lbl, label);
    lv_obj_set_style_text_font(lbl, theme_font(THEME_FONT_BODY), 0);
    lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 0, 0);
    theme_attach_refresh(lbl, style_text_primary);
    style_text_primary(lbl);

    lv_obj_t *val = lv_label_create(row);
    lv_label_set_text(val, value);
    lv_obj_set_style_text_font(val, theme_font(THEME_FONT_BODY), 0);
    lv_obj_align(val, LV_ALIGN_RIGHT_MID, on_click ? -SPACE_LG : 0, 0);
    theme_attach_refresh(val, style_text_secondary);
    style_text_secondary(val);

    if (on_click) {
        lv_obj_t *chev = lv_label_create(row);
        lv_label_set_text(chev, LV_SYMBOL_RIGHT);
        lv_obj_set_style_text_font(chev, theme_font(THEME_FONT_LABEL), 0);
        lv_obj_align(chev, LV_ALIGN_RIGHT_MID, 0, 0);
        theme_attach_refresh(chev, style_text_secondary);
        style_text_secondary(chev);
        lv_obj_add_event_cb(row, on_click, LV_EVENT_CLICKED, NULL);
    } else {
        lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
    }
}

// Row shell with the label on the left; controls are appended to the right
// by flex (label grows).
static lv_obj_t *make_row_shell(lv_obj_t *parent, const char *label)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, SCREEN_W, ROW_H);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
    theme_attach_refresh(row, style_row);
    style_row(row);
    lv_obj_set_style_pad_left(row, SPACE_MD, 0);
    lv_obj_set_style_pad_right(row, SPACE_MD, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, SPACE_MD, 0);

    lv_obj_t *lbl = lv_label_create(row);
    lv_label_set_text(lbl, label);
    lv_obj_set_style_text_font(lbl, theme_font(THEME_FONT_BODY), 0);
    lv_obj_set_flex_grow(lbl, 1);
    theme_attach_refresh(lbl, style_text_primary);
    style_text_primary(lbl);
    return row;
}

static lv_obj_t *add_value(lv_obj_t *row, const char *value)
{
    lv_obj_t *val = lv_label_create(row);
    lv_label_set_text(val, value);
    lv_obj_set_style_text_font(val, theme_font(THEME_FONT_BODY), 0);
    theme_attach_refresh(val, style_text_secondary);
    style_text_secondary(val);
    return val;
}

// --- Action row: value + a button-looking pill. The whole row is the touch
// target; the pill only says what will happen.
static void style_pill(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_RAISED), 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_BORDER_STRONG), 0);
    lv_obj_set_style_radius(o, RADIUS_PILL, 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
}

// Pass as `value` to show a green check instead of words ("done", "ok").
static const char VALUE_OK[] = "\x01";

static void style_success(lv_obj_t *o)
{
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_ACCENT_SUCCESS), 0);
}

static void add_check(lv_obj_t *row)
{
    lv_obj_t *c = lv_label_create(row);
    lv_label_set_text(c, LV_SYMBOL_OK);
    lv_obj_set_style_text_font(c, theme_font(THEME_FONT_HEADING), 0);
    theme_attach_refresh(c, style_success);
    style_success(c);
}

static void make_check_row(lv_obj_t *parent, const char *label)
{
    add_check(make_row_shell(parent, label));
}

static void make_action_row(lv_obj_t *parent, const char *label, const char *value,
                            const char *action, lv_event_cb_t on_click)
{
    lv_obj_t *row = make_row_shell(parent, label);
    if (value == VALUE_OK)      add_check(row);
    else if (value && value[0]) add_value(row, value);
    lv_obj_t *pill = lv_obj_create(row);
    lv_obj_remove_style_all(pill);
    lv_obj_remove_flag(pill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(pill, LV_SIZE_CONTENT, 40);
    lv_obj_set_style_pad_hor(pill, SPACE_MD, 0);
    theme_attach_refresh(pill, style_pill);
    style_pill(pill);
    lv_obj_t *t = lv_label_create(pill);
    lv_label_set_text(t, action);
    lv_obj_set_style_text_font(t, theme_font(THEME_FONT_LABEL_STRONG), 0);
    lv_obj_center(t);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(row, on_click, LV_EVENT_CLICKED, NULL);
}

// --- Segmented control: 2-4 short options, picked in place.
typedef void (*seg_pick_fn)(int idx);

static void style_segments(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_SURFACE), 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_BORDER_SUBTLE), 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_SECONDARY), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_RAISED),
                              LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_ACCENT_PRIMARY),
                              LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_ON_ACCENT), LV_PART_ITEMS | LV_STATE_CHECKED);
}

static void cb_segment(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) return;
    lv_obj_t *m = lv_event_get_target_obj(e);
    uint32_t idx = lv_buttonmatrix_get_selected_button(m);
    if (idx == LV_BUTTONMATRIX_BUTTON_NONE) return;
    seg_pick_fn fn = (seg_pick_fn)lv_event_get_user_data(e);
    if (fn) fn((int)idx);
}

static void make_segment_row(lv_obj_t *parent, const char *label,
                             const char *const *map, int count, int selected,
                             int seg_w, seg_pick_fn on_pick)
{
    lv_obj_t *row = make_row_shell(parent, label);
    lv_obj_t *m = lv_buttonmatrix_create(row);
    lv_obj_remove_style_all(m);
    lv_obj_set_size(m, count * seg_w + (count - 1) * SPACE_XS + 2 * SPACE_XS, SEG_H);
    lv_obj_set_style_radius(m, RADIUS_MD, 0);
    lv_obj_set_style_pad_all(m, SPACE_XS, 0);
    lv_obj_set_style_pad_column(m, SPACE_XS, 0);
    lv_obj_set_style_radius(m, RADIUS_SM, LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(m, LV_OPA_TRANSP, LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(m, LV_OPA_COVER, LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(m, LV_OPA_COVER, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_font(m, theme_font(THEME_FONT_LABEL_STRONG), LV_PART_ITEMS);
    lv_buttonmatrix_set_map(m, map);
    lv_buttonmatrix_set_button_ctrl_all(m, LV_BUTTONMATRIX_CTRL_CHECKABLE);
    lv_buttonmatrix_set_one_checked(m, true);
    if (selected >= 0 && selected < count) {
        lv_buttonmatrix_set_button_ctrl(m, (uint32_t)selected, LV_BUTTONMATRIX_CTRL_CHECKED);
    }
    theme_attach_refresh(m, style_segments);
    style_segments(m);
    lv_obj_add_event_cb(m, cb_segment, LV_EVENT_VALUE_CHANGED, (void *)on_pick);
}

// --- Switch row: the whole row toggles the switch.
typedef void (*switch_fn)(bool on);

static void style_switch(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_RAISED), 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_BORDER_STRONG), 0);
    lv_obj_set_style_radius(o, RADIUS_PILL, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_ACCENT_PRIMARY),
                              LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_set_style_radius(o, RADIUS_PILL, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_bg_color(o, lv_color_white(), LV_PART_KNOB);
    lv_obj_set_style_radius(o, RADIUS_PILL, LV_PART_KNOB);
    lv_obj_set_style_pad_all(o, -4, LV_PART_KNOB);
}

static void cb_switch_row(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    lv_obj_t *row = lv_event_get_current_target_obj(e);
    lv_obj_t *sw  = lv_obj_get_child(row, -1);
    bool on = !lv_obj_has_state(sw, LV_STATE_CHECKED);
    if (on) lv_obj_add_state(sw, LV_STATE_CHECKED);
    else    lv_obj_remove_state(sw, LV_STATE_CHECKED);
    switch_fn fn = (switch_fn)lv_event_get_user_data(e);
    if (fn) fn(on);
}

static void make_switch_row(lv_obj_t *parent, const char *label, bool on, switch_fn fn)
{
    lv_obj_t *row = make_row_shell(parent, label);
    lv_obj_t *sw = lv_switch_create(row);
    lv_obj_remove_style_all(sw);
    lv_obj_remove_flag(sw, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(sw, 56, 32);
    if (on) lv_obj_add_state(sw, LV_STATE_CHECKED);
    theme_attach_refresh(sw, style_switch);
    style_switch(sw);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(row, cb_switch_row, LV_EVENT_CLICKED, (void *)fn);
}

// --- Accent swatches. Colour comes from the swatch's index in its strip so
// the theme refresh can recolour it without per-object user data.
static void style_swatch(lv_obj_t *o)
{
    lv_obj_set_style_bg_color(o, theme_accent_color((theme_accent_t)lv_obj_get_index(o)), 0);
    lv_obj_set_style_outline_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
}

static void cb_swatch(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    uintptr_t v = (uintptr_t)lv_event_get_user_data(e);
    on_accent_picked((int)(v & 0xFF), (v & 0x100) ? (void *)(uintptr_t)1 : NULL);
}

static void make_swatch_row(lv_obj_t *parent, const char *label, uint8_t selected,
                            bool secondary)
{
    lv_obj_t *row = make_row_shell(parent, label);
    lv_obj_t *strip = lv_obj_create(row);
    lv_obj_remove_style_all(strip);
    lv_obj_remove_flag(strip, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(strip, LV_OBJ_FLAG_CLICKABLE);
    // Explicit width: a content-sized flex box packed to the END collapses.
    lv_obj_set_size(strip, THEME_ACCENT__COUNT * SWATCH_D +
                           (THEME_ACCENT__COUNT - 1) * (SWATCH_GAP + 4) + 8, ROW_H);
    lv_obj_set_flex_flow(strip, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(strip, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(strip, SWATCH_GAP + 4, 0);
    lv_obj_set_style_pad_hor(strip, 4, 0);
    for (uint8_t i = 0; i < THEME_ACCENT__COUNT; i++) {
        lv_obj_t *sw = lv_button_create(strip);
        lv_obj_remove_style_all(sw);
        lv_obj_set_size(sw, SWATCH_D, SWATCH_D);
        lv_obj_set_ext_click_area(sw, (SWATCH_GAP + 4) / 2);
        lv_obj_set_style_radius(sw, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, 0);
        lv_obj_set_style_outline_opa(sw, LV_OPA_COVER, 0);
        lv_obj_set_style_outline_pad(sw, 2, 0);
        lv_obj_set_style_outline_width(sw, i == selected ? 3 : 0, 0);
        theme_attach_refresh(sw, style_swatch);
        style_swatch(sw);
        lv_obj_add_event_cb(sw, cb_swatch, LV_EVENT_CLICKED,
                            (void *)(uintptr_t)(i | (secondary ? 0x100 : 0)));
    }
}

static void pick_theme(int idx)
{
    ui_state_publish_theme_pref((ui_theme_pref_t)idx);
    ui_event_ui_prefs_changed();
}

static void pick_layout(int idx)
{
    ui_state_publish_home_layout((ui_home_layout_t)idx);
    ui_event_ui_prefs_changed();
}

static void pick_control(int idx)
{
    ui_state_publish_control_mode((ui_control_mode_t)idx);
}

static void pick_units(int idx)
{
    ui_state_publish_units((ui_units_t)idx);
}

static void pick_zero(int idx)
{
    const ui_state_t *s = ui_state_get();
    ui_state_publish_light_prefs(s->light_fade, s->light_swap_cct, idx == 0);
    ui_event_ui_prefs_changed();
}

static void set_fade(bool on)
{
    const ui_state_t *s = ui_state_get();
    ui_state_publish_light_prefs(on, s->light_swap_cct, s->light_zero_off);
    ui_event_ui_prefs_changed();
}

static void set_swap(bool on)
{
    const ui_state_t *s = ui_state_get();
    ui_state_publish_light_prefs(s->light_fade, on, s->light_zero_off);
    ui_event_ui_prefs_changed();
}

// --- Slider row: continuous value, live preview while dragging. The value
// is applied on every change (the platform previews it) and persisted once,
// when the finger lifts.
typedef void (*slider_fn)(int value, bool final);

static void style_slider(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_RAISED), 0);
    lv_obj_set_style_radius(o, RADIUS_PILL, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_ACCENT_PRIMARY), LV_PART_INDICATOR);
    lv_obj_set_style_radius(o, RADIUS_PILL, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_bg_color(o, lv_color_white(), LV_PART_KNOB);
    lv_obj_set_style_border_width(o, 1, LV_PART_KNOB);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_BORDER_STRONG), LV_PART_KNOB);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_pad_all(o, 6, LV_PART_KNOB);
}

static void cb_slider(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *sl  = lv_event_get_target_obj(e);
    lv_obj_t *val = lv_obj_get_sibling(sl, 1);      // "80 %" label after the slider
    int v = lv_slider_get_value(sl);
    if (code == LV_EVENT_VALUE_CHANGED && val) {
        char buf[8];
        lv_snprintf(buf, sizeof(buf), "%d %%", v);
        if (strcmp(lv_label_get_text(val), buf) != 0) lv_label_set_text(val, buf);
    }
    slider_fn fn = (slider_fn)lv_event_get_user_data(e);
    if (!fn) return;
    if (code == LV_EVENT_VALUE_CHANGED) fn(v, false);
    if (code == LV_EVENT_RELEASED)      fn(v, true);
}

static void make_slider_row(lv_obj_t *parent, const char *label, int min, int max,
                            int value, slider_fn fn)
{
    lv_obj_t *row = make_row_shell(parent, label);
    lv_obj_t *sl = lv_slider_create(row);
    lv_obj_remove_style_all(sl);
    lv_obj_set_size(sl, 220, 8);
    lv_obj_set_ext_click_area(sl, (ROW_H - 8) / 2);   // whole row height is the target
    lv_slider_set_range(sl, min, max);
    lv_slider_set_value(sl, value, LV_ANIM_OFF);
    theme_attach_refresh(sl, style_slider);
    style_slider(sl);
    char buf[8];
    lv_snprintf(buf, sizeof(buf), "%d %%", value);
    lv_obj_t *val = add_value(row, buf);
    lv_obj_set_width(val, 52);
    lv_obj_set_style_text_align(val, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_add_event_cb(sl, cb_slider, LV_EVENT_VALUE_CHANGED, (void *)fn);
    lv_obj_add_event_cb(sl, cb_slider, LV_EVENT_RELEASED, (void *)fn);
}

static void set_brightness(int v, bool final)
{
    const ui_state_t *s = ui_state_get();
    ui_state_publish_display_prefs((uint8_t)v, s->disp_timeout_s, s->disp_auto);
    if (final) ui_event_ui_prefs_changed();
}

static const uint16_t k_timeouts_s[] = { 0, 60, 300, 900 };

static int timeout_index(uint16_t t)
{
    for (int i = 0; i < 4; i++) if (k_timeouts_s[i] == t) return i;
    return 2;
}

static void pick_timeout(int idx)
{
    const ui_state_t *s = ui_state_get();
    ui_state_publish_display_prefs(s->disp_brightness, k_timeouts_s[idx], s->disp_auto);
    ui_event_ui_prefs_changed();
}

static void set_auto_brightness(bool on)
{
    const ui_state_t *s = ui_state_get();
    ui_state_publish_display_prefs(s->disp_brightness, s->disp_timeout_s, on);
    ui_event_ui_prefs_changed();
    lv_async_call(rebuild_settings_async, NULL);   // Brightness row hides / shows
}

static const char *const s_seg_timeout[] = { "Never", "1 min", "5 min", "15 min", "" };
static const char *const s_seg_theme[]   = { "Dark", "Light", "Auto", "" };
static const char *const s_seg_layout[]  = { "Ring", "Tiles", "" };
static const char *const s_seg_control[] = { "Shifter", "Buttons", "" };
static const char *const s_seg_units[]   = { "mm", "cm", "in", "ft", "" };
static const char *const s_seg_zero[]    = { "Off", "Minimum", "" };

static lv_obj_t *make_list(lv_obj_t *parent)
{
    lv_obj_t *list = lv_obj_create(parent);
    lv_obj_remove_style_all(list);
    lv_obj_set_size(list, SCREEN_W, SCREEN_H - APP_BAR_H);
    lv_obj_align(list, LV_ALIGN_TOP_MID, 0, APP_BAR_H);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(list, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    return list;
}

// ---------------------------------------------------------------------------
// Builders — root (category tiles)
// ---------------------------------------------------------------------------

static void style_tile(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_SURFACE), 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_RAISED), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_BORDER_SUBTLE), 0);
    lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, RADIUS_LG, 0);
}

static void style_tile_icon(lv_obj_t *o)
{
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_ACCENT_PRIMARY), 0);
}

static void cb_open_page(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    s_page = (settings_page_t)(uintptr_t)lv_event_get_user_data(e);
    lv_async_call(rebuild_settings_async, NULL);
}

static void style_badge(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_ACCENT_WARNING), 0);
}

static void cb_run_setup(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    scr_setup_begin(true);
    nav_goto(NAV_SCREEN_SETUP);
}

// `badge` puts a warning dot in the tile's corner: something in this category
// still needs the user (same meaning as the dot on Home's settings button).
static void make_tile(lv_obj_t *grid, int w, int h, const char *symbol,
                      const char *title, const char *summary, bool badge,
                      lv_event_cb_t cb, void *user)
{
    lv_obj_t *t = lv_button_create(grid);
    lv_obj_remove_style_all(t);
    lv_obj_set_size(t, w, h);
    lv_obj_set_style_pad_all(t, TILE_PAD, 0);
    lv_obj_set_style_pad_row(t, SPACE_XS, 0);
    lv_obj_set_flex_flow(t, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(t, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    theme_attach_refresh(t, style_tile);
    style_tile(t);
    lv_obj_add_event_cb(t, cb, LV_EVENT_CLICKED, user);

    lv_obj_t *icon = lv_label_create(t);
    lv_label_set_text(icon, symbol);
    lv_obj_set_style_text_font(icon, theme_font(THEME_FONT_ICON_LG), 0);
    theme_attach_refresh(icon, style_tile_icon);
    style_tile_icon(icon);

    // Pushes title + summary to the bottom of the tile.
    lv_obj_t *spacer = lv_obj_create(t);
    lv_obj_remove_style_all(spacer);
    lv_obj_remove_flag(spacer, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_width(spacer, 1);
    lv_obj_set_flex_grow(spacer, 1);

    lv_obj_t *name = lv_label_create(t);
    lv_label_set_text(name, title);
    lv_obj_set_style_text_font(name, theme_font(THEME_FONT_LABEL_STRONG), 0);
    theme_attach_refresh(name, style_text_primary);
    style_text_primary(name);

    lv_obj_t *sum = lv_label_create(t);
    lv_label_set_text(sum, summary);
    lv_obj_set_style_text_font(sum, theme_font(THEME_FONT_TINY), 0);
    lv_label_set_long_mode(sum, LV_LABEL_LONG_DOT);
    lv_obj_set_width(sum, w - 2 * TILE_PAD - 2);
    theme_attach_refresh(sum, style_text_secondary);
    style_text_secondary(sum);

    if (badge) {
        lv_obj_t *dot = lv_obj_create(t);
        lv_obj_remove_style_all(dot);
        lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(dot, LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_obj_set_size(dot, 10, 10);
        lv_obj_align(dot, LV_ALIGN_TOP_RIGHT, 0, 0);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        theme_attach_refresh(dot, style_badge);
        style_badge(dot);
    }
}

static void build_root(lv_obj_t *parent)
{
    const ui_state_t *s = ui_state_get();

    lv_obj_t *grid = lv_obj_create(parent);
    lv_obj_remove_style_all(grid);
    lv_obj_set_size(grid, SCREEN_W, SCREEN_H - APP_BAR_H);
    lv_obj_align(grid, LV_ALIGN_TOP_MID, 0, APP_BAR_H);
    lv_obj_remove_flag(grid, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_pad_all(grid, TILE_PAD, 0);
    lv_obj_set_style_pad_row(grid, TILE_GAP, 0);
    lv_obj_set_style_pad_column(grid, TILE_GAP, 0);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(grid, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    const int w = (SCREEN_W - 2 * TILE_PAD - 2 * TILE_GAP) / 3;
    const int h = (SCREEN_H - APP_BAR_H - 2 * TILE_PAD - TILE_GAP) / 2;
    char buf[48];
    const uint8_t setup_open = ui_state_setup_open();

    static const char *const theme_short[] = { "Dark", "Light", "Auto" };
    snprintf(buf, sizeof(buf), "%s, %s", theme_short[s->theme_pref],
             s->home_layout == UI_HOME_LAYOUT_TILES ? "tiles" : "ring");
    make_tile(grid, w, h, THEME_SYMBOL_PALETTE, "Display", buf, false,
              cb_open_page, (void *)(uintptr_t)PAGE_DISPLAY);

    snprintf(buf, sizeof(buf), "%s, %s",
             s->control_mode == UI_CONTROL_SHIFTER ? "Shifter" : "Buttons",
             s->gesture_mode == UI_GESTURE_MODE_LADDER ? "ladder" : "fixed gestures");
    make_tile(grid, w, h, THEME_SYMBOL_SLIDERS, "Controls", buf,
              false, cb_open_page, (void *)(uintptr_t)PAGE_CONTROLS);

    if (s->calibrated) {
        char lo[12], hi[12];
        ui_units_format_value(lo, sizeof(lo), s->soft_min_mm, s->units);
        ui_units_format_value(hi, sizeof(hi), s->soft_max_mm, s->units);
        snprintf(buf, sizeof(buf), "%s - %s %s", lo, hi, ui_units_suffix(s->units));
    } else {
        snprintf(buf, sizeof(buf), "Not calibrated");
    }
    make_tile(grid, w, h, THEME_SYMBOL_UPDOWN, "Desk", buf,
              (setup_open & (UI_SETUP_CALIBRATION | UI_SETUP_LIMITS)) != 0,
              cb_open_page, (void *)(uintptr_t)PAGE_DESK);

    make_tile(grid, w, h, THEME_SYMBOL_BULB, "Light",
              s->light_type == UI_LIGHT_TYPE_CCT  ? "Tunable white" :
              s->light_type == UI_LIGHT_TYPE_DUAL ? "Two strips" : "Not connected", false,
              cb_open_page, (void *)(uintptr_t)PAGE_LIGHT);

    const char *net = "Not set up";
    if (s->net_wifi == UI_LINK_UP)        net = s->wifi_ssid[0] ? s->wifi_ssid : "Wi-Fi";
    else if (s->net_bt == UI_LINK_UP)     net = "Bluetooth";
    else if (s->net_wifi == UI_LINK_DOWN) net = "Offline";
    make_tile(grid, w, h, THEME_SYMBOL_WIFI, "Network", net,
              (setup_open & UI_SETUP_NETWORK) != 0,
              cb_open_page, (void *)(uintptr_t)PAGE_NETWORK);

    snprintf(buf, sizeof(buf), "Units %s, setup", ui_units_suffix(s->units));
    make_tile(grid, w, h, THEME_SYMBOL_COG, "System", buf, false,
              cb_open_page, (void *)(uintptr_t)PAGE_SYSTEM);
}

// ---------------------------------------------------------------------------
// Builders — category pages
// ---------------------------------------------------------------------------

static void build_display(lv_obj_t *list)
{
    const ui_state_t *s = ui_state_get();
    make_segment_row(list, "Theme", s_seg_theme, 3, (int)s->theme_pref, 72, pick_theme);
    make_swatch_row(list, "Primary accent", s->accent_primary, false);
    make_swatch_row(list, "Secondary accent", s->accent_secondary, true);
    make_segment_row(list, "Home layout", s_seg_layout, 2, (int)s->home_layout, 84, pick_layout);
    // Auto brightness only where the platform has a light sensor; with it on,
    // the manual slider has nothing to do.
    if (s->ambient_sensor) make_switch_row(list, "Auto brightness", s->disp_auto, set_auto_brightness);
    if (!(s->ambient_sensor && s->disp_auto)) {
        make_slider_row(list, "Brightness", 10, 100, s->disp_brightness, set_brightness);
    }
    make_segment_row(list, "Screen off", s_seg_timeout, 4, timeout_index(s->disp_timeout_s), 66,
                     pick_timeout);
}

static bool preset_order_is_default(void)
{
    const ui_state_t *s = ui_state_get();
    for (uint8_t i = 0; i < UI_PRESET_COUNT; i++) {
        if (s->preset_order[i] != i) return false;
    }
    return true;
}

static void build_controls(lv_obj_t *list)
{
    const ui_state_t *s = ui_state_get();
    make_segment_row(list, "Control mode", s_seg_control, 2, (int)s->control_mode, 92,
                     pick_control);

    make_row(list, "Gestures",
             s->gesture_mode == UI_GESTURE_MODE_LADDER ? "Ladder" : "Fixed", cb_gestures);

    if (preset_order_is_default()) make_row(list, "Preset order", "Default", NULL);
    else make_action_row(list, "Preset order", "Custom", "Reset", cb_restore_preset_order);
}

static void build_desk(lv_obj_t *list)
{
    const ui_state_t *s = ui_state_get();
    if (s->calibrated) {
        char lo[12], hi[12], buf[40];
        ui_units_format_value(lo, sizeof(lo), s->soft_min_mm, s->units);
        ui_units_format_value(hi, sizeof(hi), s->soft_max_mm, s->units);
        snprintf(buf, sizeof(buf), "%s - %s %s", lo, hi, ui_units_suffix(s->units));
        make_row(list, "Soft limits", buf, cb_open_soft_limits);
        make_action_row(list, "Desk calibration", VALUE_OK, "Redo", cb_desk_calibration);
        make_action_row(list, "Real height", "", "Measure", cb_add_real_height);
    } else {
        make_row(list, "Soft limits", "After calibration", NULL);
        make_action_row(list, "Desk calibration", "", "Calibrate", cb_desk_calibration);
        make_row(list, "Real height", "After calibration", NULL);
    }
}

// --- Light page ------------------------------------------------------------
// What is connected to the driver's light outputs is a driver setting: a tap
// only asks for it, the page follows what the driver then reports.
static void cb_light_type(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    const uint8_t type = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    if (type != (uint8_t)ui_state_get()->light_type) ui_event_set_light_type(type);
}

// Choice row: title, one line of explanation, a check on the current one.
static lv_obj_t *make_choice_row(lv_obj_t *parent, const char *title, const char *hint,
                                 bool selected, lv_event_cb_t on_click, void *user)
{
    lv_obj_t *row = lv_button_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, SCREEN_W, ROW_H);
    theme_attach_refresh(row, style_row);
    style_row(row);
    lv_obj_set_style_pad_left(row, SPACE_MD, 0);
    lv_obj_set_style_pad_right(row, SPACE_MD, 0);

    lv_obj_t *t = lv_label_create(row);
    lv_label_set_text(t, title);
    lv_obj_set_style_text_font(t, theme_font(THEME_FONT_BODY), 0);
    lv_obj_align(t, LV_ALIGN_LEFT_MID, 0, -11);
    theme_attach_refresh(t, style_text_primary);
    style_text_primary(t);

    lv_obj_t *h = lv_label_create(row);
    lv_label_set_text(h, hint);
    lv_obj_set_style_text_font(h, theme_font(THEME_FONT_LABEL), 0);
    lv_obj_align(h, LV_ALIGN_LEFT_MID, 0, 11);
    theme_attach_refresh(h, style_text_secondary);
    style_text_secondary(h);

    if (selected) {
        lv_obj_t *c = lv_label_create(row);
        lv_label_set_text(c, LV_SYMBOL_OK);
        lv_obj_set_style_text_font(c, theme_font(THEME_FONT_HEADING), 0);
        lv_obj_align(c, LV_ALIGN_RIGHT_MID, 0, 0);
        theme_attach_refresh(c, style_success);
        style_success(c);
    }
    lv_obj_add_event_cb(row, on_click, LV_EVENT_CLICKED, user);
    return row;
}

static ui_light_type_t s_light_shown;    // type the Light page was built for
static lv_obj_t       *s_light_anchor;   // first row of the Light page (teardown hook)

// Deferred: by the time it runs the user may have left the page.
static void light_rebuild_async(void *unused)
{
    (void)unused;
    if (s_page != PAGE_LIGHT || nav_current() != NAV_SCREEN_SETTINGS) return;
    rebuild_settings_async(NULL);
}

static void on_light_state(ui_state_field_t changed, void *user)
{
    (void)changed; (void)user;
    if (s_page != PAGE_LIGHT) return;
    if (ui_state_get()->light_type == s_light_shown) return;
    s_light_shown = ui_state_get()->light_type;   // one rebuild per change
    lv_async_call(light_rebuild_async, NULL);
}

static void on_light_anchor_deleted(lv_event_t *e)
{
    if (lv_event_get_target(e) != s_light_anchor) return;
    s_light_anchor = NULL;
    ui_state_unsubscribe(on_light_state, NULL);
}

static void build_light(lv_obj_t *list)
{
    const ui_state_t *s = ui_state_get();
    const ui_light_type_t type = s->light_type;

    lv_obj_t *first =
    make_choice_row(list, "None", "Nothing on the light output",
                    type == UI_LIGHT_TYPE_NONE, cb_light_type,
                    (void *)(uintptr_t)UI_LIGHT_TYPE_NONE);
    make_choice_row(list, "Tunable white strip", "Cold white on output 1, warm white on 2",
                    type == UI_LIGHT_TYPE_CCT, cb_light_type,
                    (void *)(uintptr_t)UI_LIGHT_TYPE_CCT);
    make_choice_row(list, "Two separate strips", "Each with its own switch and brightness",
                    type == UI_LIGHT_TYPE_DUAL, cb_light_type,
                    (void *)(uintptr_t)UI_LIGHT_TYPE_DUAL);

    // Behaviour, only with a light connected.
    if (type != UI_LIGHT_TYPE_NONE) {
        make_switch_row(list, "Fade on and off", s->light_fade, set_fade);
        make_segment_row(list, "Slider at 0 %", s_seg_zero, 2, s->light_zero_off ? 0 : 1, 92,
                         pick_zero);
    }
    if (type == UI_LIGHT_TYPE_CCT) {
        make_switch_row(list, "Swap warm and cool", s->light_swap_cct, set_swap);
    }

    // Follow the driver: the type changes when it confirms (or from MQTT).
    s_light_shown  = type;
    s_light_anchor = first;
    lv_obj_add_event_cb(first, on_light_anchor_deleted, LV_EVENT_DELETE, NULL);
    ui_state_unsubscribe(on_light_state, NULL);
    ui_state_subscribe(UI_STATE_FIELD_LIGHT, on_light_state, NULL);
}

static void style_danger(lv_obj_t *o)
{
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_ACCENT_DANGER), 0);
}

static void style_muted(lv_obj_t *o)
{
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_MUTED), 0);
}

// Link state as a symbol, not a word: green check = up, red "Offline" =
// down, muted "Not set up" = not in use. `name` (e.g. the SSID) is shown
// in grey before the check when up.
static void add_link_state(lv_obj_t *row, ui_link_t l, const char *name)
{
    if (l == UI_LINK_UP) {
        if (name && name[0]) add_value(row, name);
        add_check(row);
        return;
    }
    lv_obj_t *v = add_value(row, l == UI_LINK_DOWN ? "Offline" : "Not set up");
    theme_attach_refresh(v, l == UI_LINK_DOWN ? style_danger : style_muted);
    if (l == UI_LINK_DOWN) style_danger(v);
    else                   style_muted(v);
}

// Text field of the name dialog: steady, visible cursor (FOCUSED in the
// selector: the default theme styles the cursor for that state).
static void style_name_field(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_SURFACE), 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_BORDER_STRONG), 0);
    lv_obj_set_style_radius(o, RADIUS_MD, 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_MUTED), LV_PART_TEXTAREA_PLACEHOLDER);
    const lv_style_selector_t cur = LV_PART_CURSOR | LV_STATE_FOCUSED;
    lv_obj_set_style_border_side(o, LV_BORDER_SIDE_LEFT, cur);
    lv_obj_set_style_border_width(o, 2, cur);
    lv_obj_set_style_border_opa(o, LV_OPA_COVER, cur);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), cur);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, cur);
    lv_obj_set_style_anim_duration(o, 0, cur);
}

static void cb_open_wifi(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    scr_wifi_open(NAV_SCREEN_SETTINGS);
}

// ---------------------------------------------------------------------------
// Device name dialog (Network -> Name). The id ("hat-3fa2c1", also the mDNS
// name) is fixed; the name is the user's label, empty = show the id. The
// driver owns it: OK sends it and the row changes once the driver echoes it.
// ---------------------------------------------------------------------------

#define NAME_FIELD_Y   40
#define NAME_FIELD_H   44

static lv_obj_t *s_name_overlay;
static lv_obj_t *s_name_ta;

static void on_name_overlay_deleted(lv_event_t *e)
{
    (void)e;
    s_name_overlay = NULL;
    s_name_ta      = NULL;
}

// Closing tears down the keyboard that fired the event: never inline.
static void name_close_async(void *unused)
{
    (void)unused;
    if (s_name_overlay) lv_obj_delete(s_name_overlay);
    // The page may have missed updates while the dialog was up.
    if (s_page == PAGE_NETWORK && nav_current() == NAV_SCREEN_SETTINGS) {
        rebuild_settings_async(NULL);
    }
}

// Trim surrounding spaces and cut to UI_DEV_NAME_MAX - 1 bytes on a UTF-8
// character boundary.
static void clean_name(char *out, size_t outsz, const char *in)
{
    while (*in == ' ') in++;
    size_t n = strlen(in);
    while (n > 0 && in[n - 1] == ' ') n--;
    if (n > outsz - 1) {
        n = outsz - 1;
        while (n > 0 && ((uint8_t)in[n] & 0xC0) == 0x80) n--;   // continuation byte
    }
    memcpy(out, in, n);
    out[n] = '\0';
}

static void cb_name_kb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_READY) {
        char name[UI_DEV_NAME_MAX];
        clean_name(name, sizeof(name), s_name_ta ? lv_textarea_get_text(s_name_ta) : "");
        if (strcmp(name, ui_state_get()->dev_name) != 0) ui_event_set_device_name(name);
        lv_async_call(name_close_async, NULL);
    } else if (code == LV_EVENT_CANCEL) {
        lv_async_call(name_close_async, NULL);
    }
}

static void show_name_dialog(void)
{
    const ui_state_t *s = ui_state_get();
    if (s_name_overlay) return;

    s_name_overlay = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(s_name_overlay);
    lv_obj_set_size(s_name_overlay, SCREEN_W, SCREEN_H);
    lv_obj_align(s_name_overlay, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_opa(s_name_overlay, LV_OPA_COVER, 0);
    theme_attach_refresh(s_name_overlay, style_screen);
    style_screen(s_name_overlay);
    lv_obj_remove_flag(s_name_overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_name_overlay, on_name_overlay_deleted, LV_EVENT_DELETE, NULL);

    lv_obj_t *title = lv_label_create(s_name_overlay);
    lv_label_set_text(title, "Device name");
    lv_obj_set_style_text_font(title, theme_font(THEME_FONT_HEADING), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, SPACE_SM);
    theme_attach_refresh(title, style_text_primary);
    style_text_primary(title);

    s_name_ta = lv_textarea_create(s_name_overlay);
    lv_obj_set_size(s_name_ta, SCREEN_W - 2 * SPACE_LG, NAME_FIELD_H);
    lv_obj_align(s_name_ta, LV_ALIGN_TOP_MID, 0, NAME_FIELD_Y);
    lv_textarea_set_one_line(s_name_ta, true);
    lv_textarea_set_max_length(s_name_ta, UI_DEV_NAME_MAX - 1);
    lv_obj_set_style_text_font(s_name_ta, theme_font(THEME_FONT_BODY), 0);
    lv_textarea_set_placeholder_text(s_name_ta, s->dev_id);
    lv_textarea_set_text(s_name_ta, s->dev_name);
    lv_textarea_set_cursor_pos(s_name_ta, LV_TEXTAREA_CURSOR_LAST);
    theme_attach_refresh(s_name_ta, style_name_field);
    style_name_field(s_name_ta);
    lv_obj_add_state(s_name_ta, LV_STATE_FOCUSED);
    lv_obj_send_event(s_name_ta, LV_EVENT_FOCUSED, NULL);

    // What an empty name means, in the id's own words.
    char hint[48];
    snprintf(hint, sizeof(hint), "Empty = %s", s->dev_id);
    lv_obj_t *h = lv_label_create(s_name_overlay);
    lv_label_set_text(h, hint);
    lv_obj_set_style_text_font(h, theme_font(THEME_FONT_LABEL), 0);
    lv_obj_align(h, LV_ALIGN_TOP_LEFT, SPACE_LG + 2, NAME_FIELD_Y + NAME_FIELD_H + SPACE_XS);
    theme_attach_refresh(h, style_muted);
    style_muted(h);

    lv_obj_t *kb = lv_keyboard_create(s_name_overlay);
    lv_keyboard_set_textarea(kb, s_name_ta);
    lv_keyboard_set_mode(kb, LV_KEYBOARD_MODE_TEXT_LOWER);
    cmp_keyboard_highlight_actions(kb);
    lv_obj_add_event_cb(kb, cb_name_kb, LV_EVENT_READY,  NULL);
    lv_obj_add_event_cb(kb, cb_name_kb, LV_EVENT_CANCEL, NULL);
}

static void cb_open_name(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    show_name_dialog();
}

// ---------------------------------------------------------------------------
// Network page
// ---------------------------------------------------------------------------

// Plain value that never pushes the row label off screen (names are up to
// 32 characters).
static lv_obj_t *add_value_clipped(lv_obj_t *row, const char *value, bool muted)
{
    lv_obj_t *v = add_value(row, value);
    // Only a value that does not fit gets a fixed width and the dots: a
    // content-sized label in dot mode would collapse to "...".
    lv_point_t sz;
    lv_text_get_size(&sz, value, theme_font(THEME_FONT_BODY), 0, 0, LV_COORD_MAX,
                     LV_TEXT_FLAG_NONE);
    if (sz.x > NET_VALUE_MAX_W) {
        lv_obj_set_width(v, NET_VALUE_MAX_W);
        lv_label_set_long_mode(v, LV_LABEL_LONG_DOT);
    }
    if (muted) {
        theme_attach_refresh(v, style_muted);
        style_muted(v);
    }
    return v;
}

static void add_chevron(lv_obj_t *row)
{
    lv_obj_t *chev = lv_label_create(row);
    lv_label_set_text(chev, LV_SYMBOL_RIGHT);
    lv_obj_set_style_text_font(chev, theme_font(THEME_FONT_LABEL), 0);
    theme_attach_refresh(chev, style_text_secondary);
    style_text_secondary(chev);
}

static bool ip_known(const uint8_t ip[4])
{
    return ip[0] || ip[1] || ip[2] || ip[3];
}

// Everything the Network page shows; a change rebuilds it.
static uint32_t network_signature(void)
{
    const ui_state_t *s = ui_state_get();
    uint32_t h = (uint32_t)s->net_wifi | ((uint32_t)s->net_bt << 2) |
                 ((uint32_t)s->net_mqtt << 4) | ((uint32_t)s->driver_connected << 6);
    for (int i = 0; i < 4; i++) h = h * 31u + s->net_ip4[i];
    for (const char *c = s->wifi_ssid; *c; c++) h = h * 31u + (uint8_t)*c;
    h = h * 31u + 1u;
    for (const char *c = s->dev_id; *c; c++)    h = h * 31u + (uint8_t)*c;
    h = h * 31u + 2u;
    for (const char *c = s->dev_name; *c; c++)  h = h * 31u + (uint8_t)*c;
    return h;
}

static uint32_t  s_net_shown;
static lv_obj_t *s_net_anchor;   // first child of the Network page (teardown hook)

// Deferred: by the time it runs the user may have left the page.
static void network_rebuild_async(void *unused)
{
    (void)unused;
    if (s_page != PAGE_NETWORK || s_name_overlay) return;
    if (nav_current() != NAV_SCREEN_SETTINGS) return;
    rebuild_settings_async(NULL);
}

static void on_network_state(ui_state_field_t changed, void *user)
{
    (void)changed; (void)user;
    if (s_page != PAGE_NETWORK || s_name_overlay) return;   // dialog rebuilds on close
    if (network_signature() == s_net_shown) return;
    s_net_shown = network_signature();   // one rebuild per change
    lv_async_call(network_rebuild_async, NULL);
}

static void on_network_anchor_deleted(lv_event_t *e)
{
    if (lv_event_get_target(e) != s_net_anchor) return;
    s_net_anchor = NULL;
    ui_state_unsubscribe(on_network_state, NULL);
}

// Wi-Fi opens the network list (join from the display, or "Use phone");
// Name opens the keyboard; the rest is status only.
static void build_network(lv_obj_t *list)
{
    const ui_state_t *s = ui_state_get();

    lv_obj_t *wifi = make_row_shell(list, "Wi-Fi");
    add_link_state(wifi, s->net_wifi, s->wifi_ssid);
    add_chevron(wifi);
    lv_obj_add_flag(wifi, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(wifi, cb_open_wifi, LV_EVENT_CLICKED, NULL);

    // Identity: unknown (no driver, or one that does not report it) = "-".
    const bool have_id = s->dev_id[0] != '\0';
    const bool can_rename = have_id && s->driver_connected;
    lv_obj_t *name = make_row_shell(list, "Name");
    if (s->dev_name[0])  add_value_clipped(name, s->dev_name, false);
    else if (have_id)    add_value_clipped(name, s->dev_id, true);   // unnamed = the id
    else                 add_value_clipped(name, "-", true);
    if (can_rename) {
        add_chevron(name);
        lv_obj_add_flag(name, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(name, cb_open_name, LV_EVENT_CLICKED, NULL);
    }

    char buf[UI_DEV_ID_MAX + 8];
    if (have_id) snprintf(buf, sizeof(buf), "%s.local", s->dev_id);
    add_value_clipped(make_row_shell(list, "Address"), have_id ? buf : "-", !have_id);

    char ip[16];
    const bool ip_ok = ip_known(s->net_ip4);
    if (ip_ok) {
        snprintf(ip, sizeof(ip), "%u.%u.%u.%u", s->net_ip4[0], s->net_ip4[1],
                 s->net_ip4[2], s->net_ip4[3]);
    }
    add_value_clipped(make_row_shell(list, "IP"), ip_ok ? ip : "-", !ip_ok);

    // Bluetooth only where the platform uses it.
    if (s->net_bt != UI_LINK_UNUSED) add_link_state(make_row_shell(list, "Bluetooth"), s->net_bt, NULL);
    add_link_state(make_row_shell(list, "MQTT"), s->net_mqtt, NULL);
    add_link_state(make_row_shell(list, "Desk link"),
                   s->driver_connected ? UI_LINK_UP : UI_LINK_DOWN, NULL);

    // Live: the IP, the name echo and the links arrive while the page is up.
    s_net_shown  = network_signature();
    s_net_anchor = lv_obj_get_child(list, 0);
    if (s_net_anchor) lv_obj_add_event_cb(s_net_anchor, on_network_anchor_deleted,
                                          LV_EVENT_DELETE, NULL);
    ui_state_unsubscribe(on_network_state, NULL);
    ui_state_subscribe(UI_STATE_FIELD_STATUS | UI_STATE_FIELD_SETUP | UI_STATE_FIELD_CONN,
                       on_network_state, NULL);
}

static void build_system(lv_obj_t *list)
{
    const ui_state_t *s = ui_state_get();
    make_segment_row(list, "Units", s_seg_units, 4, (int)s->units, 52, pick_units);
    // Progress as "done / total" (calibration, network, soft limits).
    uint8_t open = ui_state_setup_open();
    if (open) {
        int left = ((open & UI_SETUP_CALIBRATION) != 0) + ((open & UI_SETUP_NETWORK) != 0) +
                   ((open & UI_SETUP_LIMITS) != 0);
        char prog[12];
        snprintf(prog, sizeof(prog), "%d / 3", 3 - left);
        make_action_row(list, "Setup guide", prog, "Run", cb_run_setup);
    } else {
        make_check_row(list, "Setup guide");
    }
    make_action_row(list, "Touch calibration", "", "Start", cb_recalibrate_touch);
    make_row(list, "About", s->fw_panel[0] ? s->fw_panel : "HAT Panel", NULL);
    if (s->fw_driver[0]) make_row(list, "Desk controller", s->fw_driver, NULL);
}

// ---------------------------------------------------------------------------
// Public entry
// ---------------------------------------------------------------------------

void scr_settings_show_root(void)
{
    s_page = PAGE_ROOT;
}

void scr_settings_create(lv_obj_t *parent)
{
    if (!parent) return;
    lv_obj_clean(parent);

    theme_attach_refresh(parent, style_screen);
    style_screen(parent);

    build_app_bar(parent);

    switch (s_page) {
        case PAGE_DISPLAY:  build_display(make_list(parent));  break;
        case PAGE_CONTROLS: build_controls(make_list(parent)); break;
        case PAGE_DESK:     build_desk(make_list(parent));     break;
        case PAGE_NETWORK:  build_network(make_list(parent));  break;
        case PAGE_SYSTEM:   build_system(make_list(parent));   break;
        case PAGE_LIGHT:    build_light(make_list(parent));    break;
        case PAGE_ROOT:
        default:            build_root(parent);                break;
    }
}

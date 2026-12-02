// Today screen — standing goal progress and the room readings.
//
// Layout (480 x 320):
//
//   ┌──────────────────────────────────────────────────────────┐
//   │ <                 Today                                  │  44 px
//   ├──────────────────────────────────────────────────────────┤
//   │   ╭──────╮    Standing                                   │
//   │   │ 47 % │    1 h 25 min                                 │
//   │   ╰──────╯    Goal 3 h                                   │
//   │ ┌───────────┐ ┌───────────┐ ┌───────────┐                │
//   │ │ CO2       │ │ Temperature│ │ Desk      │               │
//   │ │ 612 ppm   │ │ 22.4 °C    │ │ Occupied  │               │
//   │ └───────────┘ └───────────┘ └───────────┘                │
//   └──────────────────────────────────────────────────────────┘
//
// Read-only: everything comes from ui_state (standing tracker + status bar
// inputs). Reached from the home screen by tapping the ring / standing tile.

#include "scr_today.h"

#include "../theme/theme.h"
#include "../state/ui_state.h"
#include "../components/cmp_app_bar.h"

#define BODY_PAD_X      SPACE_MD
#define RING_SIZE       132
#define RING_WIDTH      12
#define TILE_H          72

static lv_obj_t *s_arc;
static lv_obj_t *s_pct;
static lv_obj_t *s_time;
static lv_obj_t *s_goal;
static lv_obj_t *s_co2;
static lv_obj_t *s_temp;
static lv_obj_t *s_desk;

static void style_screen(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_BASE), 0);
}

static void style_text_primary(lv_obj_t *o)
{ lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), 0); }
static void style_text_secondary(lv_obj_t *o)
{ lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_SECONDARY), 0); }

static void style_ring(lv_obj_t *o)
{
    lv_obj_set_style_arc_color(o, theme_color(THEME_COLOR_BG_RAISED), LV_PART_MAIN);
    lv_obj_set_style_arc_color(o, theme_color(THEME_COLOR_ACCENT_STAND), LV_PART_INDICATOR);
}

static void style_tile(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_SURFACE), 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_BORDER_SUBTLE), 0);
    lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, RADIUS_LG, 0);
}

static void refresh(void)
{
    const ui_state_t *s = ui_state_get();
    unsigned today = s->stand_today_min;
    unsigned goal  = s->stand_goal_min;
    int pct = goal ? (int)(today * 100u / goal) : 0;
    if (pct > 100) pct = 100;

    if (s_arc)  lv_arc_set_value(s_arc, pct);
    if (s_pct)  lv_label_set_text_fmt(s_pct, "%d %%", pct);
    if (s_time) lv_label_set_text_fmt(s_time, "%u h %02u min", today / 60, today % 60);
    if (s_goal) {
        if (goal == 0)           lv_label_set_text(s_goal, "No goal set");
        else if (goal % 60 == 0) lv_label_set_text_fmt(s_goal, "Goal %u h", goal / 60);
        else                     lv_label_set_text_fmt(s_goal, "Goal %u h %02u min", goal / 60, goal % 60);
    }
    if (s_co2) {
        if (s->env_valid) lv_label_set_text_fmt(s_co2, "%u ppm", (unsigned)s->co2_ppm);
        else              lv_label_set_text(s_co2, "--");
    }
    if (s_temp) {
        if (s->env_valid) {
            int t  = s->temp_c10;
            int at = t < 0 ? -t : t;
            lv_label_set_text_fmt(s_temp, "%s%d.%d \xC2\xB0" "C",
                                  t < 0 ? "-" : "", at / 10, at % 10);
        } else {
            lv_label_set_text(s_temp, "--");
        }
    }
    if (s_desk) {
        if (!s->presence_valid) lv_label_set_text(s_desk, "--");
        else                    lv_label_set_text(s_desk, s->presence ? "Occupied" : "Empty");
    }
}

static void on_state_change(ui_state_field_t changed, void *user)
{
    (void)changed; (void)user;
    refresh();
}

static void on_widget_deleted(lv_event_t *e)
{
    // A newer instance of this screen may already own the handles (quick
    // back-and-forth during the slide animation) — only tear down our own.
    if (lv_event_get_target(e) != s_arc) return;
    ui_state_unsubscribe(on_state_change, NULL);
    s_arc = s_pct = s_time = s_goal = s_co2 = s_temp = s_desk = NULL;
}

static lv_obj_t *make_box(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    return o;
}

static lv_obj_t *make_label(lv_obj_t *parent, theme_font_id_t font, bool primary)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, theme_font(font), 0);
    theme_attach_refresh(l, primary ? style_text_primary : style_text_secondary);
    if (primary) style_text_primary(l);
    else         style_text_secondary(l);
    return l;
}

// Caption + value tile. Returns the value label.
static lv_obj_t *make_tile(lv_obj_t *row, const char *caption)
{
    lv_obj_t *t = make_box(row);
    lv_obj_set_height(t, TILE_H);
    lv_obj_set_flex_grow(t, 1);
    lv_obj_set_style_pad_hor(t, 12, 0);
    lv_obj_set_style_pad_row(t, SPACE_XS, 0);
    lv_obj_set_flex_flow(t, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(t, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    theme_attach_refresh(t, style_tile);
    style_tile(t);

    lv_obj_t *cap = make_label(t, THEME_FONT_LABEL, false);
    lv_label_set_text(cap, caption);
    return make_label(t, THEME_FONT_HEADING, true);
}

void scr_today_create(lv_obj_t *parent)
{
    if (!parent) return;
    lv_obj_clean(parent);

    theme_attach_refresh(parent, style_screen);
    style_screen(parent);

    cmp_app_bar_create(parent, "Today");

    lv_obj_t *body = make_box(parent);
    lv_obj_set_size(body, SCREEN_W, SCREEN_H - CMP_APP_BAR_H);
    lv_obj_align(body, LV_ALIGN_TOP_MID, 0, CMP_APP_BAR_H);
    lv_obj_set_style_pad_hor(body, BODY_PAD_X, 0);
    lv_obj_set_style_pad_ver(body, SPACE_MD, 0);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(body, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    // --- Summary: ring + text ------------------------------------------
    lv_obj_t *summary = make_box(body);
    lv_obj_set_size(summary, LV_PCT(100), RING_SIZE);
    lv_obj_set_flex_flow(summary, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(summary, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(summary, SPACE_LG, 0);
    lv_obj_set_style_pad_left(summary, SPACE_SM, 0);

    lv_obj_t *ring = make_box(summary);
    lv_obj_set_size(ring, RING_SIZE, RING_SIZE);

    s_arc = lv_arc_create(ring);
    lv_obj_remove_style_all(s_arc);
    lv_obj_set_size(s_arc, RING_SIZE, RING_SIZE);
    lv_obj_center(s_arc);
    lv_arc_set_rotation(s_arc, 270);
    lv_arc_set_bg_angles(s_arc, 0, 360);
    lv_arc_set_range(s_arc, 0, 100);
    lv_obj_remove_flag(s_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(s_arc, RING_WIDTH, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_arc, RING_WIDTH, LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(s_arc, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_arc_opa(s_arc, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(s_arc, true, LV_PART_INDICATOR);
    theme_attach_refresh(s_arc, style_ring);
    style_ring(s_arc);
    lv_obj_add_event_cb(s_arc, on_widget_deleted, LV_EVENT_DELETE, NULL);

    s_pct = make_label(ring, THEME_FONT_NUM_LG, true);
    lv_obj_center(s_pct);

    lv_obj_t *txt = make_box(summary);
    lv_obj_set_size(txt, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(txt, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(txt, SPACE_XS, 0);

    lv_obj_t *cap = make_label(txt, THEME_FONT_LABEL, false);
    lv_label_set_text(cap, "Standing");
    s_time = make_label(txt, THEME_FONT_TITLE, true);
    s_goal = make_label(txt, THEME_FONT_LABEL, false);

    // --- Tiles ------------------------------------------------------------
    lv_obj_t *tiles = make_box(body);
    lv_obj_set_size(tiles, LV_PCT(100), TILE_H);
    lv_obj_set_flex_flow(tiles, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(tiles, SPACE_SM, 0);

    s_co2  = make_tile(tiles, "CO2");
    s_temp = make_tile(tiles, "Temperature");
    s_desk = make_tile(tiles, "Desk");

    refresh();

    ui_state_unsubscribe(on_state_change, NULL);
    ui_state_subscribe(UI_STATE_FIELD_STANDING | UI_STATE_FIELD_STATUS,
                       on_state_change, NULL);
}

// Gestures screen — see scr_gestures.h for the layout sketch.

#include "scr_gestures.h"

#include <stdio.h>
#include <string.h>

#include "../theme/theme.h"
#include "../state/ui_state.h"
#include "../state/ui_events.h"
#include "../state/ui_gestures.h"
#include "../navigation.h"
#include "../components/cmp_app_bar.h"

// ---------------------------------------------------------------------------
// Geometry
// ---------------------------------------------------------------------------

#define PAD_X            SPACE_MD
#define BODY_Y           CMP_APP_BAR_H
#define SEG_W            150
#define SEG_H            34

#define COL_L_X          PAD_X
#define COL_L_W          254
#define COL_R_X          (COL_L_X + COL_L_W + 12)
#define COL_R_W          (SCREEN_W - COL_R_X - PAD_X)
#define COL_CAP_Y        (BODY_Y + 8)
#define COL_Y            (BODY_Y + 30)
#define COL_H            (SCREEN_H - COL_Y - 8)

#define LINE_X           18      // ladder line inside the left column
#define RUNG_X           36
#define CHIP_H           44
#define MARK_H           26

#define ROW_H            60
#define ACTION_W         200
#define BAR_H            52
#define BAR_Y            (SCREEN_H - BAR_H - 8)

#define LIFT_MS          500     // same hold as the preset cards on Home
#define LIFT_ABORT_PX    16

#define SHEET_HEAD_H     44
#define SHEET_ROW_H      50

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------

static lv_obj_t *s_root;
static lv_obj_t *s_body;           // everything below the app bar, rebuilt
static lv_obj_t *s_seg_btn[2];
static lv_obj_t *s_col_l;          // ladder column (drop zone)
static lv_obj_t *s_col_r;          // off-ladder column (drop zone)
static lv_obj_t *s_bar;            // Fixed: preset bar
static lv_obj_t *s_rows[UI_GESTURE_MAX];
static lv_obj_t *s_mark_lbl;       // "Desk now ..."
static int       s_mark_index;     // rung index the marker was built at
static lv_obj_t *s_sheet;
static ui_gesture_t s_sheet_gesture;
static bool      s_rebuild_queued;   // async rebuild in flight
static bool      s_rebuild_pending;  // wanted while a chip was held

static struct {
    lv_obj_t   *chip;        // pressed chip
    uint8_t     slot;
    bool        from_ladder; // Ladder view: origin column
    lv_timer_t *timer;       // lift timer
    lv_point_t  press_pt;
    lv_point_t  last_pt;
    lv_obj_t   *ghost;       // floating copy on the top layer, NULL = not lifted
    int         drop_target; // Ladder: 0 none, 1 other column; Fixed: row index + 1
} s_drag;

static void rebuild(void);
static void request_rebuild(void);

// ---------------------------------------------------------------------------
// Styles
// ---------------------------------------------------------------------------

static void style_screen(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_BASE), 0);
}

static void style_zone(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_SURFACE), 0);
    lv_obj_set_style_radius(o, RADIUS_MD, 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_BORDER_SUBTLE), 0);
}

static void style_zone_hot(lv_obj_t *o)
{
    style_zone(o);
    lv_obj_set_style_border_width(o, 2, 0);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_ACCENT_PRIMARY), 0);
}

static void style_chip(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_RAISED), 0);
    lv_obj_set_style_radius(o, RADIUS_SM, 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_BORDER_SUBTLE), 0);
}

static void style_line(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BORDER_SUBTLE), 0);
}

static void style_dot(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_ACCENT_PRIMARY), 0);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
}

static void style_seg_on(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_ACCENT_PRIMARY), 0);
    lv_obj_set_style_radius(o, RADIUS_PILL, 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_ON_ACCENT), 0);
}

static void style_seg_off(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_radius(o, RADIUS_PILL, 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_SECONDARY), 0);
}

static void style_seg_track(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_RAISED), 0);
    lv_obj_set_style_radius(o, RADIUS_PILL, 0);
    lv_obj_set_style_pad_all(o, 2, 0);
}

static void style_text_primary(lv_obj_t *o)
{
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
}

static void style_text_secondary(lv_obj_t *o)
{
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_SECONDARY), 0);
}

static void style_text_muted(lv_obj_t *o)
{
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_MUTED), 0);
}

static void style_row(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_SURFACE), LV_STATE_PRESSED);
    lv_obj_set_style_border_side(o, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_BORDER_SUBTLE), 0);
}

static lv_obj_t *label(lv_obj_t *parent, const char *t, theme_font_id_t f,
                       void (*style)(lv_obj_t *))
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, t);
    lv_obj_set_style_text_font(l, theme_font(f), 0);
    theme_attach_refresh(l, style);
    style(l);
    return l;
}

static lv_color_t preset_color(uint8_t slot)
{
    const uint8_t c = ui_state_get()->preset_color[slot];
    if (c == UI_PRESET_COLOR_DEFAULT) return theme_color(THEME_COLOR_TEXT_PRIMARY);
    return theme_accent_color((theme_accent_t)(c - 1));
}

static void fmt_len(char *buf, size_t n, uint16_t mm, bool unit)
{
    const ui_state_t *s = ui_state_get();
    char num[12];
    ui_units_format_value(num, sizeof(num), mm, s->units);
    if (unit) snprintf(buf, n, "%s %s", num, ui_units_suffix(s->units));
    else      snprintf(buf, n, "%s", num);
}

static void publish(ui_gesture_mode_t mode, uint8_t mask, const uint8_t actions[UI_GESTURE_MAX])
{
    // panel_prefs watches UI_STATE_FIELD_GESTURES and persists to NVS.
    ui_state_publish_gestures(mode, mask, actions);
}

// ---------------------------------------------------------------------------
// Drag: hold a chip ~500 ms, it lifts; drop it on the other column (Ladder)
// or on a gesture row (Fixed).
// ---------------------------------------------------------------------------

static bool point_in(lv_obj_t *o, lv_point_t p)
{
    if (!o) return false;
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    return p.x >= a.x1 && p.x <= a.x2 && p.y >= a.y1 && p.y <= a.y2;
}

static void set_scroll_lock(bool lock)
{
    lv_obj_t *z[] = { s_col_l, s_col_r, s_bar };
    for (size_t i = 0; i < sizeof(z) / sizeof(z[0]); i++) {
        if (!z[i]) continue;
        if (lock) lv_obj_remove_flag(z[i], LV_OBJ_FLAG_SCROLLABLE);
        else      lv_obj_add_flag(z[i], LV_OBJ_FLAG_SCROLLABLE);
    }
}

static void mark_target(int target)
{
    if (target == s_drag.drop_target) return;
    s_drag.drop_target = target;
    const bool ladder = ui_state_get()->gesture_mode == UI_GESTURE_MODE_LADDER;
    if (ladder) {
        lv_obj_t *other = s_drag.from_ladder ? s_col_r : s_col_l;
        if (other) (target ? style_zone_hot : style_zone)(other);
    } else {
        for (int i = 0; i < UI_GESTURE_MAX; i++) {
            if (!s_rows[i]) continue;
            lv_obj_set_style_bg_opa(s_rows[i], target == i + 1 ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
            lv_obj_set_style_bg_color(s_rows[i], theme_color(THEME_COLOR_BG_RAISED), 0);
        }
    }
}

static int target_at(lv_point_t p)
{
    if (ui_state_get()->gesture_mode == UI_GESTURE_MODE_LADDER) {
        return point_in(s_drag.from_ladder ? s_col_r : s_col_l, p) ? 1 : 0;
    }
    for (int i = 0; i < UI_GESTURE_MAX; i++) {
        if (point_in(s_rows[i], p)) return i + 1;
    }
    return 0;
}

static void move_ghost(lv_point_t p)
{
    if (!s_drag.ghost) return;
    lv_obj_set_pos(s_drag.ghost, p.x - lv_obj_get_width(s_drag.ghost) / 2,
                   p.y - lv_obj_get_height(s_drag.ghost) / 2);
}

static void lift_tick(lv_timer_t *t)
{
    (void)t;
    s_drag.timer = NULL;
    if (!s_drag.chip) return;
    // Floating copy on the top layer; the original stays as a faint slot.
    lv_obj_t *g = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(g);
    lv_obj_set_size(g, lv_obj_get_width(s_drag.chip), lv_obj_get_height(s_drag.chip));
    lv_obj_remove_flag(g, LV_OBJ_FLAG_CLICKABLE);
    style_chip(g);
    lv_obj_set_style_border_color(g, theme_color(THEME_COLOR_ACCENT_PRIMARY), 0);
    lv_obj_set_style_border_width(g, 2, 0);
    lv_obj_set_style_shadow_width(g, 12, 0);
    lv_obj_set_style_shadow_opa(g, LV_OPA_50, 0);
    const ui_state_t *s = ui_state_get();
    lv_obj_t *l = lv_label_create(g);
    lv_label_set_text(l, s->presets[s_drag.slot].label);
    lv_obj_set_style_text_font(l, theme_font(THEME_FONT_LABEL_STRONG), 0);
    lv_obj_set_style_text_color(l, preset_color(s_drag.slot), 0);
    lv_obj_center(l);
    s_drag.ghost = g;
    lv_obj_set_style_opa(s_drag.chip, LV_OPA_40, 0);
    set_scroll_lock(true);
    move_ghost(s_drag.last_pt);
}

static void drag_reset(void)
{
    if (s_drag.timer) lv_timer_delete(s_drag.timer);
    if (s_drag.ghost) lv_obj_delete(s_drag.ghost);
    if (s_drag.chip)  lv_obj_set_style_opa(s_drag.chip, LV_OPA_COVER, 0);
    memset(&s_drag, 0, sizeof(s_drag));
}

static void drop(void)
{
    const ui_state_t *s = ui_state_get();
    uint8_t actions[UI_GESTURE_MAX];
    memcpy(actions, s->gesture_action, sizeof(actions));
    uint8_t mask = s->ladder_mask;
    if (s->gesture_mode == UI_GESTURE_MODE_LADDER) {
        mask ^= (uint8_t)(1u << s_drag.slot);
    } else {
        actions[s_drag.drop_target - 1] = (uint8_t)(UI_GACT_PRESET | s_drag.slot);
    }
    publish(s->gesture_mode, mask, actions);
}

static void cb_chip(lv_event_t *e)
{
    const lv_event_code_t c = lv_event_get_code(e);
    lv_indev_t *in = lv_indev_active();
    lv_point_t p = {0};
    if (in) lv_indev_get_point(in, &p);

    if (c == LV_EVENT_PRESSED) {
        drag_reset();
        const uintptr_t ud = (uintptr_t)lv_event_get_user_data(e);
        s_drag.chip        = lv_event_get_target_obj(e);
        s_drag.slot        = (uint8_t)(ud & 0x0F);
        s_drag.from_ladder = (ud & 0x10) != 0;
        s_drag.press_pt    = s_drag.last_pt = p;
        s_drag.timer = lv_timer_create(lift_tick, LIFT_MS, NULL);
        lv_timer_set_repeat_count(s_drag.timer, 1);
    } else if (c == LV_EVENT_PRESSING) {
        if (!s_drag.chip) return;
        s_drag.last_pt = p;
        if (s_drag.ghost) {
            move_ghost(p);
            mark_target(target_at(p));
        } else {
            const int dx = p.x - s_drag.press_pt.x, dy = p.y - s_drag.press_pt.y;
            if (dx * dx + dy * dy > LIFT_ABORT_PX * LIFT_ABORT_PX) drag_reset();  // a scroll
        }
    } else if (c == LV_EVENT_RELEASED || c == LV_EVENT_PRESS_LOST) {
        if (!s_drag.chip) return;
        const bool dropped = s_drag.ghost && s_drag.drop_target && c == LV_EVENT_RELEASED;
        if (dropped) drop();
        mark_target(0);
        set_scroll_lock(false);
        drag_reset();
        if (s_rebuild_pending) {
            s_rebuild_pending = false;
            request_rebuild();
        }
    }
}

static lv_obj_t *make_chip(lv_obj_t *parent, uint8_t slot, int w, bool from_ladder)
{
    const ui_state_t *s = ui_state_get();
    // w == 0: as wide as its text (preset bar); otherwise fixed (columns).
    lv_obj_t *chip = lv_obj_create(parent);
    lv_obj_remove_style_all(chip);
    lv_obj_set_size(chip, w ? w : LV_SIZE_CONTENT, CHIP_H - 6);
    lv_obj_set_style_pad_hor(chip, SPACE_SM + 2, 0);
    lv_obj_remove_flag(chip, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(chip, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_PRESS_LOCK);
    theme_attach_refresh(chip, style_chip);
    style_chip(chip);
    lv_obj_t *n = lv_label_create(chip);
    lv_label_set_text(n, s->presets[slot].label);
    lv_obj_set_style_text_font(n, theme_font(THEME_FONT_LABEL_STRONG), 0);
    lv_obj_set_style_text_color(n, preset_color(slot), 0);
    char h[12];
    fmt_len(h, sizeof(h), s->presets[slot].height_mm, false);
    lv_obj_t *v = label(chip, h, THEME_FONT_LABEL, style_text_secondary);
    if (w) {
        lv_label_set_long_mode(n, LV_LABEL_LONG_DOT);
        lv_obj_set_size(n, w - 2 * (SPACE_SM + 2) - 50, lv_font_get_line_height(theme_font(THEME_FONT_LABEL_STRONG)));
        lv_obj_align(n, LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_align(v, LV_ALIGN_RIGHT_MID, 0, 0);
    } else {
        lv_obj_set_flex_flow(chip, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(chip, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(chip, SPACE_SM + 2, 0);
    }
    const uintptr_t ud = slot | (from_ladder ? 0x10 : 0);
    const lv_event_code_t codes[] = { LV_EVENT_PRESSED, LV_EVENT_PRESSING,
                                      LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST };
    for (size_t i = 0; i < sizeof(codes) / sizeof(codes[0]); i++) {
        lv_obj_add_event_cb(chip, cb_chip, codes[i], (void *)ud);
    }
    return chip;
}

// ---------------------------------------------------------------------------
// Ladder view
// ---------------------------------------------------------------------------

static lv_obj_t *make_zone(int x, int w, const char *caption)
{
    lv_obj_t *cap = label(s_body, caption, THEME_FONT_LABEL, style_text_secondary);
    lv_obj_set_pos(cap, x, COL_CAP_Y - BODY_Y);
    lv_obj_t *z = lv_obj_create(s_body);
    lv_obj_remove_style_all(z);
    lv_obj_set_size(z, w, COL_H);
    lv_obj_set_pos(z, x, COL_Y - BODY_Y);
    lv_obj_set_style_pad_all(z, 4, 0);
    lv_obj_set_flex_flow(z, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(z, LV_DIR_VER);
    theme_attach_refresh(z, style_zone);
    style_zone(z);
    return z;
}

// Rung index for the "Desk now" marker: number of ladder presets above it.
static int marker_index(const uint8_t *order, int n)
{
    const ui_state_t *s = ui_state_get();
    int idx = 0;
    for (int i = 0; i < n; i++) {
        if (s->presets[order[i]].height_mm > s->height_mm) idx++;
    }
    return idx;
}

static void refresh_marker_text(void)
{
    if (!s_mark_lbl) return;
    char h[20], buf[32];
    fmt_len(h, sizeof(h), ui_state_get()->height_mm, true);
    snprintf(buf, sizeof(buf), "Desk now %s", h);
    if (strcmp(lv_label_get_text(s_mark_lbl), buf) != 0) lv_label_set_text(s_mark_lbl, buf);
}

static void ladder_rung(lv_obj_t *zone, lv_obj_t **row_out, int h)
{
    lv_obj_t *row = lv_obj_create(zone);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), h);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(row, LV_OBJ_FLAG_EVENT_BUBBLE);
    // Segment of the ladder line through this row.
    lv_obj_t *line = lv_obj_create(row);
    lv_obj_remove_style_all(line);
    lv_obj_set_size(line, 2, h);
    lv_obj_set_pos(line, LINE_X - 1 - 4, 0);
    lv_obj_remove_flag(line, LV_OBJ_FLAG_CLICKABLE);
    theme_attach_refresh(line, style_line);
    style_line(line);
    *row_out = row;
}

static void build_ladder(void)
{
    const ui_state_t *s = ui_state_get();
    s_col_l = make_zone(COL_L_X, COL_L_W, "On the ladder");
    s_col_r = make_zone(COL_R_X, COL_R_W, "Not on the ladder");
    lv_obj_set_style_pad_row(s_col_r, 4, 0);

    // Ladder presets, highest first (the order is always by height).
    uint8_t order[UI_PRESET_COUNT];
    int n = 0;
    for (uint8_t i = 0; i < UI_PRESET_COUNT; i++) {
        if (s->presets[i].valid && (s->ladder_mask & (1u << i))) order[n++] = i;
    }
    for (int i = 1; i < n; i++) {
        for (int j = i; j > 0 && s->presets[order[j]].height_mm >
                                 s->presets[order[j - 1]].height_mm; j--) {
            const uint8_t t = order[j]; order[j] = order[j - 1]; order[j - 1] = t;
        }
    }
    s_mark_index = marker_index(order, n);
    for (int i = 0; i <= n; i++) {
        lv_obj_t *row;
        if (i == s_mark_index) {
            ladder_rung(s_col_l, &row, MARK_H);
            lv_obj_t *tick = lv_obj_create(row);
            lv_obj_remove_style_all(tick);
            lv_obj_set_size(tick, 14, 2);
            lv_obj_set_pos(tick, LINE_X - 11, MARK_H / 2 - 1);
            theme_attach_refresh(tick, style_line);
            style_line(tick);
            s_mark_lbl = label(row, "", THEME_FONT_LABEL, style_text_muted);
            lv_obj_align(s_mark_lbl, LV_ALIGN_LEFT_MID, RUNG_X - 4, 0);
            refresh_marker_text();
        }
        if (i == n) break;
        ladder_rung(s_col_l, &row, CHIP_H);
        lv_obj_t *dot = lv_obj_create(row);
        lv_obj_remove_style_all(dot);
        lv_obj_set_size(dot, 10, 10);
        lv_obj_set_pos(dot, LINE_X - 9, CHIP_H / 2 - 5);
        theme_attach_refresh(dot, style_dot);
        style_dot(dot);
        lv_obj_t *chip = make_chip(row, order[i], COL_L_W - 8 - RUNG_X, true);
        lv_obj_set_pos(chip, RUNG_X - 4, 3);
    }
    if (n == 0) {
        lv_obj_t *l = label(s_col_l, "Drag presets here", THEME_FONT_LABEL, style_text_muted);
        lv_obj_set_style_pad_left(l, RUNG_X - 4, 0);
    }
    for (uint8_t k = 0; k < UI_PRESET_COUNT; k++) {
        const uint8_t i = s->preset_order[k];
        if (i >= UI_PRESET_COUNT || !s->presets[i].valid || (s->ladder_mask & (1u << i))) continue;
        make_chip(s_col_r, i, COL_R_W - 8, false);
    }
}

// ---------------------------------------------------------------------------
// Fixed view + action sheet
// ---------------------------------------------------------------------------

static void action_text(uint8_t a, char *buf, size_t n, lv_color_t *col, bool *muted)
{
    const ui_state_t *s = ui_state_get();
    *muted = false;
    *col = theme_color(THEME_COLOR_TEXT_PRIMARY);
    if (UI_GACT_IS_PRESET(a)) {
        const uint8_t slot = UI_GACT_SLOT(a);
        if (slot < UI_PRESET_COUNT && s->presets[slot].valid) {
            snprintf(buf, n, "%s", s->presets[slot].label);
            *col = preset_color(slot);
            return;
        }
        a = UI_GACT_NONE;   // preset deleted: the gesture does nothing
    }
    switch (a) {
        case UI_GACT_LADDER_UP:    snprintf(buf, n, "Next preset up");   break;
        case UI_GACT_LADDER_DOWN:  snprintf(buf, n, "Next preset down"); break;
        case UI_GACT_LIGHT_TOGGLE: snprintf(buf, n, "Light on / off");   break;
        default:
            snprintf(buf, n, "Nothing");
            *muted = true;
            *col = theme_color(THEME_COLOR_TEXT_MUTED);
            break;
    }
}

static void sheet_close_async(void *unused)
{
    (void)unused;
    if (s_sheet) lv_obj_delete(s_sheet);
    s_sheet = NULL;
}

static void set_action(uint8_t a)
{
    const ui_state_t *s = ui_state_get();
    uint8_t actions[UI_GESTURE_MAX];
    memcpy(actions, s->gesture_action, sizeof(actions));
    actions[s_sheet_gesture] = a;
    publish(s->gesture_mode, s->ladder_mask, actions);
    lv_async_call(sheet_close_async, NULL);
    request_rebuild();
}

static void cb_sheet_pick(lv_event_t *e)
{
    set_action((uint8_t)(uintptr_t)lv_event_get_user_data(e));
}

static void cb_sheet_outside(lv_event_t *e)
{
    (void)e;
    lv_async_call(sheet_close_async, NULL);
}

static void show_sheet(bool presets);

static void show_presets_async(void *unused)
{
    (void)unused;
    show_sheet(true);
}

static void cb_sheet_go_presets(lv_event_t *e)
{
    (void)e;
    lv_async_call(show_presets_async, NULL);
}

static void sheet_row(lv_obj_t *sheet, const char *text, lv_color_t col, bool selected,
                      lv_event_cb_t cb, uint8_t action, bool chevron)
{
    lv_obj_t *row = lv_button_create(sheet);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, SCREEN_W, SHEET_ROW_H);
    lv_obj_set_style_pad_hor(row, SPACE_MD, 0);
    lv_obj_set_style_border_side(row, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(row, 1, 0);
    lv_obj_set_style_border_color(row, theme_color(THEME_COLOR_BORDER_SUBTLE), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(row, theme_color(THEME_COLOR_BG_RAISED), LV_STATE_PRESSED);
    lv_obj_t *l = lv_label_create(row);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, theme_font(THEME_FONT_BODY), 0);
    lv_obj_set_style_text_color(l, col, 0);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
    if (selected || chevron) {
        lv_obj_t *m = lv_label_create(row);
        lv_label_set_text(m, chevron ? LV_SYMBOL_RIGHT : LV_SYMBOL_OK);
        lv_obj_set_style_text_font(m, theme_font(THEME_FONT_BODY), 0);
        lv_obj_set_style_text_color(m, theme_color(chevron ? THEME_COLOR_TEXT_MUTED
                                                           : THEME_COLOR_ACCENT_PRIMARY), 0);
        lv_obj_align(m, LV_ALIGN_RIGHT_MID, 0, 0);
    }
    lv_obj_add_event_cb(row, cb, LV_EVENT_CLICKED, (void *)(uintptr_t)action);
}

// Bottom sheet: the gesture's actions, or (presets = true) the preset list.
static void show_sheet(bool presets)
{
    const ui_state_t *s = ui_state_get();
    if (s_sheet) lv_obj_delete(s_sheet);
    const uint8_t cur = s->gesture_action[s_sheet_gesture];

    lv_obj_t *ov = lv_obj_create(s_root);
    lv_obj_remove_style_all(ov);
    lv_obj_set_size(ov, SCREEN_W, SCREEN_H);
    lv_obj_set_style_bg_color(ov, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(ov, LV_OPA_60, 0);
    lv_obj_add_flag(ov, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_remove_flag(ov, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(ov, cb_sheet_outside, LV_EVENT_CLICKED, NULL);
    s_sheet = ov;

    int n_rows = 5;
    if (presets) {
        n_rows = 0;
        for (int i = 0; i < UI_PRESET_COUNT; i++) n_rows += s->presets[i].valid;
    }
    int h = SHEET_HEAD_H + n_rows * SHEET_ROW_H;
    if (h > SCREEN_H - 24) h = SCREEN_H - 24;     // longer preset lists scroll
    lv_obj_t *sheet = lv_obj_create(ov);
    lv_obj_remove_style_all(sheet);
    lv_obj_set_size(sheet, SCREEN_W, h + RADIUS_LG);
    lv_obj_align(sheet, LV_ALIGN_BOTTOM_MID, 0, RADIUS_LG);
    lv_obj_set_style_pad_bottom(sheet, RADIUS_LG, 0);
    lv_obj_set_style_bg_opa(sheet, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(sheet, theme_color(THEME_COLOR_BG_SURFACE), 0);
    lv_obj_set_style_radius(sheet, RADIUS_LG, 0);
    lv_obj_set_flex_flow(sheet, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(sheet, LV_DIR_VER);
    lv_obj_add_flag(sheet, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *head = lv_obj_create(sheet);
    lv_obj_remove_style_all(head);
    lv_obj_set_size(head, SCREEN_W, SHEET_HEAD_H);
    lv_obj_set_style_pad_hor(head, SPACE_MD, 0);
    lv_obj_remove_flag(head, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *t = lv_label_create(head);
    lv_label_set_text(t, presets ? "Go to preset" : ui_gesture_name(s_sheet_gesture));
    lv_obj_set_style_text_font(t, theme_font(THEME_FONT_HEADING), 0);
    lv_obj_set_style_text_color(t, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
    lv_obj_align(t, LV_ALIGN_LEFT_MID, 0, 0);

    const lv_color_t prim = theme_color(THEME_COLOR_TEXT_PRIMARY);
    if (presets) {
        for (uint8_t k = 0; k < UI_PRESET_COUNT; k++) {
            const uint8_t i = s->preset_order[k];
            if (i >= UI_PRESET_COUNT || !s->presets[i].valid) continue;
            char buf[40], hh[16];
            fmt_len(hh, sizeof(hh), s->presets[i].height_mm, true);
            snprintf(buf, sizeof(buf), "%s  %s", s->presets[i].label, hh);
            const uint8_t a = (uint8_t)(UI_GACT_PRESET | i);
            sheet_row(sheet, buf, preset_color(i), cur == a, cb_sheet_pick, a, false);
        }
        return;
    }
    sheet_row(sheet, "Next preset up", prim, cur == UI_GACT_LADDER_UP,
              cb_sheet_pick, UI_GACT_LADDER_UP, false);
    sheet_row(sheet, "Next preset down", prim, cur == UI_GACT_LADDER_DOWN,
              cb_sheet_pick, UI_GACT_LADDER_DOWN, false);
    sheet_row(sheet, "Go to preset", prim, false, cb_sheet_go_presets, 0, true);
    sheet_row(sheet, "Light on / off", prim, cur == UI_GACT_LIGHT_TOGGLE,
              cb_sheet_pick, UI_GACT_LIGHT_TOGGLE, false);
    sheet_row(sheet, "Nothing", theme_color(THEME_COLOR_TEXT_SECONDARY), cur == UI_GACT_NONE,
              cb_sheet_pick, UI_GACT_NONE, false);
}

static void cb_gesture_row(lv_event_t *e)
{
    if (s_drag.ghost) return;
    s_sheet_gesture = (ui_gesture_t)(uintptr_t)lv_event_get_user_data(e);
    show_sheet(false);
}

static void build_fixed(void)
{
    const ui_state_t *s = ui_state_get();
    int y = 0;
    for (int g = 0; g < UI_GESTURE_MAX; g++) {
        if (!(s->gestures_supported & (1u << g))) continue;
        lv_obj_t *row = lv_button_create(s_body);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, SCREEN_W, ROW_H);
        lv_obj_set_pos(row, 0, y);
        lv_obj_set_style_pad_hor(row, PAD_X, 0);
        theme_attach_refresh(row, style_row);
        style_row(row);
        lv_obj_add_event_cb(row, cb_gesture_row, LV_EVENT_CLICKED, (void *)(uintptr_t)g);
        lv_obj_t *n = label(row, ui_gesture_name((ui_gesture_t)g), THEME_FONT_BODY,
                            style_text_primary);
        lv_obj_align(n, LV_ALIGN_LEFT_MID, 0, 0);

        // The action "window": a slot the presets can be dropped into.
        lv_obj_t *win = lv_obj_create(row);
        lv_obj_remove_style_all(win);
        lv_obj_set_size(win, ACTION_W, CHIP_H - 4);
        lv_obj_align(win, LV_ALIGN_RIGHT_MID, 0, 0);
        lv_obj_remove_flag(win, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_pad_hor(win, SPACE_SM + 2, 0);
        theme_attach_refresh(win, style_chip);
        style_chip(win);
        char buf[40];
        lv_color_t col;
        bool muted;
        action_text(s->gesture_action[g], buf, sizeof(buf), &col, &muted);
        lv_obj_t *a = lv_label_create(win);
        lv_label_set_text(a, buf);
        lv_label_set_long_mode(a, LV_LABEL_LONG_DOT);
        lv_obj_set_width(a, ACTION_W - 2 * (SPACE_SM + 2) - 20);
        lv_obj_set_style_text_font(a, theme_font(UI_GACT_IS_PRESET(s->gesture_action[g]) && !muted
                                                 ? THEME_FONT_LABEL_STRONG : THEME_FONT_BODY), 0);
        lv_obj_set_style_text_color(a, col, 0);
        lv_obj_align(a, LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_t *chev = label(win, LV_SYMBOL_RIGHT, THEME_FONT_LABEL, style_text_muted);
        lv_obj_align(chev, LV_ALIGN_RIGHT_MID, 0, 0);
        s_rows[g] = row;
        y += ROW_H;
    }

    lv_obj_t *hint = label(s_body, "Hold a preset and drag it onto a gesture",
                           THEME_FONT_LABEL, style_text_muted);
    lv_obj_set_pos(hint, PAD_X, BAR_Y - BODY_Y - 24);

    s_bar = lv_obj_create(s_body);
    lv_obj_remove_style_all(s_bar);
    lv_obj_set_size(s_bar, SCREEN_W, BAR_H);
    lv_obj_set_pos(s_bar, 0, BAR_Y - BODY_Y);
    lv_obj_set_style_pad_hor(s_bar, PAD_X, 0);
    lv_obj_set_style_pad_column(s_bar, SPACE_SM, 0);
    lv_obj_set_flex_flow(s_bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scroll_dir(s_bar, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(s_bar, LV_SCROLLBAR_MODE_OFF);
    for (uint8_t k = 0; k < UI_PRESET_COUNT; k++) {
        const uint8_t i = s->preset_order[k];
        if (i >= UI_PRESET_COUNT || !s->presets[i].valid) continue;
        make_chip(s_bar, i, 0, false);
    }
}

// ---------------------------------------------------------------------------
// Mode segment, rebuild, lifecycle
// ---------------------------------------------------------------------------

static void refresh_segment(void)
{
    const int on = ui_state_get()->gesture_mode == UI_GESTURE_MODE_LADDER ? 0 : 1;
    for (int i = 0; i < 2; i++) {
        if (!s_seg_btn[i]) continue;
        void (*st)(lv_obj_t *) = i == on ? style_seg_on : style_seg_off;
        theme_attach_refresh(s_seg_btn[i], st);
        st(s_seg_btn[i]);
    }
}

static void cb_segment(lv_event_t *e)
{
    const ui_gesture_mode_t m = (ui_gesture_mode_t)(uintptr_t)lv_event_get_user_data(e);
    const ui_state_t *s = ui_state_get();
    if (m == s->gesture_mode) return;
    publish(m, s->ladder_mask, s->gesture_action);
    // The observer requests the rebuild.
}

static void build_segment(lv_obj_t *bar)
{
    lv_obj_t *track = lv_obj_create(bar);
    lv_obj_remove_style_all(track);
    lv_obj_set_size(track, SEG_W, SEG_H);
    lv_obj_align(track, LV_ALIGN_RIGHT_MID, -SPACE_SM, 0);
    lv_obj_remove_flag(track, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(track, LV_FLEX_FLOW_ROW);
    theme_attach_refresh(track, style_seg_track);
    style_seg_track(track);
    const char *txt[2] = { "Ladder", "Fixed" };
    for (int i = 0; i < 2; i++) {
        lv_obj_t *b = lv_button_create(track);
        lv_obj_remove_style_all(b);
        lv_obj_set_height(b, LV_PCT(100));
        lv_obj_set_flex_grow(b, 1);
        lv_obj_set_ext_click_area(b, 6);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, txt[i]);
        lv_obj_set_style_text_font(l, theme_font(THEME_FONT_LABEL), 0);
        lv_obj_center(l);
        lv_obj_add_event_cb(b, cb_segment, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        s_seg_btn[i] = b;
    }
    refresh_segment();
}

static void rebuild(void)
{
    if (!s_body) return;
    lv_obj_clean(s_body);
    s_col_l = s_col_r = s_bar = s_mark_lbl = NULL;
    memset(s_rows, 0, sizeof(s_rows));
    refresh_segment();
    if (ui_state_get()->gesture_mode == UI_GESTURE_MODE_LADDER) build_ladder();
    else build_fixed();
}

static void rebuild_async(void *unused)
{
    (void)unused;
    s_rebuild_queued = false;
    // Never pull the tree from under a held chip; redo it after the drop.
    if (s_drag.chip) { s_rebuild_pending = true; return; }
    rebuild();
}

static void request_rebuild(void)
{
    if (s_rebuild_queued) return;
    s_rebuild_queued = true;
    lv_async_call(rebuild_async, NULL);
}

static void on_state_change(ui_state_field_t changed, void *user)
{
    (void)user;
    if (changed & (UI_STATE_FIELD_GESTURES | UI_STATE_FIELD_PRESETS
                 | UI_STATE_FIELD_PRESET_ORDER | UI_STATE_FIELD_UNITS)) {
        request_rebuild();
        return;
    }
    if ((changed & UI_STATE_FIELD_HEIGHT) && s_mark_lbl) {
        // Marker crossed a rung -> new position; otherwise only the text.
        const ui_state_t *s = ui_state_get();
        uint8_t order[UI_PRESET_COUNT];
        int n = 0;
        for (uint8_t i = 0; i < UI_PRESET_COUNT; i++) {
            if (s->presets[i].valid && (s->ladder_mask & (1u << i))) order[n++] = i;
        }
        if (marker_index(order, n) != s_mark_index) request_rebuild();
        else refresh_marker_text();
    }
}

static void on_scr_delete(lv_event_t *e)
{
    (void)e;
    ui_state_unsubscribe(on_state_change, NULL);
    lv_async_call_cancel(rebuild_async, NULL);
    lv_async_call_cancel(sheet_close_async, NULL);
    lv_async_call_cancel(show_presets_async, NULL);
    if (s_drag.timer) lv_timer_delete(s_drag.timer);
    if (s_drag.ghost) lv_obj_delete(s_drag.ghost);   // lives on the top layer
    memset(&s_drag, 0, sizeof(s_drag));
    s_root = s_body = s_col_l = s_col_r = s_bar = s_mark_lbl = s_sheet = NULL;
    s_seg_btn[0] = s_seg_btn[1] = NULL;
    memset(s_rows, 0, sizeof(s_rows));
    s_rebuild_pending = s_rebuild_queued = false;
}

void scr_gestures_create(lv_obj_t *parent)
{
    if (!parent) return;
    lv_obj_clean(parent);
    lv_obj_remove_flag(parent, LV_OBJ_FLAG_SCROLLABLE);
    theme_attach_refresh(parent, style_screen);
    style_screen(parent);
    lv_obj_add_event_cb(parent, on_scr_delete, LV_EVENT_DELETE, NULL);
    s_root = parent;

    lv_obj_t *bar = cmp_app_bar_create(parent, "Gestures");
    build_segment(bar);

    s_body = lv_obj_create(parent);
    lv_obj_remove_style_all(s_body);
    lv_obj_set_size(s_body, SCREEN_W, SCREEN_H - BODY_Y);
    lv_obj_set_pos(s_body, 0, BODY_Y);
    lv_obj_remove_flag(s_body, LV_OBJ_FLAG_SCROLLABLE);

    ui_state_subscribe(UI_STATE_FIELD_GESTURES | UI_STATE_FIELD_PRESETS
                     | UI_STATE_FIELD_PRESET_ORDER | UI_STATE_FIELD_UNITS
                     | UI_STATE_FIELD_HEIGHT,
                       on_state_change, NULL);
    rebuild();
}

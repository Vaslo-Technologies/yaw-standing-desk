// Home screen — primary control mode.
//
// Layout (480 x 320 landscape), v2:
//
//   ┌──────┬─────────────────────────────────────────────────────┐
//   │      │ 08:48 wifi bt MQTT o             [L] [E] [+] [S]    │  56 px
//   │  ↑   │ 22.4°C  612 ppm                                     │
//   │      ├─────────────────────────────────────────────────────┤
//   │  ≡   │ SITTING                                    ╭────╮   │
//   │      │ 780 mm                                     │1:25│   │  164 px
//   │  ↓   │                                            ╰────╯   │
//   │      │ ┌────┐ ┌────┐ ┌────┐ ┌────┐ ┌─                      │
//   │      │ │Sit │ │Stnd│ │Walk│ │ P4 │ │P5                     │  88 px
//   │      │ └────┘ └────┘ └────┘ └────┘ └─                      │
//   └──────┴─────────────────────────────────────────────────────┘
//    56 px
//
// Left rail spans the FULL screen height. Tapping anywhere in the upper /
// lower zone of the rail is the same as tapping the arrow itself — invisible
// buttons cover both halves, excluding a small drag strip around the handle.
//
// Left rail: motion control. Two modes selectable in settings:
//   - UI_CONTROL_SHIFTER (default): drag rail. Hamburger handle in centre,
//     drag up/down to move. Release = spring back & stop. Arrows ↑↓ flanking
//     the handle (close to it) brighten when dragging that direction.
//   - UI_CONTROL_BUTTONS: classic split, ↑ top half / ↓ bottom half, hold-to-move.
//
// Top bar, left: clock + connectivity icons (only the transports in use are
// shown) + presence dot; second line is the env readout, replaced by a
// warning while the driver is offline or the desk is not calibrated.
// Top bar, right: action buttons — light bar, edit presets (toggle), add
// preset, settings.
//
// Height block: posture / motion label above the big height readout. On the
// right either the standing-goal ring (UI_HOME_LAYOUT_RING) or two info tiles
// (UI_HOME_LAYOUT_TILES); both open the Today screen when tapped.

#include "scr_home.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "../theme/theme.h"
#include "../state/ui_state.h"
#include "../state/ui_events.h"
#include "../navigation.h"
#include "../components/cmp_keyboard.h"
#include "scr_setup.h"

// ---------------------------------------------------------------------------
// Layout constants
// ---------------------------------------------------------------------------

#define TOP_BAR_H               56   // clock + status line, action buttons
#define TOP_BAR_PAD_TOP         8
#define ACTION_BTN_SIZE         48
#define ACTION_BTN_GAP          6
#define ACTION_BTN_COUNT        3    // light, +, settings
#define ACTION_ROW_W            (ACTION_BTN_COUNT * ACTION_BTN_SIZE + \
                                 (ACTION_BTN_COUNT - 1) * ACTION_BTN_GAP)
#define ACTION_ROW_PAD_RIGHT    10
#define MAIN_PAD_X              14   // left/right inset of the main column content
#define STATUS_INFO_W           (SCREEN_W - LEFT_RAIL_W - MAIN_PAD_X - \
                                 ACTION_ROW_W - ACTION_ROW_PAD_RIGHT - SPACE_SM)
#define PRESENCE_DOT_SIZE       10
#define RING_SIZE               96
#define RING_WIDTH              9
#define TILE_W                  140
#define TILE_PAD_X              10
// CO2 tile bar: position on a fixed scale, colour by air quality.
#define CO2_SCALE_MIN_PPM       400    // outdoor air
#define CO2_SCALE_MAX_PPM       2000
#define CO2_WARN_PPM            1000   // time to ventilate
#define CO2_BAD_PPM             1400

#define LEFT_RAIL_W             56

// Top-right floating icon stack. No background container — buttons drop into
// the screen's top-right corner. ICON_BTN_W/H sized to keep the cog/plus/edit
// visually identical to the previous right rail; ICON_STACK_GAP separates them
// just enough to read as discrete touch targets.
#define ICON_BTN_W              44
#define ICON_BTN_H              56
#define ICON_STACK_GAP          8
#define ICON_STACK_TOP_PAD      4

// Preset cards: fixed height, width adapts to count.
//   - ≤ PRESET_FIT_MAX cards: spread evenly across the row (each up to
//     PRESET_CARD_W_MAX wide so 1–2 cards aren't lonely thumbnails). Scroll
//     is DISABLED in this mode.
//   - > PRESET_FIT_MAX cards: card width is sized so PRESET_FIT_MAX cards plus
//     a sliver of the next one are visible, hinting that you can scroll.
//     Scroll is enabled, snap on card start.
#define PRESET_CARD_W_MIN       80   // floor; never get narrower than this
#define PRESET_CARD_W_MAX       140  // upper cap when spreading evenly
#define PRESET_CARD_H           80
#define PRESET_CARD_GAP         8
#define PRESET_CARD_PAD_X       8
#define PRESET_ROW_BOTTOM_PAD   12
// Everything between the top bar and the preset row.
#define HEIGHT_BLOCK_H          (SCREEN_H - TOP_BAR_H - (PRESET_CARD_H + 8) - \
                                 PRESET_ROW_BOTTOM_PAD)
#define PRESET_FIT_MAX          4    // cards that fit without scrolling
#define PRESET_PEEK_RATIO_PCT   15   // how much of the next card peeks in

#define SHIFTER_DEADZONE_PX     12
#define SHIFTER_FULL_PX         40

// Shifter rail visual:
//   - Arrows rest at ±ARROW_REST_OFFSET_PX from centre.
//   - Hamburger sits below arrows in z-order so it never visually covers them.
//   - On drag, hamburger centre can travel within ±SHIFTER_PUSH_MAX_PX.
//   - The ACTIVE arrow is pushed once the hamburger gets within
//     ARROW_CONTACT_GAP_PX of its centre (smaller value = tighter spacing
//     between hamburger and arrow when in contact).
//   - The OPPOSITE arrow drifts toward / past centre at ARROW_FOLLOW_RATIO_PCT
//     of the hamburger's travel.
//   - Arrow translate is clamped so the arrow never exits the rail.
//   - Press on either arrow itself acts as a hold-to-move button.
#define ARROW_REST_OFFSET_PX    62   // distance of each arrow from centre at rest
#define SHIFTER_PUSH_MAX_PX     120  // absolute cap on hamburger position
#define HAMBURGER_HALF_PX       18   // hamburger is 36 px tall (bumped from 26 for a fatter tap target)
#define ARROW_HALF_PX           18   // arrow button is 36 px tall
// Tight contact: smaller than HAMBURGER_HALF + ARROW_HALF (= 31) so visually
// the hamburger and arrow are almost touching when push begins.
#define ARROW_CONTACT_GAP_PX    22
// How tightly the opposite arrow trails the hamburger (0..100).
#define ARROW_FOLLOW_RATIO_PCT  55


// Direction-of-motion animation on the active arrow during preset ramp.
// Repeats infinitely; translate_y oscillates outward (away from centre) by
// ARROW_MOTION_AMP_PX over ARROW_MOTION_PERIOD_MS, then back. Suppressed
// while the user is actively dragging the shifter pad (the drag handler
// already manipulates translate_y; the two would fight).
#define ARROW_MOTION_AMP_PX     6
#define ARROW_MOTION_PERIOD_MS  450

// STOP button visuals while motor is autonomously moving (preset ramp).
// Sized close to the hamburger so the swap doesn't visually jump.
#define STOP_BTN_W              40
#define STOP_BTN_H              40
#define STOP_BTN_RADIUS         8
// Touch target of the STOP button: the red square stays 40 px, but the
// whole rail width and this much height around it stops the desk.
#define STOP_HIT_H              136
// Setup guide: wait this long after a trigger before offering it, so the
// first status frames after boot (connected, then calibrated) can settle.
#define SETUP_OFFER_DELAY_MS    1500
#define BADGE_SIZE              10

// Delete-confirm modal box. Sized to centre comfortably in the 480×320 frame.
#define CONFIRM_BOX_W           320
#define CONFIRM_BOX_H           160
#define CONFIRM_BTN_H           56

// Rename dialog: row of name-colour swatches between the text field and the
// keyboard. About the size of a keyboard key.
#define SWATCH_SIZE             40
#define SWATCH_GAP              10
#define SWATCH_ROW_Y            102
#define SWATCH_RING_ROOM        8

// Drag-to-reorder. Finger holds the card still for
// DRAG_LONG_PRESS_MS, then it "lifts" and follows the finger horizontally.
// Wobbling more than DRAG_ABORT_TOLERANCE_PX during the arm phase cancels
// the long-press so the press can fall through to LVGL's scroll handling.
#define DRAG_LONG_PRESS_MS         500   // hold to lift (sheet or drag)
#define DRAG_ABORT_TOLERANCE_PX    16
#define DRAG_LIFT_SCALE_X256       280   // 1.09× zoom while lifted
#define DRAG_LIFT_SHADOW_W         12
#define DRAG_LIFT_SHADOW_OFS_Y     4

// ---------------------------------------------------------------------------
// Cached handles
// ---------------------------------------------------------------------------

static lv_obj_t *s_height_value;
static lv_obj_t *s_height_unit;     // "mm" / "cm" / "in" / "ft" beside height

static lv_obj_t *s_status_wifi;
static lv_obj_t *s_status_env;
static lv_obj_t *s_status_clock;
static lv_obj_t *s_top_bar;
static lv_obj_t *s_status_bt;
static lv_obj_t *s_status_mqtt;
static lv_obj_t *s_status_presence;
static lv_obj_t *s_state_label;      // SITTING / STANDING / GOING UP ...
static const char *s_posture_last;   // last text shown in s_state_label

// Right side of the height block — ring layout or tiles layout.
static lv_obj_t *s_ring_arc;
static lv_obj_t *s_ring_value;
static lv_obj_t *s_ring_sub;
static lv_obj_t *s_tile_stand_value;
static lv_obj_t *s_tile_stand_bar;
static lv_obj_t *s_tile_stand_unit;
static lv_obj_t *s_tile_env_value;
static lv_obj_t *s_tile_env_bar;
static ui_home_layout_t s_layout_built;
static ui_card_align_t  s_card_align_built;
static bool             s_prompt_built;       // height block shows the calibrate prompt
static bool             s_live_built;         // presets built as usable (synced + calibrated)
static lv_timer_t      *s_sync_timer;         // re-evaluates the "connecting" line

// Before the first complete driver state nothing driver-derived is shown as a
// fault: no "Not calibrated", no prompt, just calm
// placeholders. The prompt needs a synced driver that says "not calibrated".
static bool cal_prompt(const ui_state_t *s)   { return s->driver_synced && !s->calibrated; }
static bool presets_live(const ui_state_t *s) { return s->driver_synced && s->calibrated; }

#define SYNC_HINT_MS     500     // "Connecting" only if the link is not instant
#define SYNC_CABLE_MS    5000    // then point at the cable
static lv_obj_t        *s_cog_badge;          // dot on the settings button: setup steps open
static lv_timer_t      *s_setup_offer_timer;

static void refresh_posture(void);
static void refresh_motor(void);
static void refresh_setup_badge(void);
static void schedule_setup_offer(void);

static lv_obj_t *s_left_rail;
static lv_obj_t *s_arrow_up;
static lv_obj_t *s_arrow_down;
static lv_obj_t *s_shifter_pad;
static lv_obj_t *s_hamburger;     // visual handle inside shifter pad
static lv_obj_t *s_stop_btn;      // red STOP — shown instead of hamburger during preset ramp
static lv_obj_t *s_arrow_up_lbl;  // glyph label inside s_arrow_up (button)
static lv_obj_t *s_arrow_down_lbl;
static lv_obj_t *s_btn_up;
static lv_obj_t *s_btn_down;

static lv_obj_t *s_btn_settings;
static lv_obj_t *s_btn_light;
static lv_obj_t *s_btn_add;

static lv_obj_t *s_sheet_overlay;     // preset action sheet, NULL when closed
static uint8_t   s_sheet_slot;

static lv_obj_t *s_preset_row;
static lv_obj_t *s_preset_cards[UI_PRESET_COUNT];

// Modal delete-confirm overlay. Lives directly on the active screen so it
// draws over everything (including the right-edge icon stack). Pointer is
// cleared by an LV_EVENT_DELETE hook so it stays in sync if the overlay
// goes away for any reason (explicit dismiss or screen swap).
static lv_obj_t *s_confirm_overlay;
static uint8_t   s_confirm_slot;

// Rename dialog (edit mode → tap card body → keyboard for new label).
// Same lifecycle pattern as the delete confirm overlay.
static lv_obj_t *s_rename_overlay;
static lv_obj_t *s_rename_textarea;
static lv_obj_t *s_rename_swatch[UI_PRESET_COLOR_COUNT];
static uint8_t   s_rename_color;     // colour picked in the open dialog
static uint8_t   s_rename_slot;

// Drag-to-reorder state.
//
// At PRESSED we snapshot two anchors:
//   - initial_finger : finger position in SCREEN coords
//   - initial_scroll : row's scroll_x at the moment of press
// Everything else is derived from those two plus the live (finger, scroll)
// values. The dragged card's translate is computed as:
//
//   translate_x = (finger_now - initial_finger.x) + (scroll_now - initial_scroll)
//
// First term tracks the finger's screen movement; second term compensates
// for any scrolling that happened since the press, so the dragged card
// stays under the finger no matter how the row scrolls. Auto-scroll just
// changes scroll_x; the formula automatically picks that up the next time
// translate is computed.
//
//   armed    → long-press timer running, awaiting promotion
//   dragging → long-press fired, card is lifted
//   moved    → finger has actually moved past the threshold since lift,
//              i.e. this is a real reorder gesture (not a stationary
//              long-press, which falls through to rename)
static struct {
    bool        armed;
    bool        dragging;
    bool        moved;
    uint8_t     slot;
    int         card_w;
    lv_point_t  initial_finger;     // screen coords at PRESSED
    int         initial_scroll;     // row's scroll_x at PRESSED
    int         last_indev_x;       // current finger screen x (for autoscroll tick)
    lv_timer_t *timer;              // long-press arm
    lv_timer_t *scroll_timer;       // auto-scroll
} s_dnd;

// How many pixels the finger must travel after the long-press lift before
// we treat the gesture as a real drag (commit on release) rather than a
// tap-after-lift (fall through to rename).
#define DRAG_MOVE_THRESHOLD_PX  8

// Auto-scroll: when the finger lingers near the row's left/right viewport
// edge during a drag, the row scrolls in that direction so the user can
// pull the dragged card past cards that were off-screen. Velocity scales
// linearly with how deep into the edge zone the finger sits.
//
// Edge zone is intentionally narrow (30 px) so the inner ~85 % of the
// viewport is a "live drop" zone where auto-scroll never engages — the
// user can hold the dragged card anywhere in the middle without the row
// fighting them back to one end.
#define DRAG_AUTOSCROLL_EDGE_PX           35
#define DRAG_AUTOSCROLL_TICK_MS           25   // ~40 Hz
#define DRAG_AUTOSCROLL_MAX_PX_PER_TICK   6    // → max ~240 px/s

// Shared transition style attached to non-dragged cards for the duration of
// a drag. Any change to LV_STYLE_TRANSLATE_X on those cards then animates
// over ~180 ms instead of snapping — the discrete target_idx logic relies
// on this transition to make the snap-to-new-position feel smooth.
static lv_style_t                s_reorder_anim_style;
static lv_style_transition_dsc_t s_reorder_trans;
static bool                      s_reorder_inited;

// Suppress CLICKED-after-drop. CLICKED fires whenever press+release happens
// with small overall movement — including a drag that ended near the press
// origin. Without this guard, completing a tiny drag would also open the
// rename dialog. The cooldown is a short one-shot timer; while it's alive,
// cb_preset bails out of CLICKED.
#define DRAG_AFTER_DROP_COOLDOWN_MS  250
static lv_timer_t *s_drag_cooldown_timer;
// Snapshot of preset state at the last rebuild, used to decide whether the
// row needs full reconstruction or just an in-place text refresh. This is
// what prevents a button-press from being yanked out from under the user's
// finger every time `goto_preset` fires.
static uint16_t s_preset_valid_mask_last;   // 1 bit per valid slot at last build
static int      s_preset_count_last;
static uint8_t  s_preset_order_last[UI_PRESET_COUNT];  // matches state.preset_order at last build

static struct {
    bool       active;
    bool       sent_dir;
    bool       dir_up;
    lv_coord_t origin_y;
} s_drag;

// ---------------------------------------------------------------------------
// Style helpers
// ---------------------------------------------------------------------------

// lv_label_set_text() reallocates the text and invalidates the label even
// when nothing changed. Everything that runs on a state update goes through
// this instead, so an unchanged label costs one strcmp and no redraw.
static void label_set(lv_obj_t *lbl, const char *txt)
{
    if (!lbl) return;
    const char *cur = lv_label_get_text(lbl);
    if (cur && strcmp(cur, txt) == 0) return;
    lv_label_set_text(lbl, txt);
}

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

// Height readout: dimmed (DISABLED) while the driver is not synced.
static void style_height_value(lv_obj_t *o)
{
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_MUTED), LV_STATE_DISABLED);
}
static void style_rail_left(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_SURFACE), 0);
    lv_obj_set_style_border_side(o, LV_BORDER_SIDE_RIGHT, 0);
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
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_SECONDARY), 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_ACCENT_PRIMARY), LV_STATE_PRESSED);
    lv_obj_set_style_radius(o, 0, 0);
}

static void style_preset_card(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_SURFACE), 0);
    lv_obj_set_style_border_width(o, 2, 0);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_BORDER_SUBTLE), 0);
    lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, RADIUS_LG, 0);
}

static void style_preset_card_active(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_RAISED), 0);
    lv_obj_set_style_border_width(o, 2, 0);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_ACCENT_PRIMARY), 0);
    lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, RADIUS_LG, 0);
}

static void style_badge(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_ACCENT_WARNING), 0);
}

static void style_cta_button(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_ACCENT_PRIMARY), 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_ACCENT_PRIMARY_PRESS), LV_STATE_PRESSED);
    lv_obj_set_style_radius(o, RADIUS_LG, 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_BG_BASE), 0);
}

// Square action button in the top bar (light / edit / add / settings).
static void style_action_button(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_SURFACE), 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_RAISED), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_BORDER_SUBTLE), 0);
    lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, RADIUS_MD, 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_ACCENT_PRIMARY), LV_STATE_PRESSED);
}

// Light button: accent-coloured icon and outline while a light is on.
// Hidden when the driver has no light connected (light type none).
static void style_light_button(lv_obj_t *o)
{
    style_action_button(o);
    if (ui_state_get()->light_type == UI_LIGHT_TYPE_NONE) {
        lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    }
    if (ui_state_light_any_on()) {
        lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_ACCENT_STAND), 0);
        lv_obj_set_style_border_color(o, theme_color(THEME_COLOR_ACCENT_STAND), 0);
    }
}

// Preset name colour: the user's pick for that slot (rename dialog), from the
// same contrast-checked accent pairs as the theme accents. The theme refresh
// registry only hands a styler the object, so there is one styler per colour.
static void style_name_default(lv_obj_t *o)
{ lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_PRIMARY), 0); }
#define NAME_STYLER(n) \
    static void style_name_accent##n(lv_obj_t *o) \
    { lv_obj_set_style_text_color(o, theme_accent_color((theme_accent_t)(n)), 0); }
NAME_STYLER(0) NAME_STYLER(1) NAME_STYLER(2)
NAME_STYLER(3) NAME_STYLER(4) NAME_STYLER(5)
#undef NAME_STYLER

static theme_refresh_fn preset_name_styler(uint8_t slot)
{
    static const theme_refresh_fn stylers[UI_PRESET_COLOR_COUNT] = {
        style_name_default,
        style_name_accent0, style_name_accent1, style_name_accent2,
        style_name_accent3, style_name_accent4, style_name_accent5,
    };
    uint8_t c = ui_state_get()->preset_color[slot];
    return stylers[c < UI_PRESET_COLOR_COUNT ? c : UI_PRESET_COLOR_DEFAULT];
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

static void style_ring(lv_obj_t *o)
{
    lv_obj_set_style_arc_color(o, theme_color(THEME_COLOR_BG_RAISED), LV_PART_MAIN);
    lv_obj_set_style_arc_color(o, theme_color(THEME_COLOR_ACCENT_STAND), LV_PART_INDICATOR);
}

// CO2 bar: green below CO2_WARN_PPM, warning colour up to CO2_BAD_PPM,
// danger colour above. Also the theme-switch hook for the bar.
static void style_co2_bar(lv_obj_t *o)
{
    const ui_state_t *s = ui_state_get();
    theme_color_id_t col = THEME_COLOR_ACCENT_SUCCESS;
    if (s->co2_ppm >= CO2_BAD_PPM)       col = THEME_COLOR_ACCENT_DANGER;
    else if (s->co2_ppm >= CO2_WARN_PPM) col = THEME_COLOR_ACCENT_WARNING;
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_RAISED), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(o, theme_color(col), LV_PART_INDICATOR);
}

static void style_progress_bar(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_RAISED), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_ACCENT_STAND), LV_PART_INDICATOR);
}

static void style_hamburger_bar(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_TEXT_SECONDARY), 0);
}

static void style_stop_button(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_ACCENT_DANGER), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_80, LV_STATE_PRESSED);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_radius(o, STOP_BTN_RADIUS, 0);
    // Inherited by the glyph, so a theme switch recolours it too.
    lv_obj_set_style_text_color(o, theme_color(THEME_COLOR_TEXT_ON_ACCENT), 0);
}

// Arrow brightness in shifter mode. The arrow handles passed in are button
// containers; the actual label that displays the glyph is stashed in the
// module-static s_arrow_up_lbl / s_arrow_down_lbl. The fallback path (label
// passed directly) is kept for the trivial case where the caller already has
// the label.
static void apply_arrow_intensity(lv_obj_t *arrow, bool active, int strength_pct)
{
    if (!arrow) return;
    lv_obj_t *lbl = arrow;
    if (arrow == s_arrow_up   && s_arrow_up_lbl)   lbl = s_arrow_up_lbl;
    if (arrow == s_arrow_down && s_arrow_down_lbl) lbl = s_arrow_down_lbl;

    if (!active) {
        lv_obj_set_style_text_color(lbl, theme_color(THEME_COLOR_TEXT_MUTED), 0);
        lv_obj_set_style_text_opa(lbl, LV_OPA_50, 0);
    } else {
        lv_obj_set_style_text_color(lbl, theme_color(THEME_COLOR_ACCENT_PRIMARY), 0);
        int s = strength_pct > 100 ? 100 : (strength_pct < 0 ? 0 : strength_pct);
        lv_obj_set_style_text_opa(lbl, 128 + (255 - 128) * s / 100, 0);
    }
}

// ---------------------------------------------------------------------------
// Arrow motion animation + STOP swap
// ---------------------------------------------------------------------------

// Translate-y oscillation on the active arrow during autonomous motion. The
// anim drives translate_y from 0 to ±AMP and back via the playback phase;
// infinite repeat keeps it ticking until apply_arrow_motion_anim(_, false)
// cancels it.
static void anim_arrow_translate(void *var, int32_t v)
{
    // var is the arrow's glyph label. set_style_translate_y invalidates it.
    lv_obj_set_style_translate_y((lv_obj_t *)var, v, 0);
}

static void apply_arrow_motion_anim(lv_obj_t *arrow, bool on)
{
    if (!arrow) return;
    // Animate the glyph label, not the arrow button: the button is the
    // invisible 56 x 134 px tap zone, and translating it invalidated that
    // whole zone on every animation frame. The label is ~20 px square.
    // (The shifter drag still translates the button itself — a different
    // object, so the two never fight.)
    lv_obj_t *glyph = (arrow == s_arrow_up) ? s_arrow_up_lbl : s_arrow_down_lbl;
    if (!glyph) return;
    lv_anim_delete(glyph, anim_arrow_translate);
    if (!on) {
        if (lv_obj_get_style_translate_y(glyph, 0) != 0) {
            lv_obj_set_style_translate_y(glyph, 0, 0);
        }
        return;
    }
    // Up arrow drifts further up (negative translate), down arrow drifts down.
    int32_t to = (arrow == s_arrow_up) ? -ARROW_MOTION_AMP_PX
                                       :  ARROW_MOTION_AMP_PX;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, glyph);
    lv_anim_set_exec_cb(&a, anim_arrow_translate);
    lv_anim_set_values(&a, 0, to);
    lv_anim_set_duration(&a, ARROW_MOTION_PERIOD_MS);
    lv_anim_set_playback_duration(&a, ARROW_MOTION_PERIOD_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_start(&a);
}

// Swap hamburger ↔ STOP button. STOP is only shown during autonomous motor
// movement (preset ramp); while the user is actively dragging the shifter,
// they need the hamburger as the visible handle.
static void apply_shifter_stop_visual(bool show_stop)
{
    if (!s_hamburger || !s_stop_btn) return;
    if (show_stop) {
        lv_obj_add_flag(s_hamburger, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_stop_btn, LV_OBJ_FLAG_HIDDEN);
        // The STOP hit area overlaps the arrow zones; while it is shown it
        // has to win the touch.
        lv_obj_move_foreground(s_stop_btn);
    } else {
        lv_obj_remove_flag(s_hamburger, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_stop_btn, LV_OBJ_FLAG_HIDDEN);
    }
}

// ---------------------------------------------------------------------------
// Data refresh
// ---------------------------------------------------------------------------

// A preset is "active" iff the live height exactly matches its stored value.
// No active_preset state field anywhere — the highlight is derived purely
// from current state, so motor moves, manual nudges, and goto_preset all
// settle into the right visual without separate bookkeeping. Tolerance can
// be added here later if the motor turns out to overshoot in real hardware.
static bool preset_is_active(const ui_state_t *s, uint8_t slot)
{
    return s->presets[slot].valid &&
           s->presets[slot].height_mm == s->height_mm;
}

static void refresh_height(void)
{
    const ui_state_t *s = ui_state_get();
    if (s_height_value) {
        // Dimmed while the driver is not (yet) synced: last known value, or
        // dashes before the first one ever arrived.
        if (s->driver_synced) {
            lv_obj_remove_state(s_height_value, LV_STATE_DISABLED);
            if (s_height_unit) lv_obj_remove_state(s_height_unit, LV_STATE_DISABLED);
        } else {
            lv_obj_add_state(s_height_value, LV_STATE_DISABLED);
            if (s_height_unit) lv_obj_add_state(s_height_unit, LV_STATE_DISABLED);
        }
        if (!s->driver_ever_synced || !s->calibrated) {
            label_set(s_height_value, "---");
        } else {
            char buf[12];
            ui_units_format_value(buf, sizeof(buf), s->height_mm, s->units);
            label_set(s_height_value, buf);
        }
    }
    label_set(s_height_unit, ui_units_suffix(s->units));
    refresh_posture();
}

static void refresh_status_clock(void)
{
    if (!s_status_clock) return;
    const ui_state_t *s = ui_state_get();
    char buf[8];
    if (s->clock_valid) {
        lv_snprintf(buf, sizeof(buf), "%02u:%02u",
                    (unsigned)s->clock_h, (unsigned)s->clock_m);
    } else {
        lv_snprintf(buf, sizeof(buf), "--:--");
    }
    label_set(s_status_clock, buf);
}

// Connectivity icon: hidden when the transport is not used at all, dimmed
// warning colour while it is down, regular secondary text colour when up.
static void set_link_icon(lv_obj_t *lbl, ui_link_t st)
{
    if (!lbl) return;
    if (st == UI_LINK_UNUSED) {
        lv_obj_add_flag(lbl, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_remove_flag(lbl, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_text_color(lbl,
        theme_color(st == UI_LINK_UP ? THEME_COLOR_TEXT_SECONDARY
                                     : THEME_COLOR_ACCENT_WARNING), 0);
}

static void refresh_status_links(void)
{
    const ui_state_t *s = ui_state_get();
    set_link_icon(s_status_wifi, s->net_wifi);
    set_link_icon(s_status_bt,   s->net_bt);
    set_link_icon(s_status_mqtt, s->net_mqtt);

    // Presence dot: filled green = somebody at the desk, hollow = nobody.
    // Hidden when there is no presence sensor.
    if (s_status_presence) {
        if (!s->presence_valid) {
            lv_obj_add_flag(s_status_presence, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(s_status_presence, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_bg_color(s_status_presence,
                theme_color(THEME_COLOR_ACCENT_SUCCESS), 0);
            lv_obj_set_style_bg_opa(s_status_presence,
                s->presence ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
            lv_obj_set_style_border_color(s_status_presence,
                theme_color(s->presence ? THEME_COLOR_ACCENT_SUCCESS
                                        : THEME_COLOR_TEXT_MUTED), 0);
        }
    }
}

#define NOTICE_SHOW_MS  2000

static bool notice_fresh(const ui_state_t *s)
{
    return s->notice[0] && lv_tick_elaps(s->notice_tick) < NOTICE_SHOW_MS;
}

// " · 8 min" / " · 45 s" for the estimated wait, "" when unknown.
static void fmt_wait(char *buf, size_t sz, uint16_t s)
{
    if (s == 0)       buf[0] = '\0';
    else if (s >= 90) lv_snprintf(buf, sz, " \xC2\xB7 %u min", (unsigned)((s + 59) / 60));
    else              lv_snprintf(buf, sz, " \xC2\xB7 %u s", (unsigned)s);
}

// Leg list "1, 3" from a bit mask (bit i = leg i+1).
static void fmt_legs(char *buf, size_t sz, uint8_t legs)
{
    size_t n = 0;
    buf[0] = '\0';
    for (int i = 0; i < 8 && n + 4 < sz; ++i) {
        if (!((legs >> i) & 1)) continue;
        n += lv_snprintf(buf + n, sz - n, "%s%d", n ? ", " : "", i + 1);
    }
}

// Status-line text for a driver fault / rest; false = no fault.
static bool fault_text(const ui_state_t *s, char *buf, size_t sz,
                       theme_color_id_t *col)
{
    char extra[24];
    switch (s->fault) {
    case UI_FAULT_NONE:
        return false;
    case UI_FAULT_DUTY_REST:
        // Normal, like any desk: 2 min of motion, then a rest.
        fmt_wait(extra, sizeof(extra), s->cooldown_s);
        lv_snprintf(buf, sz, "Motors resting%s", extra);
        *col = THEME_COLOR_ACCENT_WARNING;
        return true;
    case UI_FAULT_OVERHEAT:
        fmt_wait(extra, sizeof(extra), s->cooldown_s);
        lv_snprintf(buf, sz, LV_SYMBOL_WARNING " Driver hot, cooling%s", extra);
        *col = THEME_COLOR_ACCENT_WARNING;
        return true;
    case UI_FAULT_SUPPLY:
        lv_snprintf(buf, sz, LV_SYMBOL_WARNING " Power dip, waiting");
        *col = THEME_COLOR_ACCENT_WARNING;
        return true;
    case UI_FAULT_OVERCURRENT:
        fmt_legs(extra, sizeof(extra), s->fault_legs);
        lv_snprintf(buf, sz, LV_SYMBOL_WARNING " Overcurrent%s%s - power-cycle",
                    extra[0] ? " leg " : "", extra);
        break;
    case UI_FAULT_RECURRING:
        lv_snprintf(buf, sz, LV_SYMBOL_WARNING " Power faults - power-cycle");
        break;
    case UI_FAULT_CHIP_LOST:
        fmt_legs(extra, sizeof(extra), s->fault_legs);
        lv_snprintf(buf, sz, LV_SYMBOL_WARNING " Driver chip lost%s%s",
                    extra[0] ? ", leg " : "", extra);
        break;
    case UI_FAULT_LEGS_MISSING:
        fmt_legs(extra, sizeof(extra), s->fault_legs);
        lv_snprintf(buf, sz, LV_SYMBOL_WARNING " Leg %s missing - check cable",
                    extra[0] ? extra : "?");
        break;
    default:
        lv_snprintf(buf, sz, LV_SYMBOL_WARNING " Desk fault - power-cycle");
        break;
    }
    *col = THEME_COLOR_ACCENT_DANGER;
    return true;
}

// Second line of the top bar. Problems the user has to act on win over the
// env readout: driver offline > driver fault / rest > desk not calibrated >
// temperature / CO2.
static void refresh_status_line2(void)
{
    if (!s_status_env) return;
    const ui_state_t *s = ui_state_get();
    theme_color_id_t col = THEME_COLOR_TEXT_MUTED;
    char buf[48];
    buf[0] = '\0';
    if (notice_fresh(s)) {
        // Short answer to a gesture ("Top of the ladder") wins for a moment.
        lv_snprintf(buf, sizeof(buf), "%s", s->notice);
        col = THEME_COLOR_TEXT_PRIMARY;
    } else if (!s->driver_synced) {
        // Quiet at first (a normal boot syncs within a few hundred ms), then
        // "connecting", then the likely cause.
        const uint32_t t = ui_state_unsynced_for_ms();
        if (t >= SYNC_CABLE_MS) {
            lv_snprintf(buf, sizeof(buf), LV_SYMBOL_WARNING " Check the desk cable");
            col = THEME_COLOR_ACCENT_DANGER;
        } else if (t >= SYNC_HINT_MS) {
            lv_snprintf(buf, sizeof(buf), "%s", s->driver_ever_synced ? "Reconnecting"
                                                                      : "Connecting to desk");
        }
    } else if (fault_text(s, buf, sizeof(buf), &col)) {
        // buf + col set
    } else if (!s->calibrated) {
        lv_snprintf(buf, sizeof(buf), LV_SYMBOL_WARNING " Not calibrated");
        col = THEME_COLOR_ACCENT_WARNING;
    } else if (s->env_valid) {
        int t  = s->temp_c10;
        int at = t < 0 ? -t : t;
        if (s_layout_built == UI_HOME_LAYOUT_TILES) {
            // CO2 already has its own tile in this layout.
            lv_snprintf(buf, sizeof(buf), "%s%d.%d\xC2\xB0" "C",
                        t < 0 ? "-" : "", at / 10, at % 10);
        } else {
            lv_snprintf(buf, sizeof(buf), "%s%d.%d\xC2\xB0" "C   %u ppm",
                        t < 0 ? "-" : "", at / 10, at % 10, (unsigned)s->co2_ppm);
        }
    }
    label_set(s_status_env, buf);
    lv_obj_set_style_text_color(s_status_env, theme_color(col), 0);
}

static void refresh_status_all(void)
{
    refresh_status_clock();
    refresh_status_links();
    refresh_status_line2();
}

// Posture / motion label above the height readout. Called on every height
// frame while the desk moves, so it only touches the label when the text
// actually changes (s_posture_last).
static void refresh_posture(void)
{
    if (!s_state_label) return;
    const ui_state_t *s = ui_state_get();
    const char *txt;
    theme_color_id_t col;
    static const char k_none[] = "";
    if (!s->driver_synced) {
        txt = k_none;             col = THEME_COLOR_TEXT_MUTED;
    } else if (s->motor == UI_MOTOR_FAULT ||
               s->fault >= UI_FAULT_FIRST_HALT) {
        txt = "FAULT";            col = THEME_COLOR_ACCENT_DANGER;
    } else if (s->fault == UI_FAULT_DUTY_REST) {
        txt = "RESTING";          col = THEME_COLOR_ACCENT_WARNING;
    } else if (s->fault != UI_FAULT_NONE) {
        txt = "COOLING DOWN";     col = THEME_COLOR_ACCENT_WARNING;
    } else if (s->motor == UI_MOTOR_CALIBRATING) {
        txt = "CALIBRATING";      col = THEME_COLOR_ACCENT_WARNING;
    } else if (s->motor == UI_MOTOR_MOVING_UP) {
        txt = "GOING UP";         col = THEME_COLOR_ACCENT_PRIMARY;
    } else if (s->motor == UI_MOTOR_MOVING_DOWN) {
        txt = "GOING DOWN";       col = THEME_COLOR_ACCENT_PRIMARY;
    } else if (!s->calibrated) {
        txt = "NOT CALIBRATED";   col = THEME_COLOR_ACCENT_WARNING;
    } else if (s->height_mm >= s->stand_threshold_mm) {
        txt = "STANDING";         col = THEME_COLOR_ACCENT_STAND;
    } else {
        txt = "SITTING";          col = THEME_COLOR_ACCENT_PRIMARY;
    }
    if (txt == s_posture_last) return;
    s_posture_last = txt;
    lv_label_set_text_static(s_state_label, txt);
    lv_obj_set_style_text_color(s_state_label, theme_color(col), 0);
}

// Standing-goal ring / tiles.
static void refresh_standing(void)
{
    const ui_state_t *s = ui_state_get();
    unsigned today = s->stand_today_min;
    unsigned goal  = s->stand_goal_min;
    int pct = goal ? (int)(today * 100u / goal) : 0;
    if (pct > 100) pct = 100;

    if (s_ring_arc)   lv_arc_set_value(s_ring_arc, pct);
    if (s_ring_value) lv_label_set_text_fmt(s_ring_value, "%u:%02u", today / 60, today % 60);
    if (s_ring_sub) {
        if (goal % 60 == 0) lv_label_set_text_fmt(s_ring_sub, "of %u h", goal / 60);
        else                lv_label_set_text_fmt(s_ring_sub, "of %u:%02u", goal / 60, goal % 60);
    }
    if (s_tile_stand_value) {
        lv_label_set_text_fmt(s_tile_stand_value, "%u:%02u", today / 60, today % 60);
    }
    if (s_tile_stand_unit) {
        if (goal % 60 == 0) lv_label_set_text_fmt(s_tile_stand_unit, "of %u h", goal / 60);
        else                lv_label_set_text_fmt(s_tile_stand_unit, "of %u:%02u", goal / 60, goal % 60);
    }
    if (s_tile_stand_bar) lv_bar_set_value(s_tile_stand_bar, pct, LV_ANIM_OFF);
    if (s_tile_env_value) {
        if (s->env_valid) lv_label_set_text_fmt(s_tile_env_value, "%u", (unsigned)s->co2_ppm);
        else              lv_label_set_text(s_tile_env_value, "-");
    }
    if (s_tile_env_bar) {
        // No reading = empty bar. A reading below the scale still shows a
        // sliver so the bar never looks "off" while the sensor works.
        int v = s->env_valid ? (int)s->co2_ppm : CO2_SCALE_MIN_PPM;
        if (s->env_valid && v < CO2_SCALE_MIN_PPM + 60) v = CO2_SCALE_MIN_PPM + 60;
        lv_bar_set_value(s_tile_env_bar, v, LV_ANIM_OFF);
        style_co2_bar(s_tile_env_bar);
    }
}

// Theme switch hook for everything whose colour depends on live state
// (link icons, warning line, posture label, height accent). Registered on
// the top bar container.
static void style_top_bar(lv_obj_t *o)
{
    (void)o;
    refresh_status_all();
    s_posture_last = NULL;
    refresh_posture();
    refresh_motor();
}

static void rebuild_preset_row(void);
static void rebuild_left_rail(void);

static void refresh_motor(void)
{
    const ui_state_t *s = ui_state_get();
    bool up     = (s->motor == UI_MOTOR_MOVING_UP);
    bool dn     = (s->motor == UI_MOTOR_MOVING_DOWN);
    bool moving = up || dn;

    // Height value picks up the accent colour while the table is in motion.
    // Override the style_text_primary attached via theme_attach_refresh; the
    // override is re-applied on every motor transition so theme switches
    // (which only happen on Settings, where motor is idle) settle correctly.
    if (s_height_value) {
        lv_obj_set_style_text_color(s_height_value,
            theme_color(moving ? THEME_COLOR_ACCENT_PRIMARY
                               : THEME_COLOR_TEXT_PRIMARY), 0);
    }

    if (s->control_mode == UI_CONTROL_SHIFTER) {
        apply_arrow_intensity(s_arrow_up,   up, 100);
        apply_arrow_intensity(s_arrow_down, dn, 100);

        // Arrow motion animation: only while the panel is reporting motion
        // AND the user isn't already manipulating translate_y via shifter
        // drag. The drag handler runs apply_arrow_motion_anim(_, false) at
        // PRESSED so we don't need to re-check s_drag.active here for the
        // false case; we just gate the true case on it.
        apply_arrow_motion_anim(s_arrow_up,   up && !s_drag.active);
        apply_arrow_motion_anim(s_arrow_down, dn && !s_drag.active);

        // STOP swap: red square replaces the hamburger only when motion is
        // truly autonomous. That excludes both shifter drag (handle owned
        // by the user) AND arrow hold-to-move (release the arrow = motor
        // stops, no separate STOP affordance needed). LVGL's pressed state
        // on the arrow button is the cleanest read of "user has their
        // finger on this arrow right now".
        bool arrow_held =
            (s_arrow_up   && lv_obj_has_state(s_arrow_up,   LV_STATE_PRESSED)) ||
            (s_arrow_down && lv_obj_has_state(s_arrow_down, LV_STATE_PRESSED));
        apply_shifter_stop_visual(moving && !s_drag.active && !arrow_held);
    }
    refresh_posture();
}

// ---------------------------------------------------------------------------
// State observer
// ---------------------------------------------------------------------------

static void on_state_change(ui_state_field_t changed, void *user);

// Fires when any home-tree widget is being deleted — which happens when the
// next screen's create() calls lv_obj_clean(parent). At that point the
// observer is still subscribed but its cached widget handles are about to
// dangle; unsubscribing here lets background state changes (e.g. Units toggle
// from Settings) fire harmlessly until home is rebuilt.
static void sheet_auto_cancel(void);

static void on_home_widget_deleted(lv_event_t *e)
{
    (void)e;
    ui_state_unsubscribe(on_state_change, NULL);
    sheet_auto_cancel();
    if (s_sync_timer) {
        lv_timer_delete(s_sync_timer);
        s_sync_timer = NULL;
    }
}

// Only does work while the driver is not synced (the line changes with time).
static void sync_tick(lv_timer_t *t)
{
    (void)t;
    // Also while a notice is up, so it disappears on time.
    static bool s_notice_was_fresh;
    const ui_state_t *s = ui_state_get();
    const bool fresh = notice_fresh(s);
    if (!s->driver_synced || fresh || s_notice_was_fresh) refresh_status_line2();
    s_notice_was_fresh = fresh;
}

// --- Setup guide hooks -------------------------------------------------------

static void refresh_setup_badge(void)
{
    if (!s_cog_badge) return;
    if (ui_state_get()->driver_synced && ui_state_setup_open()) lv_obj_remove_flag(s_cog_badge, LV_OBJ_FLAG_HIDDEN);
    else                       lv_obj_add_flag(s_cog_badge, LV_OBJ_FLAG_HIDDEN);
}

// The guide opens on its own only from Home, with the driver talking and the
// desk standing still, and only for steps the user has not skipped.
static bool setup_offer_allowed(void)
{
    const ui_state_t *s = ui_state_get();
    return nav_current() == NAV_SCREEN_HOME && s->driver_synced &&
           s->motor == UI_MOTOR_IDLE && ui_state_setup_to_offer() != 0 &&
           !s_rename_overlay && !s_confirm_overlay && !s_sheet_overlay;
}

static void setup_offer_tick(lv_timer_t *t)
{
    (void)t;
    s_setup_offer_timer = NULL;          // one-shot: LVGL deletes it after this call
    if (!setup_offer_allowed()) return;
    scr_setup_begin(false);
    nav_goto(NAV_SCREEN_SETUP);
}

static void schedule_setup_offer(void)
{
    if (s_setup_offer_timer || !setup_offer_allowed()) return;
    s_setup_offer_timer = lv_timer_create(setup_offer_tick, SETUP_OFFER_DELAY_MS, NULL);
    lv_timer_set_repeat_count(s_setup_offer_timer, 1);
}

static void cb_calibrate(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    scr_setup_begin(true);
    nav_goto(NAV_SCREEN_SETUP);
}

static void rebuild_home_async(void *unused)
{
    (void)unused;
    if (nav_current() != NAV_SCREEN_HOME) return;
    lv_obj_t *scr = lv_screen_active();
    if (scr) scr_home_create(scr);
}

static void on_state_change(ui_state_field_t changed, void *user)
{
    (void)user;
    // Height drives the active-preset highlight via preset_is_active(), so a
    // height change has to nudge the preset row even though no preset slot
    // changed — different card may now match the new value.
    if (changed & UI_STATE_FIELD_HEIGHT) {
        refresh_height();
        rebuild_preset_row();
    }
    if (changed & UI_STATE_FIELD_PRESETS) {
        rebuild_preset_row();
    }
    // Units change only affects presentation: re-render height + card values.
    if (changed & UI_STATE_FIELD_UNITS) {
        refresh_height();
        rebuild_preset_row();
    }
    if (changed & UI_STATE_FIELD_PRESET_ORDER)  rebuild_preset_row();
    if (changed & (UI_STATE_FIELD_CONN | UI_STATE_FIELD_CALIB)) {
        const ui_state_t *s = ui_state_get();
        refresh_status_line2();
        refresh_height();
        refresh_posture();
        // Number <-> "needs calibration" prompt is a different widget tree,
        // and the preset cards are styled usable / greyed at build time.
        if (cal_prompt(s) != s_prompt_built || presets_live(s) != s_live_built) {
            lv_async_call(rebuild_home_async, NULL);
        }
    }
    if (changed & (UI_STATE_FIELD_CALIB | UI_STATE_FIELD_SETUP |
                   UI_STATE_FIELD_CONN | UI_STATE_FIELD_MOTOR)) {
        refresh_setup_badge();
        schedule_setup_offer();
    }
    if (changed & UI_STATE_FIELD_STATUS) {
        refresh_status_all();
        refresh_standing();        // CO2 tile shares the env data
    }
    if (changed & UI_STATE_FIELD_STANDING)      refresh_standing();
    if ((changed & UI_STATE_FIELD_LIGHT) && s_btn_light) {
        style_light_button(s_btn_light);
    }
    // Layout variant changed (Ring <-> Tiles): rebuild the whole screen, but
    // never from inside the observer chain.
    if ((changed & UI_STATE_FIELD_UI_PREFS) &&
        (ui_state_get()->home_layout != s_layout_built ||
         ui_state_get()->card_align  != s_card_align_built)) {
        lv_async_call(rebuild_home_async, NULL);
    }
    if (changed & UI_STATE_FIELD_MOTOR) {
        refresh_motor();
        refresh_status_line2();    // fault / rest reason
        refresh_posture();
    }
    if (changed & UI_STATE_FIELD_CONTROL_MODE)  rebuild_left_rail();
}

// ---------------------------------------------------------------------------
// Up / Down callbacks (button mode)
// ---------------------------------------------------------------------------

static void cb_up_btn(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED)  ui_event_button_up(true);
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) ui_event_button_up(false);
}

static void cb_down_btn(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED)  ui_event_button_down(true);
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) ui_event_button_down(false);
}

// ---------------------------------------------------------------------------
// Shifter (Tesla-style)
// ---------------------------------------------------------------------------

static void shifter_emit_stop(void)
{
    if (!s_drag.sent_dir) return;
    if (s_drag.dir_up)  ui_event_button_up(false);
    else                ui_event_button_down(false);
    s_drag.sent_dir = false;
}

static void cb_shifter(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_active();
    if (!indev) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);

    if (code == LV_EVENT_PRESSED) {
        s_drag.active = true;
        s_drag.sent_dir = false;
        s_drag.origin_y = p.y;
        apply_arrow_intensity(s_arrow_up, false, 0);
        apply_arrow_intensity(s_arrow_down, false, 0);
        // Drag has taken over — cancel any motion animation that was running
        // due to a preset ramp, and put the hamburger back so the user has
        // a handle to grab.
        apply_arrow_motion_anim(s_arrow_up, false);
        apply_arrow_motion_anim(s_arrow_down, false);
        apply_shifter_stop_visual(false);
    } else if (code == LV_EVENT_PRESSING) {
        if (!s_drag.active) return;
        int dy = (int)p.y - (int)s_drag.origin_y;
        bool up = (dy < 0);
        int dist = abs(dy);
        int strength = 0;
        if (dist > SHIFTER_DEADZONE_PX) {
            int span = SHIFTER_FULL_PX - SHIFTER_DEADZONE_PX;
            strength = (dist - SHIFTER_DEADZONE_PX) * 100 / (span > 0 ? span : 1);
            if (strength > 100) strength = 100;
        }
        apply_arrow_intensity(s_arrow_up,   up && strength > 0, strength);
        apply_arrow_intensity(s_arrow_down, !up && strength > 0, strength);

        // Move hamburger visually with finger (clamped to SHIFTER_PUSH_MAX_PX).
        // The hamburger can freely cross ARROW_REST_OFFSET; arrows handle
        // their own "being pushed" logic below.
        int tdy = dy;

        // Stop the hamburger before it can overrun the parked arrow. Once the
        // active arrow has hit the rail edge it can't recede any further, so
        // we cap the hamburger at (contact + max_arrow_push) and subtract a
        // small buffer so it visually parks just shy of the arrow rather than
        // sliding onto it.
        {
            const int rail_half_   = SCREEN_H / 2;
            const int arrow_max_t_ =  rail_half_ - ARROW_HALF_PX - ARROW_REST_OFFSET_PX;
            const int contact_y_   =  ARROW_REST_OFFSET_PX - ARROW_CONTACT_GAP_PX;
            const int buffer_      =  8;
            int tdy_cap = contact_y_ + arrow_max_t_ - buffer_;
            if (tdy_cap > SHIFTER_PUSH_MAX_PX) tdy_cap = SHIFTER_PUSH_MAX_PX;
            if (tdy >  tdy_cap) tdy =  tdy_cap;
            if (tdy < -tdy_cap) tdy = -tdy_cap;
        }
        if (s_hamburger) {
            lv_obj_set_style_translate_y(s_hamburger, tdy, 0);
            lv_obj_invalidate(s_hamburger);
        }

        // Arrow positioning logic. For each arrow, compute two contributions:
        //   - active_push: nonzero only when hamburger's near edge meets the
        //     arrow's near edge. Pushes the arrow out by overshoot amount.
        //   - trailing_follow: proportional drift in the OPPOSITE direction
        //     of the active push (i.e. trailing arrow chases the hamburger).
        //
        // For the UP arrow (above centre, negative offset):
        //   - It's the ACTIVE arrow when dragging up (tdy < 0).
        //   - The hamburger centre meets the arrow when tdy hits
        //     -(ARROW_REST_OFFSET - ARROW_CONTACT_GAP), call it -contact_y.
        //     Once tdy goes below -contact_y, overshoot = tdy + contact_y.
        //   - When dragging down, this arrow is the TRAILING one and follows
        //     the hamburger downward at the follow ratio.
        // Same shape, mirrored, for the DOWN arrow.
        const int contact_y = ARROW_REST_OFFSET_PX - ARROW_CONTACT_GAP_PX;

        // Clamp arrow translates so the arrow never crosses the rail boundary.
        // Rail height = SCREEN_H = 320. Half = 160. Arrow centre can go up to
        // (rail_half - ARROW_HALF) from centre, so the max upward translate
        // of the UP arrow (rest at -ARROW_REST_OFFSET) is bounded by how much
        // further toward the top edge it can travel.
        const int rail_half     = SCREEN_H / 2;
        const int up_max_neg    = -(rail_half - ARROW_HALF_PX - ARROW_REST_OFFSET_PX);
        const int up_max_pos    =  (rail_half - ARROW_HALF_PX - ARROW_REST_OFFSET_PX);
        const int dn_max_pos    =  (rail_half - ARROW_HALF_PX - ARROW_REST_OFFSET_PX);
        const int dn_max_neg    = -(rail_half - ARROW_HALF_PX - ARROW_REST_OFFSET_PX);

        if (s_arrow_up) {
            int t;
            if (tdy < -contact_y) {
                t = tdy + contact_y;          // active push upward (negative)
            } else if (tdy > 0) {
                t = (tdy * ARROW_FOLLOW_RATIO_PCT) / 100;  // trailing, down
            } else {
                t = 0;
            }
            if (t < up_max_neg) t = up_max_neg;
            if (t > up_max_pos) t = up_max_pos;
            lv_obj_set_style_translate_y(s_arrow_up, t, 0);
            lv_obj_invalidate(s_arrow_up);
        }
        if (s_arrow_down) {
            int t;
            if (tdy > contact_y) {
                t = tdy - contact_y;          // active push downward (positive)
            } else if (tdy < 0) {
                t = (tdy * ARROW_FOLLOW_RATIO_PCT) / 100;  // trailing, up
            } else {
                t = 0;
            }
            if (t > dn_max_pos) t = dn_max_pos;
            if (t < dn_max_neg) t = dn_max_neg;
            lv_obj_set_style_translate_y(s_arrow_down, t, 0);
            lv_obj_invalidate(s_arrow_down);
        }

        // Fire/keep directional event.
        if (dist > SHIFTER_DEADZONE_PX) {
            if (!s_drag.sent_dir || s_drag.dir_up != up) {
                if (s_drag.sent_dir) shifter_emit_stop();
                s_drag.dir_up = up;
                if (up) ui_event_button_up(true);
                else    ui_event_button_down(true);
                s_drag.sent_dir = true;
            }
        } else {
            if (s_drag.sent_dir) shifter_emit_stop();
        }
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        s_drag.active = false;
        shifter_emit_stop();
        apply_arrow_intensity(s_arrow_up, false, 0);
        apply_arrow_intensity(s_arrow_down, false, 0);
        if (s_hamburger) {
            lv_obj_set_style_translate_y(s_hamburger, 0, 0);
            lv_obj_invalidate(s_hamburger);
        }
        if (s_arrow_up) {
            lv_obj_set_style_translate_y(s_arrow_up, 0, 0);
            lv_obj_invalidate(s_arrow_up);
        }
        if (s_arrow_down) {
            lv_obj_set_style_translate_y(s_arrow_down, 0, 0);
            lv_obj_invalidate(s_arrow_down);
        }
    }
}

// ---------------------------------------------------------------------------
// Settings / Add callbacks
// ---------------------------------------------------------------------------

static void cb_settings(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    nav_goto(NAV_SCREEN_SETTINGS);
}

static void open_light_async(void *unused)
{
    (void)unused;
    if (nav_current() == NAV_SCREEN_HOME &&
        ui_state_get()->light_type != UI_LIGHT_TYPE_NONE) {
        nav_goto(NAV_SCREEN_LIGHT);
    }
}

// Light button: a tap toggles the light (both strips when there are two),
// a long press opens its screen.
static void cb_light(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_SHORT_CLICKED) {
        ui_event_light_toggle();
    } else if (code == LV_EVENT_LONG_PRESSED) {
        // The finger is still down: swallow the rest of this press so the
        // release doesn't land on the Light screen sliding in.
        lv_indev_t *indev = lv_indev_active();
        if (indev) lv_indev_wait_release(indev);
        lv_async_call(open_light_async, NULL);
    }
}

static void cb_today(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    nav_goto(NAV_SCREEN_TODAY);
}

// STOP reacts on touch-down, not on release — it should never wait.
static void cb_stop(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_PRESSED) return;
    ui_event_stop();
}

static void flash_card_saved(lv_obj_t *card);  // forward — defined later

static void cb_add_preset(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    const ui_state_t *s = ui_state_get();
    // Walk display order, not raw slot order: the new preset should fill the
    // first empty *position the user can see*, not slot 0 (which may have
    // been reordered into the middle of the row).
    for (uint8_t pos = 0; pos < UI_PRESET_COUNT; pos++) {
        uint8_t slot = s->preset_order[pos];
        if (!s->presets[slot].valid) {
            ui_event_save_preset(slot, s->height_mm, "");
            flash_card_saved(s_preset_cards[slot]);
            return;
        }
    }
}

// ---------------------------------------------------------------------------
// Preset card — tap = goto, hold = lift (sheet / drag)
// ---------------------------------------------------------------------------

// What each card currently shows. update_preset_card() runs for every card
// on every height frame while the desk moves; without these it restyled all
// cards each time and the whole preset row was redrawn ~25x per second.
static bool    s_card_active_shown[UI_PRESET_COUNT];
static uint8_t s_card_color_shown[UI_PRESET_COUNT];

// ---------------------------------------------------------------------------
// Save-confirmation flash
// ---------------------------------------------------------------------------
//
// When a preset is saved (via long-press on an existing card, or via the +
// button creating a new one) the target card briefly pops up and pulses a
// green outline glow. The single anim drives a 1000→0 ramp; both scale and
// outline are derived from the ramp so the animation lands cleanly on the
// rest state (scale=1.0x, outline opa=0, outline width=0) without needing a
// completed-cb to reset anything.

#define FLASH_DURATION_MS       450
#define FLASH_PEAK_SCALE_DELTA  20      // 256 + 20 ≈ 1.08x at peak
#define FLASH_PEAK_OUTLINE_PX   6
#define FLASH_OUTLINE_PAD_PX    2

static void flash_anim_exec(void *var, int32_t v)
{
    lv_obj_t *card = (lv_obj_t *)var;
    int32_t scale = 256 + (v * FLASH_PEAK_SCALE_DELTA) / 1000;
    lv_obj_set_style_transform_scale_x(card, scale, 0);
    lv_obj_set_style_transform_scale_y(card, scale, 0);
    lv_obj_set_style_outline_width(card, (v * FLASH_PEAK_OUTLINE_PX) / 1000, 0);
    lv_obj_set_style_outline_opa(card, (v * 255) / 1000, 0);
}

static void flash_card_saved(lv_obj_t *card)
{
    if (!card) return;
    // Pivot at the centre so the pop expands evenly outward instead of from
    // the top-left corner.
    lv_obj_set_style_transform_pivot_x(card, LV_PCT(50), 0);
    lv_obj_set_style_transform_pivot_y(card, LV_PCT(50), 0);
    lv_obj_set_style_outline_color(card, theme_color(THEME_COLOR_ACCENT_SUCCESS), 0);
    lv_obj_set_style_outline_pad(card, FLASH_OUTLINE_PAD_PX, 0);

    // If a previous flash is still running on this card (rapid second save),
    // wipe it so the new one starts from peak rather than wherever the last
    // one happened to be.
    lv_anim_delete(card, flash_anim_exec);

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, card);
    lv_anim_set_exec_cb(&a, flash_anim_exec);
    lv_anim_set_values(&a, 1000, 0);
    lv_anim_set_duration(&a, FLASH_DURATION_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

// ---------------------------------------------------------------------------
// Delete-confirm modal (preset sheet → Delete → this dialog)
// ---------------------------------------------------------------------------

static void on_confirm_overlay_deleted(lv_event_t *e)
{
    (void)e;
    // Either explicit dismiss or screen swap killed the overlay; keep the
    // module-level pointer in sync so the next show_delete_confirm() doesn't
    // try to delete a dangling object.
    s_confirm_overlay = NULL;
}

static void dismiss_confirm(void)
{
    if (s_confirm_overlay) {
        lv_obj_delete(s_confirm_overlay);
        // on_confirm_overlay_deleted nulls s_confirm_overlay
    }
}

static void cb_confirm_cancel(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    dismiss_confirm();
}

static void cb_confirm_delete(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    uint8_t slot = s_confirm_slot;
    dismiss_confirm();   // tear down BEFORE the state change ripple
    ui_event_delete_preset(slot);
}

static void show_delete_confirm(uint8_t slot, const char *preset_label)
{
    if (s_confirm_overlay) dismiss_confirm();
    s_confirm_slot = slot;

    // Dim overlay covers the whole screen and intercepts taps (so background
    // controls are inert while the dialog is up). Direct child of the active
    // screen so it sits above home's right-edge icons in z-order.
    s_confirm_overlay = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(s_confirm_overlay);
    lv_obj_set_size(s_confirm_overlay, SCREEN_W, SCREEN_H);
    lv_obj_align(s_confirm_overlay, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_opa(s_confirm_overlay, LV_OPA_60, 0);
    lv_obj_set_style_bg_color(s_confirm_overlay, lv_color_black(), 0);
    lv_obj_remove_flag(s_confirm_overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_confirm_overlay, LV_OBJ_FLAG_CLICKABLE);  // eat taps
    lv_obj_add_event_cb(s_confirm_overlay, on_confirm_overlay_deleted,
                        LV_EVENT_DELETE, NULL);
    // Tap on the dimmed background = Cancel (the box is clickable itself,
    // so taps inside it never reach the overlay).
    lv_obj_add_event_cb(s_confirm_overlay, cb_confirm_cancel, LV_EVENT_CLICKED, NULL);

    // Dialog box
    lv_obj_t *box = lv_obj_create(s_confirm_overlay);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, CONFIRM_BOX_W, CONFIRM_BOX_H);
    lv_obj_align(box, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(box, theme_color(THEME_COLOR_BG_SURFACE), 0);
    lv_obj_set_style_radius(box, RADIUS_LG, 0);
    lv_obj_set_style_border_width(box, 1, 0);
    lv_obj_set_style_border_color(box, theme_color(THEME_COLOR_BORDER_SUBTLE), 0);
    lv_obj_set_style_pad_all(box, SPACE_MD, 0);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    // Click on the box itself should NOT bubble — otherwise it'd be treated
    // as a tap on the overlay (which currently does nothing, but it's a
    // sensible default so we can add tap-outside-to-dismiss later).
    lv_obj_add_flag(box, LV_OBJ_FLAG_CLICKABLE);

    // Question text — uses the preset's label if present, else slot number.
    lv_obj_t *lbl = lv_label_create(box);
    char buf[64];
    snprintf(buf, sizeof(buf), "Delete preset \"%s\"?",
             (preset_label && preset_label[0]) ? preset_label : "Preset");
    lv_label_set_text(lbl, buf);
    lv_obj_set_style_text_font(lbl, theme_font(THEME_FONT_BODY), 0);
    lv_obj_set_style_text_color(lbl, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
    lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(lbl, LV_ALIGN_TOP_MID, 0, 4);
    lv_obj_set_width(lbl, CONFIRM_BOX_W - 2 * SPACE_MD);

    // Cancel button (left) — neutral, X icon
    lv_obj_t *btn_cancel = lv_button_create(box);
    lv_obj_remove_style_all(btn_cancel);
    int btn_w = (CONFIRM_BOX_W - 2 * SPACE_MD - SPACE_SM) / 2;
    lv_obj_set_size(btn_cancel, btn_w, CONFIRM_BTN_H);
    lv_obj_align(btn_cancel, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_set_style_bg_opa(btn_cancel, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(btn_cancel, theme_color(THEME_COLOR_BG_RAISED), 0);
    lv_obj_set_style_radius(btn_cancel, RADIUS_MD, 0);
    lv_obj_set_style_border_width(btn_cancel, 0, 0);
    lv_obj_t *cancel_lbl = lv_label_create(btn_cancel);
    lv_label_set_text(cancel_lbl, LV_SYMBOL_CLOSE "  Cancel");
    lv_obj_set_style_text_font(cancel_lbl, theme_font(THEME_FONT_BODY), 0);
    lv_obj_set_style_text_color(cancel_lbl, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
    lv_obj_center(cancel_lbl);
    lv_obj_add_event_cb(btn_cancel, cb_confirm_cancel, LV_EVENT_CLICKED, NULL);

    // Delete button (right) — danger red, trash icon
    lv_obj_t *btn_delete = lv_button_create(box);
    lv_obj_remove_style_all(btn_delete);
    lv_obj_set_size(btn_delete, btn_w, CONFIRM_BTN_H);
    lv_obj_align(btn_delete, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_obj_set_style_bg_opa(btn_delete, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(btn_delete, theme_color(THEME_COLOR_ACCENT_DANGER), 0);
    lv_obj_set_style_radius(btn_delete, RADIUS_MD, 0);
    lv_obj_set_style_border_width(btn_delete, 0, 0);
    lv_obj_t *delete_lbl = lv_label_create(btn_delete);
    lv_label_set_text(delete_lbl, LV_SYMBOL_TRASH "  Delete");
    lv_obj_set_style_text_font(delete_lbl, theme_font(THEME_FONT_BODY), 0);
    lv_obj_set_style_text_color(delete_lbl, theme_color(THEME_COLOR_TEXT_ON_ACCENT), 0);
    lv_obj_center(delete_lbl);
    lv_obj_add_event_cb(btn_delete, cb_confirm_delete, LV_EVENT_CLICKED, NULL);
}

// X badge tap → ask for confirmation before firing delete_preset.
// ---------------------------------------------------------------------------
// Rename dialog (preset sheet → Rename and colour → keyboard + colours)
// ---------------------------------------------------------------------------

static void on_rename_overlay_deleted(lv_event_t *e)
{
    (void)e;
    s_rename_overlay  = NULL;
    s_rename_textarea = NULL;
    for (uint8_t i = 0; i < UI_PRESET_COLOR_COUNT; i++) s_rename_swatch[i] = NULL;
}

static void dismiss_rename(void)
{
    if (s_rename_overlay) lv_obj_delete(s_rename_overlay);
    // on_rename_overlay_deleted clears the static pointers.
}

// Keyboard's built-in OK / Close keys fire LV_EVENT_READY / LV_EVENT_CANCEL
// on the keyboard widget itself — no separate footer buttons needed.
static void cb_rename_kb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_READY) {
        // Snapshot the text + slot/height before tearing down the dialog —
        // the textarea is about to be deleted.
        char buf[UI_PRESET_LABEL_MAX];
        const char *txt = s_rename_textarea ? lv_textarea_get_text(s_rename_textarea) : "";
        snprintf(buf, sizeof(buf), "%s", txt ? txt : "");
        uint8_t  slot   = s_rename_slot;
        const ui_state_t *s = ui_state_get();
        // Confirming an empty field keeps the name the preset already has.
        if (!buf[0]) snprintf(buf, sizeof(buf), "%s", s->presets[slot].label);
        uint16_t height = s->presets[slot].height_mm;
        uint8_t  color  = s_rename_color;
        dismiss_rename();
        // Colour is panel-local (like the display order); tell the platform
        // to persist it.
        if (color != s->preset_color[slot]) {
            ui_state_publish_preset_color(slot, color);
            ui_event_ui_prefs_changed();
        }
        // ui_event_save_preset overwrites the slot's label while keeping the
        // current stored height — exactly the rename semantics we want.
        ui_event_save_preset(slot, height, buf);
    } else if (code == LV_EVENT_CANCEL) {
        dismiss_rename();
    }
}

static void show_rename_dialog(uint8_t slot, const char *current_label);

// Auto-generated preset names ("P6", or none at all) are placeholders: the
// rename dialog starts empty for them so the first key press replaces the
// name instead of appending to it.
static bool label_is_generic(const char *label)
{
    if (!label || !label[0]) return true;
    if (label[0] != 'P' || !label[1]) return false;
    for (const char *c = label + 1; *c; c++) {
        if (*c < '0' || *c > '9') return false;
    }
    return true;
}

static lv_color_t preset_color_value(uint8_t color)
{
    if (color == UI_PRESET_COLOR_DEFAULT) return theme_color(THEME_COLOR_TEXT_PRIMARY);
    return theme_accent_color((theme_accent_t)(color - 1));
}

// Ring around the picked swatch, none around the others.
static void refresh_rename_swatches(void)
{
    for (uint8_t i = 0; i < UI_PRESET_COLOR_COUNT; i++) {
        if (!s_rename_swatch[i]) continue;
        bool on = (i == s_rename_color);
        lv_obj_set_style_outline_width(s_rename_swatch[i], on ? 3 : 0, 0);
    }
}

static void cb_rename_swatch(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    s_rename_color = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    refresh_rename_swatches();
    // Preview: the typed name takes the picked colour.
    if (s_rename_textarea) {
        lv_obj_set_style_text_color(s_rename_textarea,
                                    preset_color_value(s_rename_color), 0);
    }
}

static void show_rename_dialog(uint8_t slot, const char *current_label)
{
    if (s_rename_overlay) dismiss_rename();
    s_rename_slot = slot;

    // Opaque full-screen overlay — the keyboard takes the bottom half, so a
    // semi-transparent dim would just clutter the visual. Direct child of
    // the active screen so it stacks above home (and above any in-flight
    // delete confirm, which we dismiss explicitly above).
    s_rename_overlay = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(s_rename_overlay);
    lv_obj_set_size(s_rename_overlay, SCREEN_W, SCREEN_H);
    lv_obj_align(s_rename_overlay, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_opa(s_rename_overlay, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_rename_overlay, theme_color(THEME_COLOR_BG_BASE), 0);
    lv_obj_remove_flag(s_rename_overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_rename_overlay, on_rename_overlay_deleted,
                        LV_EVENT_DELETE, NULL);

    lv_obj_t *title = lv_label_create(s_rename_overlay);
    lv_label_set_text(title, "Rename and colour");   // same words as the sheet row
    lv_obj_set_style_text_font(title, theme_font(THEME_FONT_HEADING), 0);
    lv_obj_set_style_text_color(title, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, SPACE_SM);

    // Single-line textarea pre-filled with the current label
    s_rename_textarea = lv_textarea_create(s_rename_overlay);
    lv_obj_set_size(s_rename_textarea, SCREEN_W - 2 * SPACE_LG, 44);
    lv_obj_align(s_rename_textarea, LV_ALIGN_TOP_MID, 0, 40);
    lv_textarea_set_one_line(s_rename_textarea, true);
    lv_textarea_set_max_length(s_rename_textarea, UI_PRESET_LABEL_MAX - 1);
    if (label_is_generic(current_label)) {
        // Generic name: show it greyed out as the placeholder, type over it.
        lv_textarea_set_text(s_rename_textarea, "");
        lv_textarea_set_placeholder_text(s_rename_textarea,
            (current_label && current_label[0]) ? current_label : "Preset");
    } else {
        // A name the user chose earlier: pre-filled, cursor at the end.
        lv_textarea_set_text(s_rename_textarea, current_label);
        lv_textarea_set_cursor_pos(s_rename_textarea, LV_TEXTAREA_CURSOR_LAST);
    }

    // English-only keyboard. The widget pins itself to the bottom half of
    // the parent by default and routes key presses into the textarea.
    // Name colour: default (plain text colour) + the accent palette.
    s_rename_color = ui_state_get()->preset_color[slot];
    lv_obj_set_style_text_color(s_rename_textarea, preset_color_value(s_rename_color), 0);
    // The cursor is only drawn while the textarea is focused, and with a
    // touch-only indev nothing focuses it - so the arrow keys moved an
    // invisible cursor. Give the cursor a visible bar, keep it steady (no
    // blink: nothing to redraw twice a second), then mark the field focused.
    // FOCUSED in the selector: the default theme styles the cursor for that
    // state, and a more specific state beats a local style.
    lv_obj_set_style_border_side(s_rename_textarea, LV_BORDER_SIDE_LEFT, LV_PART_CURSOR | LV_STATE_FOCUSED);
    lv_obj_set_style_border_width(s_rename_textarea, 2, LV_PART_CURSOR | LV_STATE_FOCUSED);
    lv_obj_set_style_border_opa(s_rename_textarea, LV_OPA_COVER, LV_PART_CURSOR | LV_STATE_FOCUSED);
    lv_obj_set_style_border_color(s_rename_textarea,
                                  theme_color(THEME_COLOR_TEXT_PRIMARY), LV_PART_CURSOR | LV_STATE_FOCUSED);
    lv_obj_set_style_bg_opa(s_rename_textarea, LV_OPA_TRANSP, LV_PART_CURSOR | LV_STATE_FOCUSED);
    lv_obj_set_style_anim_duration(s_rename_textarea, 0, LV_PART_CURSOR | LV_STATE_FOCUSED);
    lv_obj_add_state(s_rename_textarea, LV_STATE_FOCUSED);
    lv_obj_send_event(s_rename_textarea, LV_EVENT_FOCUSED, NULL);
    lv_obj_t *swatches = lv_obj_create(s_rename_overlay);
    lv_obj_remove_style_all(swatches);
    // The selection ring is an outline drawn outside the swatch, so the row
    // keeps SWATCH_RING_ROOM of padding around the swatches for it.
    lv_obj_set_size(swatches, LV_SIZE_CONTENT, SWATCH_SIZE + 2 * SWATCH_RING_ROOM);
    lv_obj_align(swatches, LV_ALIGN_TOP_MID, 0, SWATCH_ROW_Y - SWATCH_RING_ROOM);
    lv_obj_set_style_pad_all(swatches, SWATCH_RING_ROOM, 0);
    lv_obj_remove_flag(swatches, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(swatches, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(swatches, SWATCH_GAP, 0);
    for (uint8_t i = 0; i < UI_PRESET_COLOR_COUNT; i++) {
        lv_obj_t *sw = lv_button_create(swatches);
        lv_obj_remove_style_all(sw);
        lv_obj_set_size(sw, SWATCH_SIZE, SWATCH_SIZE);
        lv_obj_set_ext_click_area(sw, SWATCH_GAP / 2);
        lv_obj_set_style_radius(sw, RADIUS_MD, 0);
        lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(sw, preset_color_value(i), 0);
        lv_obj_set_style_outline_color(sw, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
        lv_obj_set_style_outline_pad(sw, 3, 0);
        lv_obj_set_style_outline_opa(sw, LV_OPA_COVER, 0);
        lv_obj_add_event_cb(sw, cb_rename_swatch, LV_EVENT_CLICKED,
                            (void *)(uintptr_t)i);
        s_rename_swatch[i] = sw;
    }
    refresh_rename_swatches();

    lv_obj_t *kb = lv_keyboard_create(s_rename_overlay);
    lv_keyboard_set_textarea(kb, s_rename_textarea);
    lv_keyboard_set_mode(kb, LV_KEYBOARD_MODE_TEXT_LOWER);
    cmp_keyboard_highlight_actions(kb);
    lv_obj_add_event_cb(kb, cb_rename_kb, LV_EVENT_READY,  NULL);
    lv_obj_add_event_cb(kb, cb_rename_kb, LV_EVENT_CANCEL, NULL);
}


// ---------------------------------------------------------------------------
// Preset action sheet (hold a card, release in place)
// ---------------------------------------------------------------------------
//
//   ┌────────────────────────────────────────────────┐
//   │ Stand                                  1100 mm │  header, preset colour
//   │ Save current height                     780 mm │
//   │ Rename and colour                              │
//   │ Delete                                         │  danger, confirms
//   └────────────────────────────────────────────────┘
// Tap on the dimmed background closes it.

#define SHEET_HEAD_H   52
#define SHEET_ROW_H    60

static void on_sheet_deleted(lv_event_t *e)
{
    (void)e;
    s_sheet_overlay = NULL;
}

static void sheet_destroy_async(void *unused)
{
    (void)unused;
    if (s_sheet_overlay) lv_obj_delete(s_sheet_overlay);
}

// Closing from inside one of the sheet's own callbacks: defer the delete.
static void close_sheet(void)
{
    lv_async_call(sheet_destroy_async, NULL);
}

static void cb_sheet_outside(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    close_sheet();
}

static void cb_sheet_save(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    const ui_state_t *s = ui_state_get();
    const uint8_t slot = s_sheet_slot;
    close_sheet();
    if (!s->presets[slot].valid || !presets_live(s)) return;
    ui_event_save_preset(slot, s->height_mm, s->presets[slot].label);
    flash_card_saved(s_preset_cards[slot]);
}

static void cb_sheet_rename(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    const uint8_t slot = s_sheet_slot;
    close_sheet();
    show_rename_dialog(slot, ui_state_get()->presets[slot].label);
}

static void cb_sheet_delete(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    const uint8_t slot = s_sheet_slot;
    close_sheet();
    show_delete_confirm(slot, ui_state_get()->presets[slot].label);
}

static lv_obj_t *sheet_row(lv_obj_t *sheet, const char *label, theme_color_id_t col,
                           const char *value, lv_event_cb_t cb)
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
    lv_label_set_text(l, label);
    lv_obj_set_style_text_font(l, theme_font(THEME_FONT_BODY), 0);
    lv_obj_set_style_text_color(l, theme_color(cb ? col : THEME_COLOR_TEXT_MUTED), 0);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
    if (value) {
        lv_obj_t *v = lv_label_create(row);
        lv_label_set_text(v, value);
        lv_obj_set_style_text_font(v, theme_font(THEME_FONT_BODY), 0);
        lv_obj_set_style_text_color(v, theme_color(THEME_COLOR_TEXT_SECONDARY), 0);
        lv_obj_align(v, LV_ALIGN_RIGHT_MID, 0, 0);
    }
    if (cb) lv_obj_add_event_cb(row, cb, LV_EVENT_CLICKED, NULL);
    else    lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
    return row;
}

static void show_preset_sheet(uint8_t slot)
{
    const ui_state_t *s = ui_state_get();
    if (slot >= UI_PRESET_COUNT || !s->presets[slot].valid) return;
    if (s_sheet_overlay) lv_obj_delete(s_sheet_overlay);
    s_sheet_slot = slot;
    const ui_preset_t *p = &s->presets[slot];

    // Theme switches cannot happen while the sheet is open (Settings is out of
    // reach), so plain colours are fine here - same as the other dialogs.
    lv_obj_t *ov = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(ov);
    lv_obj_set_size(ov, SCREEN_W, SCREEN_H);
    lv_obj_set_style_bg_color(ov, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(ov, LV_OPA_60, 0);
    lv_obj_remove_flag(ov, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(ov, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(ov, on_sheet_deleted, LV_EVENT_DELETE, NULL);
    lv_obj_add_event_cb(ov, cb_sheet_outside, LV_EVENT_CLICKED, NULL);
    s_sheet_overlay = ov;

    const int h = SHEET_HEAD_H + 3 * SHEET_ROW_H;
    lv_obj_t *sheet = lv_obj_create(ov);
    lv_obj_remove_style_all(sheet);
    // Rounded top only: the bottom corners sit below the screen edge.
    lv_obj_set_size(sheet, SCREEN_W, h + RADIUS_LG);
    lv_obj_align(sheet, LV_ALIGN_BOTTOM_MID, 0, RADIUS_LG);
    lv_obj_set_style_bg_opa(sheet, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(sheet, theme_color(THEME_COLOR_BG_SURFACE), 0);
    lv_obj_set_style_radius(sheet, RADIUS_LG, 0);
    lv_obj_set_flex_flow(sheet, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(sheet, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(sheet, LV_OBJ_FLAG_CLICKABLE);   // taps inside never close it

    // Header: name in the preset colour, stored height on the right.
    lv_obj_t *head = lv_obj_create(sheet);
    lv_obj_remove_style_all(head);
    lv_obj_remove_flag(head, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(head, SCREEN_W, SHEET_HEAD_H);
    lv_obj_set_style_pad_hor(head, SPACE_MD, 0);
    lv_obj_t *name = lv_label_create(head);
    lv_label_set_text(name, p->label[0] ? p->label : "Preset");
    lv_obj_set_style_text_font(name, theme_font(THEME_FONT_HEADING), 0);
    lv_obj_set_style_text_color(name, preset_color_value(s->preset_color[slot]), 0);
    lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
    lv_obj_set_width(name, SCREEN_W - 2 * SPACE_MD - 120);
    lv_obj_align(name, LV_ALIGN_LEFT_MID, 0, 0);
    char stored[16], now[16], num[12];
    ui_units_format_value(num, sizeof(num), p->height_mm, s->units);
    lv_snprintf(stored, sizeof(stored), "%s %s", num, ui_units_suffix(s->units));
    lv_obj_t *val = lv_label_create(head);
    lv_label_set_text(val, stored);
    lv_obj_set_style_text_font(val, theme_font(THEME_FONT_HEADING), 0);
    lv_obj_set_style_text_color(val, theme_color(THEME_COLOR_TEXT_PRIMARY), 0);
    lv_obj_align(val, LV_ALIGN_RIGHT_MID, 0, 0);

    // Saving needs a real height (synced + calibrated); otherwise muted.
    ui_units_format_value(num, sizeof(num), s->height_mm, s->units);
    lv_snprintf(now, sizeof(now), "%s %s", num, ui_units_suffix(s->units));
    sheet_row(sheet, "Save current height", THEME_COLOR_TEXT_PRIMARY,
              presets_live(s) ? now : "After calibration",
              presets_live(s) ? cb_sheet_save : NULL);
    sheet_row(sheet, "Rename and colour", THEME_COLOR_TEXT_PRIMARY, NULL, cb_sheet_rename);
    sheet_row(sheet, "Delete", THEME_COLOR_ACCENT_DANGER, NULL, cb_sheet_delete);
}

// ---------------------------------------------------------------------------
// Drag-to-reorder (hold a card, then slide)
// ---------------------------------------------------------------------------

// Translate that keeps the dragged card under the finger, no matter how
// the row has scrolled since PRESSED. Pure function of the live finger
// position + the current scroll, anchored against the snapshots taken at
// PRESSED. No accumulating state — call any time during a drag and the
// answer is consistent.
static int drag_translate_for(int finger_screen_x)
{
    int cur_scroll = s_preset_row ? (int)lv_obj_get_scroll_x(s_preset_row) : 0;
    return (finger_screen_x - s_dnd.initial_finger.x)
         + (cur_scroll - s_dnd.initial_scroll);
}

static int compute_drag_target_idx(uint8_t dragged_slot, int translate_x);

// Debug log: dumps one tab-ish-separated line with all drag positions so
// the misalignment can be diagnosed from stderr. Throttled to ~10 Hz by
// default so the log isn't drowned by per-frame events. Pass throttle=false
// for one-shot event log lines (PRESS, LIFT, RELEASE).
static void log_drag_frame(const char *trigger, bool throttle)
{
    static uint32_t s_last_ms;
    if (throttle) {
        uint32_t now = lv_tick_get();
        if (now - s_last_ms < 100) return;
        s_last_ms = now;
    }
    if (!s_dnd.dragging || !s_preset_row) return;
    lv_obj_t *dragged = s_preset_cards[s_dnd.slot];
    if (!dragged) return;

    const ui_state_t *s = ui_state_get();
    int scroll      = (int)lv_obj_get_scroll_x(s_preset_row);
    int dragged_rest = lv_obj_get_x(dragged);
    int dragged_tx   = (int)lv_obj_get_style_translate_x(dragged, 0);
    int dragged_vp   = dragged_rest + dragged_tx - scroll;

    lv_area_t row;
    lv_obj_get_coords(s_preset_row, &row);
    int finger_vp = s_dnd.last_indev_x - row.x1;

    int formula_tx  = drag_translate_for(s_dnd.last_indev_x);
    int target_idx  = compute_drag_target_idx(s_dnd.slot, formula_tx);

    fprintf(stderr,
        "[DRAG %s] finger=%d(vp=%d) scroll=%d(init=%d) initF=%d formulaT=%d tgt=%d "
        "DRG(s%u rest=%d tx=%d vp=%d w=%d)",
        trigger,
        s_dnd.last_indev_x, finger_vp,
        scroll, s_dnd.initial_scroll, (int)s_dnd.initial_finger.x,
        formula_tx, target_idx,
        s_dnd.slot, dragged_rest, dragged_tx, dragged_vp, s_dnd.card_w);

    for (uint8_t p = 0; p < UI_PRESET_COUNT; p++) {
        uint8_t slot = s->preset_order[p];
        if (!s->presets[slot].valid) continue;
        if (slot == s_dnd.slot) continue;
        lv_obj_t *c = s_preset_cards[slot];
        if (!c) continue;
        int rx = lv_obj_get_x(c);
        int tx = (int)lv_obj_get_style_translate_x(c, 0);
        fprintf(stderr, " | s%u r=%d t=%d vp=%d", slot, rx, tx, rx + tx - scroll);
    }
    fprintf(stderr, "\n");
}

static void drag_cancel_arm(void)
{
    if (s_dnd.timer) { lv_timer_delete(s_dnd.timer); s_dnd.timer = NULL; }
    s_dnd.armed = false;
}

// Lazy one-time init for the reorder transition style. Driven by translate_x
// changes: any set_style_translate_x on a card that carries this style
// animates to the new value over the transition duration.
static void reorder_anim_init(void)
{
    if (s_reorder_inited) return;
    s_reorder_inited = true;
    static const lv_style_prop_t props[] = { LV_STYLE_TRANSLATE_X, (lv_style_prop_t)0 };
    lv_style_transition_dsc_init(&s_reorder_trans, props,
                                 lv_anim_path_ease_out, 180, 0, NULL);
    lv_style_init(&s_reorder_anim_style);
    lv_style_set_transition(&s_reorder_anim_style, &s_reorder_trans);
}

static void install_reorder_transitions(uint8_t dragged_slot)
{
    reorder_anim_init();
    const ui_state_t *s = ui_state_get();
    for (uint8_t p = 0; p < UI_PRESET_COUNT; p++) {
        uint8_t slot = s->preset_order[p];
        if (!s->presets[slot].valid) continue;
        if (slot == dragged_slot)     continue;
        lv_obj_t *card = s_preset_cards[slot];
        if (card) lv_obj_add_style(card, &s_reorder_anim_style, 0);
    }
}

// Reset translate_x and detach the transition style on every valid card.
// Used when commit is a no-op (drop in place) — the cards are still alive
// and need to be returned to rest cleanly without the animated transition
// trying to interpolate them home.
static void clear_reorder_transitions(void)
{
    const ui_state_t *s = ui_state_get();
    for (uint8_t p = 0; p < UI_PRESET_COUNT; p++) {
        uint8_t slot = s->preset_order[p];
        if (!s->presets[slot].valid) continue;
        lv_obj_t *card = s_preset_cards[slot];
        if (!card) continue;
        // Remove style FIRST so the translate=0 below snaps instantly
        // instead of animating from the shifted position.
        lv_obj_remove_style(card, &s_reorder_anim_style, 0);
        lv_obj_set_style_translate_x(card, 0, 0);
    }
}

// Round-to-nearest slot index. Cards are laid out at uniform spacing
// (card_w + GAP), so we can take the dragged card's effective centre, snap
// it to the nearest slot, and that's the target. Compared to the older
// "count cards with centre left of dragged_centre" rule, rounding makes
// the snap happen at the half-step boundary instead of when the dragged
// centre crosses another card's centre — meaningfully wider drop zones
// for the user, and more forgiving after auto-scroll has pushed the
// dragged_centre far to the right (or left).
//
// IMPORTANT: in LVGL 9 lv_obj_get_x() returns the object's CURRENT position
// — layout + translate, not pure layout. Calling it on the dragged card
// would double-count translate_x (added explicitly below) and on shifted
// siblings would feed a moving target back into the calculation, both of
// which make the shift threshold flip at half the finger distance it
// should. Instead we derive the rest layout from the card's display
// position in preset_order — cards are uniformly spaced at `step`, so
// dragged's rest centre = dragged_display_pos * step + first_rest_centre.
// The pad on the row's left cancels out (both sides of the offset have it),
// so we don't need to know it.
static int compute_drag_target_idx(uint8_t dragged_slot, int translate_x)
{
    const ui_state_t *s = ui_state_get();
    int valid_n     = 0;
    int dragged_pos = -1;
    for (uint8_t p = 0; p < UI_PRESET_COUNT; p++) {
        uint8_t slot = s->preset_order[p];
        if (!s->presets[slot].valid) continue;
        if (slot == dragged_slot) dragged_pos = valid_n;
        valid_n++;
    }
    if (valid_n <= 1 || dragged_pos < 0) return 0;

    const int step = s_dnd.card_w + PRESET_CARD_GAP;
    if (step <= 0) return 0;
    // offset from the first-card centre to the dragged centre, in layout
    // coords. dragged_pos*step is the layout distance between the first
    // and dragged cards' centres; translate_x adds the live finger drag.
    int offset = dragged_pos * step + translate_x;
    if (offset < 0) return 0;
    int target = (offset + step / 2) / step;
    if (target < 0)        target = 0;
    if (target >= valid_n) target = valid_n - 1;
    return target;
}

// Discrete shifts driven by the rounded target_idx. Continuous fractional
// shifts were tried but introduced overlap (sibling A halfway-shifted
// straight into the dragged card's path at T=0.5). Sticking with discrete:
// at any moment each sibling is either at rest or shifted by ±1 step.
// Transitions (installed by install_reorder_transitions) animate the snap
// between those two states, which feels smooth even though the underlying
// shift is binary.
static void apply_reorder_shifts(uint8_t dragged_slot, int target_idx)
{
    const ui_state_t *s = ui_state_get();
    const int step = s_dnd.card_w + PRESET_CARD_GAP;
    if (step <= 0) return;

    int     valid_n = 0;
    uint8_t valid_slots[UI_PRESET_COUNT];
    int     dragged_idx = -1;
    for (uint8_t p = 0; p < UI_PRESET_COUNT; p++) {
        uint8_t slot = s->preset_order[p];
        if (!s->presets[slot].valid) continue;
        if (slot == dragged_slot) dragged_idx = valid_n;
        valid_slots[valid_n++] = slot;
    }
    if (dragged_idx < 0) return;
    if (target_idx < 0)        target_idx = 0;
    if (target_idx >= valid_n) target_idx = valid_n - 1;

    for (int i = 0; i < valid_n; i++) {
        if (i == dragged_idx) continue;
        // The card's index in the without-dragged sequence:
        int without_idx = (i < dragged_idx) ? i : (i - 1);
        // Where it ends up in the new sequence (with dragged re-inserted
        // at target_idx):
        int new_idx     = (without_idx >= target_idx) ? without_idx + 1 : without_idx;
        int shift_px    = (new_idx - i) * step;
        lv_obj_t *card = s_preset_cards[valid_slots[i]];
        if (card) lv_obj_set_style_translate_x(card, shift_px, 0);
    }
}

// Drop cooldown: while this timer is alive, CLICKED on a card is treated
// as "tail-end of a drag" and does NOT open rename. Without this, a small
// drag that ended near its origin would still register CLICKED → rename.
static void drag_cooldown_tick(lv_timer_t *t)
{
    (void)t;
    s_drag_cooldown_timer = NULL;
}

static void start_drag_cooldown(void)
{
    if (s_drag_cooldown_timer) lv_timer_delete(s_drag_cooldown_timer);
    s_drag_cooldown_timer = lv_timer_create(drag_cooldown_tick,
                                            DRAG_AFTER_DROP_COOLDOWN_MS, NULL);
    lv_timer_set_repeat_count(s_drag_cooldown_timer, 1);
}

// Auto-scroll tick: while a drag is active AND the finger has actually
// moved (i.e. we're past the lift-but-stationary state), check whether the
// finger sits near the row's left or right viewport edge. If so, scroll
// the row in that direction and slide the dragged card's translate to keep
// it under the finger. Velocity ramps linearly with how deep the finger is
// into the edge zone, so light edge taps barely creep while pinning to the
// hard edge scrolls at full speed.
static void drag_autoscroll_tick(lv_timer_t *t)
{
    (void)t;
    if (!s_dnd.dragging || !s_dnd.moved || !s_preset_row) return;
    lv_obj_t *dragged = s_preset_cards[s_dnd.slot];
    if (!dragged) return;

    lv_area_t row;
    lv_obj_get_coords(s_preset_row, &row);
    const int edge  = DRAG_AUTOSCROLL_EDGE_PX;
    const int max_v = DRAG_AUTOSCROLL_MAX_PX_PER_TICK;

    int dx_scroll = 0;
    if (s_dnd.last_indev_x < row.x1 + edge) {
        int depth = (row.x1 + edge) - s_dnd.last_indev_x;
        if (depth > edge) depth = edge;
        dx_scroll = -(max_v * depth) / edge;
    } else if (s_dnd.last_indev_x > row.x2 - edge) {
        int depth = s_dnd.last_indev_x - (row.x2 - edge);
        if (depth > edge) depth = edge;
        dx_scroll = (max_v * depth) / edge;
    }
    if (dx_scroll == 0) return;

    // Apply the scroll. If we're already at min/max, LVGL clamps and after
    // equals before — bail out without touching the visuals (no work to do).
    lv_coord_t before = lv_obj_get_scroll_x(s_preset_row);
    lv_obj_scroll_to_x(s_preset_row, before + dx_scroll, LV_ANIM_OFF);
    lv_coord_t after  = lv_obj_get_scroll_x(s_preset_row);
    if (after == before) return;

    // Scroll changed; translate now depends on the new scroll. Re-apply
    // the live translate to keep dragged under the finger, then refresh
    // the shift pattern.
    int translate_x = drag_translate_for(s_dnd.last_indev_x);
    lv_obj_set_style_translate_x(dragged, translate_x, 0);
    int target_idx = compute_drag_target_idx(s_dnd.slot, translate_x);
    apply_reorder_shifts(s_dnd.slot, target_idx);
    log_drag_frame("AUTO", true);
}

static void start_drag_autoscroll(void)
{
    if (s_dnd.scroll_timer) return;
    s_dnd.scroll_timer = lv_timer_create(drag_autoscroll_tick,
                                         DRAG_AUTOSCROLL_TICK_MS, NULL);
}

static void stop_drag_autoscroll(void)
{
    if (s_dnd.scroll_timer) {
        lv_timer_delete(s_dnd.scroll_timer);
        s_dnd.scroll_timer = NULL;
    }
}

// Visually promote the card to "being dragged": scale up, drop shadow, and
// move to the foreground so it draws over its siblings as it travels.
// Also suspend the row's scroll so LVGL doesn't try to steal the press as a
// scroll gesture mid-drag.
static void lift_card(uint8_t slot)
{
    lv_obj_t *card = s_preset_cards[slot];
    if (!card) return;
    lv_obj_set_style_transform_pivot_x(card, LV_PCT(50), 0);
    lv_obj_set_style_transform_pivot_y(card, LV_PCT(50), 0);
    lv_obj_set_style_transform_scale_x(card, DRAG_LIFT_SCALE_X256, 0);
    lv_obj_set_style_transform_scale_y(card, DRAG_LIFT_SCALE_X256, 0);
    lv_obj_set_style_shadow_color(card, lv_color_black(), 0);
    lv_obj_set_style_shadow_width(card, DRAG_LIFT_SHADOW_W, 0);
    lv_obj_set_style_shadow_ofs_y(card, DRAG_LIFT_SHADOW_OFS_Y, 0);
    lv_obj_set_style_shadow_opa(card, LV_OPA_50, 0);
    // NOTE: do NOT call lv_obj_move_foreground here. That reshuffles the
    // child order, which makes the flex container immediately re-flow —
    // visually yanking the OTHER cards to new spots before the user has
    // even started dragging. Z-order is good enough by creation order;
    // siblings dodge out of the way before the dragged card overlaps them.
    if (s_preset_row) lv_obj_remove_flag(s_preset_row, LV_OBJ_FLAG_SCROLLABLE);

    // Cache card width — uniform across the row, so a single read is enough
    // for the per-frame shift math. The dragged card itself does NOT get
    // the transition style — its translate updates on every finger move,
    // so animating each tiny change would queue overlapping anims and
    // visibly judder. Siblings are different: their shifts are discrete
    // (per target_idx), so transitions only fire on real snap events.
    s_dnd.card_w = lv_obj_get_width(card);
    install_reorder_transitions(slot);
    start_drag_autoscroll();
}

// Undo lift_card. Called before commit so any in-place styles get cleared on
// the still-living card object — if commit then triggers a rebuild, the new
// cards come up clean regardless.
static void unlift_card(uint8_t slot)
{
    lv_obj_t *card = s_preset_cards[slot];
    if (card) {
        lv_obj_set_style_transform_scale_x(card, 256, 0);
        lv_obj_set_style_transform_scale_y(card, 256, 0);
        lv_obj_set_style_translate_x(card, 0, 0);
        lv_obj_set_style_shadow_width(card, 0, 0);
        lv_obj_set_style_shadow_opa(card, 0, 0);
    }
    // Restore scrollability only if the layout currently needs it. compute_layout
    // already toggles this on full rebuilds; we mirror that decision here so
    // a no-op commit (drop in place) leaves the row in the right state.
    if (s_preset_row && s_preset_count_last > PRESET_FIT_MAX) {
        lv_obj_add_flag(s_preset_row, LV_OBJ_FLAG_SCROLLABLE);
    }
}

// Compute the new display-order permutation given that `dragged_slot` was
// released after a horizontal translate of `translate_x` pixels from its
// rest position. Publishes the new order (no-op if position is unchanged).
//
// Algorithm:
//   1. Collect (display position, slot) for valid slots — these are the only
//      slots that move during reorder.
//   2. The dragged card's effective centre is rest_x + translate_x. Count
//      how many OTHER valid cards have their centre to the left of that
//      point — that's the target index in the valid sequence.
//   3. Build the new valid sequence by removing the dragged slot from its
//      current index and inserting it at the target index.
//   4. Compose the new full permutation: valid slots fill the same array
//      positions they occupied before (preserving "holes" where invalid
//      slots live in the permutation); each hole keeps its original slot id.
// Returns true if the order actually changed (publish fired). The caller
// uses this to decide whether the rebuild will take care of resetting the
// cards' visuals, or whether we need to clean up the lift/transitions on
// the still-living card objects.
static bool commit_drag_reorder(uint8_t dragged_slot, int translate_x)
{
    const ui_state_t *s = ui_state_get();
    lv_obj_t *dragged_card = s_preset_cards[dragged_slot];
    if (!dragged_card) return false;

    int     valid_pos[UI_PRESET_COUNT];
    uint8_t valid_slots[UI_PRESET_COUNT];
    int     valid_n = 0;
    int     dragged_idx = -1;
    for (uint8_t p = 0; p < UI_PRESET_COUNT; p++) {
        uint8_t slot = s->preset_order[p];
        if (!s->presets[slot].valid) continue;
        valid_pos[valid_n]   = p;
        valid_slots[valid_n] = slot;
        if (slot == dragged_slot) dragged_idx = valid_n;
        valid_n++;
    }
    if (dragged_idx < 0 || valid_n <= 1) return false;

    // Use the same snap rule as the live preview so the final drop matches
    // the visual gap the user is staring at.
    int target_idx = compute_drag_target_idx(dragged_slot, translate_x);
    if (target_idx == dragged_idx) return false;

    uint8_t new_valid_seq[UI_PRESET_COUNT];
    int idx = 0;
    for (int v = 0; v < valid_n; v++) {
        if (idx == target_idx) new_valid_seq[idx++] = dragged_slot;
        if (v == dragged_idx) continue;
        new_valid_seq[idx++] = valid_slots[v];
    }
    if (idx == target_idx) new_valid_seq[idx++] = dragged_slot;

    uint8_t new_order[UI_PRESET_COUNT];
    memcpy(new_order, s->preset_order, UI_PRESET_COUNT);
    for (int v = 0; v < valid_n; v++) {
        new_order[valid_pos[v]] = new_valid_seq[v];
    }
    ui_state_publish_preset_order(new_order);
    return true;
}

// Long-press timer fired — promote the armed press into an active drag.
// Held still a little longer after the lift: the action sheet opens on its
// own, without waiting for the release. Sliding first cancels it (= drag).
#define SHEET_AUTO_MS  400
static lv_timer_t *s_sheet_auto_timer;

static void sheet_auto_cancel(void)
{
    if (s_sheet_auto_timer) lv_timer_delete(s_sheet_auto_timer);
    s_sheet_auto_timer = NULL;
}

static void sheet_auto_tick(lv_timer_t *t)
{
    (void)t;
    s_sheet_auto_timer = NULL;
    if (!s_dnd.dragging || s_dnd.moved) return;
    const uint8_t slot = s_dnd.slot;
    stop_drag_autoscroll();
    clear_reorder_transitions();
    unlift_card(slot);
    s_dnd.dragging = false;
    start_drag_cooldown();
    // The finger is still down: swallow the rest of this press so its release
    // does not land on a sheet row.
    for (lv_indev_t *in = lv_indev_get_next(NULL); in; in = lv_indev_get_next(in)) {
        if (lv_indev_get_type(in) == LV_INDEV_TYPE_POINTER) lv_indev_wait_release(in);
    }
    show_preset_sheet(slot);
}

static void drag_long_press_tick(lv_timer_t *t)
{
    (void)t;
    if (!s_dnd.armed) return;
    s_dnd.armed    = false;
    s_dnd.dragging = true;
    s_dnd.timer    = NULL;   // self-deletes after this one-shot
    lift_card(s_dnd.slot);
    log_drag_frame("LIFT", false);
    sheet_auto_cancel();
    s_sheet_auto_timer = lv_timer_create(sheet_auto_tick, SHEET_AUTO_MS, NULL);
    lv_timer_set_repeat_count(s_sheet_auto_timer, 1);
}

static void cb_preset(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    uintptr_t slot = (uintptr_t)lv_event_get_user_data(e);
    if (slot >= UI_PRESET_COUNT) return;
    // Ignore events that bubbled up from a child widget (the X badge). The
    // X owns its own press lifecycle and should never start a drag-arm or
    // a rename on the card behind it.
    if (lv_event_get_target_obj(e) != lv_event_get_current_target_obj(e)) return;

    // A card has three gestures (no edit mode):
    //   - quick tap                 -> drive to the preset
    //   - hold DRAG_LONG_PRESS_MS   -> the card lifts; then
    //       slide sideways          -> drag to reorder (commit on release)
    //       release in place        -> action sheet (save height, rename and
    //                                  colour, delete)
    // Once the card has lifted, the trailing CLICKED is swallowed by the
    // drop cooldown, so a lift never also drives the desk.
    {
        if (code == LV_EVENT_PRESSED) {
            drag_cancel_arm();
            s_dnd.armed = true;
            s_dnd.moved = false;
            s_dnd.slot  = (uint8_t)slot;
            lv_indev_t *indev = lv_indev_active();
            if (indev) lv_indev_get_point(indev, &s_dnd.initial_finger);
            else       s_dnd.initial_finger = (lv_point_t){0, 0};
            s_dnd.initial_scroll =
                s_preset_row ? (int)lv_obj_get_scroll_x(s_preset_row) : 0;
            s_dnd.last_indev_x = s_dnd.initial_finger.x;
            s_dnd.timer = lv_timer_create(drag_long_press_tick,
                                          DRAG_LONG_PRESS_MS, NULL);
            lv_timer_set_repeat_count(s_dnd.timer, 1);
        } else if (code == LV_EVENT_PRESSING) {
            lv_indev_t *indev = lv_indev_active();
            if (!indev) return;
            lv_point_t p;
            lv_indev_get_point(indev, &p);
            if (s_dnd.dragging && s_dnd.slot == slot) {
                s_dnd.last_indev_x = p.x;   // fed to drag_autoscroll_tick
                // The "moved" gate is about whether the FINGER actually
                // travelled, not whether the dragged card's content position
                // changed. Auto-scroll could move the card content-wise
                // without the user moving their finger — that shouldn't
                // count as a drag.
                if (!s_dnd.moved) {
                    int fdx = p.x - s_dnd.initial_finger.x;
                    int fdy = p.y - s_dnd.initial_finger.y;
                    if (fdx * fdx + fdy * fdy >
                        DRAG_MOVE_THRESHOLD_PX * DRAG_MOVE_THRESHOLD_PX) {
                        s_dnd.moved = true;
                        sheet_auto_cancel();   // it is a drag, not a hold
                    }
                }
                // Live tracking: dragged card follows the finger 1:1 via
                // translate. Siblings shift discretely based on the
                // rounded target_idx (with transition animating). Gap
                // and finger can disagree by up to step/2 inside a
                // target zone — accepted as the iOS-style trade-off.
                int translate_x = drag_translate_for(p.x);
                lv_obj_set_style_translate_x(s_preset_cards[slot], translate_x, 0);
                int target_idx = compute_drag_target_idx((uint8_t)slot, translate_x);
                apply_reorder_shifts((uint8_t)slot, target_idx);
                log_drag_frame("PRESS", true);
            } else if (s_dnd.armed && s_dnd.slot == slot) {
                int dx = p.x - s_dnd.initial_finger.x;
                int dy = p.y - s_dnd.initial_finger.y;
                if (dx * dx + dy * dy >
                    DRAG_ABORT_TOLERANCE_PX * DRAG_ABORT_TOLERANCE_PX) {
                    drag_cancel_arm();
                }
            }
        } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
            // Stop auto-scroll up front — whichever branch we take below
            // either tears the cards down (rebuild) or settles them via
            // unlift/clear_reorder, both incompatible with a still-running
            // tick that mutates translate_x.
            stop_drag_autoscroll();
            sheet_auto_cancel();
            if (s_dnd.dragging && s_dnd.slot == slot) {
                if (s_dnd.moved) {
                    // Real drag → commit the new order and block CLICKED for
                    // a short window so the tail-end of the gesture doesn't
                    // also fire as a tap-to-rename.
                    lv_indev_t *indev = lv_indev_active();
                    int translate_x = 0;
                    if (indev) {
                        lv_point_t p;
                        lv_indev_get_point(indev, &p);
                        translate_x = drag_translate_for(p.x);
                    }
                    bool reordered = commit_drag_reorder((uint8_t)slot, translate_x);
                    if (!reordered) {
                        // Released past a midpoint that visually shifted
                        // others but the commit logic decided there was no
                        // net change. Clean up the still-living cards.
                        clear_reorder_transitions();
                        unlift_card((uint8_t)slot);
                    }
                    // If reordered=true, the rebuild has already destroyed
                    // and recreated cards — no manual cleanup needed.
                    start_drag_cooldown();
                } else {
                    // Lifted, released in place: the actions for this preset.
                    // The cooldown swallows the trailing CLICKED (no drive).
                    clear_reorder_transitions();
                    unlift_card((uint8_t)slot);
                    start_drag_cooldown();
                    if (code == LV_EVENT_RELEASED) show_preset_sheet((uint8_t)slot);
                }
                s_dnd.dragging = false;
                s_dnd.moved    = false;
            }
            drag_cancel_arm();
        } else if (code == LV_EVENT_CLICKED) {
            // Quick tap. Not the tail of a lift / drag, and no moves until the
            // driver is synced and calibrated.
            if (s_drag_cooldown_timer) return;
            const ui_state_t *s = ui_state_get();
            if (s->presets[slot].valid && presets_live(s)) ui_event_goto_preset((uint8_t)slot);
        }
    }
}

// ---------------------------------------------------------------------------
// Builders — status bar
// ---------------------------------------------------------------------------

static lv_obj_t *make_plain_box(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    return o;
}

// Left half of the top bar: clock + link icons + presence dot on the first
// line, env readout / warning on the second.
static void build_status_bar(lv_obj_t *parent)
{
    s_top_bar = make_plain_box(parent);
    lv_obj_set_size(s_top_bar, STATUS_INFO_W, TOP_BAR_H);
    lv_obj_align(s_top_bar, LV_ALIGN_TOP_LEFT, LEFT_RAIL_W + MAIN_PAD_X, 0);
    lv_obj_set_style_pad_top(s_top_bar, TOP_BAR_PAD_TOP + 2, 0);
    lv_obj_set_style_pad_row(s_top_bar, 2, 0);
    lv_obj_set_flex_flow(s_top_bar, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_top_bar, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    theme_attach_refresh(s_top_bar, style_top_bar);

    lv_obj_t *row = make_plain_box(s_top_bar);
    lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, SPACE_SM, 0);

    s_status_clock = lv_label_create(row);
    lv_obj_set_style_text_font(s_status_clock, theme_font(THEME_FONT_BODY), 0);
    theme_attach_refresh(s_status_clock, style_text_primary);
    style_text_primary(s_status_clock);

    s_status_wifi = lv_label_create(row);
    lv_label_set_text(s_status_wifi, LV_SYMBOL_WIFI);
    lv_obj_set_style_text_font(s_status_wifi, theme_font(THEME_FONT_LABEL), 0);

    s_status_bt = lv_label_create(row);
    lv_label_set_text(s_status_bt, LV_SYMBOL_BLUETOOTH);
    lv_obj_set_style_text_font(s_status_bt, theme_font(THEME_FONT_LABEL), 0);

    s_status_mqtt = lv_label_create(row);
    lv_label_set_text(s_status_mqtt, "MQTT");
    lv_obj_set_style_text_font(s_status_mqtt, theme_font(THEME_FONT_TINY), 0);

    s_status_presence = make_plain_box(row);
    lv_obj_set_size(s_status_presence, PRESENCE_DOT_SIZE, PRESENCE_DOT_SIZE);
    lv_obj_set_style_radius(s_status_presence, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(s_status_presence, 2, 0);
    lv_obj_set_style_border_opa(s_status_presence, LV_OPA_COVER, 0);

    s_status_env = lv_label_create(s_top_bar);
    lv_obj_set_style_text_font(s_status_env, theme_font(THEME_FONT_LABEL), 0);

    refresh_status_all();
}

// ---------------------------------------------------------------------------
// Builders — left rail (shifter / buttons)
// ---------------------------------------------------------------------------

// Shifter layout: shifter_pad is one tall touch surface that fills the rail.
// The hamburger and the two arrows are all absolutely pinned children of the
// pad — arrows at +/-ARROW_REST_OFFSET_PX from centre, hamburger at centre.
// On drag we translate the hamburger by `dy` (clamped to HAMBURGER_TRAVEL_PX)
// and shift each arrow by a fraction of `dy` so the active arrow rides toward
// the top/bottom of the rail with the handle.
static void build_left_rail_shifter(lv_obj_t *rail, int rail_h)
{
    // shifter_pad fills the entire rail height for maximum drag range.
    s_shifter_pad = lv_obj_create(rail);
    lv_obj_remove_style_all(s_shifter_pad);
    lv_obj_set_size(s_shifter_pad, LEFT_RAIL_W, rail_h);
    lv_obj_align(s_shifter_pad, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_set_style_bg_opa(s_shifter_pad, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(s_shifter_pad, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_shifter_pad, LV_OBJ_FLAG_SCROLLABLE);

    // Hamburger — created FIRST so it lives below the arrows in z-order; that
    // way when the hamburger collides with an arrow rect, the arrow stays
    // visually on top instead of being covered by the handle.
    s_hamburger = lv_obj_create(s_shifter_pad);
    lv_obj_remove_style_all(s_hamburger);
    lv_obj_set_size(s_hamburger, 40, 36);
    lv_obj_align(s_hamburger, LV_ALIGN_CENTER, 0, 0);
    lv_obj_add_flag(s_hamburger, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_remove_flag(s_hamburger, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_flex_flow(s_hamburger, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_hamburger, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_hamburger, 5, 0);
    lv_obj_set_style_bg_opa(s_hamburger, LV_OPA_TRANSP, 0);

    for (int i = 0; i < 3; i++) {
        lv_obj_t *seg = lv_obj_create(s_hamburger);
        lv_obj_remove_style_all(seg);
        lv_obj_set_size(seg, 28, 3);
        lv_obj_set_style_radius(seg, 2, 0);
        theme_attach_refresh(seg, style_hamburger_bar);
        style_hamburger_bar(seg);
    }

    // STOP button — overlaid on the hamburger's slot, shown only while a
    // preset ramp is in flight. apply_shifter_stop_visual() does the toggle.
    s_stop_btn = lv_button_create(s_shifter_pad);
    lv_obj_remove_style_all(s_stop_btn);
    lv_obj_set_size(s_stop_btn, LEFT_RAIL_W, STOP_HIT_H);
    lv_obj_align(s_stop_btn, LV_ALIGN_CENTER, 0, 0);
    lv_obj_add_flag(s_stop_btn, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_add_flag(s_stop_btn, LV_OBJ_FLAG_HIDDEN);     // shown by refresh_motor
    lv_obj_add_event_cb(s_stop_btn, cb_stop, LV_EVENT_PRESSED, NULL);

    lv_obj_t *stop_face = lv_obj_create(s_stop_btn);
    lv_obj_remove_style_all(stop_face);
    lv_obj_set_size(stop_face, STOP_BTN_W, STOP_BTN_H);
    lv_obj_center(stop_face);
    lv_obj_remove_flag(stop_face, LV_OBJ_FLAG_CLICKABLE);
    theme_attach_refresh(stop_face, style_stop_button);
    style_stop_button(stop_face);
    lv_obj_t *stop_lbl = lv_label_create(stop_face);
    lv_label_set_text(stop_lbl, LV_SYMBOL_STOP);
    lv_obj_set_style_text_font(stop_lbl, theme_font(THEME_FONT_HEADING), 0);
    lv_obj_center(stop_lbl);

    // Drag handlers live on the shifter pad itself so the touchable area
    // covers the whole rail (including around / underneath the arrows).
    lv_obj_add_event_cb(s_shifter_pad, cb_shifter, LV_EVENT_PRESSED,    NULL);
    lv_obj_add_event_cb(s_shifter_pad, cb_shifter, LV_EVENT_PRESSING,   NULL);
    lv_obj_add_event_cb(s_shifter_pad, cb_shifter, LV_EVENT_RELEASED,   NULL);
    lv_obj_add_event_cb(s_shifter_pad, cb_shifter, LV_EVENT_PRESS_LOST, NULL);

    // Up / down arrow zones — invisible buttons that span the entire upper /
    // lower half of the rail (excluding a gap around the hamburger). The
    // glyph is anchored inside each button at the original rest position so
    // the visual is unchanged; only the tappable area grew. cb_shifter's
    // translate_y math operates on the button as before — translate is
    // relative, so the glyph still slides by the same amount.
    const int zone_h        = rail_h / 2 - HAMBURGER_HALF_PX - SPACE_SM;
    const int glyph_y_off   = (rail_h / 2 - ARROW_REST_OFFSET_PX) - (zone_h / 2);

    // Top zone — covers y=0 down to the gap above the hamburger.
    s_arrow_up = lv_button_create(s_shifter_pad);
    lv_obj_remove_style_all(s_arrow_up);
    lv_obj_set_size(s_arrow_up, LEFT_RAIL_W, zone_h);
    lv_obj_align(s_arrow_up, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_add_flag(s_arrow_up, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_set_style_bg_opa(s_arrow_up, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_arrow_up, 0, 0);
    lv_obj_set_style_pad_all(s_arrow_up, 0, 0);
    lv_obj_t *up_lbl = lv_label_create(s_arrow_up);
    lv_label_set_text(up_lbl, LV_SYMBOL_UP);
    lv_obj_set_style_text_font(up_lbl, theme_font(THEME_FONT_HEADING), 0);
    lv_obj_align(up_lbl, LV_ALIGN_CENTER, 0, glyph_y_off);
    apply_arrow_intensity(up_lbl, false, 0);
    lv_obj_add_event_cb(s_arrow_up, cb_up_btn, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_arrow_up, cb_up_btn, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_arrow_up, cb_up_btn, LV_EVENT_PRESS_LOST, NULL);
    // Stash the label handle in a module-static (NOT user_data, which the
    // theme refresh registry owns).
    s_arrow_up_lbl = up_lbl;

    // Bottom zone — mirror of the top zone.
    s_arrow_down = lv_button_create(s_shifter_pad);
    lv_obj_remove_style_all(s_arrow_down);
    lv_obj_set_size(s_arrow_down, LEFT_RAIL_W, zone_h);
    lv_obj_align(s_arrow_down, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_add_flag(s_arrow_down, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_set_style_bg_opa(s_arrow_down, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_arrow_down, 0, 0);
    lv_obj_set_style_pad_all(s_arrow_down, 0, 0);
    lv_obj_t *down_lbl = lv_label_create(s_arrow_down);
    lv_label_set_text(down_lbl, LV_SYMBOL_DOWN);
    lv_obj_set_style_text_font(down_lbl, theme_font(THEME_FONT_HEADING), 0);
    lv_obj_align(down_lbl, LV_ALIGN_CENTER, 0, -glyph_y_off);
    apply_arrow_intensity(down_lbl, false, 0);
    lv_obj_add_event_cb(s_arrow_down, cb_down_btn, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_arrow_down, cb_down_btn, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_arrow_down, cb_down_btn, LV_EVENT_PRESS_LOST, NULL);
    s_arrow_down_lbl = down_lbl;
}

static void build_left_rail_buttons(lv_obj_t *rail, int rail_h)
{
    int half = rail_h / 2;

    s_btn_up = lv_button_create(rail);
    lv_obj_remove_style_all(s_btn_up);
    lv_obj_set_size(s_btn_up, LEFT_RAIL_W, half);
    // Without explicit align both buttons would land at (0, 0) and
    // visually overlap in the top-left of the rail — easy to miss
    // in sim because the original layout happened to work via flex,
    // not in this raw lv_obj_create rail.
    lv_obj_align(s_btn_up, LV_ALIGN_TOP_LEFT, 0, 0);
    theme_attach_refresh(s_btn_up, style_icon_button);
    style_icon_button(s_btn_up);
    lv_obj_t *lblu = lv_label_create(s_btn_up);
    lv_label_set_text(lblu, LV_SYMBOL_UP);
    lv_obj_set_style_text_font(lblu, theme_font(THEME_FONT_TITLE), 0);
    lv_obj_center(lblu);
    lv_obj_add_event_cb(s_btn_up, cb_up_btn, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_btn_up, cb_up_btn, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_btn_up, cb_up_btn, LV_EVENT_PRESS_LOST, NULL);

    s_btn_down = lv_button_create(rail);
    lv_obj_remove_style_all(s_btn_down);
    lv_obj_set_size(s_btn_down, LEFT_RAIL_W, half);
    lv_obj_align(s_btn_down, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    theme_attach_refresh(s_btn_down, style_icon_button);
    style_icon_button(s_btn_down);
    lv_obj_t *lbld = lv_label_create(s_btn_down);
    lv_label_set_text(lbld, LV_SYMBOL_DOWN);
    lv_obj_set_style_text_font(lbld, theme_font(THEME_FONT_TITLE), 0);
    lv_obj_center(lbld);
    lv_obj_add_event_cb(s_btn_down, cb_down_btn, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_btn_down, cb_down_btn, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_btn_down, cb_down_btn, LV_EVENT_PRESS_LOST, NULL);
}

static void rebuild_left_rail(void)
{
    if (!s_left_rail) return;
    lv_obj_clean(s_left_rail);
    s_arrow_up = s_arrow_down = s_shifter_pad = s_hamburger = s_stop_btn = NULL;
    s_arrow_up_lbl = s_arrow_down_lbl = NULL;
    s_btn_up = s_btn_down = NULL;

    // Rail spans the full screen height — the status bar sits to its right
    // rather than above it, so the shifter's drag/tap surface is uninterrupted
    // from y=0 to y=SCREEN_H.
    int rail_h = SCREEN_H;
    const ui_state_t *s = ui_state_get();
    if (s->control_mode == UI_CONTROL_SHIFTER) build_left_rail_shifter(s_left_rail, rail_h);
    else                                       build_left_rail_buttons(s_left_rail, rail_h);
}

static void build_left_rail(lv_obj_t *parent)
{
    int rail_h = SCREEN_H;

    s_left_rail = lv_obj_create(parent);
    lv_obj_remove_style_all(s_left_rail);
    lv_obj_set_size(s_left_rail, LEFT_RAIL_W, rail_h);
    lv_obj_align(s_left_rail, LV_ALIGN_TOP_LEFT, 0, 0);
    theme_attach_refresh(s_left_rail, style_rail_left);
    style_rail_left(s_left_rail);
    lv_obj_set_style_pad_all(s_left_rail, 0, 0);

    rebuild_left_rail();
}

// ---------------------------------------------------------------------------
// Builders — top-right action buttons (light / edit / + / settings)
// ---------------------------------------------------------------------------

static lv_obj_t *make_action_button(lv_obj_t *parent, const char *symbol,
                                    const lv_font_t *font, lv_event_cb_t cb,
                                    lv_obj_t **out_lbl)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, ACTION_BTN_SIZE, ACTION_BTN_SIZE);
    // Buttons are 48 px with 6 px gaps; extend the hit area into the gaps.
    lv_obj_set_ext_click_area(btn, ACTION_BTN_GAP / 2);
    theme_attach_refresh(btn, style_action_button);
    style_action_button(btn);
    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, symbol);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_center(lbl);
    if (cb) lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
    if (out_lbl) *out_lbl = lbl;
    return btn;
}

static void build_right_icons(lv_obj_t *parent)
{
    lv_obj_t *row = make_plain_box(parent);
    lv_obj_set_size(row, ACTION_ROW_W, ACTION_BTN_SIZE);
    lv_obj_align(row, LV_ALIGN_TOP_RIGHT, -ACTION_ROW_PAD_RIGHT, TOP_BAR_PAD_TOP);
    lv_obj_set_style_pad_column(row, ACTION_BTN_GAP, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    // Packed to the right: the light button is hidden without a light.
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_END,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    // Tap toggles the light, long press opens the Light screen — so this one
    // listens to SHORT_CLICKED / LONG_PRESSED instead of plain CLICKED.
    s_btn_light = make_action_button(row, THEME_SYMBOL_BULB,
                                     theme_font(THEME_FONT_ICON), NULL, NULL);
    lv_obj_add_event_cb(s_btn_light, cb_light, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(s_btn_light, cb_light, LV_EVENT_LONG_PRESSED, NULL);
    theme_attach_refresh(s_btn_light, style_light_button);
    style_light_button(s_btn_light);

    s_btn_add = make_action_button(row, LV_SYMBOL_PLUS,
                                   theme_font(THEME_FONT_HEADING), cb_add_preset, NULL);

    s_btn_settings = make_action_button(row, LV_SYMBOL_SETTINGS,
                                        theme_font(THEME_FONT_HEADING), cb_settings, NULL);

    // Dot on the cog while a setup step is still open (not calibrated, Wi-Fi
    // or soft limits never configured) — skipped steps keep it.
    s_cog_badge = make_plain_box(s_btn_settings);
    lv_obj_set_size(s_cog_badge, BADGE_SIZE, BADGE_SIZE);
    lv_obj_align(s_cog_badge, LV_ALIGN_TOP_RIGHT, -5, 5);
    lv_obj_set_style_radius(s_cog_badge, LV_RADIUS_CIRCLE, 0);
    theme_attach_refresh(s_cog_badge, style_badge);
    style_badge(s_cog_badge);
    refresh_setup_badge();
}

// ---------------------------------------------------------------------------
// Builders — main column (height + preset row)
// ---------------------------------------------------------------------------

// Standing-goal ring (UI_HOME_LAYOUT_RING). The whole ring is one tap target
// that opens the Today screen.
static void build_ring(lv_obj_t *box)
{
    lv_obj_t *btn = lv_button_create(box);
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, RING_SIZE, RING_SIZE);
    lv_obj_align(btn, LV_ALIGN_RIGHT_MID, -MAIN_PAD_X, 0);
    lv_obj_set_ext_click_area(btn, SPACE_SM);
    lv_obj_add_event_cb(btn, cb_today, LV_EVENT_CLICKED, NULL);

    s_ring_arc = lv_arc_create(btn);
    lv_obj_remove_style_all(s_ring_arc);
    lv_obj_set_size(s_ring_arc, RING_SIZE, RING_SIZE);
    lv_obj_center(s_ring_arc);
    lv_arc_set_rotation(s_ring_arc, 270);
    lv_arc_set_bg_angles(s_ring_arc, 0, 360);
    lv_arc_set_range(s_ring_arc, 0, 100);
    lv_obj_remove_flag(s_ring_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(s_ring_arc, RING_WIDTH, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_ring_arc, RING_WIDTH, LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(s_ring_arc, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_arc_opa(s_ring_arc, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(s_ring_arc, true, LV_PART_INDICATOR);
    theme_attach_refresh(s_ring_arc, style_ring);
    style_ring(s_ring_arc);

    lv_obj_t *txt = make_plain_box(btn);
    lv_obj_set_size(txt, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_center(txt);
    lv_obj_set_flex_flow(txt, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(txt, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    s_ring_value = lv_label_create(txt);
    lv_obj_set_style_text_font(s_ring_value, theme_font(THEME_FONT_NUM_LG), 0);
    theme_attach_refresh(s_ring_value, style_text_primary);
    style_text_primary(s_ring_value);

    s_ring_sub = lv_label_create(txt);
    lv_obj_set_style_text_font(s_ring_sub, theme_font(THEME_FONT_TINY), 0);
    theme_attach_refresh(s_ring_sub, style_text_secondary);
    style_text_secondary(s_ring_sub);
}

// Info tile: big number on the left, caption above the unit on the right.
//
//   ┌──────────────────┐
//   │ 612  CO2         │
//   │      ppm         │
//   └──────────────────┘
//
// Returns the tile; *out_value / *out_unit receive the two live labels.
static lv_obj_t *make_tile(lv_obj_t *col, const char *caption, bool tappable,
                           lv_obj_t **out_value, lv_obj_t **out_unit)
{
    lv_obj_t *t = tappable ? lv_button_create(col) : lv_obj_create(col);
    lv_obj_remove_style_all(t);
    lv_obj_remove_flag(t, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_width(t, LV_PCT(100));
    lv_obj_set_flex_grow(t, 1);
    lv_obj_set_style_pad_hor(t, TILE_PAD_X, 0);
    lv_obj_set_style_pad_ver(t, 6, 0);
    lv_obj_set_style_pad_row(t, SPACE_XS, 0);
    lv_obj_set_flex_flow(t, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(t, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    theme_attach_refresh(t, style_tile);
    style_tile(t);

    lv_obj_t *row = make_plain_box(t);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 6, 0);

    lv_obj_t *val = lv_label_create(row);
    lv_obj_set_style_text_font(val, theme_font(THEME_FONT_NUM_LG), 0);
    theme_attach_refresh(val, style_text_primary);
    style_text_primary(val);

    lv_obj_t *side = make_plain_box(row);
    lv_obj_set_size(side, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(side, LV_FLEX_FLOW_COLUMN);

    lv_obj_t *cap = lv_label_create(side);
    lv_label_set_text(cap, caption);
    lv_obj_set_style_text_font(cap, theme_font(THEME_FONT_TINY), 0);
    theme_attach_refresh(cap, style_text_secondary);
    style_text_secondary(cap);

    lv_obj_t *unit = lv_label_create(side);
    lv_obj_set_style_text_font(unit, theme_font(THEME_FONT_TINY), 0);
    theme_attach_refresh(unit, style_text_muted);
    style_text_muted(unit);

    *out_value = val;
    *out_unit  = unit;
    return t;
}

// Two info tiles (UI_HOME_LAYOUT_TILES): standing today + CO2.
static void build_tiles(lv_obj_t *box)
{
    lv_obj_t *col = make_plain_box(box);
    lv_obj_set_size(col, TILE_W, HEIGHT_BLOCK_H - 2 * SPACE_SM);
    lv_obj_align(col, LV_ALIGN_RIGHT_MID, -MAIN_PAD_X, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, SPACE_SM, 0);

    lv_obj_t *t1 = make_tile(col, "Standing", true,
                             &s_tile_stand_value, &s_tile_stand_unit);
    lv_obj_add_event_cb(t1, cb_today, LV_EVENT_CLICKED, NULL);
    s_tile_stand_bar = lv_bar_create(t1);
    lv_obj_remove_style_all(s_tile_stand_bar);
    lv_obj_set_size(s_tile_stand_bar, LV_PCT(100), 6);
    lv_obj_set_style_radius(s_tile_stand_bar, 3, LV_PART_MAIN);
    lv_obj_set_style_radius(s_tile_stand_bar, 3, LV_PART_INDICATOR);
    lv_bar_set_range(s_tile_stand_bar, 0, 100);
    theme_attach_refresh(s_tile_stand_bar, style_progress_bar);
    style_progress_bar(s_tile_stand_bar);

    lv_obj_t *co2_unit = NULL;
    lv_obj_t *t2 = make_tile(col, "CO2", false, &s_tile_env_value, &co2_unit);
    lv_label_set_text(co2_unit, "ppm");
    s_tile_env_bar = lv_bar_create(t2);
    lv_obj_remove_style_all(s_tile_env_bar);
    lv_obj_set_size(s_tile_env_bar, LV_PCT(100), 6);
    lv_obj_set_style_radius(s_tile_env_bar, 3, LV_PART_MAIN);
    lv_obj_set_style_radius(s_tile_env_bar, 3, LV_PART_INDICATOR);
    lv_bar_set_range(s_tile_env_bar, CO2_SCALE_MIN_PPM, CO2_SCALE_MAX_PPM);
    theme_attach_refresh(s_tile_env_bar, style_co2_bar);
}

static void build_height_block(lv_obj_t *parent)
{
    lv_obj_t *box = make_plain_box(parent);
    lv_obj_set_size(box, LV_PCT(100), HEIGHT_BLOCK_H);
    lv_obj_align(box, LV_ALIGN_TOP_LEFT, 0, 0);

    // Left: posture label above the big height readout.
    lv_obj_t *left = make_plain_box(box);
    lv_obj_set_size(left, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_align(left, LV_ALIGN_LEFT_MID, MAIN_PAD_X, 0);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(left, SPACE_SM + 2, 0);

    s_state_label = lv_label_create(left);
    lv_obj_set_style_text_font(s_state_label, theme_font(THEME_FONT_LABEL), 0);
    lv_obj_set_style_text_letter_space(s_state_label, 1, 0);

    s_prompt_built = cal_prompt(ui_state_get());
    if (s_prompt_built) {
        // Without endstop calibration there is no height to show. Say what
        // to do instead of a row of dashes; the button starts the guide.
        lv_obj_t *hint = lv_label_create(left);
        lv_label_set_text(hint, "Find both ends of the travel to\n"
                                "get heights and presets.");
        lv_obj_set_style_text_font(hint, theme_font(THEME_FONT_BODY), 0);
        lv_obj_set_style_text_line_space(hint, 4, 0);
        theme_attach_refresh(hint, style_text_secondary);
        style_text_secondary(hint);

        lv_obj_t *cta = lv_button_create(left);
        lv_obj_remove_style_all(cta);
        lv_obj_set_size(cta, 160, MIN_TOUCH_TARGET - 4);
        theme_attach_refresh(cta, style_cta_button);
        style_cta_button(cta);
        lv_obj_t *cta_lbl = lv_label_create(cta);
        lv_label_set_text(cta_lbl, "Calibrate");
        lv_obj_set_style_text_font(cta_lbl, theme_font(THEME_FONT_LABEL_STRONG), 0);
        lv_obj_center(cta_lbl);
        lv_obj_add_event_cb(cta, cb_calibrate, LV_EVENT_CLICKED, NULL);

        s_layout_built = ui_state_get()->home_layout;
        if (s_layout_built == UI_HOME_LAYOUT_TILES) build_tiles(box);
        else                                        build_ring(box);
        refresh_posture();
        refresh_standing();
        return;
    }

    lv_obj_t *row = make_plain_box(left);
    lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(row, 6, 0);

    s_height_value = lv_label_create(row);
    lv_obj_set_style_text_font(s_height_value, theme_font(THEME_FONT_HERO), 0);

    // The hero face has no descender space (digits only), the unit font
    // does — push the unit down by its descent so both sit on one baseline.
    s_height_unit = lv_label_create(row);
    const lv_font_t *unit_font = theme_font(THEME_FONT_HEADING);
    lv_obj_set_style_text_font(s_height_unit, unit_font, 0);
    lv_obj_set_style_translate_y(s_height_unit, unit_font->base_line, 0);
    theme_attach_refresh(s_height_unit, style_text_muted);
    style_text_muted(s_height_unit);
    theme_attach_refresh(s_height_value, style_height_value);
    style_height_value(s_height_value);

    // Right: ring or tiles, depending on the panel-local layout preference.
    s_layout_built = ui_state_get()->home_layout;
    if (s_layout_built == UI_HOME_LAYOUT_TILES) build_tiles(box);
    else                                        build_ring(box);

    refresh_height();
    refresh_standing();
}

// Update a card's visible content (label + value) without recreating it.
// Used when only the data inside an existing card changed; never touches
// the widget tree or scroll position, so finger presses keep targeting
// the same object across data refreshes.
static void update_preset_card(lv_obj_t *card, uint8_t slot,
                               const ui_preset_t *p, bool is_active)
{
    if (!card) return;
    const ui_state_t *s = ui_state_get();

    // Children created by make_preset_card(): [0] = name label, [1] = value.
    lv_obj_t *name = lv_obj_get_child(card, 0);
    lv_obj_t *val  = lv_obj_get_child(card, 1);
    label_set(name, p->label[0] ? p->label : "Preset");
    if (name && s->preset_color[slot] != s_card_color_shown[slot]) {
        // The user picked another colour in the rename dialog.
        s_card_color_shown[slot] = s->preset_color[slot];
        theme_refresh_fn styler = preset_name_styler(slot);
        theme_attach_refresh(name, styler);
        styler(name);
    }
    if (val) {
        char buf[12];
        ui_units_format_value(buf, sizeof(buf), p->height_mm, s->units);
        label_set(val, buf);
    }

    // Swap the card style only when the active state flips. The theme
    // refresh registry keeps exactly one styler per object, so re-attaching
    // replaces the previous one.
    if (is_active != s_card_active_shown[slot]) {
        s_card_active_shown[slot] = is_active;
        if (is_active) {
            theme_attach_refresh(card, style_preset_card_active);
            style_preset_card_active(card);
        } else {
            theme_attach_refresh(card, style_preset_card);
            style_preset_card(card);
        }
    }
}

static lv_obj_t *make_preset_card(lv_obj_t *parent, uint8_t slot,
                                  const ui_preset_t *p, int card_w)
{
    lv_obj_t *card = lv_button_create(parent);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, card_w, PRESET_CARD_H);
    lv_obj_set_style_pad_hor(card, PRESET_CARD_PAD_X, 0);
    lv_obj_set_style_pad_ver(card, SPACE_SM, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    const bool centered = (ui_state_get()->card_align == UI_CARD_ALIGN_CENTER);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_CENTER,
                          centered ? LV_FLEX_ALIGN_CENTER : LV_FLEX_ALIGN_START,
                          centered ? LV_FLEX_ALIGN_CENTER : LV_FLEX_ALIGN_START);
    // Snap to this card when the row's horizontal scroll stops.
    lv_obj_add_flag(card, LV_OBJ_FLAG_SNAPPABLE);

    const ui_state_t *s = ui_state_get();
    bool is_active = preset_is_active(s, slot);
    s_card_active_shown[slot] = is_active;
    s_card_color_shown[slot]  = s->preset_color[slot];
    if (is_active) {
        theme_attach_refresh(card, style_preset_card_active);
        style_preset_card_active(card);
    } else {
        theme_attach_refresh(card, style_preset_card);
        style_preset_card(card);
    }

    lv_obj_t *name = lv_label_create(card);
    lv_label_set_text(name, p->label[0] ? p->label : "Preset");
    lv_obj_set_style_text_font(name, theme_font(THEME_FONT_LABEL_STRONG), 0);
    // One line only: a name that doesn't fit ends in "..." instead of wrapping.
    lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
    lv_obj_set_size(name, card_w - 2 * PRESET_CARD_PAD_X,
                    lv_font_get_line_height(theme_font(THEME_FONT_LABEL_STRONG)));
    lv_obj_set_style_text_align(name, centered ? LV_TEXT_ALIGN_CENTER
                                               : LV_TEXT_ALIGN_LEFT, 0);
    // Presets cannot run without calibration: grey the card text out.
    theme_refresh_fn name_styler = presets_live(s) ? preset_name_styler(slot)
                                                 : style_text_muted;
    theme_attach_refresh(name, name_styler);
    name_styler(name);

    lv_obj_t *val = lv_label_create(card);
    char buf[12];
    ui_units_format_value(buf, sizeof(buf), p->height_mm, s->units);
    lv_label_set_text(val, buf);
    // Value is the hero info on the card — bump from LABEL (14) to HEADING (20).
    // "mm" is dropped because the unit is already shown next to the live
    // height value at the top of the screen.
    lv_obj_set_style_text_font(val, theme_font(THEME_FONT_NUM_MD), 0);
    lv_obj_set_style_pad_top(val, SPACE_XS, 0);
    theme_refresh_fn val_styler = presets_live(s) ? style_text_primary : style_text_muted;
    theme_attach_refresh(val, val_styler);
    val_styler(val);

    lv_obj_add_event_cb(card, cb_preset, LV_EVENT_PRESSED,    (void *)(uintptr_t)slot);
    lv_obj_add_event_cb(card, cb_preset, LV_EVENT_PRESSING,   (void *)(uintptr_t)slot);
    lv_obj_add_event_cb(card, cb_preset, LV_EVENT_RELEASED,   (void *)(uintptr_t)slot);
    lv_obj_add_event_cb(card, cb_preset, LV_EVENT_PRESS_LOST, (void *)(uintptr_t)slot);
    lv_obj_add_event_cb(card, cb_preset, LV_EVENT_CLICKED,    (void *)(uintptr_t)slot);

    return card;
}

// Compute the card width and scroll regime from current preset count.
// Pure function over the inputs; no side effects on widget tree.
static void compute_layout(int n_valid, int *out_card_w, bool *out_scrolling)
{
    const int row_inner_w = (SCREEN_W - LEFT_RAIL_W) - MAIN_PAD_X - SPACE_SM;
    if (n_valid <= PRESET_FIT_MAX) {
        const int total_gap = (n_valid > 0 ? (n_valid - 1) * PRESET_CARD_GAP : 0);
        int even = n_valid > 0 ? (row_inner_w - total_gap) / n_valid
                               : PRESET_CARD_W_MIN;
        if (even < PRESET_CARD_W_MIN) even = PRESET_CARD_W_MIN;
        if (even > PRESET_CARD_W_MAX) even = PRESET_CARD_W_MAX;
        *out_card_w    = even;
        *out_scrolling = false;
    } else {
        const int N    = PRESET_FIT_MAX;
        const int peek = PRESET_PEEK_RATIO_PCT;
        int w = (row_inner_w - (N - 1) * PRESET_CARD_GAP) * 100 / (100 * N + peek);
        if (w < PRESET_CARD_W_MIN) w = PRESET_CARD_W_MIN;
        if (w > PRESET_CARD_W_MAX) w = PRESET_CARD_W_MAX;
        *out_card_w    = w;
        *out_scrolling = true;
    }
}

// Update existing cards in place — no clean, no recreate. Touch labels,
// active highlight, and that's it. The widget tree, event listeners, and
// the user's current scroll offset are preserved, so a finger press in
// progress remains valid.
static void update_preset_cards(void)
{
    const ui_state_t *s = ui_state_get();
    for (uint8_t i = 0; i < UI_PRESET_COUNT; i++) {
        if (!s->presets[i].valid || !s_preset_cards[i]) continue;
        update_preset_card(s_preset_cards[i], i, &s->presets[i],
                           preset_is_active(s, i));
    }
}

static void rebuild_preset_row(void)
{
    if (!s_preset_row) return;

    const ui_state_t *s = ui_state_get();

    // Build a bitmask of currently-valid slots and count them.
    uint16_t valid_mask = 0;
    int n_valid = 0;
    for (uint8_t i = 0; i < UI_PRESET_COUNT; i++) {
        if (s->presets[i].valid) { valid_mask |= (uint16_t)(1u << i); n_valid++; }
    }

    // Fast path: structure AND display order unchanged. Only card contents
    // may have shifted (active-preset highlight, unit format). Refresh in
    // place — do NOT touch the widget tree or the scroll offset, otherwise
    // a tap-in-progress is lost. Any reorder forces a full rebuild because
    // the cards' flex positions need to change.
    if (valid_mask == s_preset_valid_mask_last &&
        n_valid    == s_preset_count_last &&
        memcmp(s->preset_order, s_preset_order_last, UI_PRESET_COUNT) == 0) {
        update_preset_cards();
        return;
    }

    // "Growing" only counts as a meaningful increase if a prior count was
    // ever recorded. The first-build sentinel (s_preset_count_last == -1)
    // would otherwise read as growth and animate the scroll to the
    // rightmost extreme — which is jarring when returning to HOME from
    // Settings and expecting to see the first presets again.
    const bool was_growing =
        (s_preset_count_last >= 0) && (n_valid > s_preset_count_last);

    // Structure changed (slot added or removed) — full rebuild required.
    // Remember the previous scroll offset so a delete or count drop doesn't
    // dump the user back at the start of the row.
    const lv_coord_t prev_scroll_x = lv_obj_get_scroll_x(s_preset_row);

    lv_obj_clean(s_preset_row);
    for (int i = 0; i < UI_PRESET_COUNT; i++) {
        s_preset_cards[i] = NULL;
    }

    s_preset_valid_mask_last = valid_mask;
    s_preset_count_last      = n_valid;
    memcpy(s_preset_order_last, s->preset_order, UI_PRESET_COUNT);

    if (n_valid == 0) {
        lv_obj_scroll_to(s_preset_row, 0, 0, LV_ANIM_OFF);
        return;
    }

    int  card_w;
    bool scrolling;
    compute_layout(n_valid, &card_w, &scrolling);

    if (scrolling) lv_obj_add_flag(s_preset_row,    LV_OBJ_FLAG_SCROLLABLE);
    else           lv_obj_remove_flag(s_preset_row, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_set_flex_align(s_preset_row,
                          scrolling ? LV_FLEX_ALIGN_START : LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    // Iterate display positions, not raw slots — preset_order[pos] tells us
    // which slot the user wants to see at that position. Invalid slots stay
    // in the permutation but are silently skipped. s_preset_cards stays
    // indexed by slot id (the canonical identifier used by delete, rename,
    // flash, etc.); only insertion ORDER follows the display permutation.
    int last_valid_slot = -1;
    for (uint8_t pos = 0; pos < UI_PRESET_COUNT; pos++) {
        uint8_t slot = s->preset_order[pos];
        if (!s->presets[slot].valid) continue;
        s_preset_cards[slot] = make_preset_card(s_preset_row, slot,
                                                &s->presets[slot], card_w);
        last_valid_slot = slot;
    }

    // Scroll behaviour after structural change:
    //  - not scrolling → reset offset (nothing else makes sense).
    //  - scrolling AND we just grew (preset added) → animate from the
    //    previous offset to the rightmost extreme, so the user sees the new
    //    card slide into view from wherever they were.
    //  - scrolling AND we shrank → keep the previous offset, clamped to
    //    the new valid range.
    if (!scrolling) {
        lv_obj_scroll_to(s_preset_row, 0, 0, LV_ANIM_OFF);
        return;
    }

    lv_obj_update_layout(s_preset_row);
    if (was_growing) {
        // Seed the offset at the old position, then animate to the rightmost
        // extreme (10000 gets clamped to the actual max).
        lv_obj_scroll_to_x(s_preset_row, prev_scroll_x, LV_ANIM_OFF);
        lv_obj_scroll_to_x(s_preset_row, 10000, LV_ANIM_ON);
    } else {
        // Restore prior offset; LVGL clamps to the new content's range.
        lv_obj_scroll_to_x(s_preset_row, prev_scroll_x, LV_ANIM_OFF);
    }
    (void)last_valid_slot;
}

static void build_preset_row(lv_obj_t *parent)
{
    // Anchor the row to the bottom of the main column area with a small
    // margin. Width fills the inter-rail space; height fits the cards plus
    // a 4 px breathing room above/below for the border.
    s_preset_row = lv_obj_create(parent);
    lv_obj_remove_style_all(s_preset_row);
    lv_obj_set_size(s_preset_row,
                    SCREEN_W - LEFT_RAIL_W,
                    PRESET_CARD_H + 8 + PRESET_ROW_BOTTOM_PAD);
    // The row reaches down to the screen edge (bottom padding instead of a
    // margin) so a lifted card's zoom and shadow are not clipped by it; the
    // cards themselves stay where they were.
    lv_obj_align(s_preset_row, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_opa(s_preset_row, LV_OPA_TRANSP, 0);

    // Cards are placed in a horizontal flex row with a fixed gap. The row
    // scrolls horizontally if the cards overflow.
    lv_obj_set_flex_flow(s_preset_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_preset_row, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_preset_row, PRESET_CARD_GAP, 0);
    lv_obj_set_style_pad_left(s_preset_row, MAIN_PAD_X, 0);
    lv_obj_set_style_pad_right(s_preset_row, SPACE_SM, 0);
    lv_obj_set_style_pad_top(s_preset_row, 4, 0);
    lv_obj_set_style_pad_bottom(s_preset_row, 4 + PRESET_ROW_BOTTOM_PAD, 0);

    lv_obj_set_scroll_dir(s_preset_row, LV_DIR_HOR);
    // No snap — we manage the scroll offset explicitly in rebuild_preset_row.
    // Snap kept lerping the row to weird positions when the user just wanted
    // to tap a card, and pinned single-card states to the wrong edge.
    lv_obj_set_scroll_snap_x(s_preset_row, LV_SCROLL_SNAP_NONE);
    lv_obj_add_flag(s_preset_row, LV_OBJ_FLAG_SCROLLABLE);
    // No overscroll: snap stops the last card flush against the right edge,
    // and there is no elastic bounce into empty space past it.
    lv_obj_remove_flag(s_preset_row, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_remove_flag(s_preset_row, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    // Don't propagate scroll into ancestors when we hit the row's own limit.
    lv_obj_remove_flag(s_preset_row, LV_OBJ_FLAG_SCROLL_CHAIN);
    // Hide scrollbars — the cards themselves are the affordance.
    lv_obj_set_scrollbar_mode(s_preset_row, LV_SCROLLBAR_MODE_OFF);

    rebuild_preset_row();
}

static void build_main_column(lv_obj_t *parent)
{
    int main_w = SCREEN_W - LEFT_RAIL_W;
    int main_h = SCREEN_H - TOP_BAR_H;

    // Main column: no flex layout, just absolute children. Height block sits
    // at the top, preset row anchors to the bottom (see build_preset_row).
    lv_obj_t *col = lv_obj_create(parent);
    lv_obj_remove_style_all(col);
    lv_obj_set_size(col, main_w, main_h);
    lv_obj_align(col, LV_ALIGN_TOP_LEFT, LEFT_RAIL_W, TOP_BAR_H);
    lv_obj_set_style_bg_opa(col, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(col, 0, 0);
    lv_obj_remove_flag(col, LV_OBJ_FLAG_SCROLLABLE);

    build_height_block(col);
    build_preset_row(col);
}

// ---------------------------------------------------------------------------
// Public entry
// ---------------------------------------------------------------------------

void scr_home_create(lv_obj_t *parent)
{
    if (!parent) return;
    lv_obj_clean(parent);

    s_height_value = s_height_unit = NULL;
    s_status_wifi = s_status_clock = s_status_env = NULL;
    s_top_bar = s_status_bt = s_status_mqtt = s_status_presence = NULL;
    s_state_label = NULL;
    s_posture_last = NULL;
    s_ring_arc = s_ring_value = s_ring_sub = NULL;
    s_tile_stand_value = s_tile_stand_bar = s_tile_env_value = NULL;
    s_tile_stand_unit = NULL;
    s_tile_env_bar = NULL;
    s_btn_light = NULL;
    s_cog_badge = NULL;
    s_left_rail = NULL;
    s_arrow_up = s_arrow_down = s_shifter_pad = s_hamburger = s_stop_btn = NULL;
    s_arrow_up_lbl = s_arrow_down_lbl = NULL;
    s_btn_up = s_btn_down = NULL;
    s_btn_settings = s_btn_add = NULL;
    s_sheet_overlay = NULL;
    s_preset_row = NULL;
    for (int i = 0; i < UI_PRESET_COUNT; i++) {
        s_preset_cards[i]  = NULL;
    }
    // The previous home tree (if any) was the source of the dialog overlay
    // pointers; that tree is gone now, so the overlays either were already
    // dismissed or got auto-deleted with their parent. Either way, null the
    // handles here so the next show_*() doesn't touch stale memory.
    s_confirm_overlay = NULL;
    s_rename_overlay  = NULL;
    s_rename_textarea = NULL;
    // Drag-to-reorder state: timer (if any) is owned by the previous home
    // tree's LVGL context, which is gone — null it without delete to avoid
    // touching freed memory. armed/dragging reset to clean state.
    s_dnd.armed        = false;
    s_dnd.dragging     = false;
    s_dnd.moved        = false;
    s_dnd.timer        = NULL;
    s_dnd.scroll_timer = NULL;
    s_drag_cooldown_timer = NULL;
    // Fresh tree — force the next rebuild_preset_row() to take the full path.
    s_preset_valid_mask_last = 0xFFFF;  // sentinel that won't match any real state
    s_preset_count_last      = -1;
    memset(s_preset_order_last, 0xFF, sizeof(s_preset_order_last));

    s_card_align_built = ui_state_get()->card_align;
    s_live_built       = presets_live(ui_state_get());
    s_sync_timer       = NULL;   // owned by the previous tree's teardown

    theme_attach_refresh(parent, style_screen);
    style_screen(parent);

    build_status_bar(parent);
    build_left_rail(parent);
    build_main_column(parent);
    // Icons drawn LAST so they sit on top in z-order — guarantees the cog /
    // plus / edit stay clickable even though the main column now extends
    // beneath them all the way to the right edge of the screen.
    build_right_icons(parent);

    ui_state_unsubscribe(on_state_change, NULL);
    ui_state_subscribe(UI_STATE_FIELD_HEIGHT | UI_STATE_FIELD_PRESETS |
                       UI_STATE_FIELD_CONN | UI_STATE_FIELD_MOTOR |
                       UI_STATE_FIELD_CONTROL_MODE | UI_STATE_FIELD_UNITS |
                       UI_STATE_FIELD_PRESET_ORDER | UI_STATE_FIELD_CALIB |
                       UI_STATE_FIELD_STATUS | UI_STATE_FIELD_STANDING |
                       UI_STATE_FIELD_UI_PREFS | UI_STATE_FIELD_LIGHT |
                       UI_STATE_FIELD_SETUP,
                       on_state_change, NULL);

    // When the next screen calls lv_obj_clean(parent), all of home's widgets
    // get destroyed; LVGL fires LV_EVENT_DELETE on each. Use that as a hook
    // to unsubscribe so post-tear-down state changes (e.g. tapping Units in
    // Settings) don't try to refresh into freed memory. s_height_value is a
    // convenient single anchor — it's always created and lives the full
    // duration of the home screen.
    if (s_top_bar) {
        lv_obj_add_event_cb(s_top_bar, on_home_widget_deleted,
                            LV_EVENT_DELETE, NULL);
    }

    s_sync_timer = lv_timer_create(sync_tick, 250, NULL);
    schedule_setup_offer();
}

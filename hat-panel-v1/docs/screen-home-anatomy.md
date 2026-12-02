# Home screen: anatomy

Reference for the interactive mechanics implemented in `ui/screens/scr_home.c`. Also a template
for other screens that need similar behaviour (a spring-back drag control, a scrollable card
row, hold-to-lift).

## Layout

```
┌──────┬─────────────────────────────────────────────────────┐
│      │ 08:48 wifi bt MQTT o                  [L] [+] [S]   │  56 px
│  ↑   │ 22.4°C  612 ppm                                     │
│      ├─────────────────────────────────────────────────────┤
│  ≡   │ SITTING                                    ╭────╮   │
│      │ 780 mm                                     │1:25│   │  164 px
│  ↓   │                                            ╰────╯   │
│      │ ┌────┐ ┌────┐ ┌────┐ ┌────┐ ┌─                      │
│      │ │Sit │ │Stnd│ │Walk│ │ P4 │ │P5                     │  88 px
│      │ └────┘ └────┘ └────┘ └────┘ └─                      │
└──────┴─────────────────────────────────────────────────────┘
  56 px
```

- **Left rail** (`LEFT_RAIL_W` = 56 px, full screen height): motion control, either the
  shifter (default) or two hold-to-move buttons. `rebuild_left_rail` switches between
  `build_left_rail_shifter` and `build_left_rail_buttons`.
- **Top bar** (`TOP_BAR_H` = 56 px), built by `build_status_bar`: clock, connectivity icons
  (only the transports in use) and the presence dot; the second line is the environment
  readout, replaced by a notice while the driver is offline or the desk is not calibrated.
- **Action buttons** (top right, `build_right_icons`): light (tap toggles, long press
  opens the Light screen; hidden while the driver has no light connected), add preset,
  settings. The settings button carries a small dot while
  setup steps are open.
- **Height block** (`build_height_block`): posture / motion label above the big height
  readout. On the right either the standing-goal ring (`build_ring`) or two info tiles
  (`build_tiles`); both open the Today screen.
- **Preset row** (`build_preset_row`): anchored to the bottom of the main column.

`build_main_column` doesn't use flex: the height block aligns to the top and the preset row to
`LV_ALIGN_BOTTOM_MID`, so the row's vertical position doesn't depend on the height block.

## Shifter (left rail, `UI_CONTROL_SHIFTER`)

A spring-back handle. Drag up = desk up, drag down = desk down, release = stop. Holding an
arrow does the same as button mode (move while held).

### Z-order

`build_left_rail_shifter` creates the children of `s_shifter_pad` in this order:

1. Hamburger handle (`s_hamburger`), first, so the other children draw on top of it.
2. Up arrow (`s_arrow_up`, an `lv_button`).
3. Down arrow (`s_arrow_down`).

When the handle meets an arrow, the arrow stays visually on top. All three use
`LV_OBJ_FLAG_IGNORE_LAYOUT` and `lv_obj_align`, because they are positioned by pixel offsets
and animated with `translate_y`.

### Constants

| Macro | Value | Meaning |
|-------|-------|---------|
| `ARROW_REST_OFFSET_PX` | 62 | distance of each arrow's centre from the rail centre at rest |
| `ARROW_HALF_PX` | 18 | half the height of an arrow button (36 px tall) |
| `HAMBURGER_HALF_PX` | 18 | half the height of the handle (36 px tall) |
| `ARROW_CONTACT_GAP_PX` | 22 | centre distance at which the handle starts pushing an arrow; smaller than `HAMBURGER_HALF_PX + ARROW_HALF_PX`, so contact looks tight |
| `SHIFTER_PUSH_MAX_PX` | 120 | absolute cap on the handle's travel |
| `ARROW_FOLLOW_RATIO_PCT` | 55 | how closely the trailing (opposite) arrow follows the handle |
| `SHIFTER_DEADZONE_PX` | 12 | zone around the press point where no direction is sent |
| `SHIFTER_FULL_PX` | 40 | distance at which "strength" reaches 100 % (arrow brightness) |

### Drag math (`cb_shifter`, `LV_EVENT_PRESSING`)

`dy` is the vertical travel of the finger since the press.

```
contact_y   = ARROW_REST_OFFSET_PX - ARROW_CONTACT_GAP_PX            // 40

Handle translate (stops short of an arrow parked at the rail edge):
    rail_half   = SCREEN_H / 2                                       // 160
    arrow_max_t = rail_half - ARROW_HALF_PX - ARROW_REST_OFFSET_PX   // 80
    buffer      = 8
    tdy_cap     = min(contact_y + arrow_max_t - buffer,              // 112
                      SHIFTER_PUSH_MAX_PX)
    tdy         = clamp(dy, -tdy_cap, +tdy_cap)

Up arrow translate (negative = upward):
    if   tdy < -contact_y:    active push = tdy + contact_y
    elif tdy >  0:            trailing    = tdy * ARROW_FOLLOW_RATIO_PCT / 100
    else:                     0
    then clamp to ±arrow_max_t

Down arrow: mirrored.
```

The *active* arrow is the one in the drag direction. The *trailing* arrow drifts after the
handle, so the rail feels like one control and not two independent buttons.

### Arrows as buttons

The arrows are `lv_button` objects with `cb_up_btn` / `cb_down_btn` registered for PRESSED /
RELEASED / PRESS_LOST. They emit `ui_event_button_up(true|false)` and
`ui_event_button_down(true|false)`, exactly like button mode, so the code behind the UI
doesn't care whether the user drags the handle or holds an arrow.

LVGL routes a press on an arrow to the arrow's callbacks; a press anywhere else on the rail
goes to `s_shifter_pad` (drag start).

### STOP during a preset move

While the desk drives to a preset, the handle is replaced by a red STOP button (`s_stop_btn`,
`apply_shifter_stop_visual`) and the arrow in the direction of travel pulses
(`apply_arrow_motion_anim`). The STOP hit area is the whole rail width and `STOP_HIT_H` high.

## Preset row

A horizontal row of cards in display order (`preset_order`).

### Gestures (`cb_preset`)

| Gesture | Result |
|---------|--------|
| Quick tap | drive to the preset (`ui_event_goto_preset`); only when the driver is synced and the desk calibrated |
| Hold `DRAG_LONG_PRESS_MS` (500 ms) | the card lifts (`lift_card`: zoom + shadow) |
| …then slide sideways | drag to reorder; the new order is committed on release (`commit_drag_reorder`) |
| …then release in place, or keep holding another `SHEET_AUTO_MS` (400 ms) | action sheet (`show_preset_sheet`): save the current height, rename and colour, delete |

There is no edit mode and no silent long-press action. After a lift, the trailing
`LV_EVENT_CLICKED` is swallowed by a short cooldown (`DRAG_AFTER_DROP_COOLDOWN_MS`), so a lift
never also drives the desk.

### Layout modes (`compute_layout`)

| Card count | Card width | Scroll | Flex align |
|-----------:|------------|--------|------------|
| ≤ `PRESET_FIT_MAX` (4) | spread evenly, clamped to `PRESET_CARD_W_MIN`…`PRESET_CARD_W_MAX` (80–140 px) | disabled | `LV_FLEX_ALIGN_CENTER` |
| more | sized so that 4 cards plus `PRESET_PEEK_RATIO_PCT` (15 %) of the fifth are visible | enabled | `LV_FLEX_ALIGN_START` |

Width in scroll mode:

```
row_inner_w ≈ N*w + (N-1)*gap + (peek/100)*w
→ w = (row_inner_w - (N-1)*gap) * 100 / (100*N + peek)
```

With `row_inner_w = 402`, `gap = 8`, `N = 4`, `peek = 15`: w ≈ 91 px, and about 14 px of the
fifth card show.

### Scroll behaviour

- **Snap:** `LV_SCROLL_SNAP_NONE`. `SNAP_START` and `SNAP_END` both pin a single card to the
  wrong edge and move the row during taps; managing the offset by hand is simpler.
- **Elastic:** off (no overscroll bounce).
- **Momentum:** off (every pixel of scroll is a pixel of finger travel).
- **Scroll chain:** off (the gesture doesn't propagate to parents).

### Smart rebuild

`rebuild_preset_row` runs for *every* `UI_STATE_FIELD_PRESETS` change. That includes structural
changes (add, delete, reorder) and pure data changes (the active-preset highlight after a
move). Tearing down the widget tree every time would destroy the object under a tap in
progress, the press would be cancelled and the preset move would never start. So:

1. Build `valid_mask` (one bit per valid slot) and count the valid slots.
2. **Fast path:** mask, count and display order unchanged → `update_preset_cards()` only
   touches existing labels and the active style. No widgets destroyed, no scroll movement.
3. **Slow path:** structure changed → `lv_obj_clean`, rebuild, then:
   - a preset was added: restore the previous offset, then animate to the right end
     (`lv_obj_scroll_to_x(row, 10000, LV_ANIM_ON)`, LVGL clamps it);
   - a preset was removed: restore the previous offset (LVGL clamps it);
   - not scrolling (≤ 4 cards): reset to 0.

The previous state is cached in `s_preset_valid_mask_last`, `s_preset_count_last` and
`s_preset_order_last`.

### Hold-to-lift tolerance

The hold timer (`drag_long_press_tick`) starts on PRESSED. On a scrollable row, small finger
jitter must not cancel it, and a real scroll must. The press point is stored in
`s_dnd.initial_finger`; while the press is only *armed*, moving more than
`DRAG_ABORT_TOLERANCE_PX` (16 px) from it cancels the timer (`drag_cancel_arm`) and the press
falls through to LVGL's scroll handling. Once the card has lifted, travel beyond
`DRAG_MOVE_THRESHOLD_PX` (8 px) turns the gesture into a drag.

This is the pattern to copy for any hold gesture inside a scrollable container.

### Drag to reorder

The lifted card follows the finger 1:1 through `translate_x`. The other cards shift in whole
steps according to the target index (`compute_drag_target_idx`, `apply_reorder_shifts`); a
shared style transition animates each step. Near the left or right edge of the row
(`DRAG_AUTOSCROLL_EDGE_PX`) the row scrolls by itself (`drag_autoscroll_tick`), so a card can
be pulled past cards that were off screen.

### Save-confirmation flash

When a preset is saved (from the action sheet or with the + button), the card runs a ~450 ms
flash (`flash_card_saved`): a slight pop (scale 1.0 → 1.08 → 1.0) and a green outline fading
from 6 px to 0. One `lv_anim_t` ramps 1000 → 0 and both properties are derived from it, so the
rest state is reached at 0 without a completion callback.

The event flow is synchronous (`ui_event_save_preset` → publish → observer →
`rebuild_preset_row`), so when the call returns, `s_preset_cards[slot]` already points to the
card to flash, even if the row was rebuilt.

## Settings and add-preset callbacks

`cb_settings` → `nav_goto(NAV_SCREEN_SETTINGS)`.

`cb_add_preset` walks the display order, finds the first invalid slot and calls
`ui_event_save_preset(slot, height, "")`. The state observer then runs `rebuild_preset_row`,
which sees the structural change, rebuilds and animates the scroll. The default name ("P1",
"P2", …) is filled in outside the UI, by the code that handles the event
(`firmware/main/main.c`; in the simulator `sim/sim_driver.c`).

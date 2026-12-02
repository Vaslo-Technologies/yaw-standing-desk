# LVGL 9 gotchas

Bugs and workarounds found while building the panel UI (LVGL 9.2). Worth a look before any
larger interactive change.

## 1. `user_data` belongs to the theme refresh registry: don't use it for your own handles

`theme_attach_refresh(obj, fn)` stores a `theme_refresh_slot_t *` in
`lv_obj_get_user_data(obj)` and registers a cleanup on `LV_EVENT_DELETE`. If you write your
own pointer into the user_data of **any object attached to the theme registry**, a theme
switch dereferences it as a `theme_refresh_slot_t` and crashes (it reads `->fn` from random
memory).

**Rule:** once an object got `theme_attach_refresh`, its `user_data` is reserved. Keep your
own handles in module-static variables (see `s_arrow_up_lbl`, `s_arrow_down_lbl` in
`scr_home.c`).

Example: an arrow button stored the handle of its label in `user_data`. The button itself had
no theme refresh attached, but such an object can get one later, and then toggling the theme
crashes at random.

## 2. Don't call `lv_obj_clean(screen)` inside an event callback

When the user taps a button and its callback calls `scr_xxx_create` (which runs
`lv_obj_clean(parent)` internally), LVGL is still delivering the event to the original
button. The button gets destroyed → use-after-free → a crash or odd behaviour.

**Fix:** defer with `lv_async_call`.

```c
static void rebuild_settings_async(void *unused) {
    (void)unused;
    lv_obj_t *scr = lv_screen_active();
    if (scr) scr_settings_create(scr);
}

static void cb_toggle_theme(lv_event_t *e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    theme_toggle();
    lv_async_call(rebuild_settings_async, NULL);
}
```

`lv_async_call` runs on the next `lv_timer_handler` tick, when the original event is finished
and no object is under an LVGL stack frame any more.

## 3. `lv_obj_set_style_long_press_time` doesn't exist in LVGL 9

It used to in 8. Do long-press with your own timer:

```c
static void long_press_tick(lv_timer_t *t) {
    /* do the thing */
    lv_timer_delete(t);
}

// in the PRESSED handler:
ps->timer = lv_timer_create(long_press_tick, MY_DURATION_MS, ps);
lv_timer_set_repeat_count(ps->timer, 1);

// in RELEASED / PRESS_LOST: lv_timer_delete(ps->timer)
```

Watch out for PRESS_LOST: LVGL sends it even when the finger moves slightly and LVGL switches
to a scroll gesture. That naively cancels the timer even for a real long-press. Solution: see
[screen-home-anatomy.md](screen-home-anatomy.md#hold-to-lift-tolerance).

## 4. `lv_obj_remove_style_all` resets `bg_opa`

After `lv_obj_remove_style_all(o)` the object may have `bg_opa = LV_OPA_TRANSP` even though you
set `bg_color`. Always set it explicitly right after the remove:

```c
lv_obj_remove_style_all(o);
lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
lv_obj_set_style_bg_color(o, theme_color(THEME_COLOR_BG_SURFACE), 0);
```

## 5. The built-in Montserrat is ASCII-only

LVGL's built-in `lv_font_montserrat_*` has no em dash `—` and no accented letters. Either use
`-` or generate your own font (`tools/gen_font.py` here, `lv_font_conv`, or any tool that
writes the LVGL font format).

## 6. No inline hex colours

No `0x101820` or `#ff00ff` in a component. Always go through `theme_color(...)` or a
`THEME_COLOR_*` macro. A new colour goes **first into [ui-design-tokens.md](ui-design-tokens.md)**, then into
`theme_tokens.h`, and only then into code.

## 7. Scroll behaviour: which flag does what

| Flag | Default | Purpose |
|------|---------|---------|
| `LV_OBJ_FLAG_SCROLLABLE` | on (for containers) | the object can scroll at all |
| `LV_OBJ_FLAG_SCROLL_ELASTIC` | on | overscroll bounce at the edge |
| `LV_OBJ_FLAG_SCROLL_MOMENTUM` | on | inertia after release (coast) |
| `LV_OBJ_FLAG_SCROLL_CHAIN` | on | the gesture propagates to the parent at the edge |

For a tap-friendly horizontal row (preset cards): elastic off, momentum off, chain off, snap
NONE. Manage the offset by hand in the rebuild.

## 8. Snap modes are tricky

`LV_SCROLL_SNAP_START` aligns the start of a card with the left edge of the viewport.
`LV_SCROLL_SNAP_END` aligns the end of a card with the right edge.
`LV_SCROLL_SNAP_CENTER` aligns centre to centre.

None of them does what you intuitively want for a preset row ("first card on the left, last
on the right"). Snap is a single rule: with only one card in scroll mode, that rule pushes it
to its edge (usually the wrong one).

**Recommendation:** `LV_SCROLL_SNAP_NONE` plus a manual `lv_obj_scroll_to_x` to the relevant
end when needed (for example after a rebuild).

## 9. PRESSING vs PRESSED vs CLICKED

| Event | Fires when |
|-------|------------|
| `LV_EVENT_PRESSED` | finger down, once |
| `LV_EVENT_PRESSING` | every tick while the finger is down (even without movement) |
| `LV_EVENT_PRESS_LOST` | LVGL took over for a scroll gesture or the object disappeared |
| `LV_EVENT_RELEASED` | finger up, any time afterwards |
| `LV_EVENT_CLICKED` | RELEASED **inside** the object after PRESSED **on** it |
| `LV_EVENT_LONG_PRESSED` | hold > 400 ms (configurable globally) |
| `LV_EVENT_LONG_PRESSED_REPEAT` | periodically after LONG_PRESSED |

For hold-to-move (motor runs while held): PRESSED → start, RELEASED or PRESS_LOST → stop.
Don't use CLICKED (it fires only on release).

## 10. `lv_obj_clean` vs `lv_obj_del`

`lv_obj_clean(parent)` deletes all children, **but not the parent** or its event listeners.
You can build on the parent again afterwards.

`lv_obj_del(obj)` deletes `obj` and its subtree. The handle is invalid afterwards; set your
own static copy to NULL.

## 11. Layout updates are lazy

`lv_obj_set_size`, `lv_obj_align` and scroll-bound calculation are all deferred to the next
tick. When you need a consistent state right away (typically for `lv_obj_scroll_to_x` right
after a rebuild), call `lv_obj_update_layout(obj)` before scrolling.

## 12. `lv_indev_active()` can be NULL

When a callback reads the finger position (`lv_indev_get_point`), check
`lv_indev_active() != NULL` first. In some synthetic event sequences it returns NULL,
typically after `lv_async_call`.

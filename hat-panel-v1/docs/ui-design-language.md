# UI design language: HAT Panel

The rules the panel UI follows. The values (colours, fonts, sizes) are in
[ui-design-tokens.md](ui-design-tokens.md); this file is about **how** to use them. A new screen has to fit the
existing ones: when in doubt, look at `scr_settings.c`, `cmp_numpad.c` and the home screen.

## General

- UI text in English, sentence case ("Screen off", not "Screen Off"), no full stop at the end
  of labels and buttons.
- **Don't waste words.** A state is an icon, not a sentence: done = green check
  (`THEME_COLOR_ACCENT_SUCCESS`), progress = "2 / 3", error = red + a short reason. Not
  "Done", "Steps left", "Tape measure" and the like.
- Always both dark and light themes. Every new colour goes through `theme_color()` and
  `theme_attach_refresh`, never hard-coded.
- Accent 1 (primary) = active / selected / main action; accent 2 = Stand and secondary
  highlights. The user picks them, so never rely on a particular hue.
- **Text on an accent fill:** dark (`BG_BASE`) in the dark theme, white in the light theme:
  the `TEXT_ON_ACCENT` token.
- Text contrast ≥ 4.5:1 in both themes (checked by `tools/check_contrast.py`).
- Numbers: Montserrat SemiBold (custom fonts `NUM_*`, `HERO`), the unit in a smaller size next
  to the number ("1270 mm"). Units always follow the user's choice (`ui_units_*`); internally
  everything is mm.
- Touch targets ≥ 60 px (enlarge small elements with `ext_click_area`).

## Settings rows: one rule per kind

| Control | When | Looks |
|---|---|---|
| `>` chevron | opens a list or another screen | value in grey + `>` |
| Segments | 2–4 short options | in the row, the selected one in the accent |
| Switch | on / off | the whole row toggles |
| Colour dots | accent choice | in the row, the selected one with a ring |
| Slider | continuous value (brightness) | in the row, live preview |
| Button (pill) | one-off action (Redo, Measure, Run, Reset) | the whole row is the target |
| Plain value | status only | no chevron, not tappable |

A `>` never means "toggle". A row without an action has no chevron. An unavailable item is
dimmed and shows a short reason ("After calibration").

## Entering values

- Numbers: `cmp_numpad` (full screen: value, range and explanation on the left, keys on the
  right, "Set" bottom left). Nothing may cover the field being edited. Out of range: red
  "Too low – min …" / "Too high – max …".
- Text: `lv_keyboard` + `cmp_keyboard_highlight_actions` (OK in green, close in red). Cursor
  visible, not blinking. A generic name ("P6") is a placeholder: the first character typed
  replaces it.
- Values and ranges always in the user's units.

## Gestures and interaction

- Tap = the main action. **Holding 500 ms lifts the element**: moving sideways drags it,
  releasing in place opens a bottom sheet with actions. No hidden "silent" long-press actions
  (such as overwriting a preset).
- No "edit mode" toggled with a pencil.
- Destructive actions (Delete, Recalibrate) are red and ask for confirmation.
- Desk motion: STOP is always reachable and large; while the desk moves nothing turns off and
  no dialog opens on its own.

## Overlays and dialogs

- A bottom sheet for actions on an element; a centred dialog only for confirmations and
  warnings (icon, title, 1–2 sentences, Cancel + primary action on the right).
- Tapping the dimmed background cancels (except motion warnings).
- Setup guide: always "Skip" + the primary action, "n / total" at the top; a skipped step
  leaves a dot on the gear icon and on the category tile.

## State and data

- Never show an "error" state just because data hasn't arrived yet: unknown = "—", dimmed.
- "Something needs the user" = a small dot (warning colour) on the gear icon and on the
  category tile.
- Status icons at the top only for what is actually in use (Wi-Fi / BT / MQTT), plus the
  presence dot.

## Performance (ESP32-S3, i80 bus)

- Don't change a style or text when the value hasn't changed (`label_set`, caches).
- Animate small objects (a glyph), not large areas; no blinking cursors.
- Rebuild a screen only through `lv_async_call`, never inside an event callback.
- Check a new screen in the [simulator](../sim/README.md) first (headless run: `PERF` lines
  for redraw cost, `CHECK` tests), then on the device before adding more to it.

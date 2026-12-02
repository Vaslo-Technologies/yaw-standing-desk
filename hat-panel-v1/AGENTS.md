# AGENTS.md: HAT Panel

Rules for work in this folder. The repository-wide notes are in [../AGENTS.md](../AGENTS.md).

## Layout

- `ui/` is platform-neutral LVGL 9 code: no ESP-IDF includes, no hardware. It is compiled into
  the firmware **and** into the simulator, so it must build with a plain C compiler.
- `firmware/main/` is everything that touches hardware or HAT Bus (`hatbus_link.c` translates
  between the protocol and `ui_state` / `ui_events`).
- `sim/` is the desktop simulator; `sim/sim_driver.c` stands in for the driver.

## UI rules

- **State flows one way.** Screens render `ui_state` and send requests with `ui_event_*()`.
  A screen never changes desk or light state itself; it waits for the platform to publish the
  result (`ui_state_publish_*`). The driver is authoritative.
- **Tokens first.** No colour, size, radius or font literal in a screen or component. Use
  `theme_color()`, `theme_font()` and the constants in `ui/theme/theme_tokens.h`; add a token
  if one is missing. Reference: [docs/ui-design-tokens.md](docs/ui-design-tokens.md).
- **Follow the design language**: [docs/ui-design-language.md](docs/ui-design-language.md)
  (one rule per kind of settings row, how values are entered, gestures, overlays, performance).
- **Both themes.** Every styled object registers a refresh function
  (`theme_attach_refresh`), and every screen must look right in dark and light.
- **Read the LVGL pitfalls before touching events or scrolling**:
  [docs/lvgl-gotchas.md](docs/lvgl-gotchas.md). The usual ones: `user_data` of an object
  belongs to the theme registry, never rebuild a screen inside an event callback
  (`lv_async_call`), the built-in font is ASCII only.
- **Redraw cost matters.** The display hangs on an 8-bit bus. Don't set a style or text whose
  value did not change; animate small objects, not large areas.
- Colour changes: run `tools/check_contrast.py`. New glyph or icon: `tools/gen_fonts.sh`
  ([tools/README.md](tools/README.md)).

## Check in the simulator first

```sh
sim/build.sh shots /tmp/shots    # headless, no SDL needed; must print "all checks passed"
sim/build.sh run                 # window (SDL2)
```

Look at the PNG of every screen you changed, in both themes. Add a scene and `CHECK` lines to
`sim/headless/headless.c` for new behaviour, and teach `sim/sim_driver.c` any new driver
behaviour the UI relies on. Replace images in `../docs/images/ui/` when their screen changed.
Then build the firmware (`firmware/tools/build_fw.sh`); the simulator does not compile
`firmware/main/`.

## Protocol

Message layouts come from `../shared/components/hatbus_proto/` and are shared with the driver.
A protocol change means: the header, both firmwares, the fake driver, and
`../shared/docs/hatbus_protocol.md`, together.

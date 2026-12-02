// Full-screen numeric entry.
//
//   ┌──────────────────────────────────────────────────────────┐
//   │ ×              Real height                               │  44 px
//   ├──────────────────────────┬───────────────────────────────┤
//   │  29.5 in                 │   1      2      3            │
//   │  ───────────             │   4      5      6            │
//   │  Allowed 11.8 - 78.7 in  │   7      8      9            │
//   │  hint text …             │   .      0      ⌫            │
//   │  [        Set        ]   │                              │
//   └──────────────────────────┴───────────────────────────────┘
//
// Nothing overlaps: value, allowed range and explanation stay visible while
// typing. The field is always edited at its end (calculator style), so there
// is no cursor to lose. "Set" is disabled while the field is empty; a value
// outside min..max is refused and the range line turns red and says so.
//
// Values are integers in minor units: `decimals` = 0 → whole units,
// 1 → tenths, 2 → hundredths (matches ui_units_to_minor for mm/cm/in/ft).
// The "." key is hidden when decimals == 0.
#pragma once
#include <stdbool.h>
#include "lvgl.h"

typedef void (*cmp_numpad_done_cb)(int value, void *user);

// `initial` < 0 starts with an empty field. Strings are copied.
void cmp_numpad_show(const char *title, const char *hint, const char *unit,
                     uint8_t decimals, int min, int max, int initial,
                     const char *ok_text,
                     cmp_numpad_done_cb on_done, void *user);

void cmp_numpad_dismiss(void);
bool cmp_numpad_is_open(void);

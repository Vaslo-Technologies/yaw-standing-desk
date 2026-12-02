// Soft limits configuration screen.
//
//   ┌ <  Soft limits                          Now 780 mm ┐
//   │ ▲ │ ┌ Upper ──────────┐ ┌ Lower ──────────┐        │
//   │   │ │ [  1270 mm   ]  │ │ [   650 mm   ]  │  tap value -> numpad
//   │   │ │ [ - ]   [ + ]   │ │ [ - ]   [ + ]   │  hold accelerates
//   │ ▼ │ │ [ Use current ] │ │ [ Use current ] │
//   │   │ Desk travel 620 - 1270 mm        [ Save ]       │
//
// Left rail: hold-to-move arrows, so the desk can be driven to a height and
// captured with "Use current". Edits stay pending until Save (active only
// with a change); leaving with changes asks Discard / Keep editing.
// Upper always stays at least 50 mm above lower (the driver enforces the
// same gap). Values in the user's units.

#pragma once

#include "lvgl.h"

void scr_soft_limits_create(lv_obj_t *parent);

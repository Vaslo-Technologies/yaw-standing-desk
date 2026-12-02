#include "cmp_keyboard.h"

#include <string.h>

#include "../theme/theme.h"

// lv_keyboard is a button matrix: every key is drawn as a fill task and a
// label task carrying the key index in id1. Recolour the two action keys as
// their draw tasks are created.
static void on_draw_task(lv_event_t *e)
{
    lv_draw_task_t *task = lv_event_get_draw_task(e);
    lv_draw_dsc_base_t *base = lv_draw_task_get_draw_dsc(task);
    if (!base || base->part != LV_PART_ITEMS) return;

    lv_obj_t *kb = lv_event_get_target(e);
    const char *txt = lv_buttonmatrix_get_button_text(kb, base->id1);
    if (!txt) return;

    theme_color_id_t col;
    if (strcmp(txt, LV_SYMBOL_OK) == 0) {
        col = THEME_COLOR_ACCENT_SUCCESS;
    } else if (strcmp(txt, LV_SYMBOL_KEYBOARD) == 0 || strcmp(txt, LV_SYMBOL_CLOSE) == 0) {
        col = THEME_COLOR_ACCENT_DANGER;
    } else {
        return;
    }

    lv_draw_fill_dsc_t *fill = lv_draw_task_get_fill_dsc(task);
    if (fill) {
        fill->color = theme_color(col);
        fill->opa   = LV_OPA_COVER;
    }
    lv_draw_label_dsc_t *label = lv_draw_task_get_label_dsc(task);
    if (label) {
        label->color = theme_color(THEME_COLOR_TEXT_ON_ACCENT);
    }
}

void cmp_keyboard_highlight_actions(lv_obj_t *kb)
{
    if (!kb) return;
    lv_obj_add_flag(kb, LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS);
    lv_obj_add_event_cb(kb, on_draw_task, LV_EVENT_DRAW_TASK_ADDED, NULL);
}

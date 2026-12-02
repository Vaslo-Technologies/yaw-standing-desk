#include "ui.h"
#include "screens/scr_home.h"
#include "navigation.h"

static bool s_initialized = false;

// Resolve the user's theme preference (Dark / Light / Auto) into a concrete
// palette. AUTO follows ui_state.ambient_dark, which the platform feeds from
// the ambient light sensor or a day/night schedule.
static theme_mode_t resolve_theme(void)
{
    const ui_state_t *s = ui_state_get();
    switch (s->theme_pref) {
        case UI_THEME_PREF_LIGHT: return THEME_LIGHT;
        case UI_THEME_PREF_AUTO:  return s->ambient_dark ? THEME_DARK : THEME_LIGHT;
        case UI_THEME_PREF_DARK:
        default:                  return THEME_DARK;
    }
}

static void on_ui_prefs(ui_state_field_t changed, void *user)
{
    (void)changed; (void)user;
    const ui_state_t *s = ui_state_get();
    // Both are no-ops when nothing changed.
    theme_set_accents((theme_accent_t)s->accent_primary,
                      (theme_accent_t)s->accent_secondary);
    theme_set_mode(resolve_theme());
}

void ui_init(theme_mode_t initial_theme)
{
    if (!s_initialized) {
        ui_state_init();
        ui_state_publish_theme_pref(initial_theme == THEME_LIGHT
                                        ? UI_THEME_PREF_LIGHT
                                        : UI_THEME_PREF_DARK);
        theme_init(resolve_theme());
        ui_state_subscribe(UI_STATE_FIELD_UI_PREFS, on_ui_prefs, NULL);
        nav_init();
        s_initialized = true;
    }
    scr_home_create(lv_screen_active());
}

void ui_rebuild_active_screen(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_clean(scr);
    scr_home_create(scr);
}

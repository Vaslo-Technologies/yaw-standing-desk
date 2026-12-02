#include "navigation.h"
#include "screens/scr_home.h"
#include "screens/scr_settings.h"
#include "screens/scr_soft_limits.h"
#include "screens/scr_light.h"
#include "screens/scr_today.h"
#include "screens/scr_setup.h"
#include "screens/scr_wifi.h"
#include "screens/scr_real_height.h"
#include "screens/scr_gestures.h"

#define NAV_ANIM_MS  250

static nav_screen_t s_current = NAV_SCREEN_HOME;

void nav_init(void)
{
    s_current = NAV_SCREEN_HOME;
}

// Build a fresh screen object and populate it. The caller swaps it in via
// lv_screen_load_anim, which (with auto_del=true) takes care of disposing
// the previously-active screen once the animation completes.
static lv_obj_t *build_screen(nav_screen_t target)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    if (!scr) return NULL;
    switch (target) {
        case NAV_SCREEN_HOME:        scr_home_create(scr);        return scr;
        case NAV_SCREEN_SETTINGS:    scr_settings_create(scr);    return scr;
        case NAV_SCREEN_SOFT_LIMITS: scr_soft_limits_create(scr); return scr;
        case NAV_SCREEN_LIGHT:       scr_light_create(scr);       return scr;
        case NAV_SCREEN_TODAY:       scr_today_create(scr);       return scr;
        case NAV_SCREEN_SETUP:       scr_setup_create(scr);       return scr;
        case NAV_SCREEN_WIFI:        scr_wifi_create(scr);        return scr;
        case NAV_SCREEN_REAL_HEIGHT: scr_real_height_create(scr); return scr;
        case NAV_SCREEN_GESTURES:    scr_gestures_create(scr);    return scr;
        default:                     lv_obj_delete(scr);          return NULL;
    }
}

void nav_goto(nav_screen_t target)
{
    if (target == s_current) return;
    // Settings always opens on its category tiles when entered from Home;
    // coming back from a sub-screen (Soft limits) it stays on its page.
    if (target == NAV_SCREEN_SETTINGS && s_current == NAV_SCREEN_HOME) {
        scr_settings_show_root();
    }
    lv_obj_t *new_scr = build_screen(target);
    if (!new_scr) return;

    // Direction follows the iOS / Android convention: deeper screens enter
    // from the right (motion leftward), back returns by sliding the current
    // screen rightward off, revealing the previous one from the left. The
    // enum is ordered by depth (HOME=0, SETTINGS=1, SOFT_LIMITS=2) so
    // "smaller target than current" is the back direction.
    // LIGHT and TODAY hang directly off HOME, so only HOME is "back" for them.
    bool going_back = (int)target < (int)s_current;
    lv_screen_load_anim_t dir = going_back ? LV_SCR_LOAD_ANIM_MOVE_RIGHT
                                           : LV_SCR_LOAD_ANIM_MOVE_LEFT;
    // auto_del = true: previously-active screen is freed after the anim,
    // which also fires LV_EVENT_DELETE on its children — that's the hook
    // scr_home uses to unsubscribe its state observer.
    lv_screen_load_anim(new_scr, dir, NAV_ANIM_MS, 0, true);
    s_current = target;
}

void nav_back(void)
{
    // Sub-settings screens return to Settings, everything else to Home.
    // Good enough for the current flat layout; switch to an actual stack
    // once we have multi-level navigation.
    switch (s_current) {
        case NAV_SCREEN_SOFT_LIMITS:
        case NAV_SCREEN_REAL_HEIGHT:
        case NAV_SCREEN_GESTURES:
            nav_goto(NAV_SCREEN_SETTINGS);
            break;
        case NAV_SCREEN_WIFI:
            nav_goto(scr_wifi_return_screen());
            break;
        default:
            nav_goto(NAV_SCREEN_HOME);
            break;
    }
}

nav_screen_t nav_current(void)
{
    return s_current;
}

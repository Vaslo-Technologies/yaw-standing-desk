// macOS / Linux SDL simulator entry point.
//
// Build + run:  sim/build.sh run   (see sim/README.md)
//
// Hotkeys (in the SDL window):
//   t           cycle theme preference: Dark -> Light -> Auto
//   a           toggle "ambient is dark" (only matters in Auto)
//   l           toggle home layout: Ring <-> Tiles
//   n           cycle connectivity demo: Wi-Fi+MQTT -> BT only -> all down -> none
//   p           cycle presence: at desk -> away -> no sensor
//   c           toggle driver_connected   ("Driver offline" warning)
//   k           toggle calibrated         ("Not calibrated" warning)
//   m           toggle control mode: shifter / buttons
//   s           +15 min standing today
//   f           factory state: not calibrated, no network -> setup guide opens
//   w           the phone finished Wi-Fi pairing
//   b           light type: tunable white -> two strips -> none
//   up / down   publish height +/- 10 mm  (manual driver-state nudging)
//   Esc / Q     quit
//
// All UI rendering goes through the same ui/ code as firmware. The only
// difference is the display + indev backend (SDL here, ESP-LCD on device).

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "lvgl.h"
#include "src/drivers/sdl/lv_sdl_window.h"
#include "src/drivers/sdl/lv_sdl_mouse.h"
#include "src/drivers/sdl/lv_sdl_keyboard.h"

#include <SDL2/SDL.h>

#include "ui/ui.h"
#include "ui/state/ui_state.h"
#include "ui/state/ui_gestures.h"
#include "ui/state/ui_events.h"
#include "sim_driver.h"

#define SIM_W 480
#define SIM_H 320

// ---------------------------------------------------------------------------
// Custom key handler — runs before LVGL's own SDL pump consumes the event.
// ---------------------------------------------------------------------------

static void poll_custom_keys(void)
{
    SDL_PumpEvents();
    const Uint8 *kb = SDL_GetKeyboardState(NULL);
    static Uint32 last_repeat = 0;
    Uint32 now = SDL_GetTicks();
    if (now - last_repeat < 200) return;  // simple debounce

    const ui_state_t *s = ui_state_get();
    bool hit = true;

    if (kb[SDL_SCANCODE_T]) {
        ui_state_publish_theme_pref((ui_theme_pref_t)((s->theme_pref + 1) % 3));
    } else if (kb[SDL_SCANCODE_A]) {
        ui_state_publish_ambient_dark(!s->ambient_dark);
    } else if (kb[SDL_SCANCODE_L]) {
        ui_state_publish_home_layout(s->home_layout == UI_HOME_LAYOUT_RING
                                         ? UI_HOME_LAYOUT_TILES : UI_HOME_LAYOUT_RING);
    } else if (kb[SDL_SCANCODE_N]) {
        static int step = 0;
        step = (step + 1) % 4;
        switch (step) {
            case 0: ui_state_publish_net(UI_LINK_UP,     UI_LINK_UNUSED, UI_LINK_UP);     break;
            case 1: ui_state_publish_net(UI_LINK_UNUSED, UI_LINK_UP,     UI_LINK_UNUSED); break;
            case 2: ui_state_publish_net(UI_LINK_DOWN,   UI_LINK_DOWN,   UI_LINK_DOWN);   break;
            case 3: ui_state_publish_net(UI_LINK_UNUSED, UI_LINK_UNUSED, UI_LINK_UNUSED); break;
        }
    } else if (kb[SDL_SCANCODE_P]) {
        if (!s->presence_valid)  ui_state_publish_presence(true, true);
        else if (s->presence)    ui_state_publish_presence(true, false);
        else                     ui_state_publish_presence(false, false);
    } else if (kb[SDL_SCANCODE_C]) {
        // Back online = the driver answers with a full snapshot at once.
        ui_state_publish_connected(!s->driver_connected);
        if (s->driver_connected) ui_state_publish_driver_synced(true);
    } else if (kb[SDL_SCANCODE_K]) {
        ui_state_publish_calibrated(!s->calibrated);
    } else if (kb[SDL_SCANCODE_M]) {
        ui_state_publish_control_mode(
            s->control_mode == UI_CONTROL_SHIFTER ? UI_CONTROL_BUTTONS : UI_CONTROL_SHIFTER);
    } else if (kb[SDL_SCANCODE_S]) {
        ui_state_publish_standing((uint16_t)(s->stand_today_min + 15), s->stand_goal_min);
    } else if (kb[SDL_SCANCODE_F]) {
        sim_driver_factory_reset();
    } else if (kb[SDL_SCANCODE_W]) {
        sim_driver_wifi_joined();
    } else if (kb[SDL_SCANCODE_B]) {
        sim_driver_set_light_type(s->light_type == UI_LIGHT_TYPE_CCT  ? UI_LIGHT_TYPE_DUAL :
                                  s->light_type == UI_LIGHT_TYPE_DUAL ? UI_LIGHT_TYPE_NONE
                                                                      : UI_LIGHT_TYPE_CCT);
    } else if (kb[SDL_SCANCODE_PAGEUP]) {
        ui_gesture_fire(UI_GESTURE_2F_UP);          // 2-finger swipe up
    } else if (kb[SDL_SCANCODE_PAGEDOWN]) {
        ui_gesture_fire(UI_GESTURE_2F_DOWN);
    } else if (kb[SDL_SCANCODE_UP]) {
        ui_state_publish_height((uint16_t)(s->height_mm + 10));
    } else if (kb[SDL_SCANCODE_DOWN]) {
        ui_state_publish_height((uint16_t)(s->height_mm > 10 ? s->height_mm - 10 : 0));
    } else {
        hit = false;
    }
    if (hit) last_repeat = now;
}

// ---------------------------------------------------------------------------
// Main
// ---------------------------------------------------------------------------

int main(int argc, char **argv)
{
    (void)argc; (void)argv;

    lv_init();

    // SDL display
    lv_display_t *disp = lv_sdl_window_create(SIM_W, SIM_H);
    lv_sdl_window_set_title(disp, "HAT Panel simulator");

    // SDL pointer + keyboard
    (void)lv_sdl_mouse_create();
    (void)lv_sdl_keyboard_create();

    ui_init(THEME_DARK);
    sim_driver_init();

    fprintf(stderr,
            "sim ready - hotkeys: t=theme  a=ambient  l=layout  n=net  p=presence\n"
            "                     c=driver  k=calib  m=ctrl-mode  s=+standing\n"
            "                     f=factory state (setup guide)  w=wifi paired\n"
            "                     up/down=height  pgup/pgdn=2-finger swipe\n"
            "                     q/esc=quit\n");

    bool running = true;
    while (running) {
        // LVGL tick / timer
        lv_timer_handler();

        // Quit detection — peek for SDL_QUIT and Esc/Q
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) running = false;
            if (e.type == SDL_KEYDOWN) {
                SDL_Keycode k = e.key.keysym.sym;
                if (k == SDLK_ESCAPE || k == SDLK_q) running = false;
            }
        }
        poll_custom_keys();

        usleep(5000);  // ~5 ms tick
    }

    SDL_Quit();
    return 0;
}

// Headless screenshot tool — renders the UI into a memory framebuffer and
// dumps a fixed set of scenes as PPM files (sim/build.sh shots turns them
// into PNG). No SDL, no window: runs on a server and in CI.
//
//   headless <output dir>
//
// Time is virtual (tick advances 5 ms per loop), so animations and the fake
// driver's motion model are deterministic.

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "lvgl.h"

#include "ui/ui.h"
#include "ui/navigation.h"
#include "ui/state/ui_state.h"
#include "ui/state/ui_events.h"
#include "sim_driver.h"
#include "../../ui/screens/scr_settings.h"
#include "../../ui/components/cmp_numpad.h"
#include "../../ui/screens/scr_setup.h"
#include "../../ui/theme/theme.h"
#include "../../ui/state/ui_gestures.h"

#define W 480
#define H 320

static uint32_t    s_now;
static uint16_t    s_fb[W * H];
static const char *s_out_dir;

static uint32_t tick_cb(void) { return s_now; }

// Redraw accounting: how many pixels LVGL pushes to the panel, and in how
// many refreshes. On the real board every pushed pixel is two bytes over the
// 8-bit i80 bus, so this is the number that decides how fluid the UI feels.
static uint64_t s_perf_px;
static uint32_t s_perf_frames;

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    (void)px;
    s_perf_px += (uint64_t)lv_area_get_width(a) * lv_area_get_height(a);
    if (lv_display_flush_is_last(d)) s_perf_frames++;
    lv_display_flush_ready(d);
}

static void perf_begin(void) { s_perf_px = 0; s_perf_frames = 0; }

static void perf_report(const char *what)
{
    unsigned avg = s_perf_frames ? (unsigned)(s_perf_px / s_perf_frames) : 0;
    fprintf(stderr, "PERF  %-34s %3u refreshes, %6u px/refresh (%2u %% of the screen)\n",
            what, (unsigned)s_perf_frames, avg, avg * 100 / (W * H));
}

static void run(uint32_t ms)
{
    for (uint32_t t = 0; t < ms; t += 5) {
        s_now += 5;
        lv_timer_handler();
    }
}

static void save(const char *name)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.ppm", s_out_dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); return; }
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (int i = 0; i < W * H; i++) {
        uint16_t c = s_fb[i];
        uint8_t rgb[3] = {
            (uint8_t)(((c >> 11) & 0x1F) * 255 / 31),
            (uint8_t)(((c >> 5)  & 0x3F) * 255 / 63),
            (uint8_t)(( c        & 0x1F) * 255 / 31),
        };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
    fprintf(stderr, "saved %s\n", path);
}

// --- Scripted pointer -------------------------------------------------------

static lv_point_t s_pt;
static bool       s_down;

static void pointer_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    data->point = s_pt;
    data->state = s_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static void hold(int x, int y, uint32_t ms)
{
    s_pt.x = x; s_pt.y = y;
    s_down = true;
    run(ms);
    s_down = false;
    run(120);
}

static void tap(int x, int y) { hold(x, y, 100); }

// Hold at (x0, y0) long enough to lift, slide to (x1, y1), release.
static void drag(int x0, int y0, int x1, int y1)
{
    s_pt.x = x0; s_pt.y = y0;
    s_down = true;
    run(700);
    for (int i = 1; i <= 12; i++) {
        s_pt.x = x0 + (x1 - x0) * i / 12;
        s_pt.y = y0 + (y1 - y0) * i / 12;
        run(30);
    }
    run(100);
    s_down = false;
    run(200);
}

// Find a widget on the active screen (and the top layer) by label text or by
// class, so tests do not hard-code coordinates of new layouts.
static lv_obj_t *find_in(lv_obj_t *root, const char *txt, const lv_obj_class_t *cls)
{
    if (!root) return NULL;
    if (cls && lv_obj_check_type(root, cls)) return root;
    if (txt && lv_obj_check_type(root, &lv_label_class) &&
        strcmp(lv_label_get_text(root), txt) == 0 &&
        !lv_obj_has_flag(root, LV_OBJ_FLAG_HIDDEN)) return root;
    for (uint32_t i = 0; i < lv_obj_get_child_count(root); i++) {
        lv_obj_t *f = find_in(lv_obj_get_child(root, (int32_t)i), txt, cls);
        if (f) return f;
    }
    return NULL;
}

static lv_obj_t *find_text(const char *txt)
{
    return find_in(lv_screen_active(), txt, NULL);
}

// Tap the centre of the widget showing `txt`. False if it is not on screen.
static bool tap_text(const char *txt)
{
    lv_obj_t *o = find_text(txt);
    if (!o) { fprintf(stderr, "tap_text: \"%s\" not found\n", txt); return false; }
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    tap((a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2);
    return true;
}

#define CHECK(cond, what) \
    fprintf(stderr, "%s  %s\n", (cond) ? "PASS" : "FAIL", what), s_fail += !(cond)
static int s_fail;

// Top-bar action buttons (centres) and the app-bar back arrow.
#define BTN_LIGHT_X     338
#define BTN_ADD_X       392
#define BTN_SETTINGS_X  446
#define BTN_Y           32
#define BACK_X          30
#define BACK_Y          22

static void shot(const char *name, uint32_t settle_ms)
{
    run(settle_ms);
    save(name);
}

int main(int argc, char **argv)
{
    s_out_dir = argc > 1 ? argv[1] : ".";

    lv_init();
    lv_tick_set_cb(tick_cb);

    lv_display_t *disp = lv_display_create(W, H);
    lv_display_set_flush_cb(disp, flush_cb);
    lv_display_set_buffers(disp, s_fb, NULL, sizeof(s_fb),
                           LV_DISPLAY_RENDER_MODE_DIRECT);

    lv_indev_t *pointer = lv_indev_create();
    lv_indev_set_type(pointer, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(pointer, pointer_read);

    ui_init(THEME_DARK);
    sim_driver_init();
    const ui_state_t *st = ui_state_get();

    // --- Home, ring layout ------------------------------------------------
    shot("01-home-ring-dark", 600);
    ui_state_publish_theme_pref(UI_THEME_PREF_LIGHT);
    shot("02-home-ring-light", 400);

    // --- Home, tiles layout -----------------------------------------------
    ui_state_publish_home_layout(UI_HOME_LAYOUT_TILES);
    shot("03-home-tiles-light", 400);
    ui_state_publish_theme_pref(UI_THEME_PREF_DARK);
    shot("04-home-tiles-dark", 400);
    // CO2 bar: green -> warning -> danger
    ui_state_publish_env(true, 224, 1180);
    shot("04b-home-tiles-co2-warn-dark", 300);
    ui_state_publish_env(true, 224, 1650);
    shot("04c-home-tiles-co2-bad-dark", 300);
    ui_state_publish_theme_pref(UI_THEME_PREF_LIGHT);
    shot("04d-home-tiles-co2-bad-light", 400);
    ui_state_publish_theme_pref(UI_THEME_PREF_DARK);
    ui_state_publish_env(true, 224, 612);
    // Widest readout the desk can show, next to the tiles.
    ui_state_publish_height(1260);
    shot("04e-home-tiles-widest-dark", 300);
    ui_state_publish_height(780);
    ui_state_publish_home_layout(UI_HOME_LAYOUT_RING);
    run(400);

    // --- Light button: tap toggles, long press opens the Light screen -------
    CHECK(st->light_on, "light is on after seeding");
    tap(BTN_LIGHT_X, BTN_Y);
    CHECK(!st->light_on, "tap on bulb switches the light off");
    CHECK(nav_current() == NAV_SCREEN_HOME, "tap on bulb stays on Home");
    shot("05-home-light-off-dark", 200);
    tap(BTN_LIGHT_X, BTN_Y);
    CHECK(st->light_on, "second tap switches it back on");
    hold(BTN_LIGHT_X, BTN_Y, 700);
    CHECK(nav_current() == NAV_SCREEN_LIGHT, "long press on bulb opens Light");
    CHECK(st->light_on, "long press does not toggle the light");
    CHECK(!find_text("Presence"), "no mode buttons without a sensor in the driver");
    shot("06-light-dark", 600);
    tap(BACK_X, BACK_Y);
    run(600);
    CHECK(nav_current() == NAV_SCREEN_HOME, "back from Light returns Home");

    // --- Light types: two separate strips, none ------------------------------
    {
        // A driver with sensors would offer the modes.
        sim_driver_set_light_modes(0x07);
        hold(BTN_LIGHT_X, BTN_Y, 700); run(600);
        CHECK(find_text("Presence") && find_text("Circadian"),
              "mode buttons appear when the driver reports the modes");
        shot("06c-light-modes-dark", 300);
        tap(BACK_X, BACK_Y); run(600);
        sim_driver_set_light_modes(0x01);

        sim_driver_set_light_type(UI_LIGHT_TYPE_DUAL);
        run(200);
        CHECK(st->light_type == UI_LIGHT_TYPE_DUAL && !ui_state_light_any_on(),
              "changing the light type switches the light off");
        tap(BTN_LIGHT_X, BTN_Y);
        CHECK(st->light_on && st->light2_on, "two strips: the bulb switches both on");
        hold(BTN_LIGHT_X, BTN_Y, 700); run(600);
        CHECK(nav_current() == NAV_SCREEN_LIGHT, "two strips: long press opens Light");
        CHECK(find_text("Light 1") && find_text("Light 2"), "two rows, Light 1 and Light 2");
        CHECK(!find_text("Colour temperature"), "no colour temperature with two strips");
        ui_event_set_light_channel(1, true, 40); run(100);
        CHECK(st->light_on && st->light_brightness == 70 && st->light2_brightness == 40,
              "a strip's brightness leaves the other strip alone");
        shot("06b-light-dual-dark", 400);
        ui_state_publish_theme_pref(UI_THEME_PREF_LIGHT);
        shot("06b-light-dual-light", 400);
        ui_state_publish_theme_pref(UI_THEME_PREF_DARK);
        run(300);
        {
            // The switch of the second row only switches the second strip.
            lv_obj_t *l2 = find_text("Light 2");
            lv_obj_t *sw = l2 ? lv_obj_get_child(lv_obj_get_parent(l2), -1) : NULL;
            lv_area_t a = {0};
            if (sw) lv_obj_get_coords(sw, &a);
            tap((a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2);
            CHECK(st->light_on && !st->light2_on, "the row switch switches one strip");
        }
        tap(BACK_X, BACK_Y); run(600);
        tap(BTN_LIGHT_X, BTN_Y);
        CHECK(!st->light_on && !st->light2_on, "two strips: the bulb switches both off when one is on");

        // The type changes under the open screen: back Home.
        hold(BTN_LIGHT_X, BTN_Y, 700); run(600);
        sim_driver_set_light_type(UI_LIGHT_TYPE_NONE);
        run(700);
        CHECK(nav_current() == NAV_SCREEN_HOME, "light type changed under the Light screen: back Home");
        shot("05b-home-no-light-dark", 300);
        tap(BTN_LIGHT_X, BTN_Y); run(100);
        hold(BTN_LIGHT_X, BTN_Y, 700); run(600);
        CHECK(nav_current() == NAV_SCREEN_HOME && !ui_state_light_any_on(),
              "no light: the bulb is hidden and does nothing");
        tap(BTN_SETTINGS_X, BTN_Y); run(500);
        CHECK(nav_current() == NAV_SCREEN_SETTINGS, "no light: the cog stays where it was");
        scr_settings_show_root();
        tap(BACK_X, BACK_Y); run(600);
        CHECK(nav_current() == NAV_SCREEN_HOME, "back Home");
        sim_driver_set_light_type(UI_LIGHT_TYPE_CCT);
        ui_event_light_toggle(); run(200);       // back to the seeded state: on
        CHECK(st->light_type == UI_LIGHT_TYPE_CCT && st->light_on, "tunable white again, on");
    }

    // --- Preset ramp + STOP hit area ----------------------------------------
    ui_event_goto_preset(0);                 // Sit 780 -> Stand 1100
    run(300);                                // let the start-of-motion redraw settle
    perf_begin();
    run(1700);
    perf_report("home, desk moving (ring layout)");
    save("07-home-moving-dark");
    CHECK(st->motor == UI_MOTOR_MOVING_UP, "desk is ramping up");
    tap(28, 110);                            // 50 px above the red square
    CHECK(st->motor == UI_MOTOR_IDLE, "tap in the enlarged STOP area stops");
    ui_event_goto_preset(0);
    shot("08-home-standing-dark", 8000);

    // Same measurement with nothing happening: must be zero.
    perf_begin();
    run(1000);
    perf_report("home, idle");

    // --- Accent pairs --------------------------------------------------------
    ui_state_publish_accents(1 /* teal */, 3 /* pink */);
    shot("09-home-accent-teal-pink-dark", 300);
    ui_state_publish_theme_pref(UI_THEME_PREF_LIGHT);
    shot("10-home-accent-teal-pink-light", 400);
    ui_state_publish_accents(2 /* violet */, 5 /* amber */);
    shot("11-home-accent-violet-amber-light", 300);
    ui_state_publish_theme_pref(UI_THEME_PREF_DARK);
    shot("12-home-accent-violet-amber-dark", 400);
    ui_state_publish_accents(0, 4);
    run(300);

    // --- Settings: tiles -> category page -> back ---------------------------
    tap(BTN_SETTINGS_X, BTN_Y);
    shot("13-settings-tiles-dark", 600);
    CHECK(nav_current() == NAV_SCREEN_SETTINGS, "cog opens Settings");
    tap(85, 120);                            // Display tile
    shot("14-settings-display-dark", 300);
    tap(BACK_X, BACK_Y);
    run(300);
    ui_state_publish_theme_pref(UI_THEME_PREF_LIGHT);
    shot("15-settings-tiles-light", 400);
    ui_state_publish_theme_pref(UI_THEME_PREF_DARK);
    tap(BACK_X, BACK_Y);
    run(600);
    CHECK(nav_current() == NAV_SCREEN_HOME, "back from the tiles returns Home");

    // --- Today ---------------------------------------------------------------
    nav_goto(NAV_SCREEN_TODAY);
    shot("16-today-dark", 700);
    nav_goto(NAV_SCREEN_HOME);
    run(700);

    // --- Preset cards: alignment, with a name longer than the card --------
    {
        ui_preset_t p = st->presets[3];
        snprintf(p.label, sizeof(p.label), "Video meeting");
        ui_state_publish_preset(3, &p);
        shot("20-cards-left-dark", 300);
        ui_state_publish_card_align(UI_CARD_ALIGN_CENTER);
        shot("21-cards-center-dark", 300);
        ui_state_publish_card_align(UI_CARD_ALIGN_LEFT);
        snprintf(p.label, sizeof(p.label), "Meeting");
        ui_state_publish_preset(3, &p);
        run(300);
    }

    // --- Rename: generic name is replaced, custom name is edited ------------
    tap(BTN_ADD_X, BTN_Y);                   // new preset -> "P6", row scrolls to it
    run(800);
    CHECK(st->presets[5].valid, "+ created a preset in slot 6");
    // Holding still: the sheet opens by itself while the finger is down.
    s_pt.x = 400; s_pt.y = 243; s_down = true;
    shot("17c-preset-lifted-dark", 650);
    run(350);
    CHECK(find_text("Save current height") != NULL, "a still hold opens the sheet without release");
    s_down = false;
    run(200);
    CHECK(find_text("Save current height") != NULL, "the release does not close it");
    tap(240, 40);
    run(200);
    // Hold the new card (no edit mode): it lifts, released in place it
    // opens the action sheet.
    hold(400, 243, 700);
    CHECK(find_text("Save current height") != NULL, "hold + release opens the preset sheet");
    CHECK(st->motor == UI_MOTOR_IDLE, "a hold does not drive the desk");
    shot("17a-preset-sheet-dark", 200);
    tap(240, 40);                            // dimmed background
    run(200);
    CHECK(find_text("Save current height") == NULL, "tap outside closes the sheet");
    hold(400, 243, 700);
    tap_text("Rename and colour");
    shot("17-rename-generic-dark", 300);

    // Pick the teal swatch (3rd of 7), confirm with the keyboard's OK key.
    tap(240 - 3 * 50 + 2 * 50, 122);
    shot("18-rename-colour-picked-dark", 200);
    ui_state_publish_theme_pref(UI_THEME_PREF_LIGHT);
    shot("18b-rename-colour-picked-light", 400);
    ui_state_publish_theme_pref(UI_THEME_PREF_DARK);
    run(300);
    tap(441, 298);
    run(400);
    CHECK(st->preset_color[5] == 2, "swatch + OK stores the colour for slot 6");
    CHECK(strcmp(st->presets[5].label, "P6") == 0, "empty field keeps the generic name");
    shot("19-home-after-rename-dark", 300);
    ui_state_publish_theme_pref(UI_THEME_PREF_LIGHT);
    shot("19b-home-after-rename-light", 400);

    // --- Fresh desk: calibrate prompt, setup guide, badges -------------------
    ui_state_publish_theme_pref(UI_THEME_PREF_DARK);
    run(400);
    sim_driver_factory_reset();
    shot("30-home-not-calibrated-dark", 700);
    CHECK(nav_current() == NAV_SCREEN_HOME, "guide waits before it offers itself");
    run(1500);
    CHECK(nav_current() == NAV_SCREEN_SETUP, "guide opens by itself on a fresh desk");
    shot("31-setup-calibration-dark", 500);
    hold(408, 186, 11000);                   // hold "down" to the bottom stop
    CHECK(!st->calibrated, "one end is not enough");
    hold(408, 102, 14500);                   // hold "up" to the top stop
    run(300);
    CHECK(st->calibrated, "holding down, then up calibrates the desk");
    shot("32-setup-calibration-done-dark", 300);
    tap(404, 276);                           // Next
    shot("33-setup-network-dark", 400);
    CHECK(find_text("Choose network") != NULL, "network step offers Choose network");
    tap_text("Use phone");
    CHECK(st->pairing_active, "Use phone asks the platform for the access point");
    shot("34-setup-pairing-qr-dark", 400);
    sim_driver_wifi_joined();
    shot("35-setup-network-done-dark", 400);
    CHECK(!(st->setup_todo & UI_SETUP_NETWORK), "Wi-Fi up settles the network step");
    tap(404, 276);                           // Next
    shot("36-setup-limits-dark", 400);
    tap(76, 276);                            // Skip
    run(700);
    CHECK(nav_current() == NAV_SCREEN_HOME, "after the last step the guide returns Home");
    CHECK(st->setup_skipped & UI_SETUP_LIMITS, "Skip is remembered");
    shot("37-home-after-setup-dark", 300);
    run(2500);
    CHECK(nav_current() == NAV_SCREEN_HOME, "a skipped step is not offered again");
    tap(BTN_SETTINGS_X, BTN_Y);
    shot("38-settings-badge-dark", 600);

    // Calibration lost later (e.g. firmware update): offered once more.
    tap(BACK_X, BACK_Y);
    run(600);
    ui_state_publish_calibrated(false);
    run(2200);
    CHECK(nav_current() == NAV_SCREEN_SETUP, "lost calibration is offered again");
    tap(76, 276);                            // Skip
    run(700);
    shot("39-home-calibration-skipped-dark", 300);
    run(2500);
    CHECK(nav_current() == NAV_SCREEN_HOME, "skipped calibration stays skipped");


    // --- Review pass: settings pages, in-place controls, numpad ------------
    ui_state_publish_calibrated(true);
    nav_goto(NAV_SCREEN_HOME); run(600);
    tap(BTN_SETTINGS_X, BTN_Y); run(600);
    shot("40-settings-tiles-dark", 100);
    tap(85, 117);                            // Display
    shot("41-settings-display-dark", 300);
    tap(290, 134);                           // Primary accent: Violet (index 2)
    run(400);
    CHECK(st->accent_primary == 2, "primary accent swatch picks in place");
    {
        lv_obj_t *sl = find_in(lv_screen_active(), NULL, &lv_slider_class);
        CHECK(sl != NULL, "Display has a brightness slider");
        lv_obj_scroll_to_view_recursive(lv_obj_get_parent(find_text("Screen off")), LV_ANIM_OFF);
        run(200);
        shot("41b-settings-display-scrolled-dark", 100);
        lv_area_t a;
        lv_obj_get_coords(sl, &a);
        tap(a.x1 + (a.x2 - a.x1) / 4, (a.y1 + a.y2) / 2);
        run(200);
        CHECK(st->disp_brightness > 20 && st->disp_brightness < 45,
              "tapping the slider sets the brightness");
        lv_obj_t *row = lv_obj_get_parent(find_text("Screen off"));
        lv_obj_t *bm  = lv_obj_get_child(row, -1);
        lv_obj_get_coords(bm, &a);
        const int seg_y = (a.y1 + a.y2) / 2, seg_w = (a.x2 - a.x1) / 4;
        tap(a.x1 + seg_w * 1 + seg_w / 2, seg_y);          // "1 min"
        run(300);
        CHECK(st->disp_timeout_s == 60, "screen-off segment switches in place");
        shot("41c-settings-display-1min-dark", 100);
        lv_obj_get_coords(lv_obj_get_child(lv_obj_get_parent(find_text("Screen off")), -1), &a);
        tap(a.x1 + seg_w * 2 + seg_w / 2, (a.y1 + a.y2) / 2);   // back to "5 min"
        run(300);
    }
    tap(BACK_X, BACK_Y); run(300);
    tap(240, 117);                           // Controls
    run(300);
    tap(414, 74);                            // Control mode: Buttons
    shot("42-settings-controls-dark", 300);
    CHECK(st->control_mode == UI_CONTROL_BUTTONS, "control mode segment switches in place");
    tap(318, 74);                            // back to Shifter
    run(200);
    tap(BACK_X, BACK_Y); run(300);
    tap(85, 247);                            // Light
    shot("43-settings-light-dark", 300);
    CHECK(nav_current() == NAV_SCREEN_SETTINGS, "Light tile opens light settings, not the controls");
    CHECK(find_text("Tunable white strip") && find_text("Two separate strips") && find_text("None"),
          "light settings list the three light types");
    CHECK(find_text("Swap warm and cool") != NULL, "tunable white: swap warm / cool offered");
    tap_text("Fade on and off");             // Fade row toggles
    run(200);
    CHECK(!st->light_fade, "tapping the row toggles the switch");
    tap_text("Fade on and off"); run(200);
    tap_text("Two separate strips"); run(400);
    CHECK(st->light_type == UI_LIGHT_TYPE_DUAL, "picking a light type asks the driver for it");
    CHECK(find_text("Fade on and off") && !find_text("Swap warm and cool"),
          "two strips: fade stays, swap warm / cool is gone");
    shot("43b-settings-light-dual-dark", 300);
    tap_text("None"); run(400);
    CHECK(st->light_type == UI_LIGHT_TYPE_NONE, "light type none");
    CHECK(!find_text("Fade on and off") && !find_text("Slider at 0 %"),
          "no light: only the type selector is left");
    shot("43c-settings-light-none-dark", 300);
    tap_text("Tunable white strip"); run(400);
    CHECK(st->light_type == UI_LIGHT_TYPE_CCT, "back to tunable white");
    ui_event_light_toggle(); run(100);       // on again for the scenes that follow
    tap(BACK_X, BACK_Y); run(300);
    tap(395, 247);                           // System
    tap(378, 74);                            // Units: in
    shot("44-settings-system-in-dark", 300);
    CHECK(st->units == UI_UNITS_IN, "units segment switches in place");
    tap(BACK_X, BACK_Y); run(300);
    tap(395, 117);                           // Desk
    shot("45-settings-desk-in-dark", 300);
    tap(240, 194);                           // Real height > Measure
    run(400);
    CHECK(nav_current() == NAV_SCREEN_REAL_HEIGHT, "Measure opens the real height screen");
    tap_text("Enter measured height");
    run(300);
    CHECK(cmp_numpad_is_open(), "Real height opens the numpad");
    tap(270, 82); tap(434, 215); tap(270, 282); tap(352, 82);   // 1 9 . 2
    shot("46-numpad-in-typed-dark", 200);
    tap(434, 282); tap(434, 282); tap(434, 282); tap(434, 282); // clear
    tap(270, 82); tap(352, 282);             // "10" in = below 11.8 in
    tap(116, 282);                           // Set
    shot("47-numpad-out-of-range-dark", 300);
    CHECK(cmp_numpad_is_open(), "out-of-range value is refused, numpad stays open");
    tap(434, 282); tap(434, 282);
    tap(352, 82); tap(434, 215); tap(270, 282); tap(352, 149);  // 2 9 . 5
    tap(116, 282);
    run(400);
    CHECK(!cmp_numpad_is_open(), "valid value closes the numpad");
    ui_state_publish_theme_pref(UI_THEME_PREF_LIGHT);
    run(300);
    tap_text("Enter");                       // whichever step it is on
    run(300);
    tap(352, 82); tap(434, 215);
    shot("48-numpad-light", 300);
    tap(BACK_X, BACK_Y); run(300);
    ui_state_publish_theme_pref(UI_THEME_PREF_DARK);
    ui_state_publish_units(UI_UNITS_MM);
    run(300);

    nav_goto(NAV_SCREEN_SOFT_LIMITS);
    shot("50-soft-limits-dark", 700);
    {
        // Soft limits: cards, -/+ with hold acceleration, Use current,
        // Save only with a change, leave-confirm.
        ui_event_stop();
        ui_state_publish_height(900);
        run(200);
        const uint16_t max0 = st->soft_max_mm, min0 = st->soft_min_mm;
        tap(398, 288);                       // Save without a change
        run(100);
        CHECK(st->soft_max_mm == max0 && st->soft_min_mm == min0, "Save is inactive without a change");
        tap(122, 168);                       // Upper -
        run(100);
        hold(122, 168, 2500);                // held: accelerates
        run(100);
        shot("50a-soft-limits-edited-dark", 200);
        tap(165 + 206, 221);                 // Lower: Use current (900)
        run(100);
        tap(BACK_X, BACK_Y);
        run(200);
        CHECK(find_text("Discard changes?") != NULL, "leaving with changes asks first");
        shot("50b-soft-limits-discard-dark", 200);
        tap_text("Keep editing");
        run(200);
        CHECK(nav_current() == NAV_SCREEN_SOFT_LIMITS && find_text("Discard changes?") == NULL,
              "Keep editing stays on the screen");
        tap(398, 288);                       // Save
        run(300);
        CHECK(st->soft_min_mm == 900, "Use current sets the lower limit");
        CHECK(st->soft_max_mm < max0 - 60, "holding - accelerates");
        tap(165, 112);                       // Upper value -> numpad
        run(300);
        shot("50c-soft-limits-numpad-dark", 300);
        cmp_numpad_dismiss();
        run(200);
        tap(BACK_X, BACK_Y);                 // no changes: leaves directly
        run(500);
        CHECK(nav_current() != NAV_SCREEN_SOFT_LIMITS, "back without changes leaves");
        ui_state_publish_limits(620, 1270);
    }
    {
        // Real height: point 1, move < 200 mm keeps step 2 locked, a refused
        // value shows the red hint, point 2 -> "Scale corrected" -> Settings.
        ui_event_stop();
        ui_state_publish_height(720);
        nav_goto(NAV_SCREEN_REAL_HEIGHT);
        shot("53-real-height-1-dark", 500);
        CHECK(find_text("1 / 2") != NULL, "real height starts at 1 / 2");
        tap_text("Enter measured height");
        run(300);
        tap(270, 215); tap(270, 82); tap(352, 215);  // 7 1 8
        tap(116, 282);                               // Set
        run(300);
        CHECK(find_text("2 / 2") != NULL && st->height_mm == 718, "point 1 accepted -> step 2");
        lv_obj_t *second = find_text("Enter second height");
        CHECK(second && lv_obj_has_state(lv_obj_get_parent(second), LV_STATE_DISABLED),
              "second point waits for the desk to move");
        ui_state_publish_height(818);
        run(100);
        CHECK(lv_obj_has_state(lv_obj_get_parent(find_text("Enter second height")), LV_STATE_DISABLED),
              "100 mm is not enough");
        ui_state_publish_height(1058);
        run(100);
        CHECK(!lv_obj_has_state(lv_obj_get_parent(find_text("Enter second height")), LV_STATE_DISABLED),
              "after 200 mm the second point opens");
        shot("54-real-height-2-dark", 200);
        tap_text("Enter second height");
        run(300);
        tap(270, 82); tap(352, 149); tap(352, 282); tap(352, 282);  // 1 5 0 0
        tap(116, 282);
        run(2800);
        CHECK(find_text("Not accepted - check the value") != NULL,
              "a refused point shows why");
        shot("55-real-height-refused-dark", 200);
        tap_text("Enter second height");
        run(300);
        tap(270, 82); tap(352, 282); tap(434, 149); tap(352, 282);  // 1 0 6 0
        tap(116, 282);
        run(300);
        CHECK(find_text("Scale corrected") != NULL, "second point corrects the scale");
        shot("56-real-height-done-dark", 200);
        run(1800);
        CHECK(nav_current() == NAV_SCREEN_SETTINGS, "done returns to Settings");
    }
    {
        // --- Gestures: ladder pick (pure), lift-style ladder swipes, screen.
        const uint16_t LH[UI_PRESET_COUNT] = { 1100, 780, 1200, 950, 700 };
        const bool     LV[UI_PRESET_COUNT] = { 1, 1, 1, 1, 1 };
        const uint8_t  M = (1u << 0) | (1u << 1) | (1u << 3);   // Stand, Sit, Meeting
        CHECK(ui_ladder_pick(LH, LV, M, 900, true) == 3,   "ladder up from 900 -> Meeting");
        CHECK(ui_ladder_pick(LH, LV, M, 945, true) == 0,   "standing on a rung (+-10) skips it");
        CHECK(ui_ladder_pick(LH, LV, M, 1100, true) == -1, "top of the ladder: nothing above");
        CHECK(ui_ladder_pick(LH, LV, M, 900, false) == 1,  "ladder down from 900 -> Sit");
        CHECK(ui_ladder_pick(LH, LV, M, 785, false) == -1, "on the bottom rung: nothing below");
        CHECK(ui_ladder_pick(LH, LV, 0, 900, true) == -1,  "empty ladder never moves");

        uint8_t acts[UI_GESTURE_MAX] = { UI_GACT_PRESET | 0, UI_GACT_PRESET | 1 };
        ui_state_publish_gestures(UI_GESTURE_MODE_LADDER, M, acts);
        nav_goto(NAV_SCREEN_HOME); run(600);
        ui_event_stop();
        ui_state_publish_height(900);
        run(100);
        ui_gesture_fire(UI_GESTURE_2F_UP);           // -> Meeting 950
        run(60);
        CHECK(st->motor != UI_MOTOR_IDLE, "ladder swipe drives the desk");
        ui_gesture_fire(UI_GESTURE_2F_UP);           // while moving: one more rung
        for (int i = 0; i < 200 && st->motor != UI_MOTOR_IDLE; i++) run(50);
        CHECK(st->height_mm == 1100, "second swipe during travel goes one rung further");
        ui_gesture_fire(UI_GESTURE_2F_UP);
        run(100);
        CHECK(st->motor == UI_MOTOR_IDLE && strcmp(st->notice, "Top of the ladder") == 0,
              "top of the ladder: no move, short notice");
        CHECK(find_text("Top of the ladder") != NULL, "notice shows on Home");
        shot("57-home-ladder-notice-dark", 100);
        run(2500);
        CHECK(find_text("Top of the ladder") == NULL, "notice goes away");

        nav_goto(NAV_SCREEN_GESTURES);
        shot("58-gestures-ladder-dark", 600);
        lv_obj_t *walk = find_text("Walk");
        CHECK(walk != NULL, "Walk is offered off the ladder");
        if (walk) {
            lv_area_t a;
            lv_obj_get_coords(lv_obj_get_parent(walk), &a);
            drag((a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2, 140, 160);
        }
        run(300);
        CHECK(st->ladder_mask & (1u << 2), "dragging Walk onto the ladder adds it");
        shot("59-gestures-ladder-walk-dark", 200);

        tap_text("Fixed");
        run(300);
        CHECK(st->gesture_mode == UI_GESTURE_MODE_FIXED, "segment switches to Fixed");
        shot("60g-gestures-fixed-dark", 200);
        tap_text("2 fingers up");
        run(300);
        shot("61g-gestures-sheet-dark", 200);
        tap_text("Light on / off");
        run(300);
        CHECK(st->gesture_action[UI_GESTURE_2F_UP] == UI_GACT_LIGHT_TOGGLE, "sheet sets the action");
        lv_obj_t *meet = find_text("Meeting");
        if (meet) {
            lv_area_t a;
            lv_obj_scroll_to_view(lv_obj_get_parent(meet), LV_ANIM_OFF);
            run(100);
            lv_obj_get_coords(lv_obj_get_parent(meet), &a);
            drag((a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2, 360, 44 + 60 + 30);
        }
        run(300);
        CHECK(st->gesture_action[UI_GESTURE_2F_DOWN] == (UI_GACT_PRESET | 3),
              "a preset dropped on a gesture binds it");
        shot("62g-gestures-fixed-bound-dark", 200);
        const bool light0 = st->light_on;
        ui_gesture_fire(UI_GESTURE_2F_UP);
        run(200);
        CHECK(st->light_on != light0, "Fixed: gesture runs its own action");
        ui_gesture_fire(UI_GESTURE_2F_UP);           // light back
        run(200);
        ui_state_publish_gestures(UI_GESTURE_MODE_LADDER, (1u << 0) | (1u << 1), acts);
        ui_event_stop();
        run(200);
    }
    {
        // New screens in the light theme (contrast check by eye).
        ui_state_publish_theme_pref(UI_THEME_PREF_LIGHT);
        nav_goto(NAV_SCREEN_SETTINGS); run(500);
        nav_goto(NAV_SCREEN_GESTURES);
        shot("63-gestures-light", 600);
        nav_goto(NAV_SCREEN_SETTINGS); run(500);
        nav_goto(NAV_SCREEN_SOFT_LIMITS);
        shot("64-soft-limits-light", 600);
        nav_goto(NAV_SCREEN_SETTINGS); run(500);
        nav_goto(NAV_SCREEN_REAL_HEIGHT);
        shot("65-real-height-light", 600);
        ui_state_publish_theme_pref(UI_THEME_PREF_DARK);
        nav_goto(NAV_SCREEN_SETTINGS); run(500);
    }
    nav_goto(NAV_SCREEN_HOME); run(700);
    {
        // Sheet actions on the first card (Sit 780). Let any motion finish
        // first: the fake driver keeps publishing its own height meanwhile.
        ui_event_stop();
        run(100);
        ui_state_publish_height(812);
        run(200);
        hold(92, 251, 700);
        shot("51-preset-sheet-dark", 300);
        tap_text("Save current height");
        run(300);
        CHECK(st->presets[st->preset_order[0]].height_mm == 812,
              "Save current height stores the desk height");
        hold(92, 251, 700);
        tap_text("Delete");
        run(200);
        CHECK(find_text("Delete preset \"Sit\"?") != NULL, "Delete asks first");
        tap(240, 20);                        // background = cancel
        run(300);
        CHECK(st->presets[st->preset_order[0]].valid, "cancelled delete keeps the preset");
        hold(92, 251, 700);
        tap_text("Rename and colour");
        shot("52-rename-cursor-dark", 700);
    }

    // --- No flash of "Not calibrated" while the driver is not synced (s. 9) --
    nav_goto(NAV_SCREEN_HOME); run(700);
    ui_state_publish_connected(false);       // link lost: synced goes false
    ui_state_publish_calibrated(false);      // stale / unknown data meanwhile
    run(300);
    CHECK(!find_text("Calibrate") && !find_text("NOT CALIBRATED"),
          "unsynced: no calibration prompt");
    CHECK(!find_text("Reconnecting"), "unsynced: quiet for the first 500 ms");
    run(700);
    CHECK(find_text("Reconnecting") != NULL, "unsynced: Reconnecting after 500 ms");
    shot("80-home-reconnecting-dark", 100);
    run(4500);
    CHECK(find_text(LV_SYMBOL_WARNING " Check the desk cable") != NULL,
          "unsynced: cable hint after 5 s");
    shot("81-home-check-cable-dark", 100);
    ui_state_publish_connected(true);
    ui_state_publish_driver_synced(true);    // snapshot says: not calibrated
    run(400);
    CHECK(find_text("Calibrate") != NULL, "synced + not calibrated: prompt appears");
    ui_state_publish_calibrated(true);
    run(400);

    // --- Wi-Fi from the display ---------------------
    nav_goto(NAV_SCREEN_SETTINGS); run(700); // drops the rename dialog with Home
    tap_text("Network");
    shot("60-settings-network-dark", 300);
    CHECK(find_text("Home-5G") != NULL, "Network page shows the joined network");
    tap_text("Wi-Fi");
    run(400);
    CHECK(nav_current() == NAV_SCREEN_WIFI, "Wi-Fi row opens the network list");
    CHECK(st->wifi_scan == UI_WIFI_SCAN_BUSY, "opening the list starts a scan");
    shot("61-wifi-scanning-dark", 200);
    run(1500);
    CHECK(st->wifi_scan == UI_WIFI_SCAN_DONE && st->wifi_ap_count == 6, "scan result arrives");
    shot("62-wifi-list-dark", 300);
    ui_state_publish_theme_pref(UI_THEME_PREF_LIGHT);
    shot("62b-wifi-list-light", 400);
    ui_state_publish_theme_pref(UI_THEME_PREF_DARK);
    run(300);
    tap_text("Corp-8021X");
    run(300);
    CHECK(find_text("Corp-8021X") && !find_in(lv_screen_active(), NULL, &lv_textarea_class),
          "enterprise network is not selectable");
    tap_text("Office");
    run(400);
    lv_obj_t *ta = find_in(lv_screen_active(), NULL, &lv_textarea_class);
    CHECK(ta != NULL, "secured network asks for the password");
    shot("63-wifi-password-empty-dark", 200);
    lv_textarea_set_text(ta, "wrongpass");
    tap_text(THEME_SYMBOL_EYE);              // show
    shot("64-wifi-password-shown-dark", 300);
    tap_text("Connect");
    run(200);
    CHECK(st->wifi_join == UI_WIFI_JOIN_CONNECTING, "Connect starts the join");
    CHECK(!find_in(lv_screen_active(), NULL, &lv_textarea_class), "password field is gone");
    shot("65-wifi-connecting-dark", 300);
    run(1600);
    CHECK(st->wifi_join == UI_WIFI_JOIN_FAILED && st->wifi_join_fail == UI_WIFI_FAIL_PASSWORD,
          "wrong password is reported");
    shot("66-wifi-wrong-password-dark", 300);
    tap_text("Try again");
    run(400);
    ta = find_in(lv_screen_active(), NULL, &lv_textarea_class);
    CHECK(ta && strlen(lv_textarea_get_text(ta)) == 0, "Try again opens an empty field");
    CHECK(find_text("Wrong password") != NULL, "the reason stays on the hint line");
    shot("67-wifi-password-retry-dark", 200);
    lv_textarea_set_text(ta, "short");
    tap_text("Connect");
    CHECK(st->wifi_join == UI_WIFI_JOIN_FAILED, "a too-short password is not sent");
    lv_textarea_set_text(ta, "correct horse");
    tap_text("Connect");
    run(1700);
    CHECK(st->wifi_join == UI_WIFI_JOIN_OK && strcmp(st->wifi_ssid, "Office") == 0,
          "right password joins the network");
    shot("68-wifi-connected-dark", 100);
    run(1800);
    CHECK(nav_current() == NAV_SCREEN_SETTINGS, "after joining it returns to Settings");
    shot("69-settings-network-office-dark", 300);

    // --- Device identity on the Network page (name / address / IP) ---------
    CHECK(find_text("192.168.1.42") != NULL, "Network page shows the IP address");
    CHECK(find_text("hat-3fa2c1.local") != NULL, "Network page shows the mDNS address");
    CHECK(find_text("hat-3fa2c1") != NULL, "an unnamed desk shows its id as the name");
    shot("wifi-info-dark", 100);
    ui_state_publish_theme_pref(UI_THEME_PREF_LIGHT);
    shot("wifi-info-light", 400);
    ui_state_publish_theme_pref(UI_THEME_PREF_DARK);
    run(300);
    tap_text("hat-3fa2c1");
    run(300);
    lv_obj_t *name_ta = find_in(lv_screen_active(), NULL, &lv_textarea_class);
    CHECK(name_ta != NULL && find_text("Device name") != NULL, "Name row opens the keyboard");
    CHECK(find_text("Empty = hat-3fa2c1") != NULL, "dialog says what an empty name means");
    shot("wifi-name-empty-dark", 200);
    if (name_ta) lv_textarea_set_text(name_ta, "  Standing desk ");
    shot("wifi-name-typed-dark", 200);
    ui_state_publish_theme_pref(UI_THEME_PREF_LIGHT);
    shot("wifi-name-typed-light", 400);
    ui_state_publish_theme_pref(UI_THEME_PREF_DARK);
    run(300);
    tap(441, 298);                           // keyboard OK
    run(400);
    CHECK(strcmp(st->dev_name, "Standing desk") == 0, "OK sends the trimmed name");
    CHECK(!find_in(lv_screen_active(), NULL, &lv_textarea_class), "OK closes the dialog");
    CHECK(find_text("Standing desk") != NULL, "renamed desk shows the echoed name");
    shot("wifi-info-renamed-dark", 200);
    // Longest name: the row must not run into its label.
    tap_text("Standing desk");
    run(300);
    name_ta = find_in(lv_screen_active(), NULL, &lv_textarea_class);
    if (name_ta) lv_textarea_set_text(name_ta, "Patrik's standing desk, office 2");
    tap(441, 298);
    run(400);
    CHECK(strlen(st->dev_name) == 32, "a 32-character name is accepted");
    shot("wifi-info-long-name-dark", 200);
    {
        lv_obj_t *lbl = find_text("Name");
        lv_obj_t *val = find_text("Patrik's standing desk, office 2");
        lv_area_t a, b;
        if (lbl && val) { lv_obj_get_coords(lbl, &a); lv_obj_get_coords(val, &b); }
        CHECK(lbl && val && a.x2 < b.x1 && b.x2 <= W, "long name stays clear of its label");
    }
    // Empty = back to the id.
    tap_text("Patrik's standing desk, office 2");
    run(300);
    name_ta = find_in(lv_screen_active(), NULL, &lv_textarea_class);
    if (name_ta) lv_textarea_set_text(name_ta, "");
    tap(441, 298);
    run(400);
    CHECK(st->dev_name[0] == '\0' && find_text("hat-3fa2c1") != NULL,
          "an empty name resets the desk to its id");
    // Cancel keeps the name.
    tap_text("hat-3fa2c1");
    run(300);
    name_ta = find_in(lv_screen_active(), NULL, &lv_textarea_class);
    if (name_ta) lv_textarea_set_text(name_ta, "Nope");
    tap(39, 298);                            // keyboard close key
    run(400);
    CHECK(st->dev_name[0] == '\0' && !find_in(lv_screen_active(), NULL, &lv_textarea_class),
          "closing the keyboard keeps the name");

    // From the guide: Choose network -> list -> back returns to the guide.
    sim_driver_factory_reset();
    ui_state_publish_calibrated(true);
    scr_setup_begin_step(UI_SETUP_NETWORK);
    nav_goto(NAV_SCREEN_SETUP); run(600);
    tap_text("Choose network");
    run(1700);
    CHECK(nav_current() == NAV_SCREEN_WIFI, "guide hands over to the network list");
    CHECK(find_text("Use phone") != NULL, "list offers the phone path when offline");
    shot("70-wifi-list-from-guide-dark", 100);
    tap_text("Cafe guest");                  // open network: joins at once
    run(1700);
    CHECK(st->net_wifi == UI_LINK_UP, "open network joins without a password");
    run(1800);
    CHECK(nav_current() == NAV_SCREEN_SETUP, "after joining it returns to the guide");
    shot("71-setup-network-joined-dark", 300);

    fprintf(stderr, "%s\n", s_fail ? "CHECKS FAILED" : "all checks passed");
    return s_fail ? 1 : 0;
}

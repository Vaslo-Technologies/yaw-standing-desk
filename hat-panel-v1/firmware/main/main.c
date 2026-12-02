// YAW HAT panel firmware.
//
// Boot path:
//   1. Bring up ILI9488 + LVGL + touch chip (neutral chip flags — software
//      transform comes later).
//   2. Load the touch calibration from NVS; a fresh chip runs the
//      four-corner calibration screen first.
//   3. Load the panel-local settings, start the home UI via ui_init() and
//      bring up the HAT Bus link to the driver.
//
// The panel has no radio. Network state, clock, pairing and firmware
// updates all come from the driver over HAT Bus (see hatbus_link.c,
// panel_ota.c).

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_lvgl_port.h"
#include "lvgl.h"

#include "bsp/pins.h"
#include "bsp/lcd_panel_ili9488.h"
#include "bsp/touch_init.h"

#include "touch_calib.h"
#include "scr_calib.h"

#include "ui/ui.h"
#include "ui/state/ui_state.h"
#include "ui/state/ui_events.h"
#include "ui/state/ui_gestures.h"

#include "display_power.h"
#include "hatbus_link.h"
#include "panel_log.h"
#include "panel_ota.h"
#include "panel_prefs.h"
#include "standing.h"

// Driver source: 0 = real YAW driver over HAT Bus UART (integration
// build), 1 = the on-panel fake motion model (UI demo without a driver).
#define USE_DRIVER_SIM 0

static const char *TAG = "panel";

static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_panel_handle_t    s_panel;
static esp_lcd_touch_handle_t    s_tp;

// Live touch transform. Starts as identity (== chip raw passes through),
// gets replaced once the calibration screen completes.
static touch_calib_t s_calib = { 0 };

// Set by calib_done; polled by app_main while it waits for the user to
// finish the four-tap calibration.
static volatile bool s_calib_complete = false;

// ---------------------------------------------------------------------------
// LCD + touch bringup (1:1 from LCD_test_35)
// ---------------------------------------------------------------------------

static void init_lcd(void)
{
    if (LCD_PIN_RD >= 0) {
        gpio_config_t rd = {
            .mode = GPIO_MODE_OUTPUT,
            .pin_bit_mask = 1ULL << LCD_PIN_RD,
        };
        ESP_ERROR_CHECK(gpio_config(&rd));
        gpio_set_level(LCD_PIN_RD, 1);
    }

    ESP_LOGI(TAG, "i80 bus init");
    esp_lcd_i80_bus_handle_t i80 = NULL;
    esp_lcd_i80_bus_config_t bus_cfg = {
        .dc_gpio_num  = LCD_PIN_DC,
        .wr_gpio_num  = LCD_PIN_WR,
        .clk_src      = LCD_CLK_SRC_DEFAULT,
        .data_gpio_nums = {
            LCD_PIN_D0, LCD_PIN_D1, LCD_PIN_D2, LCD_PIN_D3,
            LCD_PIN_D4, LCD_PIN_D5, LCD_PIN_D6, LCD_PIN_D7,
        },
        .bus_width        = 8,
        .max_transfer_bytes = LCD_H_RES * 80 * sizeof(uint16_t),
        .psram_trans_align  = 64,
        .sram_trans_align   = 4,
    };
    ESP_ERROR_CHECK(esp_lcd_new_i80_bus(&bus_cfg, &i80));

    esp_lcd_panel_io_i80_config_t io_cfg = {
        .cs_gpio_num = LCD_PIN_CS,
        .pclk_hz     = LCD_PCLK_HZ,
        .trans_queue_depth = 10,
        .dc_levels = {
            .dc_idle_level = 0,
            .dc_cmd_level  = 0,
            .dc_dummy_level = 0,
            .dc_data_level = 1,
        },
        .lcd_cmd_bits  = 8,
        .lcd_param_bits = 8,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i80(i80, &io_cfg, &s_io));

    ili9488_vendor_config_t vendor = {
        .reset_gpio_num = LCD_PIN_RST,
        .invert_color = LCD_INVERT_COLOR,
        .flags = {
            .mirror_x = LCD_MIRROR_X,
            .mirror_y = LCD_MIRROR_Y,
            .swap_xy  = LCD_SWAP_XY,
        },
        .bits_per_pixel = 16,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_ili9488(s_io, &vendor, &s_panel));

    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_panel, true));
    ESP_LOGI(TAG, "panel up");
}

// ---------------------------------------------------------------------------
// Touch read with software transform + raw-press dispatch to scr_calib +
// 2-finger swipe gesture detection.
// ---------------------------------------------------------------------------

// FT5x06/FT6236 family caps at 2 simultaneous points, but the API accepts
// up to 5 (GT911 etc) so size the local arrays generously.
#define GESTURE_MAX_FINGERS    5
#define GESTURE_MIN_FINGERS    2
#define GESTURE_MIN_DELTA_PX   60     // LVGL pixels in the Y axis
#define GESTURE_MIN_MS         60     // too fast = touch noise
#define GESTURE_MAX_MS         1500   // too slow = scroll attempt, not a swipe

static struct {
    bool     tracking;
    int      start_avg_y;
    int      last_avg_y;
    uint8_t  peak_fingers;
    uint32_t start_ms;
} s_gesture;

// Deferred: the gesture's action runs on the next LVGL tick, AFTER the
// current indev poll has finished delivering the implicit RELEASED that ends
// any in-flight shifter drag / arrow press. Run in-line, refresh_motor would
// observe stale `s_drag.active = true` from the press that immediately
// preceded the swipe and hide the STOP button when it should be shown.
// What the gesture does (ladder step, preset, light) is decided in
// ui/state/ui_gestures.c, shared with the simulator.
static void gesture_fire_async(void *user)
{
    ui_gesture_fire((ui_gesture_t)(uintptr_t)user);
}

static void gesture_emit_swipe(int dy_lvgl, uint32_t dt_ms)
{
    if (dt_ms < GESTURE_MIN_MS || dt_ms > GESTURE_MAX_MS) return;
    if (abs(dy_lvgl) < GESTURE_MIN_DELTA_PX) return;
    bool up = (dy_lvgl < 0);   // LVGL Y shrinks toward the top of the screen
    // 3+ fingers is its own gesture; the FT6236 reports at most 2, so this
    // only fires on controllers that track more (gestures_supported says so).
    const bool three = s_gesture.peak_fingers >= 3;
    const ui_gesture_t g = three ? (up ? UI_GESTURE_3F_UP : UI_GESTURE_3F_DOWN)
                                 : (up ? UI_GESTURE_2F_UP : UI_GESTURE_2F_DOWN);
    // Runs inside the indev read, i.e. on the LVGL task: a swipe on a dark
    // screen does its action as usual and lights the display up.
    display_power_wake();
    ESP_LOGI(TAG, "swipe %s (dy=%d, dt=%ums, fingers=%u) -> %s, action 0x%02x",
             up ? "UP" : "DOWN", dy_lvgl, (unsigned)dt_ms,
             (unsigned)s_gesture.peak_fingers, ui_gesture_name(g),
             (unsigned)ui_gesture_action(g));
    lv_async_call(gesture_fire_async, (void *)(uintptr_t)g);
}

// Update the gesture tracker with the latest multi-touch frame. Inputs
// are RAW chip coords; we apply touch_calib_apply per finger before
// averaging Y so the swipe direction stays sane regardless of the
// panel's mounting orientation.
static void gesture_step(const uint16_t xs[], const uint16_t ys[], uint8_t cnt)
{
    uint32_t now = lv_tick_get();
    if (cnt >= GESTURE_MIN_FINGERS) {
        int sum_y = 0;
        for (uint8_t i = 0; i < cnt; i++) {
            uint16_t lx = xs[i], ly = ys[i];
            touch_calib_apply(&lx, &ly, &s_calib, LCD_H_RES, LCD_V_RES);
            sum_y += (int)ly;
        }
        int avg_y = sum_y / cnt;
        if (!s_gesture.tracking) {
            s_gesture.tracking      = true;
            s_gesture.start_avg_y   = avg_y;
            s_gesture.last_avg_y    = avg_y;
            s_gesture.peak_fingers  = cnt;
            s_gesture.start_ms      = now;
        } else {
            s_gesture.last_avg_y = avg_y;
            if (cnt > s_gesture.peak_fingers) s_gesture.peak_fingers = cnt;
        }
    } else {
        if (s_gesture.tracking) {
            int dy = s_gesture.last_avg_y - s_gesture.start_avg_y;
            uint32_t dt = now - s_gesture.start_ms;
            gesture_emit_swipe(dy, dt);
            s_gesture.tracking = false;
        }
    }
}

static void custom_touch_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    if (!s_tp) {
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }

    uint16_t xs[GESTURE_MAX_FINGERS] = {0};
    uint16_t ys[GESTURE_MAX_FINGERS] = {0};
    uint8_t cnt = 0;
    esp_lcd_touch_read_data(s_tp);
    bool pressed = esp_lcd_touch_get_coordinates(s_tp, xs, ys, NULL, &cnt,
                                                  GESTURE_MAX_FINGERS);

    gesture_step(xs, ys, cnt);

    static bool s_was_pressed = false;
    // Mask LVGL while >= 2 fingers are down so a 2-finger swipe doesn't
    // also drive a horizontal scroll / drag-reorder on whatever the
    // first finger happens to be on top of.
    bool now_pressed = pressed && cnt > 0 && cnt < GESTURE_MIN_FINGERS;
    // A touch on a dark screen only switches the backlight on; LVGL does
    // not see it until every finger has lifted.
    if (display_power_filter_touch(pressed ? cnt : 0)) now_pressed = false;

    if (now_pressed) {
        uint16_t lx = xs[0], ly = ys[0];
        touch_calib_apply(&lx, &ly, &s_calib, LCD_H_RES, LCD_V_RES);

        if (!s_was_pressed) {
            ESP_LOGI(TAG, "press raw=(%u, %u) -> lvgl=(%u, %u)",
                     (unsigned)xs[0], (unsigned)ys[0], (unsigned)lx, (unsigned)ly);
            scr_calib_feed_raw_press(xs[0], ys[0]);
        }
        data->point.x = lx;
        data->point.y = ly;
        data->state = LV_INDEV_STATE_PRESSED;
    } else {
        data->state = LV_INDEV_STATE_RELEASED;
    }
    s_was_pressed = now_pressed;
}

#if !USE_DRIVER_SIM
// ---------------------------------------------------------------------------
// Real driver over HAT Bus. Transport lives in hatbus_link.c; this handler
// keeps the panel-local events (touch recalibration) and forwards the rest.
// ---------------------------------------------------------------------------

static void real_event_handler(const ui_event_t *evt, void *user)
{
    (void)user;
    switch (evt->id) {
        case UI_EVENT_START_CALIBRATION:
            // Touch recalibration is a panel affair — clear the stored
            // transform and reboot into the four-corner screen.
            touch_calib_clear();
            ESP_LOGI(TAG, "recalibration requested - restarting");
            esp_restart();
            break;
        case UI_EVENT_THEME_CHANGED:
            break;                        // panel-local, nothing to send
        default:
            hatbus_link_send_event(evt);  // everything else goes on the wire
            break;
    }
}
#endif // !USE_DRIVER_SIM

#if USE_DRIVER_SIM
// ---------------------------------------------------------------------------
// Fake driver motion model (port of sim/sim_driver.c).
// ---------------------------------------------------------------------------

typedef enum {
    SIM_MOTION_IDLE = 0,
    SIM_MOTION_DRIFTING_UP,
    SIM_MOTION_DRIFTING_DOWN,
    SIM_MOTION_RAMPING,
} sim_motion_t;

#define SIM_MOTION_TICK_MS    40
#define SIM_MOTION_STEP_MM    2

static sim_motion_t s_motion = SIM_MOTION_IDLE;
static uint16_t     s_motion_target = 0;
// True while the user is inside the Soft Limits screen. Used purely
// to detect "stuck at soft limit" so we can prompt the user for the
// bypass; motion clamping is still done with soft limits until the
// bypass is actually granted.
static bool         s_limits_config_mode = false;
// Per-direction bypass permissions. The user has to acknowledge the
// warning separately for upper and lower limits — granting "drive past
// max" doesn't also unlock "drive past min". Both reset on every
// LIMITS_CONFIG_ENTER/EXIT.
static bool         s_bypass_up_permitted   = false;
static bool         s_bypass_down_permitted = false;

static void motion_set_idle(void)
{
    s_motion = SIM_MOTION_IDLE;
    ui_state_publish_motor(UI_MOTOR_IDLE);
}

// One iteration of the motion model. Run from driver_sim_task on CPU 0,
// holding lvgl_port_lock so the state publish + observer chain (which
// touches LVGL widgets) doesn't race the renderer on CPU 1.
static void motion_step(void)
{
    if (s_motion == SIM_MOTION_IDLE) return;

    const ui_state_t *s = ui_state_get();
    uint16_t h  = s->height_mm;

    // Target is direction-dependent: while drifting up only the upper
    // bound matters; while drifting down, only the lower. Each direction
    // uses the mechanical hard stop instead of the soft limit when the
    // user has explicitly granted bypass for THAT direction.
    bool up_to_mech   = s_limits_config_mode && s_bypass_up_permitted;
    bool down_to_mech = s_limits_config_mode && s_bypass_down_permitted;

    uint16_t target;
    switch (s_motion) {
        case SIM_MOTION_DRIFTING_UP:
            target = up_to_mech ? s->mech_max_mm : s->soft_max_mm;
            break;
        case SIM_MOTION_DRIFTING_DOWN:
            target = down_to_mech ? s->mech_min_mm : s->soft_min_mm;
            break;
        case SIM_MOTION_RAMPING:
            target = s_motion_target;
            break;
        default:
            return;
    }

    if (target == h) {
        // Sitting at the boundary. If we got here via a soft-limit clamp
        // while the user is editing limits and the bypass for THIS
        // direction hasn't been granted yet, raise limits_hit so the
        // screen can prompt for permission. Per-direction so granting
        // upper bypass doesn't suppress the lower-bound prompt later.
        if (s_limits_config_mode) {
            if (s_motion == SIM_MOTION_DRIFTING_UP &&
                !s_bypass_up_permitted &&
                h == s->soft_max_mm &&
                s->limits_hit != UI_LIMIT_HIT_UPPER) {
                ui_state_publish_limits_hit(UI_LIMIT_HIT_UPPER);
            } else if (s_motion == SIM_MOTION_DRIFTING_DOWN &&
                       !s_bypass_down_permitted &&
                       h == s->soft_min_mm &&
                       s->limits_hit != UI_LIMIT_HIT_LOWER) {
                ui_state_publish_limits_hit(UI_LIMIT_HIT_LOWER);
            }
        }
        if (s_motion == SIM_MOTION_RAMPING) s_motion = SIM_MOTION_IDLE;
        ui_state_publish_motor(UI_MOTOR_IDLE);
        return;
    }

    if (target > h) {
        uint16_t step = (target - h) < SIM_MOTION_STEP_MM
                            ? (uint16_t)(target - h) : SIM_MOTION_STEP_MM;
        ui_state_publish_height((uint16_t)(h + step));
        ui_state_publish_motor(UI_MOTOR_MOVING_UP);
    } else {
        uint16_t step = (h - target) < SIM_MOTION_STEP_MM
                            ? (uint16_t)(h - target) : SIM_MOTION_STEP_MM;
        ui_state_publish_height((uint16_t)(h - step));
        ui_state_publish_motor(UI_MOTOR_MOVING_DOWN);
    }
}

static void fake_event_handler(const ui_event_t *evt, void *user)
{
    (void)user;
    switch (evt->id) {
        case UI_EVENT_BUTTON_UP_PRESSED:
            s_motion = SIM_MOTION_DRIFTING_UP;
            ui_state_publish_motor(UI_MOTOR_MOVING_UP);
            break;
        case UI_EVENT_BUTTON_UP_RELEASED:
            if (s_motion == SIM_MOTION_DRIFTING_UP) motion_set_idle();
            break;
        case UI_EVENT_BUTTON_DOWN_PRESSED:
            s_motion = SIM_MOTION_DRIFTING_DOWN;
            ui_state_publish_motor(UI_MOTOR_MOVING_DOWN);
            break;
        case UI_EVENT_BUTTON_DOWN_RELEASED:
            if (s_motion == SIM_MOTION_DRIFTING_DOWN) motion_set_idle();
            break;
        case UI_EVENT_STOP:
            motion_set_idle();
            break;
        case UI_EVENT_START_CALIBRATION:
            // User tapped "Calibration (touch)" in Settings. Erase the
            // stored flags so the next boot runs the four-corner screen,
            // then reboot. A live reset is the simplest way to drop the
            // current LVGL state without writing a "rebuild screens"
            // tear-down path that's only used once.
            touch_calib_clear();
            ESP_LOGI(TAG, "recalibration requested - restarting");
            esp_restart();
            break;
        case UI_EVENT_LIMITS_CONFIG_ENTER:
            s_limits_config_mode = true;
            s_bypass_up_permitted = false;
            s_bypass_down_permitted = false;
            ui_state_publish_limits_hit(UI_LIMIT_HIT_NONE);
            ESP_LOGI(TAG, "limits-config mode ON (motion clamped to soft)");
            break;
        case UI_EVENT_LIMITS_CONFIG_EXIT:
            s_limits_config_mode = false;
            s_bypass_up_permitted = false;
            s_bypass_down_permitted = false;
            ui_state_publish_limits_hit(UI_LIMIT_HIT_NONE);
            ESP_LOGI(TAG, "limits-config mode OFF");
            break;
        case UI_EVENT_BYPASS_GRANTED:
            if (evt->payload.u8) {
                s_bypass_up_permitted = true;
                ESP_LOGI(TAG, "bypass granted UP - mech max unlocked");
            } else {
                s_bypass_down_permitted = true;
                ESP_LOGI(TAG, "bypass granted DOWN - mech min unlocked");
            }
            break;
        case UI_EVENT_SAVE_PRESET: {
            ui_preset_t p = { .valid = true,
                              .height_mm = evt->payload.preset.height_mm };
            const char *given = evt->payload.preset.label;
            if (given && given[0]) {
                snprintf(p.label, sizeof(p.label), "%s", given);
            } else {
                snprintf(p.label, sizeof(p.label), "P%u",
                         (unsigned)(evt->payload.preset.slot + 1));
            }
            ui_state_publish_preset(evt->payload.preset.slot, &p);
            break;
        }
        case UI_EVENT_DELETE_PRESET: {
            uint8_t slot = evt->payload.u8;
            if (slot < UI_PRESET_COUNT) {
                ui_preset_t p = { .valid = false, .height_mm = 0 };
                p.label[0] = '\0';
                ui_state_publish_preset(slot, &p);
            }
            break;
        }
        case UI_EVENT_GOTO_PRESET: {
            const ui_state_t *s = ui_state_get();
            uint8_t slot = evt->payload.u8;
            if (slot < UI_PRESET_COUNT && s->presets[slot].valid) {
                uint16_t target = s->presets[slot].height_mm;
                s_motion_target = target;
                s_motion        = SIM_MOTION_RAMPING;
                if      (target > s->height_mm) ui_state_publish_motor(UI_MOTOR_MOVING_UP);
                else if (target < s->height_mm) ui_state_publish_motor(UI_MOTOR_MOVING_DOWN);
            }
            break;
        }
        default:
            break;
    }
}

static void seed_state(void)
{
    ui_state_publish_connected(true);
    ui_state_publish_calibrated(true);
    ui_state_publish_height(1100);
    ui_state_publish_limits(620, 1250);

    ui_preset_t p;
    p.valid = true; p.height_mm = 1100; snprintf(p.label, sizeof(p.label), "Stand");
    ui_state_publish_preset(0, &p);
    p.valid = true; p.height_mm = 720;  snprintf(p.label, sizeof(p.label), "Sit");
    ui_state_publish_preset(1, &p);
    p.valid = true; p.height_mm = 950;  snprintf(p.label, sizeof(p.label), "Meeting");
    ui_state_publish_preset(2, &p);
    p.valid = false; p.height_mm = 0;   p.label[0] = '\0';
    for (uint8_t i = 3; i < UI_PRESET_COUNT; i++) {
        ui_state_publish_preset(i, &p);
    }
}
#endif // USE_DRIVER_SIM

// Called from scr_calib once the user has tapped all four corners.
// Runs on the LVGL port task (inside custom_touch_read -> feed_raw_press
// -> done callback). We only mutate `s_calib` here; the screen rebuild
// is handed off to app_main via the `s_calib_complete` flag so it runs
// outside the indev read context.
static void calib_done(const uint16_t corners[4][2], void *user)
{
    (void)user;
    touch_calib_compute(corners, LCD_H_RES, LCD_V_RES, &s_calib);
    touch_calib_save(&s_calib);
    s_calib_complete = true;
}

#if USE_DRIVER_SIM
// Simulated driver task — what the real HAT Bus UART task will eventually
// look like.
//
// Runs on CPU 0 (the "system" core) while LVGL owns CPU 1. The split
// matters once we have real I/O happening in parallel with the UI: a
// blocking UART read or a slow sensor sample on CPU 0 cannot stall the
// renderer.
//
// Cross-core safety: any call that triggers an observer (publish_*)
// also synchronously touches LVGL widgets via on_state_change. LVGL is
// NOT thread-safe, so we grab `lvgl_port_lock` for the duration of the
// state mutation. The lock is held for the few hundred microseconds the
// publish + observer chain needs — well below a render frame, so the
// LVGL task on CPU 1 sees zero perceptible delay. This is exactly the
// pattern the real UART task will use when it decodes a status frame
// and pushes it into ui_state_publish_*.
static void driver_sim_task(void *arg)
{
    (void)arg;
    const TickType_t period = pdMS_TO_TICKS(SIM_MOTION_TICK_MS);
    TickType_t next_wake = xTaskGetTickCount();
    while (1) {
        vTaskDelayUntil(&next_wake, period);
        lvgl_port_lock(0);
        motion_step();
        lvgl_port_unlock();
    }
}
#endif // USE_DRIVER_SIM

// Periodic heap report. Prints free + largest-free-block for DRAM and
// PSRAM separately so we can tell a steady leak (free total drops over
// time) from fragmentation (free total OK, largest block shrinks).
//
// Reads min-free-ever once per tick — if that ever drops far below
// the live "free" reading, something allocated and freed a big chunk
// at some point (probably benign for short bursts; suspicious for
// repeated drops).
static void heap_log_tick(lv_timer_t *t)
{
    (void)t;
    size_t dram_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t dram_big  = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    size_t ps_free   = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    size_t ps_big    = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    size_t min_free  = esp_get_minimum_free_heap_size();
    ESP_LOGI("heap",
             "DRAM free=%u (largest=%u)  PSRAM free=%u (largest=%u)  min_ever=%u",
             (unsigned)dram_free, (unsigned)dram_big,
             (unsigned)ps_free,   (unsigned)ps_big,
             (unsigned)min_free);
}

// ---------------------------------------------------------------------------

void app_main(void)
{
    panel_log_init();
    const char *fw_version = esp_app_get_description()->version;
    ESP_LOGI(TAG, "boot, firmware %s", fw_version);

    display_power_init();
    init_lcd();

    // NVS is where the touch calibration lives. Out-of-the-box flash
    // (or after erase-region) returns NO_FREE_PAGES / NEW_VERSION; in
    // both cases we erase and re-init so the rest of the boot still
    // proceeds - we just lose any saved data, which only forces a
    // re-calibration at most.
    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES ||
        nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "nvs needs erase (%s)", esp_err_to_name(nvs_err));
        nvs_flash_erase();
        ESP_ERROR_CHECK(nvs_flash_init());
    } else {
        ESP_ERROR_CHECK(nvs_err);
    }
    panel_prefs_load();
    panel_ota_init();

    // Pin LVGL to CPU 1 so the system tasks (UART driver comm, sensor
    // polling, button input) can own CPU 0 without preempting the
    // renderer. esp_lvgl_port's default task_max_sleep_ms is small
    // enough that IDLE1 still runs - no watchdog risk.
    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    port_cfg.task_affinity = 1;
    // The port default (6 KB) is too small for LVGL 9 here: nested flex
    // layouts + drawing overflowed it and silently overwrote the heap block
    // allocated just before the stack - esp_lvgl_port's own timer / LVGL
    // mutexes (assert in xQueueSemaphoreTake from lvgl_port_tick_increment,
    // interrupt WDT on its spinlock). Seen with the Tiles home layout.
    port_cfg.task_stack = 16 * 1024;
    ESP_ERROR_CHECK(lvgl_port_init(&port_cfg));

    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle    = s_io,
        .panel_handle = s_panel,
        .buffer_size  = LCD_H_RES * 40,
        .double_buffer = true,
        .hres = LCD_H_RES,
        .vres = LCD_V_RES,
        .monochrome = false,
        .rotation = {
            .swap_xy = LCD_SWAP_XY,
            .mirror_x = LCD_MIRROR_X,
            .mirror_y = LCD_MIRROR_Y,
        },
        .flags = {
            .buff_dma = true,
            .swap_bytes = true,
        },
    };
    lv_display_t *disp = lvgl_port_add_disp(&disp_cfg);
    assert(disp);

    // Touch chip is configured with neutral axis flags + a generous raw
    // range (the chip is portrait-native and would otherwise clamp Y).
    // The runtime swap/mirror happens inside custom_touch_read.
    const uint16_t raw_max = (LCD_H_RES > LCD_V_RES) ? LCD_H_RES : LCD_V_RES;
    touch_chip_t chip;
    if (touch_init(raw_max, raw_max,
                   false, false, false,
                   &s_tp, &chip) == ESP_OK) {
        const lvgl_port_touch_cfg_t tcfg = {
            .disp = disp,
            .handle = s_tp,
        };
        lv_indev_t *indev = lvgl_port_add_touch(&tcfg);
        ESP_LOGI(TAG, "touch indev = %p", indev);
        lv_indev_set_read_cb(indev, custom_touch_read);
    } else {
        ESP_LOGW(TAG, "touch init failed - UI without touch");
    }

    // Try the saved calibration first. On a fresh chip (or after a
    // "Recalibrate touch" from Settings, which clears NVS + restarts)
    // there is no saved value and we run the four-corner screen.
    if (touch_calib_load(&s_calib)) {
        ESP_LOGI(TAG, "calibration loaded from NVS: swap=%d mx=%d my=%d",
                 (int)s_calib.swap_xy, (int)s_calib.mirror_x, (int)s_calib.mirror_y);
    } else {
        ESP_LOGI(TAG, "no calibration in NVS - running scr_calib");
        lvgl_port_lock(0);
        scr_calib_show(calib_done, NULL);
        lvgl_port_unlock();
        while (!s_calib_complete) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
        ESP_LOGI(TAG, "calibration captured - starting UI");
    }

    lvgl_port_lock(0);
#if USE_DRIVER_SIM
    ui_event_set_handler(fake_event_handler, NULL);
#else
    ui_event_set_handler(real_event_handler, NULL);
#endif
    ui_init(panel_prefs_initial_theme());
    panel_prefs_apply_and_watch();
    // FT6236: two touch points, so only the 2-finger swipes exist here.
    ui_state_publish_gestures_supported((1u << UI_GESTURE_2F_UP) |
                                        (1u << UI_GESTURE_2F_DOWN));
    ui_state_publish_versions(fw_version, NULL);
    standing_start();
    display_power_start();
#if USE_DRIVER_SIM
    seed_state();
#endif
    // Heap log was used to verify that the LV_USE_CLIB_MALLOC switch
    // didn't introduce a leak. Numbers held flat over a 3-minute stress
    // session, so it's left disabled to keep the monitor output clean.
    // Re-enable if a memory regression is suspected.
    // lv_timer_create(heap_log_tick, 5000, NULL);
    lvgl_port_unlock();

    panel_prefs_start_writer();

#if USE_DRIVER_SIM
    // Spawn the simulated driver on CPU 0. In production this is where
    // the HAT Bus UART RX task lives.
    xTaskCreatePinnedToCore(driver_sim_task, "drvsim",
                            4096, NULL, 5, NULL, 0);
#else
    // Real driver link on CPU 0. The UI starts disconnected (grey wifi
    // icon, empty presets) and fills in as soon as the HELLO handshake
    // and the driver's full sync land.
    ESP_ERROR_CHECK(hatbus_link_start());
#endif

    ESP_LOGI(TAG, "ready");
}

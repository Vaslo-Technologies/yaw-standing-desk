#include "display_power.h"

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_log.h"
#include "lvgl.h"

#include "bsp/pins.h"
#include "ui/navigation.h"
#include "ui/state/ui_state.h"

static const char *TAG = "disp";

#define BL_TIMER        LEDC_TIMER_0
#define BL_CHANNEL      LEDC_CHANNEL_0
#define BL_MODE         LEDC_LOW_SPEED_MODE
#define BL_RES_BITS     11                      // 80 MHz / 20 kHz = 4000 steps
#define BL_DUTY_MAX     ((1u << BL_RES_BITS) - 1)

#define DIM_HOLD_MS     10000   // time spent dimmed before switching off
#define DIM_PERCENT     10      // dimmed level, on the brightness-setting scale
#define FADE_MS         300
#define POLL_MS         200

typedef enum { ST_ON = 0, ST_DIM, ST_OFF } disp_state_t;

static bool         s_ready;            // LEDC is driving the pin
static disp_state_t s_state = ST_ON;
static uint8_t      s_applied_pct = 0xFF;
static bool         s_hold;
static bool         s_swallow;          // withholding a wake-up touch from LVGL

// Setting (10..100 %) -> PWM duty. Perceived brightness is roughly the
// 2.2th root of luminance, so a linear duty would put all of the visible
// change into the bottom of the slider. BL_FLOOR keeps the lowest setting
// readable; tune both on the real panel.
#define BL_FLOOR_PERMILLE  40

static uint32_t duty_for(uint8_t pct)
{
    if (pct == 0) return 0;
    if (pct < 10)  pct = 10;
    if (pct > 100) pct = 100;
    // x in 0..1000 over the 10..100 % range; x^2.2 approximated as
    // x^2 * x^0.2 with x^0.2 ~ (1 + 4x) / 5 on 0..1 - within a few percent
    // of the exact curve, without pulling in libm.
    const uint32_t x  = ((uint32_t)(pct - 10) * 1000u) / 90u;
    const uint32_t x2 = (x * x) / 1000u;
    const uint32_t g  = (x2 * (200u + (4u * x) / 5u)) / 1000u;       // 0..1000
    const uint32_t permille = BL_FLOOR_PERMILLE +
                              (g * (1000u - BL_FLOOR_PERMILLE)) / 1000u;
    return (permille * BL_DUTY_MAX) / 1000u;
}

static void apply(uint8_t pct, bool fade)
{
    if (!s_ready || pct == s_applied_pct) return;
    s_applied_pct = pct;
    uint32_t duty = duty_for(pct);
    if (LCD_BL_ON_LEVEL == 0) duty = BL_DUTY_MAX - duty;
    if (fade) {
        ledc_set_fade_with_time(BL_MODE, BL_CHANNEL, duty, FADE_MS);
        ledc_fade_start(BL_MODE, BL_CHANNEL, LEDC_FADE_NO_WAIT);
    } else {
        ledc_set_duty(BL_MODE, BL_CHANNEL, duty);
        ledc_update_duty(BL_MODE, BL_CHANNEL);
    }
}

static uint8_t level_for(disp_state_t st)
{
    const uint8_t set = ui_state_get()->disp_brightness;
    switch (st) {
    case ST_ON:  return set;
    case ST_DIM: return set < DIM_PERCENT ? set : DIM_PERCENT;
    default:     return 0;
    }
}

static void enter(disp_state_t st)
{
    const bool changed = (st != s_state);
    s_state = st;
    // Fade first: publishing disp_awake re-enters on_state_change(), whose
    // un-faded apply() must find the level already taken.
    apply(level_for(st), true);
    if (changed) {
        ESP_LOGI(TAG, "%s", st == ST_ON ? "on" : st == ST_DIM ? "dim" : "off");
        ui_state_publish_disp_awake(st != ST_OFF);
    }
}

void display_power_init(void)
{
    if (LCD_PIN_BL < 0) return;
#if LCD_BL_PWM
    const ledc_timer_config_t tcfg = {
        .speed_mode      = BL_MODE,
        .timer_num       = BL_TIMER,
        .duty_resolution = BL_RES_BITS,
        .freq_hz         = LCD_BL_PWM_HZ,
        .clk_cfg         = LEDC_AUTO_CLK,
    };
    const ledc_channel_config_t ccfg = {
        .gpio_num   = LCD_PIN_BL,
        .speed_mode = BL_MODE,
        .channel    = BL_CHANNEL,
        .timer_sel  = BL_TIMER,
        .duty       = 0,
        .hpoint     = 0,
    };
    if (ledc_timer_config(&tcfg) == ESP_OK &&
        ledc_channel_config(&ccfg) == ESP_OK &&
        ledc_fade_func_install(0) == ESP_OK) {
        s_ready = true;
        apply(80, false);
        return;
    }
    ESP_LOGE(TAG, "backlight PWM setup failed - falling back to on/off");
#endif
    const gpio_config_t io = {
        .mode         = GPIO_MODE_OUTPUT,
        .pin_bit_mask = 1ULL << LCD_PIN_BL,
    };
    gpio_config(&io);
    gpio_set_level(LCD_PIN_BL, LCD_BL_ON_LEVEL);
}

// What must stay visible regardless of how long nobody touched the panel.
static bool must_stay_on(void)
{
    const ui_state_t *s = ui_state_get();
    return s_hold ||
           s->motor != UI_MOTOR_IDLE ||          // moving, calibrating, fault
           s->limits_hit != UI_LIMIT_HIT_NONE ||  // soft-limit prompt
           s->pairing_active ||
           nav_current() == NAV_SCREEN_SETUP;
}

static void poll_cb(lv_timer_t *t)
{
    (void)t;
    if (must_stay_on()) lv_display_trigger_activity(NULL);

    const uint32_t timeout_ms = (uint32_t)ui_state_get()->disp_timeout_s * 1000u;
    const uint32_t idle_ms    = lv_display_get_inactive_time(NULL);

    disp_state_t want = ST_ON;
    if (timeout_ms != 0) {
        if (idle_ms >= timeout_ms + DIM_HOLD_MS) want = ST_OFF;
        else if (idle_ms >= timeout_ms)          want = ST_DIM;
    }
    enter(want);
}

// Live preview while the brightness slider moves, and immediate wake-up
// for the conditions in must_stay_on().
static void on_state_change(ui_state_field_t changed, void *user)
{
    (void)user;
    if ((changed & ~UI_STATE_FIELD_UI_PREFS) && must_stay_on()) {
        display_power_wake();
    } else if (changed & UI_STATE_FIELD_UI_PREFS) {
        apply(level_for(s_state), false);
    }
}

void display_power_start(void)
{
    apply(level_for(ST_ON), false);
    ui_state_publish_ambient_sensor(false);     // no light sensor on this board yet
    ui_state_publish_disp_awake(true);
    ui_state_subscribe(UI_STATE_FIELD_UI_PREFS | UI_STATE_FIELD_MOTOR |
                       UI_STATE_FIELD_LIMITS_HIT | UI_STATE_FIELD_SETUP,
                       on_state_change, NULL);
    lv_timer_create(poll_cb, POLL_MS, NULL);
}

void display_power_wake(void)
{
    lv_display_trigger_activity(NULL);
    enter(ST_ON);
}

void display_power_set_hold(bool hold)
{
    s_hold = hold;
    if (hold) display_power_wake();
}

bool display_power_filter_touch(uint8_t fingers)
{
    if (fingers == 0) {
        s_swallow = false;
        return false;
    }
    if (s_state == ST_OFF) {
        s_swallow = true;           // this touch only switches the light on
        display_power_wake();
    } else if (s_state == ST_DIM) {
        display_power_wake();       // still readable: the touch counts
    } else if (s_swallow || fingers >= 2) {
        // LVGL never sees these, so it would not count them as activity.
        lv_display_trigger_activity(NULL);
    }
    return s_swallow;
}

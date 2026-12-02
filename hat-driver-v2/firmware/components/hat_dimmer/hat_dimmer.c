// hat_dimmer.c: handles, lock, fades, the shared tick and the LEDC output.
//
// One esp_timer serves all channels. It runs only while something is
// fading and stops itself when idle. A tick computes each fading channel's
// level from the clock (esp_timer_get_time), so a fade keeps its duration
// even when a tick is late, then writes the duties that changed. The
// callback runs in the esp_timer task and does no logging.
//
// LEDC, low-speed mode. Resolution: the highest bit depth an 80 MHz source
// clock gives at the requested frequency (floor(log2(80 MHz / f))), clamped
// to the LEDC timer width and to 14 bit; if LEDC refuses, the depth is
// lowered step by step down to 10 bit. 100 % = duty (1 << bits), which LEDC
// outputs as constant high.

#include "hat_dimmer.h"
#include "hat_dimmer_curve.h"

#include <math.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "soc/soc_caps.h"

static const char *TAG = "hat_dimmer";

#define DIMMER_MAGIC    0x4844494du   // "HDIM"
#define LEDC_SRC_HZ     80000000u
#define MIN_BITS        10
#define MAX_BITS        14

// All LEDC timers of a chip with one global low-speed clock must use the
// same source. The motors' 20 kHz / 11 bit timer resolves to the 80 MHz
// PLL clock, so ask for it by name where it exists.
#if SOC_LEDC_SUPPORT_PLL_DIV_CLOCK
#define DIMMER_LEDC_CLK LEDC_USE_PLL_DIV_CLK
#else
#define DIMMER_LEDC_CLK LEDC_AUTO_CLK
#endif

struct hat_dimmer {
    uint32_t         magic;
    hat_dimmer_cfg_t cfg;
    float            gamma;
    uint32_t         freq_hz;     // actual
    uint32_t         duty_max;    // duty meaning 100 %
    uint32_t         duty;        // duty last written
    // fade state, linear in perceptual space
    float            level;       // level at the last update
    float            target;
    float            from;
    int64_t          t0_us;
    int64_t          dur_us;
    bool             fading;
};

typedef struct {
    bool     used;
    uint32_t freq_hz;             // as requested
    uint32_t bits;
} timer_slot_t;

static SemaphoreHandle_t   s_lock;
static esp_timer_handle_t  s_timer;
static bool                s_running;
static struct hat_dimmer  *s_ch[HAT_DIMMER_MAX_CHANNELS];
static int                 s_nch;
static timer_slot_t        s_timers[LEDC_TIMER_MAX];
static portMUX_TYPE        s_init_mux = portMUX_INITIALIZER_UNLOCKED;

static void lock(void)   { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }

static bool valid(hat_dimmer_handle_t d)
{
    return d && d->magic == DIMMER_MAGIC;
}

// ---------------------------------------------------------------------
// LEDC (lock held)
// ---------------------------------------------------------------------
static uint32_t max_bits(uint32_t freq_hz)
{
    uint32_t bits = 0;
    while (bits < SOC_LEDC_TIMER_BIT_WIDTH && bits < MAX_BITS &&
           ((uint64_t)freq_hz << (bits + 1)) <= LEDC_SRC_HZ) {
        bits++;
    }
    return bits;
}

static esp_err_t timer_get(ledc_timer_t t, uint32_t freq_hz, uint32_t *out_bits)
{
    if ((int)t < 0 || t >= LEDC_TIMER_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_timers[t].used) {
        if (s_timers[t].freq_hz != freq_hz) {
            return ESP_ERR_INVALID_ARG;     // one frequency per timer
        }
        *out_bits = s_timers[t].bits;
        return ESP_OK;
    }
    esp_err_t err = ESP_ERR_INVALID_ARG;
    for (uint32_t bits = max_bits(freq_hz); bits >= MIN_BITS; bits--) {
        ledc_timer_config_t tc = {
            .speed_mode      = LEDC_LOW_SPEED_MODE,
            .duty_resolution = (ledc_timer_bit_t)bits,
            .timer_num       = t,
            .freq_hz         = freq_hz,
            .clk_cfg         = DIMMER_LEDC_CLK,
        };
        err = ledc_timer_config(&tc);
        if (err == ESP_OK) {
            s_timers[t].used    = true;
            s_timers[t].freq_hz = freq_hz;
            s_timers[t].bits    = bits;
            *out_bits = bits;
            return ESP_OK;
        }
    }
    ESP_LOGE(TAG, "no LEDC config for %u Hz at >= %d bit", (unsigned)freq_hz, MIN_BITS);
    return err;
}

static esp_err_t hw_add(struct hat_dimmer *d)
{
    const hat_dimmer_cfg_t *c = &d->cfg;
    if (!GPIO_IS_VALID_OUTPUT_GPIO(c->gpio) || c->freq_hz < 100 || c->freq_hz > 40000 ||
        (int)c->ledc_channel < 0 || c->ledc_channel >= LEDC_CHANNEL_MAX ||
        max_bits(c->freq_hz) < MIN_BITS) {
        return ESP_ERR_INVALID_ARG;
    }
    uint32_t bits = 0;
    esp_err_t err = timer_get(c->ledc_timer, c->freq_hz, &bits);
    if (err != ESP_OK) {
        return err;
    }
    ledc_channel_config_t cc = {
        .gpio_num   = c->gpio,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel    = c->ledc_channel,
        .intr_type  = LEDC_INTR_DISABLE,
        .timer_sel  = c->ledc_timer,
        .duty       = 0,
        .hpoint     = 0,
        .flags.output_invert = c->active_high ? 0 : 1,
    };
    err = ledc_channel_config(&cc);
    if (err != ESP_OK) {
        return err;         // the timer stays configured; it is reused by number
    }
    d->duty_max = 1u << bits;
    d->freq_hz  = ledc_get_freq(LEDC_LOW_SPEED_MODE, c->ledc_timer);
    d->duty     = 0;
    return ESP_OK;
}

static void hw_write(struct hat_dimmer *d, uint32_t duty)
{
    ledc_set_duty(LEDC_LOW_SPEED_MODE, d->cfg.ledc_channel, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, d->cfg.ledc_channel);
}

// ---------------------------------------------------------------------
// engine (lock held)
// ---------------------------------------------------------------------
static float level_at(const struct hat_dimmer *d, int64_t now)
{
    if (!d->fading) {
        return d->level;
    }
    return hat_dimmer_curve_fade(d->from, d->target, now - d->t0_us, d->dur_us);
}

// Write d's duty for its current level if it changed.
static void write_level(struct hat_dimmer *d)
{
    uint32_t duty = hat_dimmer_curve_duty(d->level, d->gamma, d->duty_max);
    if (duty != d->duty) {
        hw_write(d, duty);
        d->duty = duty;
    }
}

static void timer_run(bool on)
{
    if (on == s_running) {
        return;
    }
    esp_err_t err = on ? esp_timer_start_periodic(s_timer, HAT_DIMMER_TICK_MS * 1000u)
                       : esp_timer_stop(s_timer);
    if (err == ESP_OK || err == ESP_ERR_INVALID_STATE) {
        s_running = on;
    }
}

static void tick_cb(void *arg)
{
    (void)arg;
    lock();
    int64_t now = esp_timer_get_time();
    bool fading = false;
    for (int i = 0; i < s_nch; i++) {
        struct hat_dimmer *d = s_ch[i];
        if (!d->fading) {
            continue;
        }
        d->level = level_at(d, now);
        if (now - d->t0_us >= d->dur_us) {
            d->level  = d->target;
            d->fading = false;
        } else {
            fading = true;
        }
        write_level(d);
    }
    if (!fading) {
        timer_run(false);
    }
    unlock();
}

static void set_locked(struct hat_dimmer *d, float level, uint32_t fade_ms, int64_t now)
{
    float cur = level_at(d, now);
    d->target = level;
    if (fade_ms == 0 || cur == level) {
        d->level  = level;
        d->fading = false;
        write_level(d);
    } else {
        // Interrupt (or start) from the current level; full new duration.
        d->level  = cur;
        d->from   = cur;
        d->t0_us  = now;
        d->dur_us = (int64_t)fade_ms * 1000;
        d->fading = true;
    }
}

static esp_err_t module_init(void)
{
    if (s_lock) {
        return ESP_OK;
    }
    // Race-free first init without a static mutex: create outside the
    // critical section, publish inside, drop the loser.
    SemaphoreHandle_t m = xSemaphoreCreateMutex();
    if (!m) {
        return ESP_ERR_NO_MEM;
    }
    bool won = false;
    portENTER_CRITICAL(&s_init_mux);
    if (!s_lock) {
        s_lock = m;
        won = true;
    }
    portEXIT_CRITICAL(&s_init_mux);
    if (!won) {
        vSemaphoreDelete(m);
        return ESP_OK;
    }
    const esp_timer_create_args_t ta = {
        .callback = tick_cb,
        .name     = "hat_dimmer",
    };
    esp_err_t err = esp_timer_create(&ta, &s_timer);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_timer_create: %s", esp_err_to_name(err));
    }
    return err;
}

// ---------------------------------------------------------------------
// API
// ---------------------------------------------------------------------
esp_err_t hat_dimmer_create(const hat_dimmer_cfg_t *cfg, hat_dimmer_handle_t *out)
{
    if (!cfg || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    float gamma = hat_dimmer_curve_gamma(cfg->gamma);
    if (gamma < 0.0f || (int)cfg->gpio < 0) {
        ESP_LOGE(TAG, "invalid cfg (gpio %d, gamma %.2f)", (int)cfg->gpio, (double)cfg->gamma);
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = module_init();
    if (err != ESP_OK || !s_timer) {
        return err != ESP_OK ? err : ESP_ERR_INVALID_STATE;
    }
    struct hat_dimmer *d = calloc(1, sizeof(*d));
    if (!d) {
        return ESP_ERR_NO_MEM;
    }
    d->magic = DIMMER_MAGIC;
    d->cfg   = *cfg;
    d->gamma = gamma;

    lock();
    for (int i = 0; i < s_nch; i++) {
        if (s_ch[i]->cfg.gpio == cfg->gpio || s_ch[i]->cfg.ledc_channel == cfg->ledc_channel) {
            err = ESP_ERR_INVALID_ARG;      // same pin or LEDC channel twice
        }
    }
    if (err == ESP_OK) {
        err = s_nch < HAT_DIMMER_MAX_CHANNELS ? hw_add(d) : ESP_ERR_NOT_FOUND;
    }
    if (err == ESP_OK) {
        s_ch[s_nch++] = d;
    }
    unlock();

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "create gpio %d: %s", (int)cfg->gpio, esp_err_to_name(err));
        free(d);
        return err;
    }
    ESP_LOGI(TAG, "gpio %d: LEDC timer %d channel %d, %u Hz, %u steps, gamma %.2f, %s",
             (int)cfg->gpio, (int)cfg->ledc_timer, (int)cfg->ledc_channel,
             (unsigned)d->freq_hz, (unsigned)d->duty_max, (double)gamma,
             cfg->active_high ? "active-high" : "active-low");
    *out = d;
    return ESP_OK;
}

esp_err_t hat_dimmer_set_group(const hat_dimmer_handle_t *d, const float *levels,
                               size_t n, uint32_t fade_ms)
{
    if (!d || !levels || n == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    for (size_t i = 0; i < n; i++) {
        if (!valid(d[i]) || isnan(levels[i])) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    lock();
    int64_t now = esp_timer_get_time();
    bool fading = false;
    for (size_t i = 0; i < n; i++) {
        set_locked(d[i], hat_dimmer_curve_clamp(levels[i]), fade_ms, now);
        fading |= d[i]->fading;
    }
    if (fading) {
        timer_run(true);
    }
    unlock();
    return ESP_OK;
}

esp_err_t hat_dimmer_set(hat_dimmer_handle_t d, float level, uint32_t fade_ms)
{
    return hat_dimmer_set_group(&d, &level, 1, fade_ms);
}

float hat_dimmer_level(hat_dimmer_handle_t d)
{
    if (!valid(d)) {
        return 0.0f;
    }
    lock();
    float l = level_at(d, esp_timer_get_time());
    unlock();
    return l;
}

float hat_dimmer_target(hat_dimmer_handle_t d)
{
    if (!valid(d)) {
        return 0.0f;
    }
    lock();
    float t = d->target;
    unlock();
    return t;
}

uint32_t hat_dimmer_duty(hat_dimmer_handle_t d)
{
    if (!valid(d)) {
        return 0;
    }
    lock();
    uint32_t v = d->duty;
    unlock();
    return v;
}

uint32_t hat_dimmer_duty_max(hat_dimmer_handle_t d)
{
    return valid(d) ? d->duty_max : 0;     // immutable after create
}

uint32_t hat_dimmer_freq_hz(hat_dimmer_handle_t d)
{
    return valid(d) ? d->freq_hz : 0;      // immutable after create
}

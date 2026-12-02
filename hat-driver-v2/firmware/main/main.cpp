// YAW HAT Driver V2.0 — main firmware.
//
// Multi-leg manual control: BTN_UP / BTN_DOWN drive *all four legs*
// simultaneously through hat::Motor (PH/EN, LEDC PWM, non-blocking ramp).
// Per-leg encoder + IPROPI sampling, per-leg stall detection with sticky
// soft endstops. **Anti-tilt protection**: if any leg is blocked (soft
// endstop, stall lockout), every leg coasts so the table doesn't tip.
//
// Default leg → connector mapping (configured by the cabling, not HW):
//   M1 → L1 (front-left, user-side)
//   M2 → L2 (back-left,  monitor-side)
//   M3 → L3 (back-right, monitor-side)
//   M4 → L4 (front-right, user-side)
//
// Nothing runs autonomously — every motion requires a button press.

#include <cmath>
#include <cstdio>
#include <cstring>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "led_strip.h"
#include "nvs_flash.h"
#include "nvs.h"

#include "hat_drv8873.hpp"
#include "hat_ipropi.hpp"
#include "hat_motor.hpp"
#include "hat_encoder.hpp"

#include "hatbus_proto.h"
#include "hatbus_link.hpp"
#include "hat_light.hpp"

#include "esp_app_desc.h"
#include "hat_net.hpp"
#include "startup_heap.h"

// Control source. The CTRL RJ45 UART pins (GPIO4/5) double as the plain
// push-button inputs, so a smart HAT Panel and raw buttons are mutually
// exclusive at the hardware level:
//   1 = HAT Panel over HAT Bus UART (default integration build)
//   0 = plain push buttons wired to the same RJ45 pins (bring-up build)
#define CTRL_VIA_HATBUS 1

// ---------- Pins (HAT Driver V2.0 README; connectors in docs/pinout.md) ----------
namespace pins {
    constexpr int STATUS_LED   = 2;

    // DRV8873S — shared SPI bus
    constexpr int DRV_SCLK     = 42;
    constexpr int DRV_MOSI     = 43;
    constexpr int DRV_MISO     = 44;
    constexpr int DRV_NSLEEP   = 47;
    constexpr int DRV_CS[4]    = { 10, 28, 33, 41 };

    // PH (direction) and EN (PWM speed) per leg.
    constexpr int DRV_EN[4]    = {  9, 27, 32, 40 };
    constexpr int DRV_PH[4]    = {  8, 26, 31, 39 };

    // IPROPI — DRV1/2 on ADC1, DRV3/4 on ADC2
    struct IpropiPin {
        adc_unit_t    unit;
        adc_channel_t channel;
        int           gpio;     // for log only
    };
    constexpr IpropiPin IPROPI[4] = {
        { ADC_UNIT_1, ADC_CHANNEL_5, 21 },
        { ADC_UNIT_1, ADC_CHANNEL_6, 22 },
        { ADC_UNIT_2, ADC_CHANNEL_3, 52 },
        { ADC_UNIT_2, ADC_CHANNEL_4, 53 },
    };

    // Hall encoder GPIOs per leg.
    constexpr int HALL_A[4]    = { 20, 13, 49, 48 };
    constexpr int HALL_B[4]    = { 11, 12, 51, 50 };

    // CTRL RJ45 pins 5/4. With CTRL_VIA_HATBUS these are UART1 to the HAT
    // Panel: TX1 = GPIO4 = RJ45 pin 5 → panel RX, RX1 = GPIO5 = RJ45 pin 4
    // ← panel TX. In the button build the same pins read plain active-low
    // push buttons: UP on RJ45 pin 5 (GPIO4), DOWN on RJ45 pin 4 (GPIO5).
    // Full RJ45 table: docs/pinout.md.
    constexpr int BTN_UP     = 4;
    constexpr int BTN_DOWN   = 5;
    constexpr int HATBUS_TX  = 4;
    constexpr int HATBUS_RX  = 5;
    constexpr int HATBUS_UART = 1;

    // HW mod: all 4 DRV8873S DISABLE pins tied to a single GPIO so
    // configure_default_protection() can pulse them high→low and re-latch
    // each chip's IC1.MODE bits into the bridge logic.
    constexpr int DRV_DISABLE = 34;

    // Light output (CCT connector): two PWM channels through a
    // non-inverting gate driver and low-side MOSFETs, so high = strip on.
    // Channel 1 = LED1 (connector pin 2): cold white or strip 1.
    // Channel 2 = LED2 (connector pin 1): warm white or strip 2.
    constexpr int LIGHT_CH1 = 46;
    constexpr int LIGHT_CH2 = 45;
}

// ---------- Light output ----------
// Own LEDC timer and channels (the motors use timer 0, channels 0..3).
// 19 531 Hz = 80 MHz / 4096: above the audible range, a whole divider and
// 12 bit of resolution.
namespace lightcfg {
    constexpr int      LEDC_TIMER    = 1;
    constexpr int      LEDC_CHANNEL1 = 4;
    constexpr int      LEDC_CHANNEL2 = 5;
    constexpr uint32_t PWM_FREQ_HZ   = 19531;
}

// ---------- Manual control parameters ----------
namespace manual {
    constexpr int NUM_LEGS       = 4;

    constexpr int PWM_FREQ_HZ    = 20'000;   // inaudible PWM
    constexpr int MOVE_PERCENT   = 100;      // base duty for slowest leg (PI scales others down)
    constexpr int LOG_PERIOD_MS  = 200;
    constexpr int LOOP_PERIOD_MS = 10;
    constexpr int WARMUP_SECONDS = 3;

    // Ramp rate (%% duty per second). Default in hat::Motor is 500 %%/s =
    // full 0→100 %% in 200 ms. We halve it to 250 %%/s so the inrush
    // dI/dt during press start is gentler — the 24 V rail was sagging
    // hard enough on press onset that the leg furthest from the input
    // connector (L4) was tripping UVLO. Half dI/dt → half voltage sag
    // across the supply path inductance/resistance.
    constexpr int RAMP_RATE_PCT_PER_S = 250;

    // Deceleration is gentler than acceleration: the accel rate is pinned
    // by the UVLO inrush ceiling, but nothing forces stops to be equally
    // brisk. 150 %/s hands the worm-gear inertia off over ~670 ms and
    // takes the edge off both manual releases and goto arrivals. End-of-
    // travel safety is preserved by the approach governor below, which
    // tapers duty before any known stop so the longer coast can't push
    // through a limit.
    constexpr int DECEL_RATE_PCT_PER_S = 150;

    // Button debounce: a press/release must hold its new level for this
    // long before we accept it. Buttons routed through CTRL RJ45 have been
    // observed bouncing badly (15+ transitions in 400 ms), which under no
    // debounce kept resetting PI / restarting ramps so legs never reached
    // cruise speed.
    constexpr int BTN_DEBOUNCE_MS = 30;

    // ---- Position-tracking duty compensation (per leg) ----
    // Goal: keep all legs at the same absolute encoder position during
    // travel. The leg that is *behind* in the current direction sets the
    // pace (runs at MOVE_PERCENT, no trim); every leg ahead of it has
    // its duty trimmed in proportion to its lead. Net effect:
    //   - legs stay aligned during the stroke (no end-of-stroke drift),
    //   - the faster DRV chips aren't fighting at full duty to drive a
    //     leg that's already ahead → less heat,
    //   - on-release leveling has almost nothing left to do.
    //
    // Formula:
    //   lead[i]  = (enc[i] - ref_pos) * direction      (≥ 0)
    //   trim[i]  = clamp(Kp * lead[i], 0, POS_TRIM_MAX_PCT)
    //   duty[i]  = clamp(MOVE_PERCENT - trim[i], POS_DUTY_MIN_PCT, MOVE_PERCENT)
    //
    // Velocity samples are still kept at PI_UPDATE_MS cadence — they're
    // used in the status log to show each leg's ticks/s, but no longer
    // drive the duty trim (which now runs every iteration off positions).
    constexpr int PI_UPDATE_MS        = 100;   // velocity sampling cadence
    constexpr int POS_KP_NUM          = 5;     // Kp = NUM/DEN = 0.5 %% per tick of lead
    constexpr int POS_KP_DEN          = 10;
    constexpr int POS_TRIM_MAX_PCT    = 50;    // most we can subtract from MOVE_PERCENT
    constexpr int POS_DUTY_MIN_PCT    = 50;    // floor — never drive a moving leg below this

    // ---- Stall detection (no endstops on the legs) ----
    // Two-signal detector per leg: encoder progress + IPROPI current. When
    // commanded duty >= STALL_DUTY_THRESHOLD_PCT and the encoder window
    // shows fewer than STALL_MIN_TICKS_PER_WIN ticks, fast-trip if current
    // > STALL_CURRENT_MA, otherwise wait STALL_TRIP_MS for the streak.
    constexpr int STALL_DUTY_THRESHOLD_PCT = 50;
    constexpr int STALL_CHECK_PERIOD_MS    = 100;
    constexpr int STALL_MIN_TICKS_PER_WIN  = 15;
    constexpr int STALL_CURRENT_MA         = 2800;   // log threshold only
    constexpr int STALL_TRIP_MS            = 300;   // = 3 consecutive 100 ms bad windows

    // Stall-detection guard: ignore stalls for the first STALL_GUARD_MS after
    // a target change. The startup transient on a heavy table fights worm-
    // gear static friction → high current + low encoder progress, which
    // looks like a stall to the detector but is just normal inrush.
    constexpr int STALL_GUARD_MS           = 500;

    // ---- Soft endstops / calibration ----
    // Per leg, sticky after the first stall. Drive in either direction is
    // ramped down SOFT_ENDSTOP_MARGIN ticks before the known limit so the
    // motor never has to push against the stop again. Power-cycle to
    // re-calibrate.
    constexpr long SOFT_ENDSTOP_MARGIN = 100;

    // A stall re-captures a travel end only if it happens this close to
    // where that end is already known to be (~5 mm at 18.5 ticks/mm).
    // Farther away it is an obstacle - chair, cabinet, radiator - and
    // must not become the new end: that would shift zero and every
    // height with it. Only applies once the leg knows both ends; the
    // first calibration (and CALIBRATE, which forgets them) is unaffected.
    constexpr long ENDSTOP_RECAPTURE_TOL = 93;
    // Drift between the known end and a re-captured one above which the
    // log calls it out (~2 mm): repeated large values = slipping encoder.
    constexpr long ENDSTOP_DRIFT_WARN    = 37;

    // ---- No-motion output guard (last-line thermal protection) ----
    // Independent of calibration state and of every higher-level guard:
    // ANY leg driven at >= NOMOTION_MIN_DUTY whose encoder does not move
    // for NOMOTION_TRIP_MS gets cut. Catches "the system believes a limit
    // is elsewhere and keeps pushing a leg into the physical stop" at
    // duties below the fast stall detector's 50 % threshold. Cuts only —
    // it never captures an endpoint (its data may be exactly what's
    // wrong). Trips clear on button release, like stall lockouts.
    constexpr int  NOMOTION_MIN_DUTY_PCT = 15;
    constexpr int  NOMOTION_CHECK_MS     = 200;
    constexpr long NOMOTION_MIN_TICKS    = 4;
    constexpr int  NOMOTION_TRIP_MS      = 1500;

    // ---- Fault recovery ----
    // TSD/OTW/UVLO/CPUV are self-clearing conditions (hot chip, sagging
    // rail): stop all motion, hold, and resume automatically once every
    // chip reads clean for FAULT_CLEAN_MS. Escalate to a permanent halt
    // on OCP (possible short) or when recoveries repeat too often —
    // that's a hardware problem, not a transient.
    // Supply faults (UVLO/CPUV) count towards the escalation; thermal
    // holds (OTW/TSD) do not - a hot chip protects itself and the duty-cycle
    // budget below keeps it from happening again and again. A thermal hold
    // waits THERMAL_CLEAN_MS of clean readouts, because OTW clears only a
    // few degrees below its threshold and would re-trip on the next ride.
    constexpr int     FAULT_CLEAN_MS             = 5000;
    constexpr int     THERMAL_CLEAN_MS           = 60 * 1000;
    constexpr int     FAULT_MAX_RECOVERIES       = 3;
    constexpr int64_t FAULT_RECOVERY_WINDOW_MS   = 30LL * 60 * 1000;

    // ---- Duty cycle (motor / driver thermal budget) ----
    // Desk leg actuators (Alza ET2 included) are rated for 10 % duty: 2 min
    // of motion, then 18 min of rest. A property of the hardware, hence
    // compile time. Leaky bucket: motor-on time fills it, rest drains it
    // at DUTY_ON_PCT / (100 - DUTY_ON_PCT) (1/9), so the long-run average
    // never exceeds the rating. With a full bucket no new motion starts
    // until it has drained to DUTY_RESUME_MS (~9 min of rest, then 60 s of
    // motion are available again). A ride in progress may overrun the
    // budget by DUTY_GRACE_MS, so a preset move is not cut just short of
    // its target; past that it is stopped.
    constexpr int     DUTY_ON_PCT     = 10;
    constexpr int64_t DUTY_BUDGET_MS  = 120 * 1000;
    constexpr int64_t DUTY_RESUME_MS  = 60 * 1000;
    constexpr int64_t DUTY_GRACE_MS   = 20 * 1000;
    static_assert(DUTY_ON_PCT > 0 && DUTY_ON_PCT < 100, "duty cycle in %");
    static_assert(DUTY_RESUME_MS < DUTY_BUDGET_MS, "resume below the budget");

    // ---- Approach governor (manual drive) ----
    // Inside the last APPROACH_ZONE ticks before a known stop point
    // (physical endstop margin or a configured mm soft limit) the duty is
    // capped proportionally to the remaining distance:
    //   cap = APPROACH_MIN_PCT + dist / APPROACH_DIV   (≤ 100)
    // so the table glides into its limits instead of running full speed
    // until the hard cut and coasting through with a jerk.
    constexpr long APPROACH_ZONE_TICKS = 400;
    constexpr int  APPROACH_MIN_PCT    = 20;
    constexpr int  APPROACH_DIV        = 5;    // 0.2 % per tick

    // ---- Position-based leveling on release ----
    // When the user lets go of the button, the four legs are typically a
    // few dozen ticks apart (PI velocity compensation only matches *rate*,
    // not absolute position). To finish flat, we keep the slower legs
    // moving briefly so they catch up to the fastest one.
    //   UP   release: leveling_target = max(enc); slow legs keep going UP
    //   DOWN release: leveling_target = min(enc); slow legs keep going DOWN
    //
    // Catchup duty is *proportional* to each leg's distance from target:
    //   duty% = clamp(Kp * delta, 0, LEVELING_DUTY_MAX_PCT)
    // Far legs sprint, close legs walk → smooth catchup gradient instead
    // of the previous binary "all-or-nothing" 50 % step that looked jerky.
    //
    // Skipped entirely when the spread at release is below
    // LEVELING_VAR_DEADBAND_TICKS — for tiny offsets the natural ramp-
    // down is already smoother than any intervention.
    constexpr int  LEVELING_KP_NUM            = 10;   // Kp = NUM/DEN = 1.0
    constexpr int  LEVELING_KP_DEN            = 10;   //  → 1 %% duty per tick
    constexpr int  LEVELING_DUTY_MAX_PCT      = 60;   // cap catchup duty
    constexpr long LEVELING_MARGIN_TICKS      = 30;   // "close enough"
    constexpr long LEVELING_VAR_DEADBAND_TICKS= 40;   // skip if spread is small
    constexpr int  LEVELING_TIMEOUT_MS        = 1500; // safety bound

    // Encoder-progress safety net. If leveling tries to drive a leg that
    // can't actually move (because it's pressed against an un-captured
    // physical endstop, e.g. user released before STALL_TRIP_MS elapsed),
    // the DRV chip keeps sinking 3–4 A into a stalled motor and trips TSD.
    // So during leveling we sample each commanded leg's encoder every
    // LEVELING_PROGRESS_PERIOD_MS; if it gains fewer than
    // LEVELING_PROGRESS_MIN_TICKS over LEVELING_PROGRESS_TIMEOUT_MS, abort
    // the whole maneuver. Much faster than waiting for the 300 ms stall
    // streak to confirm.
    constexpr int  LEVELING_PROGRESS_PERIOD_MS  = 50;
    constexpr long LEVELING_PROGRESS_MIN_TICKS  = 3;   // ~60 tps floor
    constexpr int  LEVELING_PROGRESS_TIMEOUT_MS = 150; // give up after this
}

// ---------- Desk geometry & goto-preset parameters ----------
namespace desk {
    // Mechanical travel envelope of the installed legs (Alza Ergo ET2
    // NewGen). Height is measured desk-surface-to-floor; the bottom
    // physical endstop corresponds to MECH_MIN_MM, the top to MECH_MAX_MM.
    // Adjust to the real installation before trusting absolute heights.
    constexpr uint16_t MECH_MIN_MM = 620;
    constexpr uint16_t MECH_MAX_MM = 1270;

    // Motion direction vs. cabling. First field test (2026-07-07) showed
    // panel UP driving the table DOWN — the bench sign convention
    // ("PH=1 → +encoder → up") is inverted on the real installation's
    // motor cabling. This flag flips BOTH the PH polarity and the
    // encoder direction (A/B swap) so the "+velocity = +encoder = table
    // up" invariant that calibration and mm mapping rely on stays true.
    // NOTE: flipping this invalidates stored calibration — bump
    // cal::SCHEMA whenever it changes.
    constexpr bool INVERT_MOTION = true;

    // Reported over HAT Bus in the HELLO response.
    constexpr uint8_t FW_MAJOR = 0;
    constexpr uint8_t FW_MINOR = 4;

    // Ticks-per-mm fallback when a leg's stroke isn't calibrated yet
    // (measured strokes ~12 000 ticks over the 650 mm envelope).
    constexpr float DEFAULT_TICKS_PER_MM = 18.5f;

    // Goto-preset controller: a single trapezoidal motion profile
    // generates a floating setpoint (ticks above each leg's own bottom
    // stop) and every leg tracks it with PI + velocity feedforward.
    // Comparing each leg against the same moving plane keeps the table
    // level for the WHOLE ride (the old leg-vs-leg proportional trim
    // needed a standing ~20-tick error to generate any correction); the
    // integral term absorbs the standing load asymmetry (L3 pulls ~40 %
    // more than L1) with zero steady-state error.
    constexpr long  GOTO_DONE_TICKS       = 12;      // ~0.7 mm — arrived
    constexpr int   GOTO_TIMEOUT_MS       = 45000;   // hard bound on any goto
    // Profile speeds (ticks/s). V_FULL_* = measured speed at 100 % duty
    // under load (used for the duty feedforward); V_MAX_* is set below
    // that so the PI loop keeps ~20 % duty authority on the weakest leg.
    constexpr float GOTO_V_FULL_UP_TPS    = 680.0f;
    constexpr float GOTO_V_FULL_DOWN_TPS  = 800.0f;
    // ~90 % feedforward duty: field data showed the load asymmetry costs
    // current, not duty headroom, so ~10 % PI authority is enough. Full
    // 100 % is off the table — a saturated leg has nothing left to
    // correct with and the plane tracking falls apart.
    constexpr float GOTO_V_MAX_UP_TPS     = 615.0f;
    constexpr float GOTO_V_MAX_DOWN_TPS   = 720.0f;
    constexpr float GOTO_ACCEL_TPS2       = 900.0f;  // 0→max in ~0.6 s
    constexpr float GOTO_DECEL_TPS2       = 500.0f;  // decel zone ~16 mm
    constexpr float GOTO_V_CRAWL_TPS      = 70.0f;   // floor near target
    // Per-leg tracking loop.
    constexpr float GOTO_KP_PCT_PER_TICK  = 0.4f;
    constexpr float GOTO_KI_PCT_PER_TICK_S = 1.0f;
    constexpr float GOTO_I_CLAMP_PCT      = 15.0f;
    constexpr float GOTO_ERR_DB_TICKS     = 3.0f;    // P deadband (dither)
    // Safety: a leg lagging this far behind the plane is obstructed or
    // overloaded — stop the whole move.
    constexpr long  GOTO_LAG_ABORT_TICKS  = 350;     // ~19 mm
    constexpr int   GOTO_SETTLE_TIMEOUT_MS = 800;    // final convergence cap
}

constexpr const char* TAG = "hat_driver";

// ---------- Status LED ----------
static led_strip_handle_t led_init() {
    led_strip_handle_t s = nullptr;
    led_strip_config_t cfg = {};
    cfg.strip_gpio_num = pins::STATUS_LED;
    cfg.max_leds       = 1;
    cfg.led_model      = LED_MODEL_WS2812;

    led_strip_rmt_config_t rmt = {};
    rmt.clk_src       = RMT_CLK_SRC_DEFAULT;
    rmt.resolution_hz = 10 * 1000 * 1000;

    esp_err_t e = led_strip_new_rmt_device(&cfg, &rmt, &s);
    if (e != ESP_OK) {
        ESP_LOGE("hat_driver", "led_strip_new_rmt_device failed: %s",
                 esp_err_to_name(e));
        return nullptr;
    }
    led_strip_clear(s);
    return s;
}

static void led_color(led_strip_handle_t s, uint8_t r, uint8_t g, uint8_t b) {
    if (!s) return;
    led_strip_set_pixel(s, 0, r, g, b);
    led_strip_refresh(s);
}

// Boot self-test: cycle R / G / B for 300 ms each so the user can verify the
// pixel is wired and the driver is talking to it. If this sequence doesn't
// light up at boot, the LED hardware itself (or GPIO routing) is the issue,
// not the higher-level state machine.
static void led_self_test(led_strip_handle_t s) {
    if (!s) return;
    constexpr uint8_t LVL = 96;
    ESP_LOGI("hat_driver", "LED self-test: red");
    led_color(s, LVL, 0, 0);   vTaskDelay(pdMS_TO_TICKS(300));
    ESP_LOGI("hat_driver", "LED self-test: green");
    led_color(s, 0, LVL, 0);   vTaskDelay(pdMS_TO_TICKS(300));
    ESP_LOGI("hat_driver", "LED self-test: blue");
    led_color(s, 0, 0, LVL);   vTaskDelay(pdMS_TO_TICKS(300));
    led_color(s, 0, 0, 0);
    ESP_LOGI("hat_driver", "LED self-test: done");
}

// ---------- Status LED state table ----------
//
//   LED color    | meaning
//   -------------|------------------------------------------
//   dim blue     | boot / init in progress
//   yellow       | idle, calibration incomplete (drive table to each
//                |   limit once to capture soft endstops)
//   green        | idle, fully calibrated, ready for use
//   cyan         | table moving UP
//   magenta      | table moving DOWN
//   orange       | a leg has stalled — release the button to re-arm
//   red blinking | resting / cooling down (duty-cycle budget used up,
//                |   driver chip too hot, supply sagged) — resumes by itself
//   red (solid)  | halted (OCP, recurring faults, chip lost, legs missing
//                |   at boot) — power-cycle; reason in `status` / MQTT diag
//
enum class LedState : uint8_t {
    BOOT, IDLE_UNCAL, IDLE_CAL, MOVING_UP, MOVING_DOWN, STALLED, HALTED,
    COOL_ON, COOL_OFF,   // the two phases of the red blink
};

static void led_apply_state(led_strip_handle_t s, LedState st) {
    switch (st) {
        case LedState::BOOT:        led_color(s,  0,  0, 96); break;  // blue
        case LedState::IDLE_UNCAL:  led_color(s, 96, 96,  0); break;  // yellow
        case LedState::IDLE_CAL:    led_color(s,  0, 96,  0); break;  // green
        case LedState::MOVING_UP:   led_color(s,  0, 96, 96); break;  // cyan
        case LedState::MOVING_DOWN: led_color(s, 96,  0, 96); break;  // magenta
        case LedState::STALLED:     led_color(s,128, 32,  0); break;  // orange
        case LedState::HALTED:      led_color(s,128,  0,  0); break;  // red
        case LedState::COOL_ON:     led_color(s,128,  0,  0); break;  // red ...
        case LedState::COOL_OFF:    led_color(s,  0,  0,  0); break;  // ... blink
    }
}

// ---------- NVS calibration store ----------
// Schema (namespace "motor_cal"):
//   "v"        u8         schema version (currently 1)
//   "mask"     u8         per-leg known flags, 2 bits/leg: bit(2*i+0)=bot, bit(2*i+1)=top
//   "bot<i>"   i32        soft_bot_enc for leg i (0..3), absolute encoder ticks
//   "top<i>"   i32        soft_top_enc for leg i
//   "pos<i>"   i32        last known encoder position when motor went idle
//
// Writes are *small* and infrequent: per-leg endpoint update fires once per
// stall (so a few times per calibration session), per-leg position update
// fires only on a motion → idle transition. NVS endurance is fine.
namespace cal {
    constexpr const char* NS    = "motor_cal";
    // Bump on every breaking change to the on-flash layout *or* the
    // semantics of the stored values. v2: stall handler now rebases
    // soft_top when bottom-zeroing the encoder, so older v1 data with
    // top captured from boot-position-zero (instead of bot-zero) would
    // be off by ~10 000 ticks. Forcing a wipe keeps the user from
    // chasing ghost endstops after upgrading firmware. v3: motion
    // direction inverted (desk::INVERT_MOTION) — endpoints/positions
    // recorded by earlier builds live in a mirrored coordinate system.
    constexpr uint8_t     SCHEMA = 3;

    struct LegCal {
        bool    bot_known = false;
        bool    top_known = false;
        int32_t bot_enc   = 0;
        int32_t top_enc   = 0;
        int32_t last_pos  = 0;
        bool    pos_known = false;
    };

    static nvs_handle_t handle_ = 0;
    static bool         ready_  = false;

    static void open() {
        esp_err_t e = nvs_flash_init();
        if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
            ESP_LOGW("hat_driver", "NVS needs erase (%s) — wiping", esp_err_to_name(e));
            nvs_flash_erase();
            e = nvs_flash_init();
        }
        if (e != ESP_OK) {
            ESP_LOGE("hat_driver", "nvs_flash_init failed: %s — calibration not persistent",
                     esp_err_to_name(e));
            return;
        }
        e = nvs_open(NS, NVS_READWRITE, &handle_);
        if (e != ESP_OK) {
            ESP_LOGE("hat_driver", "nvs_open(%s) failed: %s", NS, esp_err_to_name(e));
            return;
        }
        ready_ = true;

        uint8_t v = 0;
        if (nvs_get_u8(handle_, "v", &v) == ESP_OK && v != SCHEMA) {
            ESP_LOGW("hat_driver", "NVS cal schema mismatch (have %u, want %u) — clearing",
                     v, SCHEMA);
            nvs_erase_all(handle_);
            nvs_set_u8(handle_, "v", SCHEMA);
            nvs_commit(handle_);
        } else if (v == 0) {
            nvs_set_u8(handle_, "v", SCHEMA);
            nvs_commit(handle_);
        }
    }

    static void load(LegCal out[4]) {
        for (int i = 0; i < 4; ++i) out[i] = LegCal{};
        if (!ready_) return;
        uint8_t mask = 0;
        nvs_get_u8(handle_, "mask", &mask);
        char key[8];
        for (int i = 0; i < 4; ++i) {
            const bool bk = (mask >> (2 * i + 0)) & 1;
            const bool tk = (mask >> (2 * i + 1)) & 1;
            if (bk) {
                snprintf(key, sizeof(key), "bot%d", i);
                if (nvs_get_i32(handle_, key, &out[i].bot_enc) == ESP_OK) out[i].bot_known = true;
            }
            if (tk) {
                snprintf(key, sizeof(key), "top%d", i);
                if (nvs_get_i32(handle_, key, &out[i].top_enc) == ESP_OK) out[i].top_known = true;
            }
            snprintf(key, sizeof(key), "pos%d", i);
            int32_t p = 0;
            if (nvs_get_i32(handle_, key, &p) == ESP_OK) {
                out[i].last_pos  = p;
                out[i].pos_known = true;
            }
        }
    }

    // Convert leg index + endpoint kind into the (mask bit, key) pair.
    static uint8_t bit_for(int leg, bool top) { return top ? (2 * leg + 1) : (2 * leg + 0); }

    static void save_endpoint(int leg, bool top, int32_t value) {
        if (!ready_) return;
        char key[8];
        snprintf(key, sizeof(key), top ? "top%d" : "bot%d", leg);
        nvs_set_i32(handle_, key, value);
        uint8_t mask = 0;
        nvs_get_u8(handle_, "mask", &mask);
        mask |= (1 << bit_for(leg, top));
        nvs_set_u8(handle_, "mask", mask);
        nvs_commit(handle_);
    }

    static void save_pos(int leg, int32_t value) {
        if (!ready_) return;
        char key[8];
        snprintf(key, sizeof(key), "pos%d", leg);
        nvs_set_i32(handle_, key, value);
        nvs_commit(handle_);
    }

    // ---- Async position snapshots ----
    // An NVS commit can stall for tens of ms (flash page erase). Doing
    // that inside the control loop stretches its tick, and because the
    // motion profile advances by elapsed time the stall shows up as a
    // duty dip on every mid-motion save (2 s period — field log
    // 2026-07-07). The loop therefore only enqueues a snapshot; a
    // low-priority task pinned to CPU1 owns the writes. Depth-1 queue
    // with overwrite semantics: the sender never blocks and the task
    // always persists the newest snapshot.
    struct PosSnapshot {
        uint8_t mask;                       // bit i = pos[i] valid
        int32_t pos[manual::NUM_LEGS];
    };
    static QueueHandle_t pos_q_ = nullptr;

    static void pos_save_task(void*) {
        PosSnapshot s;
        while (true) {
            if (xQueueReceive(pos_q_, &s, portMAX_DELAY) != pdTRUE) continue;
            for (int i = 0; i < manual::NUM_LEGS; ++i) {
                if ((s.mask >> i) & 1) save_pos(i, s.pos[i]);
            }
        }
    }

    static void start_pos_save_task() {
        pos_q_ = xQueueCreate(1, sizeof(PosSnapshot));
        xTaskCreatePinnedToCore(pos_save_task, "cal_pos_save", 4096,
                                nullptr, 3, nullptr, 1);
    }

    static void save_pos_async(const PosSnapshot& s) {
        if (!ready_ || !pos_q_) return;
        xQueueOverwrite(pos_q_, &s);
    }

    // Call before any SYNCHRONOUS position write (halt/fault paths,
    // encoder rebase, wipe): a snapshot still sitting in the queue is
    // older than what's being written and must not land afterwards.
    static void drop_pending_pos() {
        if (pos_q_) xQueueReset(pos_q_);
    }

    // Forget everything (endpoints + positions) — used by the panel's
    // "recalibrate desk" action. Keeps the schema marker so the next
    // boot doesn't mistake the empty namespace for a version mismatch.
    static void wipe() {
        if (!ready_) return;
        drop_pending_pos();
        nvs_erase_all(handle_);
        nvs_set_u8(handle_, "v", SCHEMA);
        nvs_commit(handle_);
    }
}

// ---------- NVS config store: presets + soft limits ----------
// The driver owns this data (it is a plain store, no UI logic); the panel
// only mirrors it over HAT Bus. Namespace "yaw_cfg":
//   "v"        u8    schema version
//   "presets"  blob  HATBUS_PRESET_COUNT × PresetNv
//   "soft_min" u16 / "soft_max" u16
//   "light_prefs" u8 HATBUS_LIGHT_PREF_* bits from the panel (CMD_LIGHT_PREFS)
// First boot seeds slot 0 = "Stand", slot 1 = "Sit" and soft limits =
// full mechanical envelope.
namespace cfg {
    constexpr const char* NS     = "yaw_cfg";
    constexpr uint8_t     SCHEMA = 1;

    struct __attribute__((packed)) PresetNv {
        uint8_t  valid;
        uint16_t height_mm;
        char     label[HATBUS_LABEL_MAX];
    };

    static nvs_handle_t handle_ = 0;
    static bool         ready_  = false;

    static PresetNv presets[HATBUS_PRESET_COUNT];
    static uint16_t soft_min_mm = desk::MECH_MIN_MM;
    static uint16_t soft_max_mm = desk::MECH_MAX_MM;
    static uint8_t  light_prefs = 0;

    static void save_light_prefs() {
        if (!ready_) return;
        nvs_set_u8(handle_, "light_prefs", light_prefs);
        nvs_commit(handle_);
    }

    static void seed_defaults() {
        memset(presets, 0, sizeof(presets));
        presets[0].valid = 1; presets[0].height_mm = 1100;
        snprintf(presets[0].label, sizeof(presets[0].label), "Stand");
        presets[1].valid = 1; presets[1].height_mm = 780;
        snprintf(presets[1].label, sizeof(presets[1].label), "Sit");
        soft_min_mm = desk::MECH_MIN_MM;
        soft_max_mm = desk::MECH_MAX_MM;
    }

    static void save_presets() {
        if (!ready_) return;
        nvs_set_blob(handle_, "presets", presets, sizeof(presets));
        nvs_commit(handle_);
    }

    static void save_limits() {
        if (!ready_) return;
        nvs_set_u16(handle_, "soft_min", soft_min_mm);
        nvs_set_u16(handle_, "soft_max", soft_max_mm);
        nvs_commit(handle_);
    }

    // Real-height reference points ("tape-measure calibration"). rel_ticks
    // is the average encoder distance above the per-leg bottom endstops at
    // the moment the user typed in a measured height. One point corrects
    // the offset of the mm mapping; two points at different heights correct
    // offset AND scale. Survives endstop recalibration because rel is
    // always measured from the (rebased) bottom stalls.
    struct __attribute__((packed)) HrefPoint {
        int32_t  rel_ticks;
        uint16_t mm;
        uint8_t  valid;
    };
    static HrefPoint href[2];

    static void save_href() {
        if (!ready_) return;
        nvs_set_blob(handle_, "href", href, sizeof(href));
        nvs_commit(handle_);
    }

    // Call after nvs_flash_init (cal::open() does the flash init).
    static void open() {
        seed_defaults();
        esp_err_t e = nvs_open(NS, NVS_READWRITE, &handle_);
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "nvs_open(%s) failed: %s — presets not persistent",
                     NS, esp_err_to_name(e));
            return;
        }
        ready_ = true;

        uint8_t v = 0;
        if (nvs_get_u8(handle_, "v", &v) != ESP_OK || v != SCHEMA) {
            ESP_LOGW(TAG, "yaw_cfg schema %u -> %u — writing factory defaults",
                     v, SCHEMA);
            nvs_erase_all(handle_);
            nvs_set_u8(handle_, "v", SCHEMA);
            save_presets();
            save_limits();
            return;
        }

        size_t len = sizeof(presets);
        if (nvs_get_blob(handle_, "presets", presets, &len) != ESP_OK ||
            len != sizeof(presets)) {
            ESP_LOGW(TAG, "presets blob missing/short — reseeding");
            seed_defaults();
            save_presets();
        }
        nvs_get_u16(handle_, "soft_min", &soft_min_mm);
        nvs_get_u16(handle_, "soft_max", &soft_max_mm);
        nvs_get_u8(handle_, "light_prefs", &light_prefs);
        size_t hlen = sizeof(href);
        if (nvs_get_blob(handle_, "href", href, &hlen) != ESP_OK ||
            hlen != sizeof(href)) {
            memset(href, 0, sizeof(href));
        }
        // Sanity: never trust flash blindly for motion bounds. Only a loose
        // check here (same bounds as the envelope sanity in control_main):
        // with a real-height reference the mm envelope is shifted away from
        // MECH_MIN/MAX, and checking against those wiped valid user limits
        // at every boot. The tight clamp to the real envelope happens once
        // the calibration is restored (clamp_limits_to_envelope).
        if (soft_min_mm < 100 || soft_max_mm > 3000 ||
            soft_min_mm + 50 > soft_max_mm) {
            ESP_LOGW(TAG, "stored soft limits invalid (%u..%u) — resetting",
                     soft_min_mm, soft_max_mm);
            soft_min_mm = desk::MECH_MIN_MM;
            soft_max_mm = desk::MECH_MAX_MM;
            save_limits();
        }
    }
}

// ---------- App ----------
// The whole firmware - init and the 10 ms control loop - runs in its own
// "ctrl" task, not in the main task (see app_main at the end of the file).
static void control_main(void) {
    ESP_LOGI(TAG, "===== YAW HAT Driver V2.0 firmware =====");
    ESP_LOGI(TAG, "version %s, build: %s %s",
             esp_app_get_description()->version, __DATE__, __TIME__);
    startup_heap_log();

    // Light outputs low before anything slow: the strips stay dark until
    // the PWM is started further down.
    hat::light::park(pins::LIGHT_CH1, pins::LIGHT_CH2);

    led_strip_handle_t led = led_init();
    if (led) {
        ESP_LOGI(TAG, "LED init OK on GPIO%d", pins::STATUS_LED);
        led_self_test(led);
        led_apply_state(led, LedState::BOOT);
    } else {
        ESP_LOGE(TAG, "LED init FAILED on GPIO%d — proceeding without status LED",
                 pins::STATUS_LED);
    }

    // Calibration persistence is ON: endpoints are saved at each stall
    // capture and the last position at every motion→idle transition. The
    // worm-gear legs can't back-drive while powered off, so the restored
    // position is trustworthy; if the mechanics were moved by hand, one
    // drive to either endstop re-captures the truth.
    cal::open();
    // Mid-motion position snapshots are written from CPU1 so a flash
    // stall never stretches the control loop tick.
    cal::start_pos_save_task();
    // Presets + soft limits (HAT Bus visible config).
    cfg::open();

    // ---- [hat_net hook] network stack ----
    // Wi-Fi / MQTT / OTA run in their own tasks on CPU1 and only exchange
    // small snapshots with the control loop below (see hat_net.hpp).
    // Returns immediately; the desk works the same with nothing configured.
    hat::net::start();
    // MQTT state mirror: presets + soft limits are otherwise only copied
    // when they go to the panel, so seed them once (no panel needed).
    hat::net::desk_limits(cfg::soft_min_mm, cfg::soft_max_mm);
    for (uint8_t s = 0; s < HATBUS_PRESET_COUNT; ++s) {
        hat::net::desk_preset(s, cfg::presets[s].valid != 0,
                              cfg::presets[s].height_mm, cfg::presets[s].label);
    }

#if CTRL_VIA_HATBUS
    // Bring the panel link up early so even an init-fault halt below can
    // report FAULT status to the panel.
    if (hatlink::init(pins::HATBUS_UART, pins::HATBUS_TX, pins::HATBUS_RX) != ESP_OK) {
        ESP_LOGE(TAG, "HAT Bus UART init failed — running headless");
    }
#endif

    // ---- Shared SPI bus ----
    spi_bus_config_t buscfg = {};
    buscfg.sclk_io_num     = pins::DRV_SCLK;
    buscfg.mosi_io_num     = pins::DRV_MOSI;
    buscfg.miso_io_num     = pins::DRV_MISO;
    buscfg.quadwp_io_num   = -1;
    buscfg.quadhd_io_num   = -1;
    buscfg.max_transfer_sz = 16;
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_DISABLED));

    // ---- Shared DISABLE bus FIRST (LOW before nSLEEP wake) ----
    ESP_ERROR_CHECK(hat::Drv8873::init_shared_disable(pins::DRV_DISABLE));

    // ---- Wake all DRV8873S via shared nSLEEP ----
    ESP_ERROR_CHECK(hat::Drv8873::init_shared_nsleep(pins::DRV_NSLEEP));

    // ---- 4× DRV8873S ----
    hat::Drv8873 drv[manual::NUM_LEGS];
    int drv_ok_mask = 0;
    for (int i = 0; i < manual::NUM_LEGS; ++i) {
        hat::Drv8873Config cfg = {};
        cfg.host           = SPI2_HOST;
        cfg.cs_gpio        = pins::DRV_CS[i];
        cfg.spi_clock_hz   = 1'000'000;
        cfg.input_delay_ns = 1000;

        if (drv[i].init(cfg) != ESP_OK) {
            ESP_LOGE(TAG, "DRV%d init failed", i + 1);
            continue;
        }
        if (drv[i].configure_default_protection(hat::ItripLevel::A_5_4) != ESP_OK) {
            ESP_LOGE(TAG, "DRV%d configure failed (no 24V? wrong CS?)", i + 1);
            continue;
        }
        // Outputs disabled during sandbox bring-up so a stray ITRIP event
        // can't briefly drive the bridge. Re-enabled when the motor is
        // initialized below.
        if (drv[i].enable_outputs(false) != ESP_OK) {
            ESP_LOGW(TAG, "DRV%d enable_outputs(false) failed", i + 1);
        }
        drv_ok_mask |= (1 << i);
    }
    ESP_LOGI(TAG, "DRV8873S: %d/4 configured", __builtin_popcount(drv_ok_mask));

    // ---- 4× IPROPI ADC ----
    hat::Ipropi ipropi[manual::NUM_LEGS];
    int ipropi_ok_mask = 0;
    for (int i = 0; i < manual::NUM_LEGS; ++i) {
        hat::IpropiConfig icfg = {};
        icfg.unit              = pins::IPROPI[i].unit;
        icfg.channel           = pins::IPROPI[i].channel;
        icfg.atten             = ADC_ATTEN_DB_12;
        icfg.r_sense_ohm       = 511;
        icfg.a_ipropi_uA_per_A = 1175.0f;
        icfg.avg_samples       = 8;
        if (ipropi[i].init(icfg) == ESP_OK) {
            ipropi_ok_mask |= (1 << i);
            ESP_LOGI(TAG, "IPROPI L%d  GPIO%d  ADC%d_CH%d  initialized",
                     i + 1, pins::IPROPI[i].gpio,
                     (int)pins::IPROPI[i].unit + 1,
                     (int)pins::IPROPI[i].channel);
        } else {
            ESP_LOGE(TAG, "IPROPI L%d  GPIO%d  init failed",
                     i + 1, pins::IPROPI[i].gpio);
        }
    }

    // Tare each IPROPI channel against the no-motor zero state.
    constexpr int TARE_SUSPICIOUS_MV = 250;
    ESP_LOGI(TAG, "---- Taring IPROPI channels (no motor expected) ----");
    vTaskDelay(pdMS_TO_TICKS(50));
    for (int i = 0; i < manual::NUM_LEGS; ++i) {
        if (((ipropi_ok_mask >> i) & 1) == 0) continue;
        int offset_mv = 0;
        if (ipropi[i].tare(64, &offset_mv) != ESP_OK) {
            ESP_LOGW(TAG, "IPROPI L%d  tare failed", i + 1);
            continue;
        }
        if (offset_mv > TARE_SUSPICIOUS_MV) {
            ESP_LOGW(TAG, "IPROPI L%d  offset %d mV is suspiciously large",
                     i + 1, offset_mv);
        }
    }

    // ---- 4× Motor + Encoder ----
    // All four motors share one LEDC timer (same PWM freq). Each motor
    // gets its own LEDC channel (CHANNEL_0..3) and its own EN/PH pins.
    hat::Motor motors[manual::NUM_LEGS];
    bool motor_ok[manual::NUM_LEGS] = {false, false, false, false};
    hat::Encoder encs[manual::NUM_LEGS];
    bool enc_ok[manual::NUM_LEGS] = {false, false, false, false};

    int active_mask = 0;
    for (int i = 0; i < manual::NUM_LEGS; ++i) {
        if (((drv_ok_mask >> i) & 1) == 0) continue;
        if (drv[i].enable_outputs(true) != ESP_OK) {
            ESP_LOGE(TAG, "DRV%d enable_outputs(true) failed — leg disabled", i + 1);
            continue;
        }

        hat::MotorConfig mcfg = {};
        mcfg.drv          = &drv[i];
        mcfg.ph_gpio      = pins::DRV_PH[i];
        mcfg.en_gpio      = pins::DRV_EN[i];
        mcfg.ledc_timer   = LEDC_TIMER_0;                          // shared
        mcfg.ledc_channel = static_cast<ledc_channel_t>(i);        // CH0..CH3
        mcfg.pwm_freq_hz  = manual::PWM_FREQ_HZ;
        mcfg.ramp_rate_pct_per_s = manual::RAMP_RATE_PCT_PER_S;
        mcfg.decel_rate_pct_per_s = manual::DECEL_RATE_PCT_PER_S;
        mcfg.invert_dir   = desk::INVERT_MOTION;
        if (motors[i].init(mcfg) == ESP_OK) {
            motor_ok[i] = true;
            ESP_LOGI(TAG, "L%d motor wired (M%d / DRV%d)", i + 1, i + 1, i + 1);
        } else {
            ESP_LOGE(TAG, "L%d motor init failed", i + 1);
            drv[i].enable_outputs(false);
            continue;
        }

        hat::EncoderConfig ecfg = {};
        // Swapping A/B inverts the quadrature count direction — paired
        // with Motor invert_dir so "+velocity → encoder up" stays true.
        ecfg.gpio_a           = desk::INVERT_MOTION ? pins::HALL_B[i]
                                                    : pins::HALL_A[i];
        ecfg.gpio_b           = desk::INVERT_MOTION ? pins::HALL_A[i]
                                                    : pins::HALL_B[i];
        ecfg.glitch_filter_ns = 1000;
        if (encs[i].init(ecfg) == ESP_OK) {
            enc_ok[i] = true;
        } else {
            ESP_LOGE(TAG, "L%d encoder init failed", i + 1);
        }

        if (motor_ok[i]) active_mask |= (1 << i);
    }
    ESP_LOGI(TAG, "Active motors: %d/4", __builtin_popcount(active_mask));

#if CTRL_VIA_HATBUS
    // ---- Light output ----
    // After the motors, so their LEDC timer is already set up. The light
    // does not depend on the motors: it also works on a halted desk. It
    // starts switched off; a failed init leaves it as type none.
    {
        hat::light::Config lc = {};
        lc.gpio_ch1      = pins::LIGHT_CH1;
        lc.gpio_ch2      = pins::LIGHT_CH2;
        lc.ledc_timer    = lightcfg::LEDC_TIMER;
        lc.ledc_channel1 = lightcfg::LEDC_CHANNEL1;
        lc.ledc_channel2 = lightcfg::LEDC_CHANNEL2;
        lc.freq_hz       = lightcfg::PWM_FREQ_HZ;
        hat::light::init(lc, hat::net::light_type(), cfg::light_prefs);
        hatbus_light_t l;
        hat::light::wire(&l);
        hat::net::desk_light(l);   // MQTT state mirror (no panel needed)
    }
#endif

    // ---- Bring-up integrity check ----
    // The whole table only moves safely when every leg can be driven, so a
    // partial bring-up (1–3 legs of 4 available) must NOT drive anything —
    // even one missing leg would tilt the table when the others move.
    // Common cause: cold solder / loose connector on a DRV8873S CS / power.
    // Show the failure on the status LED (red) and halt forever; the user
    // has to fix the wiring and reset.
    bool init_fault = false;   // halted from the start, see safety_halt()
    if (__builtin_popcount(active_mask) != manual::NUM_LEGS) {
        ESP_LOGE(TAG, "================================================================");
        ESP_LOGE(TAG, ">>>>> INIT FAULT: only %d of %d legs came up — refusing to run <<<<<",
                 __builtin_popcount(active_mask), manual::NUM_LEGS);
        for (int i = 0; i < manual::NUM_LEGS; ++i) {
            ESP_LOGE(TAG, "    L%d: DRV=%s  motor=%s  encoder=%s",
                     i + 1,
                     ((drv_ok_mask    >> i) & 1) ? "OK" : "FAIL",
                     motor_ok[i]                ? "OK" : "FAIL",
                     enc_ok[i]                  ? "OK" : "FAIL");
        }
        ESP_LOGE(TAG, ">>>>> check 24 V supply + CS/SPI wiring on the failed DRV chips <<<<<");
        ESP_LOGE(TAG, "================================================================");
        // Defensive: coast any motor that *did* come up, then pull DISABLE
        // high so every chip's bridge is in Hi-Z.
        for (int i = 0; i < manual::NUM_LEGS; ++i) {
            if (motor_ok[i]) motors[i].coast();
        }
        for (int i = 0; i < manual::NUM_LEGS; ++i) {
            if ((drv_ok_mask >> i) & 1) drv[i].enable_outputs(false);
        }
        hat::Drv8873::set_disable(true);
        hat::net::notify_outputs_disabled();   // [hat_net hook]
        // No endless blink loop here: the control loop still runs (with
        // every output off) so the panel and MQTT keep a link and can show
        // the reason. safety_halt() below records it once it exists.
        init_fault = true;
    }

#if !CTRL_VIA_HATBUS
    // ---- Buttons on CTRL UART pins (active-low, internal pull-up) ----
    {
        gpio_config_t io = {};
        io.pin_bit_mask = (1ULL << pins::BTN_UP) | (1ULL << pins::BTN_DOWN);
        io.mode         = GPIO_MODE_INPUT;
        io.pull_up_en   = GPIO_PULLUP_ENABLE;
        io.pull_down_en = GPIO_PULLDOWN_DISABLE;
        io.intr_type    = GPIO_INTR_DISABLE;
        ESP_ERROR_CHECK(gpio_config(&io));
    }
    auto btn_up_pressed   = []() { return gpio_get_level((gpio_num_t)pins::BTN_UP)   == 0; };
    auto btn_down_pressed = []() { return gpio_get_level((gpio_num_t)pins::BTN_DOWN) == 0; };
#endif

    // ---- Per-leg sample (fault, IPROPI mV/mA) ----
    // A dead/asleep DRV8873S answers SDO=0x00 which decodes as "no fault"
    // — i.e. an unmonitored motor. Escalate a *persistent* invalid/failed
    // status read to fatal instead of trusting it as healthy.
    int sdo_bad_streak[manual::NUM_LEGS] = {0, 0, 0, 0};
    constexpr int SDO_BAD_STREAK_FATAL = 10;
    // Latest decoded fault bits per leg (valid=false when the chip did
    // not answer) — the fault-recovery state machine reads these.
    hat::Fault leg_fault[manual::NUM_LEGS] = {};
    auto sample_leg = [&](int i, char* fault_buf, size_t fault_sz,
                          int& mv_out, int& ma_out) -> bool {
        bool fatal = false;
        bool status_read_ok = false;
        if ((drv_ok_mask >> i) & 1) {
            hat::Fault f{};
            if (drv[i].read_fault(f) == ESP_OK) {
                leg_fault[i] = f;
                if (!f.valid) {
                    snprintf(fault_buf, fault_sz, "SDO inv 0x%02X", f.raw_status);
                } else if (f.any()) {
                    snprintf(fault_buf, fault_sz, "%s%s%s%s%s%s",
                             f.otw  ? "OTW "  : "",
                             f.uvlo ? "UVLO " : "",
                             f.cpuv ? "CPUV " : "",
                             f.ocp  ? "OCP "  : "",
                             f.tsd  ? "TSD "  : "",
                             f.old  ? "OLD "  : "");
                    if (f.fatal()) fatal = true;
                    status_read_ok = true;
                } else {
                    snprintf(fault_buf, fault_sz, "clean");
                    status_read_ok = true;
                }
            } else {
                snprintf(fault_buf, fault_sz, "read fail");
                leg_fault[i] = hat::Fault{};   // valid=false
            }
            if (status_read_ok) {
                sdo_bad_streak[i] = 0;
            } else if (++sdo_bad_streak[i] >= SDO_BAD_STREAK_FATAL) {
                // Chip stopped answering while we may be driving it.
                fatal = true;
            }
        }
        mv_out = 0; ma_out = 0;
        if ((ipropi_ok_mask >> i) & 1) {
            ipropi[i].read_voltage_mv(mv_out);
            ipropi[i].read_current_ma(ma_out);
        }
        return fatal;
    };

    // Which legs were fatal when the runtime halt fired — filled by the
    // fault-snapshot block, reported to the panel from safety_halt.
    uint8_t runtime_fault_mask = 0;

    // Recoverable-fault hold (thermal cooldown etc.). While true all
    // motion is blocked; normal operation resumes automatically once
    // every chip reads clean for FAULT_CLEAN_MS.
    bool    fault_hold          = false;
    int64_t fault_clean_since   = -1;
    int     fault_recoveries    = 0;
    int64_t first_recovery_ms   = 0;

    // Fault state shared by the hold, the halt and the duty-cycle rest.
    // `halted` implies `fault_hold`, so every motion gate that checks the
    // hold also blocks a halted desk.
    bool    halted              = false;
    uint8_t fault_reason        = HATBUS_FAULT_NONE;   // hatbus_fault_reason_t

    // Reason for a fatal chip readout of leg i (decoded leg_fault[i]).
    auto leg_reason = [&](int i) -> uint8_t {
        const hat::Fault &f = leg_fault[i];
        if (!f.valid)         return HATBUS_FAULT_CHIP_LOST;
        if (f.ocp)            return HATBUS_FAULT_OVERCURRENT;
        if (f.tsd || f.otw)   return HATBUS_FAULT_OVERHEAT;
        return HATBUS_FAULT_SUPPLY;
    };

    // Permanent halt: every output off until the board is power-cycled.
    // NOT an endless loop any more: the control loop keeps running (all
    // motion gated off by fault_hold) so the panel and MQTT stay linked and
    // show the reason instead of "check the cable". The reason is also kept
    // in NVS (hat::net::record_fault) so it survives the power-cycle.
    auto safety_halt = [&](uint8_t reason, const char* detail) {
        if (halted) return;
        ESP_LOGE(TAG, ">>>>> SAFETY HALT: %s <<<<<", detail);
        halted       = true;
        fault_hold   = true;
        fault_reason = reason;
        // Persist the CURRENT positions first. A halt can strike
        // mid-motion, and restoring a stale pre-move position after the
        // power-cycle would shift the whole coordinate system by however
        // far the table travelled (real field failure: TSD mid-ride →
        // reboot → height off by ~15 cm until a full recalibration).
        // Synchronous on purpose — and any older queued snapshot must
        // not land after these writes.
        cal::drop_pending_pos();
        for (int i = 0; i < manual::NUM_LEGS; ++i) {
            if (((active_mask >> i) & 1) && enc_ok[i]) {
                cal::save_pos(i, (int32_t)encs[i].position());
            }
        }
        // Coast every motor first, then disable outputs as belt-and-suspenders.
        for (int i = 0; i < manual::NUM_LEGS; ++i) {
            if (motor_ok[i]) motors[i].coast();
        }
        for (int i = 0; i < manual::NUM_LEGS; ++i) {
            if ((drv_ok_mask >> i) & 1) drv[i].enable_outputs(false);
        }
        // Final word: pull DISABLE high to put every chip in Hi-Z too.
        hat::Drv8873::set_disable(true);
        hat::net::notify_outputs_disabled();   // [hat_net hook]
        if (runtime_fault_mask == 0) runtime_fault_mask = (uint8_t)active_mask;
        hat::net::record_fault(reason, runtime_fault_mask, detail);
        led_apply_state(led, LedState::HALTED);
        ESP_LOGW(TAG, "halted (runtime fault) — outputs off, power-cycle the "
                      "board to retry; panel / MQTT stay connected");
    };

    if (init_fault) {
        char detail[48];
        int n = snprintf(detail, sizeof(detail), "legs missing at boot:");
        for (int i = 0; i < manual::NUM_LEGS && n < (int)sizeof(detail); ++i) {
            if (((active_mask >> i) & 1) == 0)
                n += snprintf(detail + n, sizeof(detail) - n, " L%d", i + 1);
        }
        runtime_fault_mask = (uint8_t)(~active_mask & 0x0F);
        safety_halt(HATBUS_FAULT_LEGS_MISSING, detail);
    }

    // ---- Stage 2: warmup (sample each leg once per second) ----
    ESP_LOGI(TAG, "---- Warmup: %d s before manual control activates ----",
             manual::WARMUP_SECONDS);
    for (int s = 0; s < manual::WARMUP_SECONDS; ++s) {
        for (int i = 0; i < manual::NUM_LEGS; ++i) {
            if (((drv_ok_mask >> i) & 1) == 0) continue;
            char fbuf[64] = ""; int mv = 0, ma = 0;
            if (sample_leg(i, fbuf, sizeof(fbuf), mv, ma) && !halted) {
                char detail[48];
                snprintf(detail, sizeof(detail), "warmup L%d: %.32s", i + 1, fbuf);
                runtime_fault_mask = (uint8_t)(1u << i);
                safety_halt(leg_reason(i), detail);
            }
            ESP_LOGI(TAG, "[warmup] L%d  fault=[%s]  ipropi=[%dmV %dmA]  enc=%ld",
                     i + 1, fbuf, mv, ma,
                     enc_ok[i] ? (long)encs[i].position() : 0L);
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }

    if (active_mask == 0 && !halted) {
        ESP_LOGW(TAG, "no motors available — staying in monitor-only loop");
        while (true) {
            for (int i = 0; i < manual::NUM_LEGS; ++i) {
                if (((drv_ok_mask >> i) & 1) == 0) continue;
                char fbuf[64] = ""; int mv = 0, ma = 0;
                sample_leg(i, fbuf, sizeof(fbuf), mv, ma);
                ESP_LOGI(TAG, "[idle] L%d  fault=[%s]  ipropi=[%dmA]  enc=%ld",
                         i + 1, fbuf, ma,
                         enc_ok[i] ? (long)encs[i].position() : 0L);
            }
            vTaskDelay(pdMS_TO_TICKS(2000));
        }
    }

    ESP_LOGI(TAG, "---- Manual control ready ----");
    ESP_LOGI(TAG, "  hold BTN_UP   (GPIO%d) → all legs UP %d%%",
             pins::BTN_UP, manual::MOVE_PERCENT);
    ESP_LOGI(TAG, "  hold BTN_DOWN (GPIO%d) → all legs DOWN %d%%",
             pins::BTN_DOWN, manual::MOVE_PERCENT);
    ESP_LOGI(TAG, "  release both          → coast (ramp to 0)");
    ESP_LOGI(TAG, "  Calibration: drive each direction once until the soft");
    ESP_LOGI(TAG, "  endpoint is captured. After that, the motors stop %ld",
             manual::SOFT_ENDSTOP_MARGIN);
    ESP_LOGI(TAG, "  ticks before the known limit on every press.");
    ESP_LOGI(TAG, "  Anti-tilt: any leg blocked → all legs coast together.");

    // ---- Per-leg state ----
    struct LegState {
        int     stall_lockout_dir    = 0;
        int     stall_streak_ms      = 0;
        int64_t stall_last_check_ms  = 0;
        long    stall_last_check_enc = 0;
        // No-motion output guard bookkeeping.
        int     nomo_ms              = 0;
        int64_t nomo_last_check_ms   = 0;
        long    nomo_prev_enc        = 0;
        bool    soft_top_known       = false;
        long    soft_top_enc         = 0;
        bool    soft_bot_known       = false;
        long    soft_bot_enc         = 0;
    };
    LegState leg_state[manual::NUM_LEGS];

    // Restore calibration + last position from NVS. The PCNT counters
    // power up at 0, so rebasing the encoders to the saved positions is
    // what makes the restored endpoints meaningful.
    {
        cal::LegCal saved[manual::NUM_LEGS];
        cal::load(saved);
        for (int i = 0; i < manual::NUM_LEGS; ++i) {
            if (((active_mask >> i) & 1) == 0) continue;
            if (saved[i].pos_known && enc_ok[i]) {
                encs[i].set_position(saved[i].last_pos);
            }
            // Endpoints are only usable together with a restored position.
            if (saved[i].pos_known && saved[i].bot_known) {
                leg_state[i].soft_bot_known = true;
                leg_state[i].soft_bot_enc   = saved[i].bot_enc;
            }
            if (saved[i].pos_known && saved[i].top_known) {
                leg_state[i].soft_top_known = true;
                leg_state[i].soft_top_enc   = saved[i].top_enc;
            }
            if (saved[i].pos_known) {
                ESP_LOGI(TAG, "L%d cal restored: pos=%ld bot=%s%ld top=%s%ld",
                         i + 1, (long)saved[i].last_pos,
                         saved[i].bot_known ? "" : "?", (long)saved[i].bot_enc,
                         saved[i].top_known ? "" : "?", (long)saved[i].top_enc);
            }
        }

        // Consistency guard: the table is physically (near-)level, so the
        // restored per-leg offsets above their bottoms must agree within
        // a few dozen ticks. A big spread means the stored positions are
        // stale (power loss / halt mid-motion on old firmware) — trusting
        // them would corrupt the whole coordinate system, so drop the
        // calibration and ask for a fresh run to both ends instead.
        {
            long lo = LONG_MAX, hi = LONG_MIN;
            int  n = 0;
            for (int i = 0; i < manual::NUM_LEGS; ++i) {
                if (((active_mask >> i) & 1) == 0) continue;
                if (!saved[i].pos_known || !saved[i].bot_known) continue;
                const long rel = saved[i].last_pos - saved[i].bot_enc;
                if (rel < lo) lo = rel;
                if (rel > hi) hi = rel;
                n++;
            }
            if (n >= 2 && (hi - lo) > 300) {
                ESP_LOGW(TAG, ">>> restored positions disagree by %ld ticks "
                              "— stored calibration is stale, starting "
                              "UNCALIBRATED (drive to both ends)", hi - lo);
                for (int i = 0; i < manual::NUM_LEGS; ++i) {
                    leg_state[i].soft_top_known = false;
                    leg_state[i].soft_bot_known = false;
                    if (enc_ok[i]) encs[i].set_position(0);
                }
            }
        }
    }

    int      last_leg_target[manual::NUM_LEGS] = {0, 0, 0, 0};
    int      last_requested        = 0;
    int64_t  last_log_ms           = 0;
    // Start true when the restore already yielded a full calibration:
    // the announce block also DEFAULTS THE SOFT LIMITS to the fresh
    // envelope, which must only happen for a calibration performed this
    // run — not clobber the user's limits on every reboot.
    bool     calibration_announced = [&]() {
        if (active_mask == 0) return false;
        for (int i = 0; i < manual::NUM_LEGS; ++i) {
            if (((active_mask >> i) & 1) == 0) continue;
            if (!leg_state[i].soft_top_known || !leg_state[i].soft_bot_known)
                return false;
        }
        return true;
    }();
    // LED state — recomputed every loop iteration and applied only on
    // change so MOVING / STALLED / IDLE transitions are visible within
    // 10 ms instead of waiting for the next 200 ms status-log tick.
    LedState last_led_state        = LedState::BOOT;

    // ---- Position leveling on release ----
    bool     leveling_active    = false;
    int      leveling_dir       = 0;     // +1 = UP catchup, -1 = DOWN catchup
    long     leveling_target    = 0;     // logged on completion
    int64_t  leveling_start_ms  = 0;
    // Per-leg encoder-progress tracking for the stuck-leg safety abort.
    long     lev_prog_prev_enc[manual::NUM_LEGS]    = {0,0,0,0};
    int      lev_prog_no_progress_ms[manual::NUM_LEGS] = {0,0,0,0};
    int64_t  lev_prog_last_check_ms = 0;

#if !CTRL_VIA_HATBUS
    // Debounced button state. raw_* tracks the latest GPIO read; *_state
    // is the accepted (debounced) level the rest of the code uses. We
    // accept a level change only after BTN_DEBOUNCE_MS of stable signal.
    bool    btn_up_raw        = false;
    bool    btn_up_state      = false;
    int64_t btn_up_change_t   = 0;
    bool    btn_down_raw      = false;
    bool    btn_down_state    = false;
    int64_t btn_down_change_t = 0;
#endif

    // ---- PI velocity compensation state ----
    // Per-leg current cruise duty (% magnitude). Slowest leg sticks at
    // MOVE_PERCENT (100), faster legs trim down toward PI_DUTY_MIN.
    int     pi_duty[manual::NUM_LEGS] = {
        manual::MOVE_PERCENT, manual::MOVE_PERCENT,
        manual::MOVE_PERCENT, manual::MOVE_PERCENT };
    long    pi_prev_enc[manual::NUM_LEGS] = {0};
    int     pi_velocity_tps[manual::NUM_LEGS] = {0};   // signed ticks/s
    int64_t pi_last_update_ms     = 0;
    int64_t pi_request_change_ms  = 0;

    // ---- Per-press diagnostics: how hard position-tracking worked each leg ----
    // The position-tracker drops fast legs' duty below MOVE_PERCENT to keep
    // them aligned with the slowest leg. Trimmed duty + heavy mechanical
    // load means higher peak motor current on the drive phase, which
    // translates to more I²·Rds_on heating in the DRV chip. This summary
    // logs at every release so you can see *which* leg got trimmed the
    // hardest and *how long* it spent below 100 %% during the press —
    // useful for correlating with TSD trips.
    int     press_min_duty[manual::NUM_LEGS]    = {100, 100, 100, 100};
    int     press_max_ma[manual::NUM_LEGS]      = {0, 0, 0, 0};
    int     press_trim_integral_ms[manual::NUM_LEGS] = {0, 0, 0, 0};
    int64_t press_last_sample_ms                = 0;

    // ---- mm <-> ticks mapping ----
    // All motion control runs in encoder TICKS; millimetres are only a
    // presentation/API skin for the user. Every leg has the same gearbox,
    // so ticks-per-mm is ONE global constant — measured from the two
    // tape-measure reference points when available, DEFAULT otherwise.
    // Per-leg strokes differ only by where the mechanical stops sit.
    auto avg_stroke_ticks = [&]() -> float {
        float sum = 0.0f;
        int   n   = 0;
        for (int i = 0; i < manual::NUM_LEGS; ++i) {
            if (((active_mask >> i) & 1) == 0) continue;
            const auto& st = leg_state[i];
            if (st.soft_top_known && st.soft_bot_known &&
                st.soft_top_enc > st.soft_bot_enc) {
                sum += (float)(st.soft_top_enc - st.soft_bot_enc);
                n++;
            }
        }
        if (n == 0)
            return desk::DEFAULT_TICKS_PER_MM *
                   (float)(desk::MECH_MAX_MM - desk::MECH_MIN_MM);
        return sum / (float)n;
    };
    auto ticks_per_mm = [&]() -> float {
        const auto& h0 = cfg::href[0];
        const auto& h1 = cfg::href[1];
        if (h0.valid && h1.valid &&
            h1.rel_ticks != h0.rel_ticks && h1.mm != h0.mm) {
            const float t = (float)(h1.rel_ticks - h0.rel_ticks) /
                            (float)((int)h1.mm - (int)h0.mm);
            if (t > 0.5f * desk::DEFAULT_TICKS_PER_MM &&
                t < 2.0f * desk::DEFAULT_TICKS_PER_MM) {
                return t;
            }
        }
        return desk::DEFAULT_TICKS_PER_MM;
    };
    // Effective envelope in mm — anchor from a reference point (offset
    // correction), otherwise the MECH_* constants.
    auto envelope_mm = [&](float* out_min, float* out_max) {
        const float tpm    = ticks_per_mm();
        const float stroke = avg_stroke_ticks();
        float env_min = (float)desk::MECH_MIN_MM;
        if (cfg::href[0].valid) {
            env_min = (float)cfg::href[0].mm -
                      (float)cfg::href[0].rel_ticks / tpm;
        }
        float env_max = env_min + stroke / tpm;
        // Sanity — a wild entry must never produce a nonsense envelope.
        if (!(env_max - env_min >= 200.0f) ||
            env_min < 100.0f || env_max > 3000.0f) {
            env_min = (float)desk::MECH_MIN_MM;
            env_max = (float)desk::MECH_MAX_MM;
        }
        *out_min = env_min;
        *out_max = env_max;
    };
    [[maybe_unused]] auto env_min_mm = [&]() -> uint16_t {
        float lo, hi; envelope_mm(&lo, &hi); return (uint16_t)(lo + 0.5f);
    };
    [[maybe_unused]] auto env_max_mm = [&]() -> uint16_t {
        float lo, hi; envelope_mm(&lo, &hi); return (uint16_t)(hi + 0.5f);
    };
    // Keep the user's soft limits, but inside the calibrated envelope.
    // A limit within SNAP_MM of an envelope end means "full travel" and
    // follows the end (a recalibration shifts the ends by a few mm). Saves
    // only when something changed. Falls back to the full envelope when the
    // clamped pair would be unusable.
    auto clamp_limits_to_envelope = [&](const char *why) {
        constexpr int SNAP_MM = 10;
        const int lo = env_min_mm(), hi = env_max_mm();
        int mn = cfg::soft_min_mm, mx = cfg::soft_max_mm;
        if (mn <= lo + SNAP_MM) mn = lo;
        if (mx >= hi - SNAP_MM) mx = hi;
        if (mn > hi) mn = lo;
        if (mx < lo) mx = hi;
        if (mx - mn < 50) { mn = lo; mx = hi; }
        if (mn == cfg::soft_min_mm && mx == cfg::soft_max_mm) return;
        ESP_LOGI(TAG, "soft limits %u..%u -> %d..%d mm (%s, envelope %d..%d)",
                 cfg::soft_min_mm, cfg::soft_max_mm, mn, mx, why, lo, hi);
        cfg::soft_min_mm = (uint16_t)mn;
        cfg::soft_max_mm = (uint16_t)mx;
        cfg::save_limits();
        hat::net::desk_limits(cfg::soft_min_mm, cfg::soft_max_mm);   // [hat_net] MQTT
    };
    if (calibration_announced) clamp_limits_to_envelope("boot");
    // Same tick offset above every leg's own bottom stop — equal ticks =
    // the table stays exactly as level as it was at the bottom reference.
    [[maybe_unused]] auto mm_to_leg_ticks = [&](int i, uint16_t mm) -> long {
        float lo, hi;
        envelope_mm(&lo, &hi);
        return leg_state[i].soft_bot_enc +
               (long)(((float)mm - lo) * ticks_per_mm() + 0.5f);
    };
    [[maybe_unused]] auto fully_calibrated = [&]() -> bool {
        for (int i = 0; i < manual::NUM_LEGS; ++i) {
            if (((active_mask >> i) & 1) == 0) continue;
            if (!leg_state[i].soft_top_known || !leg_state[i].soft_bot_known)
                return false;
        }
        return active_mask != 0;
    };
    [[maybe_unused]] auto current_height_mm = [&](const long enc_now[]) -> uint16_t {
        float lo, hi;
        envelope_mm(&lo, &hi);
        const float tpm = ticks_per_mm();
        long sum = 0;
        int  n   = 0;
        for (int i = 0; i < manual::NUM_LEGS; ++i) {
            if (((active_mask >> i) & 1) == 0) continue;
            if (!leg_state[i].soft_bot_known) continue;
            const float mm = lo +
                (float)(enc_now[i] - leg_state[i].soft_bot_enc) / tpm;
            long v = (long)(mm + 0.5f);
            if (v < 0) v = 0;
            sum += v;
            n++;
        }
        if (n == 0) return 0;
        long avg = sum / n;
        if (avg > 65535) avg = 65535;
        return (uint16_t)avg;
    };

#if CTRL_VIA_HATBUS
    // ---- HAT Bus session / goto-preset state ----
    bool     limits_session = false;   // panel is on the Soft Limits screen
    bool     bypass_up      = false;   // per-direction soft-limit bypass,
    bool     bypass_down    = false;   //   valid only within the session
    bool     link_was_alive = false;

    bool     goto_active    = false;
    int      goto_dir       = 0;       // +1 up / -1 down, fixed at start
    long     goto_tgt_rel   = 0;       // common target (ticks above bottoms)
    float    goto_prof_pos  = 0.0f;    // floating setpoint (rel ticks)
    float    goto_prof_vel  = 0.0f;    // profile velocity (ticks/s)
    bool     goto_settling  = false;   // profile finished, legs converging
    int64_t  goto_settle_ms = 0;
    float    goto_integ[manual::NUM_LEGS] = {0, 0, 0, 0};
    bool     goto_leg_done[manual::NUM_LEGS] = {false, false, false, false};
    int64_t  goto_start_ms  = 0;

    int64_t  last_status_tx_ms     = 0;
    uint8_t  last_sent_motor_state = 0xFF;
    uint8_t  last_sent_reason      = 0xFF;
    // Duty-cycle bucket (ms x (100 - DUTY_ON_PCT)) and its rest state.
    int64_t  duty_level            = 0;
    bool     duty_rest             = false;
    bool     net_lock_granted      = false;   // [hat_net] firmware-update interlock
    bool     was_moving_pos_save   = false;
    int64_t  last_moving_pos_save_ms = 0;

    auto goto_abort = [&](const char* why) {
        if (!goto_active) return;
        goto_active = false;
        ESP_LOGW(TAG, ">>> goto aborted (%s)", why);
    };

    auto send_full_sync = [&]() {
        hatlink::send_hello_rsp(env_min_mm(), env_max_mm(),
                                desk::FW_MAJOR, desk::FW_MINOR,
                                esp_app_get_description()->version);
        hatlink::send_limits(cfg::soft_min_mm, cfg::soft_max_mm);
        for (uint8_t s = 0; s < HATBUS_PRESET_COUNT; ++s) {
            hatlink::send_preset(s, cfg::presets[s].valid != 0,
                                 cfg::presets[s].height_mm,
                                 cfg::presets[s].label);
        }
        // [hat_net hook] v2 state: network, clock, an open pairing AP and
        // a running update (snapshots only — nothing here waits).
        {
            hatbus_net_t nt;
            hat::net::take_net(&nt, true);
            hatlink::send_net(nt);
            hatbus_clock_t ck;
            hat::net::take_clock(&ck, true);
            hatlink::send_clock(ck);
            bool pa = false;
            char pt[HATBUS_PAIRING_MAX];
            if (hat::net::take_pairing(&pa, pt, sizeof(pt), true)) {
                hatlink::send_pairing(pa, pt);
            }
            hatbus_ota_status_t os;
            if (hat::net::current_ota_status(&os)) hatlink::send_ota_status(os);
            hatbus_wifi_join_state_t wj;
            hat::net::take_wifi_join(&wj, true);
            hatlink::send_raw(HATBUS_EVT_WIFI_JOIN, &wj, sizeof(wj));
            // Panel log forwarding: the panel drops it with the link, so
            // it is re-armed after every HELLO (0 while MQTT is down).
            hatbus_flag_t lc = {};
            hat::net::take_log_ctrl(&lc.value, true);
            hatlink::send_raw(HATBUS_LOG_CTRL, &lc, sizeof(lc));
        }
        // Light type and state (also tells the panel whether to show the
        // light at all).
        {
            hatbus_light_t l;
            hat::light::wire(&l);
            hatlink::send_light(l);
        }
        last_status_tx_ms = 0;   // force an immediate status frame
    };
#endif

    int64_t prev_loop_ms = esp_timer_get_time() / 1000;

    while (true) {
        const int64_t now = esp_timer_get_time() / 1000;

        // Time actually elapsed this iteration. The motion profile and
        // the duty ramps must advance by real time, not by the nominal
        // period — a stalled tick (flash write, log burst) otherwise
        // becomes a setpoint-vs-world mismatch and a visible duty dent.
        // Clamped: a pathological stall must not slingshot the profile.
        int loop_dt_ms = (int)(now - prev_loop_ms);
        prev_loop_ms = now;
        if (loop_dt_ms < 1)   loop_dt_ms = 1;
        if (loop_dt_ms > 100) loop_dt_ms = 100;

#if CTRL_VIA_HATBUS
        // Drain the panel link. MOVE keepalives update the virtual
        // buttons inside; action commands queue up for the block below.
        hatlink::poll(now);

        // ---- [hat_net hook] firmware-update motion interlock ----
        // An update (driver or panel image) requests the interlock and
        // waits. It is granted only at a moment the desk is completely
        // idle; from then on every motion input is ignored (MOVE reads as
        // released, GOTO / CALIBRATE are NAKed BUSY) until the update
        // releases it or the board reboots. Atomics only — never blocks.
        {
            const bool req = hat::net::motion_lock_requested();
            if (req && !net_lock_granted) {
                bool idle = !hatlink::up_held(now) && !hatlink::down_held(now) &&
                            !goto_active && !leveling_active;
                for (int i = 0; i < manual::NUM_LEGS && idle; ++i) {
                    if (((active_mask >> i) & 1) &&
                        motors[i].current_velocity() != 0) idle = false;
                }
                if (idle) {
                    net_lock_granted = true;
                    hatlink::clear_move();
                    ESP_LOGW(TAG, ">>> firmware update: motion LOCKED");
                }
            } else if (!req && net_lock_granted) {
                net_lock_granted = false;
                ESP_LOGW(TAG, ">>> firmware update finished: motion unlocked");
            }
            hat::net::set_motion_lock_granted(net_lock_granted);
        }

        // Virtual buttons: held only while the panel's MOVE keepalive is
        // fresh (dead-man) — a crashed panel or unplugged cable reads as
        // an immediate release. UART frames carry clean edges, so no
        // debounce is needed here.
        const bool up   = !net_lock_granted && hatlink::up_held(now);
        const bool down = !net_lock_granted && hatlink::down_held(now);

        // Link-loss housekeeping: a vanished panel must not leave a
        // limits-config session (and its soft-limit bypasses) armed, and
        // an autonomous goto is safer stopped than finishing unattended.
        const bool link_alive = hatlink::ms_since_rx(now) < HATBUS_LINK_TIMEOUT_MS;
        if (link_was_alive && !link_alive) {
            ESP_LOGW(TAG, ">>> HAT Bus link lost");
            hatlink::clear_move();
            if (limits_session) {
                limits_session = false;
                bypass_up = bypass_down = false;
                ESP_LOGW(TAG, "    limits-config session cleared");
            }
            goto_abort("link lost");
        }
        link_was_alive = link_alive;
#else
        // Debounce buttons: only accept a level change after it's been
        // stable for BTN_DEBOUNCE_MS. Anything shorter is treated as
        // bounce/noise and ignored.
        const bool raw_up   = btn_up_pressed();
        const bool raw_down = btn_down_pressed();
        if (raw_up != btn_up_raw)     { btn_up_raw   = raw_up;   btn_up_change_t   = now; }
        if (raw_down != btn_down_raw) { btn_down_raw = raw_down; btn_down_change_t = now; }
        if (now - btn_up_change_t   >= manual::BTN_DEBOUNCE_MS) btn_up_state   = btn_up_raw;
        if (now - btn_down_change_t >= manual::BTN_DEBOUNCE_MS) btn_down_state = btn_down_raw;
        const bool up   = btn_up_state;
        const bool down = btn_down_state;
#endif

        // Per-leg sample (fault, current, encoder) — always before any
        // decision so the stall detector sees fresh values.
        int  mv [manual::NUM_LEGS] = {0};
        int  ma [manual::NUM_LEGS] = {0};
        long enc[manual::NUM_LEGS] = {0};
        char fbuf[manual::NUM_LEGS][32];
        for (int i = 0; i < manual::NUM_LEGS; ++i) fbuf[i][0] = '\0';

        bool any_fatal = false;
        for (int i = 0; i < manual::NUM_LEGS; ++i) {
            if (((active_mask >> i) & 1) == 0) continue;
            if (sample_leg(i, fbuf[i], sizeof(fbuf[i]), mv[i], ma[i])) {
                any_fatal = true;
                runtime_fault_mask |= (uint8_t)(1 << i);
            }
            if (enc_ok[i]) enc[i] = (long)encs[i].position();
        }
        // Stop every motion source at once (fault hold, halt, duty-cycle
        // overrun). The worm gears keep the table exactly where it is.
        auto stop_all_motion = [&](const char* why) {
            for (int i = 0; i < manual::NUM_LEGS; ++i) {
                if (motor_ok[i]) motors[i].coast();
                last_leg_target[i] = 0;
            }
            leveling_active = false;
            cal::drop_pending_pos();   // stale queued snapshot must not win
            for (int i = 0; i < manual::NUM_LEGS; ++i) {
                if (((active_mask >> i) & 1) && enc_ok[i]) {
                    cal::save_pos(i, (int32_t)enc[i]);
                }
            }
#if CTRL_VIA_HATBUS
            goto_abort(why);
            hatlink::clear_move();
#else
            (void)why;
#endif
        };

        // An over-temperature WARNING is not fatal for the chip, but riding
        // on ends in thermal shutdown mid-move: hold on the warning already.
        bool any_otw = false;
        for (int i = 0; i < manual::NUM_LEGS; ++i) {
            if (((active_mask >> i) & 1) == 0) continue;
            if (leg_fault[i].valid && leg_fault[i].otw) {
                any_otw = true;
                runtime_fault_mask |= (uint8_t)(1 << i);
            }
        }

        if ((any_fatal || any_otw) && !fault_hold) {
            // Log per-leg fault detail so we know *which* chip tripped
            // and *which* fault bit (OCP / TSD / OTW / CPUV / UVLO / OLD).
            ESP_LOGE(TAG, "================ fault snapshot ================");
            bool any_ocp = false, any_lost = false, any_hot = false;
            char detail[48];
            int  dn = 0;
            detail[0] = '\0';
            for (int i = 0; i < manual::NUM_LEGS; ++i) {
                if (((active_mask >> i) & 1) == 0) continue;
                ESP_LOGE(TAG, "  L%d  fault=[%s]  %d mA  enc=%ld  cmd=%+d%%  vel=%+d%%",
                         i + 1, fbuf[i], ma[i], enc[i],
                         last_leg_target[i],
                         motors[i].current_velocity());
                if (((runtime_fault_mask >> i) & 1) == 0) continue;
                const uint8_t r = leg_reason(i);
                if (r == HATBUS_FAULT_OVERCURRENT) any_ocp  = true;
                if (r == HATBUS_FAULT_CHIP_LOST)   any_lost = true;
                if (r == HATBUS_FAULT_OVERHEAT)    any_hot  = true;
                if (dn < (int)sizeof(detail) - 1) {
                    dn += snprintf(detail + dn, sizeof(detail) - dn, "%sL%d: %s",
                                   dn ? ", " : "", i + 1, fbuf[i]);
                }
            }
            ESP_LOGE(TAG, "================================================");
            stop_all_motion("driver fault");
            if (any_ocp) {
                // Overcurrent = possible short — not something to retry.
                safety_halt(HATBUS_FAULT_OVERCURRENT, detail);
            } else if (any_lost) {
                // A chip that stopped answering may still be driving.
                safety_halt(HATBUS_FAULT_CHIP_LOST, detail);
            } else {
                // Thermal / rail faults are self-clearing: hold and resume
                // automatically once the chips read clean.
                fault_hold        = true;
                fault_reason      = any_hot ? HATBUS_FAULT_OVERHEAT
                                            : HATBUS_FAULT_SUPPLY;
                fault_clean_since = -1;
                hat::net::record_fault(fault_reason, runtime_fault_mask, detail);
                ESP_LOGW(TAG, ">>> FAULT HOLD (%s): motion blocked until every "
                              "chip is clean for %d s",
                         any_hot ? "overheat" : "supply",
                         (any_hot ? manual::THERMAL_CLEAN_MS
                                  : manual::FAULT_CLEAN_MS) / 1000);
            }
        }

        // Fault-hold recovery: wait for a sustained all-clean readout,
        // then clear latched flags and hand control back. Never for a
        // halt — that one needs a power-cycle.
        if (fault_hold && !halted) {
            bool all_clean = true;
            for (int i = 0; i < manual::NUM_LEGS; ++i) {
                if (((active_mask >> i) & 1) == 0) continue;
                if (!leg_fault[i].valid || leg_fault[i].any()) {
                    all_clean = false;
                    break;
                }
            }
            const bool thermal = fault_reason == HATBUS_FAULT_OVERHEAT;
            const int  need_ms = thermal ? manual::THERMAL_CLEAN_MS
                                         : manual::FAULT_CLEAN_MS;
            if (!all_clean) {
                fault_clean_since = -1;
            } else if (fault_clean_since < 0) {
                fault_clean_since = now;
            } else if (now - fault_clean_since >= need_ms) {
                bool escalate = false;
                if (!thermal) {
                    if (fault_recoveries == 0 ||
                        (now - first_recovery_ms) >= manual::FAULT_RECOVERY_WINDOW_MS) {
                        fault_recoveries  = 0;
                        first_recovery_ms = now;
                    }
                    fault_recoveries++;
                    escalate = fault_recoveries > manual::FAULT_MAX_RECOVERIES;
                }
                if (escalate) {
                    char detail[48];
                    snprintf(detail, sizeof(detail),
                             "supply faults recurring, legs 0x%X",
                             runtime_fault_mask);
                    safety_halt(HATBUS_FAULT_RECURRING, detail);
                } else {
                    for (int i = 0; i < manual::NUM_LEGS; ++i) {
                        if ((drv_ok_mask >> i) & 1) drv[i].clear_fault();
                    }
                    runtime_fault_mask = 0;
                    fault_hold         = false;
                    fault_reason       = HATBUS_FAULT_NONE;
                    ESP_LOGI(TAG, ">>> fault cleared — normal operation resumed "
                                  "(%s, supply recoveries %d)",
                             thermal ? "cooled down" : "supply ok",
                             fault_recoveries);
                }
            }
        }

        // Duty-cycle budget (leaky bucket, see manual::DUTY_*). Units:
        // ms x (100 - DUTY_ON_PCT), so filling and draining are exact
        // integers (fill dt x 90, drain dt x 10 for 10 %).
        {
            bool motor_on = false;
            for (int i = 0; i < manual::NUM_LEGS; ++i) {
                if (((active_mask >> i) & 1) &&
                    motors[i].current_velocity() != 0) { motor_on = true; break; }
            }
            constexpr int64_t K      = 100 - manual::DUTY_ON_PCT;
            constexpr int64_t FULL   = manual::DUTY_BUDGET_MS * K;
            constexpr int64_t RESUME = manual::DUTY_RESUME_MS * K;
            constexpr int64_t CAP    = (manual::DUTY_BUDGET_MS + manual::DUTY_GRACE_MS) * K;
            if (motor_on) duty_level += (int64_t)loop_dt_ms * K;
            else          duty_level -= (int64_t)loop_dt_ms * manual::DUTY_ON_PCT;
            if (duty_level < 0)   duty_level = 0;
            if (duty_level > CAP) duty_level = CAP;

            if (!duty_rest && duty_level >= FULL && !motor_on) {
                duty_rest = true;
                ESP_LOGW(TAG, ">>> DUTY REST: %d s of motion used, resting "
                              "(~%d s) before the next move",
                         (int)(manual::DUTY_BUDGET_MS / 1000),
                         (int)((duty_level - RESUME) / manual::DUTY_ON_PCT / 1000));
            } else if (!duty_rest && duty_level >= CAP) {
                duty_rest = true;
                ESP_LOGW(TAG, ">>> DUTY REST: budget + %d s grace used up "
                              "mid-ride - stopping",
                         (int)(manual::DUTY_GRACE_MS / 1000));
                stop_all_motion("duty cycle");
            } else if (duty_rest && duty_level <= RESUME) {
                duty_rest = false;
                ESP_LOGI(TAG, ">>> duty rest over - motion allowed again");
            }
        }

#if CTRL_VIA_HATBUS
        // ---- HAT Bus command processing ----
        {
            bool want_full_sync = false;
            hatbus_frame_t cmd;
            while (hatlink::fetch_command(&cmd)) {
                switch (cmd.type) {
                case HATBUS_CMD_HELLO: {
                    // v1 HELLO = proto byte only; v2 adds fw_version.
                    if (cmd.len >= HATBUS_HELLO_V1_LEN) {
                        hatbus_hello_t h = {};
                        memcpy(&h, cmd.payload,
                               cmd.len < sizeof(h) ? cmd.len : sizeof(h));
                        h.fw_version[sizeof(h.fw_version) - 1] = '\0';
                        ESP_LOGI(TAG, ">>> panel HELLO (proto v%u, fw \"%s\")",
                                 h.proto_version, h.fw_version);
                        if (h.proto_version != HATBUS_PROTO_VERSION) {
                            ESP_LOGW(TAG, "    protocol mismatch (ours v%u) — "
                                          "syncing anyway", HATBUS_PROTO_VERSION);
                        }
                        hat::net::on_panel_hello(h.fw_version);   // [hat_net hook]
                    }
                    want_full_sync = true;
                    break;
                }
                case HATBUS_CMD_GET_STATE:
                    want_full_sync = true;
                    break;

                case HATBUS_CMD_STOP:
                    hatlink::clear_move();
                    goto_abort("STOP command");
                    hatlink::send_ack(cmd.type, cmd.seq, HATBUS_OK);
                    break;

                case HATBUS_CMD_GOTO_PRESET: {
                    uint8_t status = HATBUS_OK;
                    uint8_t slot = (cmd.len >= 1) ? cmd.payload[0] : 0xFF;
                    if (slot >= HATBUS_PRESET_COUNT) {
                        status = HATBUS_ERR_BAD_SLOT;
                    } else if (!cfg::presets[slot].valid) {
                        status = HATBUS_ERR_EMPTY_SLOT;
                    } else if (!fully_calibrated()) {
                        status = HATBUS_ERR_NOT_CALIBRATED;
                    } else if (up || down) {
                        status = HATBUS_ERR_BUSY;
                    } else if (net_lock_granted || hat::net::update_in_progress()) {
                        status = HATBUS_ERR_BUSY;          // [hat_net] update interlock
                    } else if (fault_hold || duty_rest) {
                        status = HATBUS_ERR_FAULT;    // reason in EVT_STATUS
                    } else {
                        // Don't start a long move on a chip that is
                        // already reporting an over-temperature warning —
                        // it would TSD mid-ride.
                        for (int i = 0; i < manual::NUM_LEGS; ++i) {
                            if (((active_mask >> i) & 1) == 0) continue;
                            if (leg_fault[i].otw || leg_fault[i].tsd) {
                                status = HATBUS_ERR_FAULT;
                                ESP_LOGW(TAG, "goto refused — L%d is hot "
                                              "(OTW), let it cool", i + 1);
                                break;
                            }
                        }
                    }
                    if (status == HATBUS_OK) {
                        const uint16_t h = cfg::presets[slot].height_mm;
                        if (h < cfg::soft_min_mm || h > cfg::soft_max_mm) {
                            // Design rule: preset outside soft limits = refuse,
                            // don't clamp — the user must see it's wrong.
                            status = HATBUS_ERR_OUT_OF_LIMITS;
                        } else {
                            // Common target = same tick offset above every
                            // leg's bottom stop, bounded by the shortest
                            // leg's usable stroke.
                            float lo_mm, hi_mm;
                            envelope_mm(&lo_mm, &hi_mm);
                            long rel = (long)(((float)h - lo_mm) *
                                              ticks_per_mm() + 0.5f);
                            long min_stroke = LONG_MAX;
                            long rel_sum = 0;
                            int  n = 0;
                            float goto_integ_saved[manual::NUM_LEGS];
                            for (int i = 0; i < manual::NUM_LEGS; ++i) {
                                goto_integ_saved[i] = goto_integ[i];
                            }
                            for (int i = 0; i < manual::NUM_LEGS; ++i) {
                                if (((active_mask >> i) & 1) == 0) continue;
                                const long stroke = leg_state[i].soft_top_enc -
                                                    leg_state[i].soft_bot_enc;
                                if (stroke < min_stroke) min_stroke = stroke;
                                rel_sum += enc[i] - leg_state[i].soft_bot_enc;
                                n++;
                                goto_integ[i]    = 0.0f;
                                goto_leg_done[i] = false;
                            }
                            if (rel < manual::SOFT_ENDSTOP_MARGIN)
                                rel = manual::SOFT_ENDSTOP_MARGIN;
                            if (rel > min_stroke - manual::SOFT_ENDSTOP_MARGIN)
                                rel = min_stroke - manual::SOFT_ENDSTOP_MARGIN;
                            // Retarget while riding (ladder gesture: "one more
                            // step" like a lift). Same direction and further
                            // away: keep the running profile - setpoint,
                            // speed and integrators - and only move the
                            // target, so the desk does not jerk or re-ramp.
                            // Anything else (reverse, nearer, settling)
                            // starts a fresh profile as before.
                            const bool extend =
                                goto_active && !goto_settling &&
                                ((float)rel - goto_prof_pos) * (float)goto_dir >
                                    ((float)goto_tgt_rel - goto_prof_pos) * (float)goto_dir;
                            if (extend) {
                                for (int i = 0; i < manual::NUM_LEGS; ++i) {
                                    goto_integ[i]    = goto_integ_saved[i];
                                    goto_leg_done[i] = false;
                                }
                                goto_tgt_rel  = rel;
                                goto_start_ms = now;        // fresh timeout budget
                                ESP_LOGI(TAG, ">>> goto preset %u (\"%s\", %u mm) - "
                                              "target extended to rel %ld",
                                         slot, cfg::presets[slot].label, h, rel);
                                hatlink::send_ack(cmd.type, cmd.seq, status);
                                break;
                            }
                            goto_tgt_rel   = rel;
                            goto_prof_pos  = (float)(rel_sum / n);
                            goto_prof_vel  = 0.0f;
                            goto_settling  = false;
                            goto_dir       = (rel >= (long)(goto_prof_pos + 0.5f))
                                                 ? 1 : -1;
                            goto_active    = true;
                            goto_start_ms  = now;
                            leveling_active = false;
                            ESP_LOGI(TAG, ">>> goto preset %u (\"%s\", %u mm, rel %ld -> %ld)",
                                     slot, cfg::presets[slot].label, h,
                                     (long)goto_prof_pos, rel);
                        }
                    }
                    hatlink::send_ack(cmd.type, cmd.seq, status);
                    break;
                }

                case HATBUS_CMD_SAVE_PRESET: {
                    uint8_t status = HATBUS_OK;
                    hatbus_preset_t p = {};
                    if (cmd.len < sizeof(p)) {
                        status = HATBUS_ERR_BAD_ARG;
                    } else {
                        memcpy(&p, cmd.payload, sizeof(p));
                        p.label[sizeof(p.label) - 1] = '\0';
                        uint16_t h = p.height_mm;
                        if (h == 0) h = current_height_mm(enc);
                        if (p.slot >= HATBUS_PRESET_COUNT) {
                            status = HATBUS_ERR_BAD_SLOT;
                        } else if (h < env_min_mm() || h > env_max_mm()) {
                            status = HATBUS_ERR_BAD_ARG;
                        } else {
                            cfg::presets[p.slot].valid     = 1;
                            cfg::presets[p.slot].height_mm = h;
                            memcpy(cfg::presets[p.slot].label, p.label,
                                   sizeof(cfg::presets[p.slot].label));
                            cfg::save_presets();
                            hatlink::send_preset(p.slot, true, h,
                                                 cfg::presets[p.slot].label);
                            ESP_LOGI(TAG, ">>> preset %u saved: \"%s\" @ %u mm",
                                     p.slot, cfg::presets[p.slot].label, h);
                        }
                    }
                    hatlink::send_ack(cmd.type, cmd.seq, status);
                    break;
                }

                case HATBUS_CMD_DELETE_PRESET: {
                    uint8_t status = HATBUS_OK;
                    uint8_t slot = (cmd.len >= 1) ? cmd.payload[0] : 0xFF;
                    if (slot >= HATBUS_PRESET_COUNT) {
                        status = HATBUS_ERR_BAD_SLOT;
                    } else {
                        cfg::presets[slot].valid     = 0;
                        cfg::presets[slot].height_mm = 0;
                        cfg::presets[slot].label[0]  = '\0';
                        cfg::save_presets();
                        hatlink::send_preset(slot, false, 0, "");
                        ESP_LOGI(TAG, ">>> preset %u deleted", slot);
                    }
                    hatlink::send_ack(cmd.type, cmd.seq, status);
                    break;
                }

                case HATBUS_CMD_SET_LIMITS: {
                    uint8_t status = HATBUS_OK;
                    hatbus_limits_t l;
                    if (cmd.len < sizeof(l)) {
                        status = HATBUS_ERR_BAD_ARG;
                    } else {
                        memcpy(&l, cmd.payload, sizeof(l));
                        if (l.min_mm < env_min_mm() ||
                            l.max_mm > env_max_mm() ||
                            l.min_mm >= l.max_mm) {
                            status = HATBUS_ERR_BAD_ARG;
                            // Corrective echo: the panel shows the value
                            // optimistically before the ACK, so a bare NAK
                            // would leave a rejected limit on its display.
                            hatlink::send_limits(cfg::soft_min_mm,
                                                 cfg::soft_max_mm);
                        } else {
                            cfg::soft_min_mm = l.min_mm;
                            cfg::soft_max_mm = l.max_mm;
                            cfg::save_limits();
                            hatlink::send_limits(l.min_mm, l.max_mm);
                            ESP_LOGI(TAG, ">>> soft limits set: %u..%u mm",
                                     l.min_mm, l.max_mm);
                        }
                    }
                    hatlink::send_ack(cmd.type, cmd.seq, status);
                    break;
                }

                case HATBUS_CMD_LIMITS_CONFIG: {
                    const bool active = (cmd.len >= 1) && cmd.payload[0] != 0;
                    limits_session = active;
                    bypass_up = bypass_down = false;
                    ESP_LOGI(TAG, ">>> limits-config session %s",
                             active ? "ON" : "OFF");
                    hatlink::send_ack(cmd.type, cmd.seq, HATBUS_OK);
                    break;
                }

                case HATBUS_CMD_BYPASS_GRANT: {
                    uint8_t status = HATBUS_OK;
                    if (!limits_session || cmd.len < 1) {
                        status = HATBUS_ERR_BAD_ARG;
                    } else if (cmd.payload[0]) {
                        bypass_up = true;
                        ESP_LOGW(TAG, ">>> UPPER soft limit bypass granted (session)");
                    } else {
                        bypass_down = true;
                        ESP_LOGW(TAG, ">>> LOWER soft limit bypass granted (session)");
                    }
                    hatlink::send_ack(cmd.type, cmd.seq, status);
                    break;
                }

                case HATBUS_CMD_CALIBRATE: {
                    // Panel-requested recalibration: forget the travel
                    // ends, zero the encoders and go back to the
                    // uncalibrated state. The user then drives the desk
                    // to both physical stops to recapture them (the same
                    // stall-based procedure as the first calibration).
                    // Presets and the real-height reference points are
                    // kept — they live in a different namespace and stay
                    // valid because rel is measured from the re-captured
                    // bottoms.
                    uint8_t status = HATBUS_OK;
                    bool moving = up || down || goto_active;
                    for (int i = 0; i < manual::NUM_LEGS && !moving; ++i) {
                        if (((active_mask >> i) & 1) &&
                            motors[i].current_velocity() != 0) moving = true;
                    }
                    if (fault_hold) {
                        status = HATBUS_ERR_FAULT;
                    } else if (moving) {
                        status = HATBUS_ERR_BUSY;
                    } else if (net_lock_granted || hat::net::update_in_progress()) {
                        status = HATBUS_ERR_BUSY;          // [hat_net] update interlock
                    } else {
                        for (int i = 0; i < manual::NUM_LEGS; ++i) {
                            leg_state[i].soft_top_known    = false;
                            leg_state[i].soft_bot_known    = false;
                            leg_state[i].stall_lockout_dir = 0;
                            leg_state[i].stall_streak_ms   = 0;
                            if (enc_ok[i]) encs[i].set_position(0);
                            enc[i] = 0;
                        }
                        cal::wipe();
                        calibration_announced = false;
                        ESP_LOGW(TAG, ">>> desk calibration RESET by panel — "
                                      "drive to both ends to recapture");
                        // Envelope reverted to the MECH_* defaults — re-sync
                        // mech + limits + status so the panel drops the
                        // calibrated-envelope numbers along with the flag.
                        want_full_sync = true;
                    }
                    hatlink::send_ack(cmd.type, cmd.seq, status);
                    break;
                }

                case HATBUS_CMD_SET_REAL_HEIGHT: {
                    uint8_t status = HATBUS_OK;
                    hatbus_real_height_t rh = {};
                    bool moving = up || down || goto_active;
                    for (int i = 0; i < manual::NUM_LEGS && !moving; ++i) {
                        if (((active_mask >> i) & 1) &&
                            motors[i].current_velocity() != 0) moving = true;
                    }
                    if (cmd.len < sizeof(rh)) {
                        status = HATBUS_ERR_BAD_ARG;
                    } else if (!fully_calibrated()) {
                        // rel needs stable bottom references on every leg.
                        status = HATBUS_ERR_NOT_CALIBRATED;
                    } else if (moving) {
                        status = HATBUS_ERR_BUSY;
                    } else {
                        memcpy(&rh, cmd.payload, sizeof(rh));
                        if (rh.measured_mm < 300 || rh.measured_mm > 2000) {
                            status = HATBUS_ERR_BAD_ARG;
                        } else {
                            // Average distance above the bottom endstops.
                            long rel_sum = 0;
                            int  n = 0;
                            for (int i = 0; i < manual::NUM_LEGS; ++i) {
                                if (((active_mask >> i) & 1) == 0) continue;
                                rel_sum += enc[i] - leg_state[i].soft_bot_enc;
                                n++;
                            }
                            const int32_t rel = (int32_t)(rel_sum / n);

                            // Insertion: fill empty slots first; if a slot
                            // sits close in travel (< 500 ticks ≈ 27 mm) the
                            // new entry is a correction of that same spot;
                            // otherwise replace the point NOT written last,
                            // so a two-step measurement on the panel never
                            // overwrites its own first point (nearer-of-two
                            // only when nothing was written since boot).
                            static int last_href_idx = -1;
                            auto ldist = [](int32_t a, int32_t b) -> long {
                                long d = (long)a - (long)b;
                                return d < 0 ? -d : d;
                            };
                            cfg::HrefPoint backup[2] = { cfg::href[0], cfg::href[1] };
                            int idx;
                            if (cfg::href[0].valid &&
                                ldist(cfg::href[0].rel_ticks, rel) < 500) {
                                idx = 0;
                            } else if (cfg::href[1].valid &&
                                       ldist(cfg::href[1].rel_ticks, rel) < 500) {
                                idx = 1;
                            } else if (!cfg::href[0].valid) {
                                idx = 0;
                            } else if (!cfg::href[1].valid) {
                                idx = 1;
                            } else if (last_href_idx >= 0) {
                                idx = 1 - last_href_idx;
                            } else {
                                idx = (ldist(cfg::href[0].rel_ticks, rel) <=
                                       ldist(cfg::href[1].rel_ticks, rel)) ? 0 : 1;
                            }
                            cfg::href[idx].rel_ticks = rel;
                            cfg::href[idx].mm        = rh.measured_mm;
                            cfg::href[idx].valid     = 1;

                            // Pair sanity: the two points must define a
                            // plausible positive slope, otherwise reject the
                            // entry (typo protection) and restore.
                            if (cfg::href[0].valid && cfg::href[1].valid) {
                                const float dr = (float)(cfg::href[1].rel_ticks -
                                                         cfg::href[0].rel_ticks);
                                const float dm = (float)((int)cfg::href[1].mm -
                                                         (int)cfg::href[0].mm);
                                const float def_slope =
                                    (float)(desk::MECH_MAX_MM - desk::MECH_MIN_MM)
                                    / avg_stroke_ticks();          // mm per tick
                                const float slope = (dr != 0.0f) ? dm / dr : 0.0f;
                                if (slope < 0.5f * def_slope ||
                                    slope > 2.0f * def_slope) {
                                    cfg::href[0] = backup[0];
                                    cfg::href[1] = backup[1];
                                    status = HATBUS_ERR_BAD_ARG;
                                }
                            }

                            if (status == HATBUS_OK) {
                                last_href_idx = idx;
                                cfg::save_href();
                                ESP_LOGI(TAG,
                                         ">>> real height point: %u mm @ rel=%ld "
                                         "(envelope now %u..%u mm)",
                                         rh.measured_mm, (long)rel,
                                         env_min_mm(), env_max_mm());
                                clamp_limits_to_envelope("real height");
                                // Envelope changed — re-sync mech + limits +
                                // presets + status so the panel UI updates.
                                want_full_sync = true;
                            }
                        }
                    }
                    hatlink::send_ack(cmd.type, cmd.seq, status);
                    break;
                }

                case HATBUS_CMD_PING:
                    // Panel idle heartbeat — freshness was already noted at
                    // the link layer; nothing to do and never ACK it.
                    break;

                // ---- [hat_net hook] HAT Bus v2 commands ----
                case HATBUS_CMD_LIGHT_PREFS: {
                    // Fade, cold/warm swap, "0 % = off". The panel re-sends
                    // after every RSP_HELLO, so only write flash when the
                    // bits actually change.
                    uint8_t status = HATBUS_OK;
                    if (cmd.len < sizeof(hatbus_flag_t)) {
                        status = HATBUS_ERR_BAD_ARG;
                    } else {
                        const uint8_t v = cmd.payload[0] &
                            (HATBUS_LIGHT_PREF_FADE | HATBUS_LIGHT_PREF_SWAP_CCT |
                             HATBUS_LIGHT_PREF_ZERO_OFF);
                        if (v != cfg::light_prefs) {
                            cfg::light_prefs = v;
                            cfg::save_light_prefs();
                            hat::light::set_prefs(v);
                            ESP_LOGI(TAG, ">>> light prefs 0x%02X saved", v);
                        }
                    }
                    hatlink::send_ack(cmd.type, cmd.seq, status);
                    break;
                }

                case HATBUS_CMD_SET_LIGHT: {
                    // From the panel or MQTT. Not tied to motion: allowed
                    // during a fault, a halt, the duty rest and an update.
                    // Only computes two levels; the fade runs in the dimmer.
                    const uint8_t status = hat::light::command(cmd.payload, cmd.len);
                    hatlink::send_ack(cmd.type, cmd.seq, status);
                    if (status == HATBUS_OK) {
                        hatbus_light_t l;
                        hat::light::wire(&l);
                        hatlink::send_light(l);     // the authoritative echo
                    }
                    break;
                }

                case HATBUS_CMD_SET_LIGHT_TYPE: {
                    // Validated here, stored by hat_net (setting
                    // `light_type`); the switch-over and EVT_LIGHT follow
                    // below once the setting reports the new value.
                    uint8_t status = HATBUS_OK;
                    if (cmd.len < sizeof(hatbus_flag_t) ||
                        cmd.payload[0] > HATBUS_LIGHT_TYPE_DUAL) {
                        status = HATBUS_ERR_BAD_ARG;
                    } else if (!hat::light::ready()) {
                        status = HATBUS_ERR_UNSUPPORTED;
                    } else {
                        hat::net::on_set_light_type(cmd.payload[0]);
                    }
                    hatlink::send_ack(cmd.type, cmd.seq, status);
                    break;
                }

                case HATBUS_CMD_WIFI_SCAN: {
                    // Scanning takes the radio briefly; refused during an
                    // update for the same reason as PAIRING.
                    uint8_t status = HATBUS_OK;
                    if (hat::net::update_in_progress()) status = HATBUS_ERR_BUSY;
                    else hat::net::on_wifi_scan_cmd();
                    hatlink::send_ack(cmd.type, cmd.seq, status);
                    break;
                }

                case HATBUS_CMD_WIFI_JOIN: {
                    // Carries a password: validated here, handed over, never
                    // logged, and the frame copy is wiped afterwards.
                    uint8_t status = HATBUS_OK;
                    if (cmd.len < sizeof(hatbus_wifi_join_t)) {
                        status = HATBUS_ERR_BAD_ARG;
                    } else if (hat::net::update_in_progress()) {
                        status = HATBUS_ERR_BUSY;
                    } else {
                        hatbus_wifi_join_t j;
                        memcpy(&j, cmd.payload, sizeof(j));
                        const size_t sl = strnlen(j.ssid, sizeof(j.ssid));
                        const size_t pl = strnlen(j.pass, sizeof(j.pass));
                        bool ok = sl >= 1 && sl < sizeof(j.ssid) && pl < sizeof(j.pass) &&
                                  (pl == 0 || pl >= 8);
                        if (ok && pl == 64) {          // 64 chars = raw PSK in hex
                            for (size_t k = 0; k < pl && ok; k++) {
                                const char c = j.pass[k];
                                ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                                     (c >= 'A' && c <= 'F');
                            }
                        }
                        if (ok) hat::net::on_wifi_join_cmd(j);
                        else    status = HATBUS_ERR_BAD_ARG;
                        memset(&j, 0, sizeof(j));
                    }
                    memset(cmd.payload, 0, cmd.len);
                    hatlink::send_ack(cmd.type, cmd.seq, status);
                    break;
                }

                case HATBUS_CMD_PAIRING: {
                    // Opening the provisioning AP takes the Wi-Fi radio off
                    // the network, so it is refused while an update runs.
                    // Motion is unaffected either way.
                    uint8_t status = HATBUS_OK;
                    if (cmd.len < sizeof(hatbus_flag_t)) {
                        status = HATBUS_ERR_BAD_ARG;
                    } else if (cmd.payload[0] && hat::net::update_in_progress()) {
                        status = HATBUS_ERR_BUSY;
                    } else {
                        hat::net::on_pairing_cmd(cmd.payload[0] != 0);
                    }
                    hatlink::send_ack(cmd.type, cmd.seq, status);
                    break;
                }

                case HATBUS_CMD_SET_NAME: {
                    // [hat_net hook] device name from the panel. Validated
                    // here, stored by hat_net's MQTT task (NVS), which then
                    // re-sends EVT_NET with the new name. Copy + bit only.
                    uint8_t status = HATBUS_OK;
                    hatbus_set_name_t n = {};
                    if (cmd.len < sizeof(n)) {
                        status = HATBUS_ERR_BAD_ARG;
                    } else {
                        memcpy(&n, cmd.payload, sizeof(n));
                        if (!hat::net::valid_device_name(n.name, sizeof(n.name))) {
                            status = HATBUS_ERR_BAD_ARG;
                        } else if (hat::net::update_in_progress()) {
                            status = HATBUS_ERR_BUSY;
                        } else {
                            hat::net::on_set_name(n.name);
                        }
                    }
                    hatlink::send_ack(cmd.type, cmd.seq, status);
                    break;
                }

                case HATBUS_CMD_OTA_ACK:
                    // Panel's answer during a panel firmware transfer —
                    // handed to hat_net (zero-timeout queue). Never ACKed.
                    if (cmd.len >= sizeof(hatbus_ota_ack_t)) {
                        hatbus_ota_ack_t a;
                        memcpy(&a, cmd.payload, sizeof(a));
                        hat::net::on_panel_ota_ack(a);
                    }
                    break;

                case HATBUS_CMD_LOG:
                    // [hat_net hook] panel log line -> MQTT {site}/{id}/x/log.
                    // Slot copy under a spinlock, never waits; never ACKed.
                    hat::net::on_panel_log(cmd.payload, cmd.len);
                    break;

                default:
                    ESP_LOGW(TAG, "unknown HAT Bus command 0x%02X", cmd.type);
                    hatlink::send_ack(cmd.type, cmd.seq, HATBUS_ERR_UNSUPPORTED);
                    break;
                }
            }
            if (want_full_sync) send_full_sync();

            // Setting `light_type` changed (console, MQTT or the panel):
            // switch over, light off, tell the panel and MQTT.
            if (hat::light::ready() && hat::net::light_type() != hat::light::type()) {
                hat::light::set_type(hat::net::light_type());
                hatbus_light_t l;
                hat::light::wire(&l);
                hatlink::send_light(l);
            }

            // ---- [hat_net hook] network -> panel ----
            // Snapshots / zero-timeout queues only; the frames go out from
            // here so all UART TX stays on this task.
            {
                hatbus_net_t nt;
                if (hat::net::take_net(&nt, false)) hatlink::send_net(nt);
                hatbus_clock_t ck;
                if (hat::net::take_clock(&ck, false)) hatlink::send_clock(ck);
                bool pa = false;
                char pt[HATBUS_PAIRING_MAX];
                if (hat::net::take_pairing(&pa, pt, sizeof(pt), false)) {
                    hatlink::send_pairing(pa, pt);
                }
                hatbus_ota_status_t os;
                for (int k = 0; k < 4 && hat::net::take_ota_status(&os); ++k) {
                    hatlink::send_ota_status(os);
                }
                hatbus_flag_t lc = {};
                if (hat::net::take_log_ctrl(&lc.value, false)) {
                    hatlink::send_raw(HATBUS_LOG_CTRL, &lc, sizeof(lc));
                }
                hatbus_wifi_join_state_t wj;
                if (hat::net::take_wifi_join(&wj, false)) {
                    hatlink::send_raw(HATBUS_EVT_WIFI_JOIN, &wj, sizeof(wj));
                }
                // Wi-Fi scan result: one page per tick, only with room in
                // the TX ring.
                if (hatlink::tx_free() >= HATBUS_MAX_FRAME + 1024) {
                    static hatbus_wifi_scan_t ws;
                    uint8_t ws_len = 0;
                    if (hat::net::take_wifi_scan_page(&ws, &ws_len)) {
                        hatlink::send_raw(HATBUS_EVT_WIFI_SCAN, &ws, ws_len);
                    }
                }
                // Panel firmware frames: at most two per tick and only
                // while the UART TX ring has room, so uart_write_bytes()
                // never waits for the wire.
                static hat::net::BusFrame pf;
                for (int k = 0; k < 2 &&
                                hatlink::tx_free() >= HATBUS_MAX_FRAME + 1024 &&
                                hat::net::take_panel_frame(&pf); ++k) {
                    hatlink::send_raw(pf.type, pf.payload, pf.len);
                }
            }
        }
#endif

        // Hard direction lockout: if every active leg already has the
        // soft endstop for this direction *and* sits inside the margin,
        // the press does literally nothing — we don't even start a ramp.
        // This is what stops "press DOWN at the bottom" from re-running
        // the inrush every time. Lockout clears the moment any leg backs
        // off (or the user drives the other direction).
        auto direction_blocked = [&](int dir) -> bool {
            for (int i = 0; i < manual::NUM_LEGS; ++i) {
                if (((active_mask >> i) & 1) == 0) continue;
                const auto& s = leg_state[i];
                if (dir > 0) {
                    if (!s.soft_top_known) return false;
                    if (enc[i] < s.soft_top_enc - manual::SOFT_ENDSTOP_MARGIN) return false;
                } else {
                    if (!s.soft_bot_known) return false;
                    if (enc[i] > s.soft_bot_enc + manual::SOFT_ENDSTOP_MARGIN) return false;
                }
            }
            return true;
        };

        // Compute the requested target from buttons. A fault hold, a halt
        // or a duty-cycle rest overrides everything — the table stays
        // parked until the chips recover / the motors have rested.
        int requested_target = 0;
        if (!fault_hold && !duty_rest) {
            if      (up && !down) requested_target =  manual::MOVE_PERCENT;
            else if (down && !up) requested_target = -manual::MOVE_PERCENT;
        }

        // Apply hard lockout. Log once per press-edge so the user gets a
        // single "ignored" message instead of spam.
        static bool prev_up_locked   = false;
        static bool prev_down_locked = false;
        const bool up_locked   = up   && requested_target > 0 && direction_blocked(+1);
        const bool down_locked = down && requested_target < 0 && direction_blocked(-1);
        if (up_locked && !prev_up_locked) {
            ESP_LOGW(TAG, ">>> UP press ignored — every leg already at the TOP soft endstop");
        }
        if (down_locked && !prev_down_locked) {
            ESP_LOGW(TAG, ">>> DOWN press ignored — every leg already at the BOTTOM soft endstop");
        }
        prev_up_locked   = up_locked;
        prev_down_locked = down_locked;
        if (up_locked || down_locked) requested_target = 0;

        // PI compensation reset on requested-target change. We rebase each
        // leg back to MOVE_PERCENT and stamp the encoder positions so the
        // next velocity sample is taken from a fresh window.
        if (requested_target != last_requested) {
            pi_request_change_ms = now;
            pi_last_update_ms    = now;
            for (int i = 0; i < manual::NUM_LEGS; ++i) {
                pi_duty[i]        = manual::MOVE_PERCENT;
                pi_prev_enc[i]    = enc[i];
                pi_velocity_tps[i] = 0;
            }
            // On a *new press* (going from idle to non-zero target),
            // reset the per-press diagnostics so each press logs fresh
            // stats. On release (non-zero → 0) we leave them in place
            // until the summary log fires.
            if (requested_target != 0 && last_requested == 0) {
                for (int i = 0; i < manual::NUM_LEGS; ++i) {
                    press_min_duty[i]          = manual::MOVE_PERCENT;
                    press_max_ma[i]            = 0;
                    press_trim_integral_ms[i]  = 0;
                }
                press_last_sample_ms = now;
            }
        }

        // Encoder velocity sample — slow cadence, used by the status log
        // only. The duty trim below is now driven by *position* lead, not
        // velocity error, but having ticks/s per leg in the log is still
        // useful for diagnosing how hard each leg is actually pulling.
        if (requested_target != 0 &&
            (now - pi_last_update_ms) >= manual::PI_UPDATE_MS) {
            const int dt_ms = static_cast<int>(now - pi_last_update_ms);
            for (int i = 0; i < manual::NUM_LEGS; ++i) {
                if (((active_mask >> i) & 1) == 0) continue;
                const long delta = enc[i] - pi_prev_enc[i];
                pi_velocity_tps[i] = static_cast<int>((delta * 1000) / dt_ms);
                pi_prev_enc[i]     = enc[i];
            }
            pi_last_update_ms = now;
        }

        // Position-tracking duty trim — runs every iteration while the
        // user is holding a direction. The leg currently *behind* in the
        // travel direction sets the pace (duty = MOVE_PERCENT); every
        // other leg's duty is reduced in proportion to how many encoder
        // ticks it's ahead. Without this, fast legs run at 100 % the
        // whole stroke and drift ~100 ticks ahead by end-of-travel, so
        // the table tilts and the on-release leveling has to fight back.
        if (requested_target != 0) {
            const int dir = (requested_target > 0) ? 1 : -1;
            long ref_pos = (dir > 0) ? LONG_MAX : LONG_MIN;
            bool any_active = false;
            for (int i = 0; i < manual::NUM_LEGS; ++i) {
                if (((active_mask >> i) & 1) == 0) continue;
                if (leg_state[i].stall_lockout_dir != 0) continue;
                any_active = true;
                if (dir > 0) { if (enc[i] < ref_pos) ref_pos = enc[i]; }
                else         { if (enc[i] > ref_pos) ref_pos = enc[i]; }
            }
            if (any_active) {
                for (int i = 0; i < manual::NUM_LEGS; ++i) {
                    if (((active_mask >> i) & 1) == 0) continue;
                    if (leg_state[i].stall_lockout_dir != 0) continue;
                    long lead = (enc[i] - ref_pos) * dir;
                    if (lead < 0) lead = 0;
                    long trim = (lead * manual::POS_KP_NUM) / manual::POS_KP_DEN;
                    if (trim > manual::POS_TRIM_MAX_PCT)
                        trim = manual::POS_TRIM_MAX_PCT;
                    int new_duty = manual::MOVE_PERCENT - static_cast<int>(trim);
                    if (new_duty < manual::POS_DUTY_MIN_PCT)
                        new_duty = manual::POS_DUTY_MIN_PCT;
                    if (new_duty > manual::MOVE_PERCENT)
                        new_duty = manual::MOVE_PERCENT;
                    pi_duty[i] = new_duty;
                }
            }
        }

        // Per-press diagnostics sampling — tracks the deepest trim, peak
        // current, and time-integrated duty trim per leg. Runs every loop
        // iteration while a press is active. The trim integral is in
        // "percent × ms" — a leg that spent 1 second at 90 %% (10 %% trim)
        // shows 10 000; same time at 80 %% shows 20 000. High trim
        // integral on a single leg correlates with extra DRV heat.
        if (requested_target != 0) {
            const int dt_ms = static_cast<int>(now - press_last_sample_ms);
            if (dt_ms > 0) {
                for (int i = 0; i < manual::NUM_LEGS; ++i) {
                    if (((active_mask >> i) & 1) == 0) continue;
                    if (pi_duty[i] < press_min_duty[i]) press_min_duty[i] = pi_duty[i];
                    if (ma[i] > press_max_ma[i])       press_max_ma[i]    = ma[i];
                    const int trim = manual::MOVE_PERCENT - pi_duty[i];
                    if (trim > 0) press_trim_integral_ms[i] += trim * dt_ms;
                }
            }
            press_last_sample_ms = now;
        }

        // Calibration-aware blocking: in the *calibration phase* for a
        // direction (= some leg still missing its endpoint), each leg
        // runs to its own stall independently — anti-tilt is OFF so the
        // table can level itself by letting all four legs reach their
        // physical limits in turn. Once every leg has the endpoint for
        // this direction (= "calibrated"), full anti-tilt kicks in: any
        // single leg approaching its known limit stops the whole table
        // together.
        bool dir_calibrated = false;
        if (requested_target != 0) {
            dir_calibrated = true;
            for (int i = 0; i < manual::NUM_LEGS; ++i) {
                if (((active_mask >> i) & 1) == 0) continue;
                const auto& s = leg_state[i];
                if (requested_target > 0 && !s.soft_top_known) { dir_calibrated = false; break; }
                if (requested_target < 0 && !s.soft_bot_known) { dir_calibrated = false; break; }
            }
        }

        // Per-leg target: drive at requested_target unless this leg is
        // individually blocked. We track soft-endstop blocks separately
        // from stall-lockouts because they trigger different anti-tilt
        // behavior (see below).
        int  leg_target[manual::NUM_LEGS] = {0, 0, 0, 0};
        bool any_stall_locked = false;
        [[maybe_unused]] bool mm_blocked_up   = false;   // clamped by the mm soft limit, not
        [[maybe_unused]] bool mm_blocked_down = false;   //   the physical endstop
        const int direction = (requested_target > 0) ? 1 : (requested_target < 0) ? -1 : 0;
        for (int i = 0; i < manual::NUM_LEGS; ++i) {
            if (((active_mask >> i) & 1) == 0) continue;
            // Per-leg PI-adjusted duty. Slowest leg stays at MOVE_PERCENT,
            // others sit somewhere between PI_DUTY_MIN and MOVE_PERCENT.
            leg_target[i] = direction * pi_duty[i];
            const auto& s = leg_state[i];
            bool soft_blocked = false;
            bool stall_blocked = false;
            if (requested_target > 0) {
                if (s.soft_top_known && enc[i] >= s.soft_top_enc - manual::SOFT_ENDSTOP_MARGIN) soft_blocked = true;
                if (s.stall_lockout_dir > 0) stall_blocked = true;
            } else if (requested_target < 0) {
                if (s.soft_bot_known && enc[i] <= s.soft_bot_enc + manual::SOFT_ENDSTOP_MARGIN) soft_blocked = true;
                if (s.stall_lockout_dir < 0) stall_blocked = true;
            }
#if CTRL_VIA_HATBUS
            // Configured (mm) soft limits — a second, tighter clamp inside
            // the physical envelope. Applied ONLY on a fully calibrated
            // leg: during a calibration drive the physical stop IS the
            // destination, and clamping there once locked the table under
            // its (stale) soft_max with no way to ever capture the top
            // (field bug 2026-07-07). A limits-config bypass lifts the
            // clamp for its direction for the session.
            if (s.soft_bot_known && s.soft_top_known && requested_target != 0) {
                if (requested_target > 0 &&
                    !(limits_session && bypass_up) &&
                    cfg::soft_max_mm < env_max_mm() &&
                    enc[i] >= mm_to_leg_ticks(i, cfg::soft_max_mm)) {
                    soft_blocked  = true;
                    mm_blocked_up = true;
                } else if (requested_target < 0 &&
                           !(limits_session && bypass_down) &&
                           cfg::soft_min_mm > env_min_mm() &&
                           enc[i] <= mm_to_leg_ticks(i, cfg::soft_min_mm)) {
                    soft_blocked    = true;
                    mm_blocked_down = true;
                }
            }
#endif
            if (soft_blocked || stall_blocked) {
                leg_target[i] = 0;
            }
#if CTRL_VIA_HATBUS
            const bool lim_up_active   = !(limits_session && bypass_up);
            const bool lim_down_active = !(limits_session && bypass_down);
#else
            [[maybe_unused]] const bool lim_up_active   = false;
            [[maybe_unused]] const bool lim_down_active = false;
#endif
            // Approach governor: glide into known stop points instead of
            // running full duty until the hard cut. Uses the nearest stop
            // in the drive direction — physical endstop margin or the
            // configured mm soft limit.
            if (leg_target[i] != 0) {
                long stop_enc = 0;
                bool have_stop = false;
                if (requested_target > 0) {
                    if (s.soft_top_known) {
                        stop_enc  = s.soft_top_enc - manual::SOFT_ENDSTOP_MARGIN;
                        have_stop = true;
                    }
#if CTRL_VIA_HATBUS
                    if (s.soft_bot_known && s.soft_top_known && lim_up_active &&
                        cfg::soft_max_mm < env_max_mm()) {
                        const long lim = mm_to_leg_ticks(i, cfg::soft_max_mm);
                        if (!have_stop || lim < stop_enc) stop_enc = lim;
                        have_stop = true;
                    }
#endif
                    if (have_stop) {
                        const long d = stop_enc - enc[i];
                        if (d >= 0 && d < manual::APPROACH_ZONE_TICKS) {
                            int cap = manual::APPROACH_MIN_PCT +
                                      (int)(d / manual::APPROACH_DIV);
                            if (leg_target[i] > cap) leg_target[i] = cap;
                        }
                    }
                } else if (requested_target < 0) {
                    if (s.soft_bot_known) {
                        stop_enc  = s.soft_bot_enc + manual::SOFT_ENDSTOP_MARGIN;
                        have_stop = true;
                    }
#if CTRL_VIA_HATBUS
                    if (s.soft_bot_known && s.soft_top_known && lim_down_active &&
                        cfg::soft_min_mm > env_min_mm()) {
                        const long lim = mm_to_leg_ticks(i, cfg::soft_min_mm);
                        if (!have_stop || lim > stop_enc) stop_enc = lim;
                        have_stop = true;
                    }
#endif
                    if (have_stop) {
                        const long d = enc[i] - stop_enc;
                        if (d >= 0 && d < manual::APPROACH_ZONE_TICKS) {
                            int cap = manual::APPROACH_MIN_PCT +
                                      (int)(d / manual::APPROACH_DIV);
                            if (leg_target[i] < -cap) leg_target[i] = -cap;
                        }
                    }
                }
            }
            if (stall_blocked) any_stall_locked = true;
        }

        // Anti-tilt: only triggers on *unexpected* stall events (safety),
        // not on planned soft-endstop approaches. Reaching a soft endpoint
        // is the desired self-levelling behavior at end-of-stroke — each
        // leg stops at its own limit, so the table flattens itself when
        // driven all the way down (or up). Stalls during calibrated drive
        // mean something went wrong (mechanism drift, jam) and we coast
        // every leg together.
        if (dir_calibrated && any_stall_locked) {
            for (int i = 0; i < manual::NUM_LEGS; ++i) leg_target[i] = 0;
        }

        // Clear per-leg lockout once the user releases the locked direction.
        for (int i = 0; i < manual::NUM_LEGS; ++i) {
            if (leg_state[i].stall_lockout_dir > 0 && !up)
                leg_state[i].stall_lockout_dir = 0;
            if (leg_state[i].stall_lockout_dir < 0 && !down)
                leg_state[i].stall_lockout_dir = 0;
        }

        // Log the requested target on user transition. Also tell the user
        // explicitly when the press hits an end-of-travel block so they
        // know "nothing happens because we are at the limit, press the
        // other direction to back off".
        if (requested_target != last_requested) {
            const char* mode = (requested_target == 0) ? "release" :
                               dir_calibrated         ? "calibrated (anti-tilt)" :
                                                        "calibration phase (per-leg)";
            ESP_LOGI(TAG, ">>> requested velocity = %+d %%   [%s]",
                     requested_target, mode);

            // On release: print the per-press diagnostics. min_duty shows
            // how deep position-tracking trimmed each leg; trim·ms shows
            // how *long* it was trimmed (percent·ms); peak mA is the
            // worst current spike seen during the press. A leg with low
            // min_duty + high trim·ms + high peak mA is the hot one.
            if (requested_target == 0 && last_requested != 0) {
                ESP_LOGI(TAG, "    press summary  (min duty / trim·ms / peak mA)");
                for (int i = 0; i < manual::NUM_LEGS; ++i) {
                    if (((active_mask >> i) & 1) == 0) continue;
                    ESP_LOGI(TAG, "        L%d  %3d %%  %6d %%·ms  %5d mA",
                             i + 1,
                             press_min_duty[i],
                             press_trim_integral_ms[i],
                             press_max_ma[i]);
                }
            }

            // Detect "press would do nothing" — every active leg already
            // has its target = 0 because of soft endstops or lockouts.
            if (requested_target != 0) {
                bool every_leg_blocked = true;
                for (int i = 0; i < manual::NUM_LEGS; ++i) {
                    if (((active_mask >> i) & 1) == 0) continue;
                    if (leg_target[i] != 0) { every_leg_blocked = false; break; }
                }
                if (every_leg_blocked) {
                    const char* dir_word = requested_target > 0 ? "UP" : "DOWN";
                    const char* other    = requested_target > 0 ? "DOWN" : "UP";
                    ESP_LOGW(TAG, "    table is at the %s end-of-travel — press %s to back off",
                             dir_word, other);
#if CTRL_VIA_HATBUS
                    // Stuck specifically at the *configured* soft limit
                    // while the panel edits limits and hasn't granted the
                    // bypass yet → prompt the user on the panel.
                    if (limits_session) {
                        if (requested_target > 0 && mm_blocked_up && !bypass_up) {
                            hatlink::send_limit_hit(HATBUS_LIMIT_HIT_UPPER);
                        } else if (requested_target < 0 && mm_blocked_down && !bypass_down) {
                            hatlink::send_limit_hit(HATBUS_LIMIT_HIT_LOWER);
                        }
                    }
#endif
                }
            }

            // ---- Leveling state machine edges ----
            // Release: arm leveling in the just-finished direction so the
            // slower legs can catch up to the leg that travelled the
            // farthest. New press: cancel any in-flight leveling — user
            // has taken over. Skip leveling entirely when the spread is
            // already small — natural ramp-down handles it without the
            // jerk that comes from briefly powering some legs but not
            // others.
            if (requested_target == 0 && last_requested != 0) {
                long min_enc = LONG_MAX, max_enc = LONG_MIN;
                for (int i = 0; i < manual::NUM_LEGS; ++i) {
                    if (((active_mask >> i) & 1) == 0) continue;
                    if (enc[i] < min_enc) min_enc = enc[i];
                    if (enc[i] > max_enc) max_enc = enc[i];
                }
                const long variance = max_enc - min_enc;
                if (variance < manual::LEVELING_VAR_DEADBAND_TICKS) {
                    ESP_LOGI(TAG,
                             ">>> release: spread %ld ticks within deadband — natural coast",
                             variance);
                } else {
                    leveling_dir            = last_requested > 0 ? 1 : -1;
                    leveling_active         = true;
                    leveling_start_ms       = now;
                    lev_prog_last_check_ms  = now;
                    for (int i = 0; i < manual::NUM_LEGS; ++i) {
                        lev_prog_prev_enc[i]       = enc[i];
                        lev_prog_no_progress_ms[i] = 0;
                    }
                    ESP_LOGI(TAG,
                             ">>> leveling armed (spread %ld ticks, catch up to the %s leg, dir=%s)",
                             variance,
                             leveling_dir > 0 ? "highest" : "lowest",
                             leveling_dir > 0 ? "UP"      : "DOWN");
                }
            } else if (requested_target != 0 && leveling_active) {
                leveling_active = false;
                ESP_LOGI(TAG, ">>> leveling cancelled (new press)");
            }
            last_requested = requested_target;
        }

        // ---- Position leveling override ----
        // While armed: re-evaluate leveling_target every iteration as
        // max(enc) for UP or min(enc) for DOWN, and push slower legs
        // toward it at LEVELING_DUTY_PCT. Stops once every leg is within
        // LEVELING_MARGIN_TICKS of the moving target. Respects soft
        // endstops (won't drive past a known limit) and aborts on any
        // unexpected stall (safety — table would tilt otherwise).
        if (leveling_active) {
            if ((now - leveling_start_ms) > manual::LEVELING_TIMEOUT_MS) {
                leveling_active = false;
                ESP_LOGW(TAG, ">>> leveling timeout after %d ms",
                         manual::LEVELING_TIMEOUT_MS);
            } else {
                long target = (leveling_dir > 0) ? LONG_MIN : LONG_MAX;
                for (int i = 0; i < manual::NUM_LEGS; ++i) {
                    if (((active_mask >> i) & 1) == 0) continue;
                    if (leveling_dir > 0) {
                        if (enc[i] > target) target = enc[i];
                    } else {
                        if (enc[i] < target) target = enc[i];
                    }
                }
                leveling_target = target;

                bool all_at_target = true;
                bool any_stalled   = false;
                for (int i = 0; i < manual::NUM_LEGS; ++i) {
                    if (((active_mask >> i) & 1) == 0) continue;
                    if (leg_state[i].stall_lockout_dir != 0) any_stalled = true;

                    // Proportional duty: leg far from target sprints,
                    // leg near target walks. Inside margin → 0 (done).
                    long delta = (leveling_dir > 0) ? (target - enc[i])
                                                    : (enc[i] - target);
                    int desired = 0;
                    if (delta > manual::LEVELING_MARGIN_TICKS) {
                        long mag = (delta * manual::LEVELING_KP_NUM)
                                 / manual::LEVELING_KP_DEN;
                        if (mag > manual::LEVELING_DUTY_MAX_PCT)
                            mag = manual::LEVELING_DUTY_MAX_PCT;
                        if (mag < 0) mag = 0;
                        desired = leveling_dir * static_cast<int>(mag);
                    }
                    // Respect soft endstops (don't drive past a known
                    // limit just to chase the target) and stall lockouts.
                    const auto& s = leg_state[i];
                    if (desired > 0) {
                        if (s.soft_top_known &&
                            enc[i] >= s.soft_top_enc - manual::SOFT_ENDSTOP_MARGIN)
                            desired = 0;
                        if (s.stall_lockout_dir > 0) desired = 0;
                    } else if (desired < 0) {
                        if (s.soft_bot_known &&
                            enc[i] <= s.soft_bot_enc + manual::SOFT_ENDSTOP_MARGIN)
                            desired = 0;
                        if (s.stall_lockout_dir < 0) desired = 0;
                    }
                    leg_target[i] = desired;
                    if (desired != 0) all_at_target = false;
                }
                // Fast stuck-leg safety: if a commanded leg's encoder
                // hasn't moved enough over the last
                // LEVELING_PROGRESS_TIMEOUT_MS, it's pressed against
                // something (almost always an un-captured physical
                // endstop). Aborting now stops the DRV chip from baking
                // before STALL_TRIP_MS confirms it as a stall.
                bool any_stuck = false;
                int  stuck_leg = -1;
                if (now - lev_prog_last_check_ms >= manual::LEVELING_PROGRESS_PERIOD_MS) {
                    const int dt_ms = static_cast<int>(now - lev_prog_last_check_ms);
                    for (int i = 0; i < manual::NUM_LEGS; ++i) {
                        if (((active_mask >> i) & 1) == 0) continue;
                        if (leg_target[i] == 0) {
                            // Not commanded → no expectation, hold counter.
                            lev_prog_no_progress_ms[i] = 0;
                            lev_prog_prev_enc[i]       = enc[i];
                            continue;
                        }
                        long delta = enc[i] - lev_prog_prev_enc[i];
                        if (delta < 0) delta = -delta;
                        if (delta < manual::LEVELING_PROGRESS_MIN_TICKS) {
                            lev_prog_no_progress_ms[i] += dt_ms;
                            if (lev_prog_no_progress_ms[i] >= manual::LEVELING_PROGRESS_TIMEOUT_MS) {
                                any_stuck = true;
                                stuck_leg = i;
                            }
                        } else {
                            lev_prog_no_progress_ms[i] = 0;
                        }
                        lev_prog_prev_enc[i] = enc[i];
                    }
                    lev_prog_last_check_ms = now;
                }

                if (any_stalled) {
                    leveling_active = false;
                    for (int i = 0; i < manual::NUM_LEGS; ++i) leg_target[i] = 0;
                    ESP_LOGW(TAG, ">>> leveling aborted (stall during catchup)");
                } else if (any_stuck) {
                    leveling_active = false;
                    for (int i = 0; i < manual::NUM_LEGS; ++i) leg_target[i] = 0;
                    ESP_LOGW(TAG,
                             ">>> leveling aborted (L%d not making progress — likely at uncaptured endstop)",
                             stuck_leg + 1);
                } else if (all_at_target) {
                    leveling_active = false;
                    ESP_LOGI(TAG, ">>> leveling complete at enc=%ld (%lld ms)",
                             leveling_target,
                             (long long)(now - leveling_start_ms));
                }
            }
        }

#if CTRL_VIA_HATBUS
        // ---- Goto-preset controller ----
        // A trapezoidal profile advances a floating setpoint (rel ticks
        // above each leg's bottom stop); every leg runs PI + velocity
        // feedforward against that same moving plane. Levelness is held
        // continuously — legs are never compared against each other, only
        // against the plane — and the profile's built-in decel shapes a
        // soft, simultaneous arrival with a short bounded settle phase.
        if (goto_active) {
            if (requested_target != 0) {
                goto_abort("manual override");
            } else if ((now - goto_start_ms) > desk::GOTO_TIMEOUT_MS) {
                goto_abort("timeout");
            } else {
                const float dt   = (float)loop_dt_ms / 1000.0f;
                const float dirf = (float)goto_dir;
                const float v_max  = goto_dir > 0 ? desk::GOTO_V_MAX_UP_TPS
                                                  : desk::GOTO_V_MAX_DOWN_TPS;
                const float v_full = goto_dir > 0 ? desk::GOTO_V_FULL_UP_TPS
                                                  : desk::GOTO_V_FULL_DOWN_TPS;

                // Advance the profile: accel-limited ramp up, cruise at
                // v_max, decel governed by sqrt(2·a·remaining).
                if (!goto_settling) {
                    const float remaining =
                        ((float)goto_tgt_rel - goto_prof_pos) * dirf;
                    if (remaining <= 1.0f) {
                        goto_prof_pos  = (float)goto_tgt_rel;
                        goto_prof_vel  = 0.0f;
                        goto_settling  = true;
                        goto_settle_ms = now;
                    } else {
                        float v_lim = sqrtf(2.0f * desk::GOTO_DECEL_TPS2 * remaining);
                        float v = goto_prof_vel + desk::GOTO_ACCEL_TPS2 * dt;
                        if (v > v_max) v = v_max;
                        if (v > v_lim) v = v_lim;
                        if (v < desk::GOTO_V_CRAWL_TPS) v = desk::GOTO_V_CRAWL_TPS;
                        goto_prof_vel = v;
                        goto_prof_pos += dirf * v * dt;
                        // The setpoint never passes the target.
                        if (((float)goto_tgt_rel - goto_prof_pos) * dirf < 0.0f)
                            goto_prof_pos = (float)goto_tgt_rel;
                    }
                }

                bool all_done  = true;
                float worst_lag = 0.0f;
                for (int i = 0; i < manual::NUM_LEGS; ++i) {
                    if (((active_mask >> i) & 1) == 0) continue;
                    const float sp  = (float)leg_state[i].soft_bot_enc + goto_prof_pos;
                    const float err = sp - (float)enc[i];   // + = leg must go up
                    const float lag = err * dirf;           // + = behind the plane
                    if (lag > worst_lag) worst_lag = lag;

                    if (goto_leg_done[i]) {
                        leg_target[i] = 0;
                        continue;
                    }
                    if (goto_settling &&
                        (err < 0 ? -err : err) <= (float)desk::GOTO_DONE_TICKS) {
                        goto_leg_done[i] = true;
                        leg_target[i]    = 0;
                        continue;
                    }
                    all_done = false;

                    // Velocity feedforward + P (with a small deadband
                    // against dither) + clamped I for the standing load
                    // asymmetry.
                    float duty = dirf * (goto_prof_vel / v_full) * 100.0f;
                    if (err > desk::GOTO_ERR_DB_TICKS ||
                        err < -desk::GOTO_ERR_DB_TICKS) {
                        duty += err * desk::GOTO_KP_PCT_PER_TICK;
                    }
                    goto_integ[i] += err * dt;
                    float iterm = desk::GOTO_KI_PCT_PER_TICK_S * goto_integ[i];
                    if (iterm > desk::GOTO_I_CLAMP_PCT) {
                        iterm = desk::GOTO_I_CLAMP_PCT;
                        goto_integ[i] = iterm / desk::GOTO_KI_PCT_PER_TICK_S;
                    } else if (iterm < -desk::GOTO_I_CLAMP_PCT) {
                        iterm = -desk::GOTO_I_CLAMP_PCT;
                        goto_integ[i] = iterm / desk::GOTO_KI_PCT_PER_TICK_S;
                    }
                    duty += iterm;

                    // Never reverse against the move — a leg ahead of the
                    // plane just waits at 0 (the worm gear holds it).
                    if (goto_dir > 0) {
                        if (duty < 0.0f)   duty = 0.0f;
                        if (duty > 100.0f) duty = 100.0f;
                    } else {
                        if (duty > 0.0f)    duty = 0.0f;
                        if (duty < -100.0f) duty = -100.0f;
                    }
                    int desired = (int)(duty + (duty >= 0.0f ? 0.5f : -0.5f));
                    // Physical endstop margins stay inviolable.
                    const auto& st = leg_state[i];
                    if (desired > 0 && st.soft_top_known &&
                        enc[i] >= st.soft_top_enc - manual::SOFT_ENDSTOP_MARGIN) desired = 0;
                    if (desired < 0 && st.soft_bot_known &&
                        enc[i] <= st.soft_bot_enc + manual::SOFT_ENDSTOP_MARGIN) desired = 0;
                    leg_target[i] = desired;
                }

                // A leg this far behind the plane is obstructed or
                // overloaded — stop the whole move rather than tilt.
                if (worst_lag > (float)desk::GOTO_LAG_ABORT_TICKS) {
                    goto_abort("leg lagging — obstruction?");
                    for (int i = 0; i < manual::NUM_LEGS; ++i) leg_target[i] = 0;
                } else if (goto_settling) {
                    if (all_done) {
                        goto_active = false;
                        ESP_LOGI(TAG, ">>> goto complete at %u mm (%lld ms)",
                                 current_height_mm(enc),
                                 (long long)(now - goto_start_ms));
                    } else if ((now - goto_settle_ms) > desk::GOTO_SETTLE_TIMEOUT_MS) {
                        goto_active = false;
                        ESP_LOGW(TAG, ">>> goto settled with residual error at %u mm",
                                 current_height_mm(enc));
                    }
                }
            }
            if (!goto_active) {
                for (int i = 0; i < manual::NUM_LEGS; ++i) {
                    if (requested_target == 0) leg_target[i] = 0;
                }
            }
        }
#endif

        // Apply per-leg targets on transition.
        for (int i = 0; i < manual::NUM_LEGS; ++i) {
            if (((active_mask >> i) & 1) == 0) continue;
            if (leg_target[i] != last_leg_target[i]) {
                if (leg_target[i] != 0) drv[i].clear_fault();
                motors[i].set_target_velocity(leg_target[i]);
                last_leg_target[i] = leg_target[i];
            }
        }

        // Tick all motors — advance ramps in lock-step, by measured time.
        for (int i = 0; i < manual::NUM_LEGS; ++i) {
            if ((active_mask >> i) & 1) motors[i].tick(loop_dt_ms);
        }

        // (Motion-stop NVS snapshot disabled along with the rest of the
        // calibration persistence — see note near cal::open().)

        // Per-leg stall detection. On trip we only coast *that* one leg
        // and capture its endpoint — other legs keep going so each can
        // reach its own end-of-stroke during calibration. Anti-tilt for
        // calibrated directions is enforced earlier via the per-leg target
        // logic, not here.
        for (int i = 0; i < manual::NUM_LEGS; ++i) {
            if (((active_mask >> i) & 1) == 0) continue;
            auto& s = leg_state[i];
            const int cur_vel = motors[i].current_velocity();
            const int abs_vel = cur_vel < 0 ? -cur_vel : cur_vel;

            // Stall guard: don't false-trip during the initial transient
            // after a press. Heavy table load against worm-gear static
            // friction can pull >2.8 A while encoder is still spinning up,
            // which would otherwise look like a stall.
            const bool past_stall_guard =
                (now - pi_request_change_ms) >= manual::STALL_GUARD_MS;
            if (past_stall_guard && abs_vel >= manual::STALL_DUTY_THRESHOLD_PCT) {
                if (now - s.stall_last_check_ms >= manual::STALL_CHECK_PERIOD_MS) {
                    long delta = enc[i] - s.stall_last_check_enc;
                    if (delta < 0) delta = -delta;
                    if (delta >= manual::STALL_MIN_TICKS_PER_WIN) {
                        s.stall_streak_ms = 0;
                    } else {
                        s.stall_streak_ms += static_cast<int>(now - s.stall_last_check_ms);
                        const bool streak_done      = s.stall_streak_ms >= manual::STALL_TRIP_MS;
                        const bool current_confirms = (ma[i] >= manual::STALL_CURRENT_MA);
                        if (streak_done) {
                            s.stall_lockout_dir = cur_vel > 0 ? 1 : -1;
                            motors[i].coast();
                            last_leg_target[i] = 0;
                            const long old_enc = enc[i];
                            // Known end vs. obstacle, see ENDSTOP_RECAPTURE_TOL.
                            const bool ends_known = s.soft_top_known && s.soft_bot_known;
                            const long end_err = old_enc - (cur_vel > 0 ? (long)s.soft_top_enc
                                                                        : (long)s.soft_bot_enc);
                            const long end_dist = end_err < 0 ? -end_err : end_err;
                            const bool obstacle = ends_known &&
                                                  end_dist > manual::ENDSTOP_RECAPTURE_TOL;
                            if (obstacle) {
                                ESP_LOGW(TAG, ">>> L%d stalled %ld ticks from its %s end - "
                                              "OBSTACLE, calibration kept",
                                         i + 1, end_err, cur_vel > 0 ? "top" : "bottom");
                            } else if (ends_known && end_dist > manual::ENDSTOP_DRIFT_WARN) {
                                ESP_LOGW(TAG, ">>> L%d %s end drifted %+ld ticks since "
                                              "the last capture",
                                         i + 1, cur_vel > 0 ? "top" : "bottom", end_err);
                            }
                            if (obstacle) {
                                // Leg is cut and locked out above; nothing is stored.
                            } else if (cur_vel > 0) {
                                s.soft_top_known = true;
                                s.soft_top_enc   = enc[i];
                                cal::save_endpoint(i, true, (int32_t)s.soft_top_enc);
                            } else {
                                if (enc_ok[i]) encs[i].set_position(0);
                                enc[i] = 0;
                                if (s.soft_top_known) {
                                    s.soft_top_enc -= old_enc;
                                    cal::save_endpoint(i, true, (int32_t)s.soft_top_enc);
                                }
                                s.soft_bot_known = true;
                                s.soft_bot_enc   = 0;
                                cal::save_endpoint(i, false, 0);
                                // Encoder was rebased — a queued snapshot
                                // with the pre-rebase value must not land
                                // after this write.
                                cal::drop_pending_pos();
                                cal::save_pos(i, 0);
                            }
                            ESP_LOGW(TAG, ">>> STALL on L%d %s end-of-stroke "
                                          "(vel=%+d%%, %ld ticks/%d ms, %d mA, %s) — "
                                          "old_enc=%ld  bot=%ld  top=%ld  stroke=%ld",
                                     i + 1,
                                     cur_vel > 0 ? "UP" : "DOWN",
                                     cur_vel, delta, manual::STALL_CHECK_PERIOD_MS,
                                     ma[i],
                                     current_confirms ? "current-confirmed" : "encoder-only",
                                     old_enc,
                                     (long)s.soft_bot_enc,
                                     (long)s.soft_top_enc,
                                     (long)(s.soft_top_known && s.soft_bot_known
                                            ? s.soft_top_enc - s.soft_bot_enc : 0));
                            s.stall_streak_ms = 0;
                            led_apply_state(led, LedState::STALLED);
#if CTRL_VIA_HATBUS
                            // A stall while a preset move is running means
                            // the model of the world is wrong — stop the
                            // whole maneuver, not just this leg. (Checked
                            // here because the per-loop lockout-clear would
                            // hide the flag before the goto block runs.)
                            if (goto_active) {
                                goto_abort("stall");
                                for (int k = 0; k < manual::NUM_LEGS; ++k) {
                                    if (((active_mask >> k) & 1) == 0) continue;
                                    motors[k].coast();
                                    last_leg_target[k] = 0;
                                }
                            }
#endif
                        }
                    }
                    s.stall_last_check_enc = enc[i];
                    s.stall_last_check_ms  = now;
                }
            } else {
                s.stall_streak_ms      = 0;
                s.stall_last_check_enc = enc[i];
                s.stall_last_check_ms  = now;
            }
        }

        // ---- No-motion output guard ----
        // Last-line thermal protection, deliberately independent of the
        // calibration data: power going out + encoder standing still for
        // NOMOTION_TRIP_MS = something is being pushed into something.
        // Cut that leg (lockout like a stall, but WITHOUT capturing an
        // endpoint) and stop any autonomous move.
        for (int i = 0; i < manual::NUM_LEGS; ++i) {
            if (((active_mask >> i) & 1) == 0) continue;
            auto& s = leg_state[i];
            const int cur_vel = motors[i].current_velocity();
            const int abs_vel = cur_vel < 0 ? -cur_vel : cur_vel;
            if (abs_vel < manual::NOMOTION_MIN_DUTY_PCT) {
                s.nomo_ms            = 0;
                s.nomo_prev_enc      = enc[i];
                s.nomo_last_check_ms = now;
                continue;
            }
            if (now - s.nomo_last_check_ms < manual::NOMOTION_CHECK_MS) continue;
            long d = enc[i] - s.nomo_prev_enc;
            if (d < 0) d = -d;
            if (d >= manual::NOMOTION_MIN_TICKS) {
                s.nomo_ms = 0;
            } else {
                s.nomo_ms += (int)(now - s.nomo_last_check_ms);
                if (s.nomo_ms >= manual::NOMOTION_TRIP_MS) {
                    ESP_LOGW(TAG, ">>> L%d driving %+d%% with NO encoder "
                                  "motion for %d ms — output cut "
                                  "(thermal protection)",
                             i + 1, cur_vel, s.nomo_ms);
                    s.stall_lockout_dir = cur_vel > 0 ? 1 : -1;
                    motors[i].coast();
                    last_leg_target[i] = 0;
                    s.nomo_ms = 0;
#if CTRL_VIA_HATBUS
                    if (goto_active) {
                        goto_abort("no motion — output guard");
                        for (int k = 0; k < manual::NUM_LEGS; ++k) {
                            if (((active_mask >> k) & 1) == 0) continue;
                            motors[k].coast();
                            last_leg_target[k] = 0;
                        }
                    }
#endif
                    if (leveling_active) {
                        leveling_active = false;
                        for (int k = 0; k < manual::NUM_LEGS; ++k) {
                            if (((active_mask >> k) & 1) == 0) continue;
                            motors[k].coast();
                            last_leg_target[k] = 0;
                        }
                        ESP_LOGW(TAG, ">>> leveling stopped by output guard");
                    }
                }
            }
            s.nomo_prev_enc      = enc[i];
            s.nomo_last_check_ms = now;
        }

        // One-shot calibration-complete announcement once every active
        // leg has both endpoints known.
        if (!calibration_announced) {
            bool all_calibrated = true;
            for (int i = 0; i < manual::NUM_LEGS; ++i) {
                if (((active_mask >> i) & 1) == 0) continue;
                if (!leg_state[i].soft_top_known || !leg_state[i].soft_bot_known) {
                    all_calibrated = false;
                    break;
                }
            }
            if (all_calibrated) {
                ESP_LOGI(TAG, ">>> calibration complete:");
                for (int i = 0; i < manual::NUM_LEGS; ++i) {
                    if (((active_mask >> i) & 1) == 0) continue;
                    const auto& s = leg_state[i];
                    ESP_LOGI(TAG, "    L%d stroke=%ld ticks  (bot=%ld, top=%ld)",
                             i + 1, s.soft_top_enc - s.soft_bot_enc,
                             s.soft_bot_enc, s.soft_top_enc);
                }
                calibration_announced = true;
                // A fresh calibration defines a fresh mm envelope. Keep the
                // user's soft limits (saved in NVS) but pull them inside it,
                // then push envelope + limits to the panel - a limit above
                // the new physical top must never stay on the display.
                clamp_limits_to_envelope("calibration");
#if CTRL_VIA_HATBUS
                send_full_sync();
#endif
            }
        }

        // LED state update — every iteration. Cheap (a couple of compares
        // and one led_strip_refresh on actual change), and gives instant
        // visual feedback on press, stall, and idle transitions.
        {
            int  ref_vel       = 0;
            bool any_stalled   = false;
            bool all_top_known = true;
            bool all_bot_known = true;
            for (int i = 0; i < manual::NUM_LEGS; ++i) {
                if (((active_mask >> i) & 1) == 0) continue;
                if (ref_vel == 0) ref_vel = motors[i].current_velocity();
                if (leg_state[i].stall_lockout_dir != 0) any_stalled = true;
                if (!leg_state[i].soft_top_known) all_top_known = false;
                if (!leg_state[i].soft_bot_known) all_bot_known = false;
            }
            LedState s;
            if      (halted)                            s = LedState::HALTED;
            else if (fault_hold || duty_rest)
                s = ((now / 500) & 1) ? LedState::COOL_OFF : LedState::COOL_ON;
            else if (any_stalled)                       s = LedState::STALLED;
            else if (ref_vel > 0)                       s = LedState::MOVING_UP;
            else if (ref_vel < 0)                       s = LedState::MOVING_DOWN;
            else if (all_top_known && all_bot_known)    s = LedState::IDLE_CAL;
            else                                        s = LedState::IDLE_UNCAL;
            if (s != last_led_state) {
                led_apply_state(led, s);
                last_led_state = s;
            }
        }

        // Status log (rate-limited).
        if (now - last_log_ms >= manual::LOG_PERIOD_MS) {
            last_log_ms = now;

            // Direction label from any active motor's velocity.
            int ref_vel = 0;
            for (int i = 0; i < manual::NUM_LEGS; ++i) {
                if ((active_mask >> i) & 1) { ref_vel = motors[i].current_velocity(); break; }
            }
            const char* dir_label = ref_vel > 0 ? "UP  " : ref_vel < 0 ? "DOWN" : "stop";

            char per_leg[256] = "";
            int  pos = 0;
            int  total_ma = 0;

            for (int i = 0; i < manual::NUM_LEGS; ++i) {
                if (((active_mask >> i) & 1) == 0) continue;
                const auto& s = leg_state[i];
                const int v = motors[i].current_velocity();
                total_ma += ma[i];

                // Per-leg flags: ! = stall-locked, T/B/TB = endpoints known
                char flags[6] = "";
                int fpos = 0;
                if (s.stall_lockout_dir != 0) flags[fpos++] = '!';
                if (s.soft_top_known)         flags[fpos++] = 'T';
                if (s.soft_bot_known)         flags[fpos++] = 'B';
                flags[fpos] = '\0';

                // Per-leg snippet: actual %, mA, enc, flags. If PI is
                // active for this iteration we also append the measured
                // velocity in ticks/s (handy to see which leg is slowest).
                pos += snprintf(per_leg + pos, sizeof(per_leg) - pos,
                                " L%d=%+d%%/%dmA/%ld",
                                i + 1, v, ma[i], enc[i]);
                if (requested_target != 0 && pi_velocity_tps[i] != 0) {
                    pos += snprintf(per_leg + pos, sizeof(per_leg) - pos,
                                    "/%dtps/%d%%",
                                    pi_velocity_tps[i], pi_duty[i]);
                }
                if (flags[0]) {
                    pos += snprintf(per_leg + pos, sizeof(per_leg) - pos,
                                    "/%s", flags);
                }
            }

            const char* mode_tag =
                requested_target == 0 ? "" :
                dir_calibrated        ? "" : " CAL";
            ESP_LOGI(TAG, "[%s%s] btn=%c%c tgt=%+d%% I=%dmA%s",
                     dir_label, mode_tag,
                     up   ? 'U' : '-',
                     down ? 'D' : '-',
                     requested_target, total_ma, per_leg);

            // (LED state already applied per-iteration above the status
            // log block — keeping that out of here avoids the 200 ms gap
            // between a press and a visible color change.)
        }

#if CTRL_VIA_HATBUS
        // ---- Position persistence ----
        // Save on every motion→idle transition, plus every 2 s WHILE
        // moving — so even a power loss (or hard halt) mid-ride restores
        // within a couple of seconds' travel instead of a whole stroke.
        {
            bool moving_now = false;
            for (int i = 0; i < manual::NUM_LEGS; ++i) {
                if (((active_mask >> i) & 1) == 0) continue;
                if (motors[i].current_velocity() != 0) { moving_now = true; break; }
            }
            const bool stop_edge = was_moving_pos_save && !moving_now;
            const bool periodic  = moving_now &&
                (now - last_moving_pos_save_ms >= 2000);
            if (stop_edge || periodic) {
                // Hand the snapshot to the CPU1 writer task — an inline
                // NVS commit here stalls the loop and dents the motion
                // profile (2 s duty ripple in field logs).
                cal::PosSnapshot snap = {};
                for (int i = 0; i < manual::NUM_LEGS; ++i) {
                    if (((active_mask >> i) & 1) == 0) continue;
                    if (!enc_ok[i]) continue;
                    snap.mask   |= (uint8_t)(1u << i);
                    snap.pos[i]  = (int32_t)enc[i];
                }
                cal::save_pos_async(snap);
                last_moving_pos_save_ms = now;
            }
            was_moving_pos_save = moving_now;
        }

        // ---- Status TX to the panel ----
        // Fast cadence while anything moves (smooth height readout),
        // slow heartbeat at rest (drives the panel's link watchdog).
        // Motor-state transitions always go out immediately.
        {
            int ref_vel = 0;
            for (int i = 0; i < manual::NUM_LEGS; ++i) {
                if (((active_mask >> i) & 1) == 0) continue;
                const int v = motors[i].current_velocity();
                if (v != 0) { ref_vel = v; break; }
            }
            const uint8_t motor_state =
                halted      ? HATBUS_MOTOR_FAULT :
                ref_vel > 0 ? HATBUS_MOTOR_MOVING_UP :
                ref_vel < 0 ? HATBUS_MOTOR_MOVING_DOWN :
                              HATBUS_MOTOR_IDLE;
            // Why motion is refused + estimated wait. Rounded up to 15 s so
            // the MQTT state is not republished every second while resting.
            const uint8_t reason = fault_hold ? fault_reason
                                 : duty_rest  ? (uint8_t)HATBUS_FAULT_DUTY_REST
                                              : (uint8_t)HATBUS_FAULT_NONE;
            int64_t wait_ms = 0;
            if (!fault_hold && duty_rest) {
                const int64_t resume = manual::DUTY_RESUME_MS *
                                       (100 - manual::DUTY_ON_PCT);
                wait_ms = (duty_level - resume) / manual::DUTY_ON_PCT;
            } else if (fault_hold && !halted &&
                       fault_reason == HATBUS_FAULT_OVERHEAT &&
                       fault_clean_since >= 0) {
                wait_ms = manual::THERMAL_CLEAN_MS - (now - fault_clean_since);
            }
            if (wait_ms < 0) wait_ms = 0;
            int64_t wait_s = (wait_ms + 999) / 1000;
            wait_s = (wait_s + 14) / 15 * 15;
            if (wait_s > 0xFFFF) wait_s = 0xFFFF;
            uint8_t flags = 0;
            if (fully_calibrated()) flags |= HATBUS_FLAG_CALIBRATED;
            if (limits_session)     flags |= HATBUS_FLAG_LIMITS_SESSION;
            if (bypass_up)          flags |= HATBUS_FLAG_BYPASS_UP;
            if (bypass_down)        flags |= HATBUS_FLAG_BYPASS_DOWN;
            if (goto_active)        flags |= HATBUS_FLAG_GOTO_ACTIVE;
            if (cfg::href[0].valid || cfg::href[1].valid)
                flags |= HATBUS_FLAG_HREF_SET;
            if (cfg::href[0].valid && cfg::href[1].valid)
                flags |= HATBUS_FLAG_HREF_FULL;

            const int period = (goto_active || ref_vel != 0)
                                   ? HATBUS_STATUS_MOVING_MS
                                   : HATBUS_STATUS_IDLE_MS;
            if (motor_state != last_sent_motor_state ||
                reason != last_sent_reason ||
                (now - last_status_tx_ms) >= period) {
                hatbus_status_t st = {};
                st.height_mm    = current_height_mm(enc);
                st.motor_state  = motor_state;
                st.flags        = flags;
                st.leg_mask     = (uint8_t)active_mask;
                st.fault_mask   = runtime_fault_mask;
                st.fault_reason = reason;
                st.cooldown_s   = (uint16_t)wait_s;
                hatlink::send_status(st);
                last_status_tx_ms     = now;
                last_sent_motor_state = motor_state;
                last_sent_reason      = reason;
            }

            // [hat_net hook] heartbeat + motion state (image confirmation,
            // reboot interlock, panel update). Atomics only.
            hat::net::control_tick(ref_vel != 0 || goto_active ||
                                   leveling_active || up || down,
                                   link_alive);
        }
#else
        // [hat_net hook] button build: same heartbeat, no panel link.
        // (No interlock grant here, so an update can never start.)
        {
            bool moving = leveling_active || up || down;
            for (int i = 0; i < manual::NUM_LEGS; ++i) {
                if (((active_mask >> i) & 1) &&
                    motors[i].current_velocity() != 0) moving = true;
            }
            hat::net::control_tick(moving, false);
        }
#endif

        vTaskDelay(pdMS_TO_TICKS(manual::LOOP_PERIOD_MS));
    }
}

// Why the control loop is not simply app_main: the main task's stack is
// allocated before the FreeRTOS scheduler starts, when only the RAM below
// the bootloader's area is usable, and ESP-Hosted (Wi-Fi via the C6)
// claims most of that in its start-up constructor. With a 16 KB main stack
// that window overflowed, the idle tasks landed in LP RAM and the boot
// asserted in xTaskCreateStaticPinnedToCore (xPortcheckValidStackMem) -
// field crash 2026-11-19. A task created here gets its stack from the full
// heap. Same core (0) and priority (1) as the main task had, so the loop's
// timing is unchanged.
static void control_task(void *) {
    control_main();
    vTaskDelete(nullptr);
}

extern "C" void app_main(void) {
    constexpr uint32_t CONTROL_STACK = 16384;   // was the main task's stack size
    if (xTaskCreatePinnedToCore(control_task, "ctrl", CONTROL_STACK, nullptr,
                                1, nullptr, 0) != pdPASS) {
        ESP_LOGE(TAG, "cannot start the control task - halting");
        abort();
    }
}

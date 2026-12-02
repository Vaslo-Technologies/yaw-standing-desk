// Remote logs over MQTT (shared/docs/hat-mqtt.md, extension topic).
//
//   {site}/{id}/x/log   <- device  one log line per message, QoS 0
//
// Off by default; `{"action": "log_level", "level": "off|error|warn|info|
// debug"}` on {site}/{id}/set turns them on (net_mqtt.cpp -> set_level()).
//
// Driver lines are captured by an esp_log_set_vprintf() hook; panel lines
// arrive as HATBUS_CMD_LOG frames through the control loop. Both go into
// one fixed ring of line slots that a low-priority publisher task on CPU1
// drains at a bounded rate.
//
// Hook rules — it runs on the stack of whatever task logged, including
// sys_evt (2304 B) and the control loop:
//   * the console always gets the line first (the original vprintf);
//   * while MQTT is down it does nothing else (one atomic load);
//   * it never blocks: a slot is claimed under a spinlock held for a few
//     instructions, and when the ring is full the line is dropped and
//     counted;
//   * it formats straight into the claimed slot — no line buffer on the
//     caller's stack. The only extra stack is one vsnprintf() frame, used
//     after the console vprintf() frame has already returned (sequential,
//     not nested);
//   * it never logs, and it ignores lines from the publisher task and the
//     MQTT client task, so publishing cannot feed itself.
//
// Remote level: off after every boot (deliberately not persisted). The
// core dump summary of a previous crash is published once per boot even
// with logs off (it is what `diag.reset: panic` needs to be useful).

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_core_dump.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "sdkconfig.h"
#include "net_internal.hpp"

namespace hat::net::rlog {

namespace {

// ---- sizes and limits ----
constexpr int      SLOTS       = 48;    // queued lines (driver + panel)
constexpr int      TEXT_MAX    = 192;   // per line incl. NUL; longer lines are cut
constexpr int      RATE_PER_S  = 20;    // sustained publish rate, lines/s
constexpr int      BURST       = 40;    // token bucket depth, lines
constexpr int      PERIOD_MS   = 50;    // publisher wake-up period
constexpr size_t   PANEL_MAX   = 160;   // panel contract: <= 160 B per line (longer is cut)
constexpr char     PANEL_PREFIX[] = "panel: ";

enum : uint8_t { SLOT_FREE = 0, SLOT_WRITING = 1, SLOT_READY = 2 };

struct Slot {
    std::atomic<uint8_t> state;
    uint8_t              len;
    char                 text[TEXT_MAX];
};

// Heap, allocated in init(): static RAM is scarce before the scheduler
// starts (see the stack note in main.cpp app_main), heap is not.
Slot                 *s_ring = nullptr;
portMUX_TYPE          s_mux = portMUX_INITIALIZER_UNLOCKED;
uint32_t              s_head = 0;              // next slot to claim (under s_mux)
uint32_t              s_tail = 0;              // next slot to publish (publisher only)
std::atomic<uint32_t> s_dropped{0};            // lines lost (ring full / publish failed)

std::atomic<bool>     s_active{false};         // MQTT connected: capture lines
std::atomic<uint8_t>  s_level{0};              // remote threshold, 0 = off
std::atomic<bool>     s_level_note{false};     // announce a level change
std::atomic<TaskHandle_t> s_pub_task{nullptr};
std::atomic<TaskHandle_t> s_mqtt_task{nullptr};
vprintf_like_t        s_orig = nullptr;

// Severity of an esp_log line from its format string (log v1, colours off:
// "E (%lu) %s: ..."). 0 = not a level-prefixed line (ignored).
inline uint8_t level_of(const char *fmt)
{
    if (!fmt || fmt[0] == '\0' || fmt[1] != ' ' || fmt[2] != '(') return 0;
    switch (fmt[0]) {
    case 'E': return ESP_LOG_ERROR;
    case 'W': return ESP_LOG_WARN;
    case 'I': return ESP_LOG_INFO;
    case 'D': return ESP_LOG_DEBUG;
    case 'V': return ESP_LOG_VERBOSE;
    default:  return 0;
    }
}

// Claim the next free slot or count a drop. Never waits.
Slot *claim()
{
    Slot *s = nullptr;
    portENTER_CRITICAL_SAFE(&s_mux);
    Slot &c = s_ring[s_head];
    if (c.state.load(std::memory_order_relaxed) == SLOT_FREE) {
        c.state.store(SLOT_WRITING, std::memory_order_relaxed);
        s = &c;
        s_head = (s_head + 1) % SLOTS;
    }
    portEXIT_CRITICAL_SAFE(&s_mux);
    if (!s) s_dropped.fetch_add(1, std::memory_order_relaxed);
    return s;
}

inline void commit(Slot *s, size_t len)
{
    while (len > 0 && (s->text[len - 1] == '\n' || s->text[len - 1] == '\r' ||
                       s->text[len - 1] == ' '  || s->text[len - 1] == '\0')) {
        --len;
    }
    s->text[len] = '\0';
    s->len = (uint8_t)len;
    s->state.store(SLOT_READY, std::memory_order_release);
}

int hook(const char *fmt, va_list ap)
{
    va_list cp;
    va_copy(cp, ap);
    const int r = s_orig ? s_orig(fmt, ap) : vprintf(fmt, ap);

    if (s_active.load(std::memory_order_relaxed)) {
        const uint8_t lvl = level_of(fmt);
        if (lvl != 0 && lvl <= s_level.load(std::memory_order_relaxed) &&
            !xPortInIsrContext() &&
            xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
            const TaskHandle_t me = xTaskGetCurrentTaskHandle();
            if (me != s_pub_task.load(std::memory_order_relaxed) &&
                me != s_mqtt_task.load(std::memory_order_relaxed)) {
                if (Slot *s = claim()) {
                    const int n = vsnprintf(s->text, TEXT_MAX, fmt, cp);
                    commit(s, n < 0 ? 0 : (n >= TEXT_MAX ? TEXT_MAX - 1 : (size_t)n));
                }
            }
        }
    }
    va_end(cp);
    return r;
}

const char *level_name(uint8_t l)
{
    switch (l) {
    case 0:             return "off";
    case ESP_LOG_ERROR: return "error";
    case ESP_LOG_WARN:  return "warn";
    case ESP_LOG_INFO:  return "info";
    case ESP_LOG_DEBUG: return "debug";
    default:            return "?";
    }
}

// RISC-V synchronous exception causes (mcause without the interrupt bit).
const char *cause_name(uint32_t mcause)
{
    if (mcause & 0x80000000u) return "interrupt";
    switch (mcause) {
    case 0:  return "instruction misaligned";
    case 1:  return "instruction access fault";
    case 2:  return "illegal instruction";
    case 3:  return "breakpoint";
    case 4:  return "load misaligned";
    case 5:  return "load access fault";
    case 6:  return "store misaligned";
    case 7:  return "store access fault";
    case 11: return "ecall from M-mode";
    default: return "other";
    }
}

// One-line summary of a stored core dump. Returns false when none.
bool coredump_line(char *out, size_t out_len)
{
    if (esp_core_dump_image_check() != ESP_OK) return false;
    auto *sum = static_cast<esp_core_dump_summary_t *>(calloc(1, sizeof(esp_core_dump_summary_t)));
    if (!sum) return false;
    if (esp_core_dump_get_summary(sum) != ESP_OK) {
        free(sum);
        snprintf(out, out_len, "E (%lu) coredump: a core dump is stored but its summary "
                               "could not be read", (unsigned long)esp_log_timestamp());
        return true;
    }
    char reason[64] = "";
    esp_core_dump_get_panic_reason(reason, sizeof(reason));
    sum->exc_task[sizeof(sum->exc_task) - 1] = '\0';

    int n = snprintf(out, out_len,
                     "E (%lu) coredump: previous crash in task \"%s\": pc=0x%08lx "
                     "mcause=0x%lx (%s) mtval=0x%08lx ra=0x%08lx sp=0x%08lx "
                     "reason=\"%s\" elf=%.8s bt(stack scan):",
                     (unsigned long)esp_log_timestamp(), sum->exc_task,
                     (unsigned long)sum->exc_pc, (unsigned long)sum->ex_info.mcause,
                     cause_name(sum->ex_info.mcause), (unsigned long)sum->ex_info.mtval,
                     (unsigned long)sum->ex_info.ra, (unsigned long)sum->ex_info.sp,
                     reason, (const char *)sum->app_elf_sha256);
    // RISC-V has no frame-pointer backtrace on the device: list the first
    // words of the crashed task's stack that point into executable memory
    // (candidate return addresses, decode with addr2line against the ELF).
    const uint32_t words = sum->exc_bt_info.dump_size / 4;
    const uint32_t *stk = reinterpret_cast<const uint32_t *>(sum->exc_bt_info.stackdump);
    int found = 0;
    for (uint32_t i = 0; i < words && found < 10 && n > 0 && (size_t)n < out_len - 12; ++i) {
        uint32_t w;
        memcpy(&w, &stk[i], sizeof(w));
        if (esp_ptr_executable(reinterpret_cast<void *>(w))) {
            n += snprintf(out + n, out_len - n, " 0x%08lx", (unsigned long)w);
            ++found;
        }
    }
    if (found == 0 && n > 0 && (size_t)n < out_len - 8) {
        snprintf(out + n, out_len - n, " none");
    }
    free(sum);
    return true;
}

void task(void *)
{
    s_pub_task.store(xTaskGetCurrentTaskHandle());
    int32_t  tokens   = BURST * 1000;   // milli-lines
    int64_t  last_ms  = now_ms();
    uint32_t reported = 0;               // s_dropped value already reported
    bool     dump_done = false;
    char     msg[96];

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(PERIOD_MS));

        const bool up = mqtt::connected();
        s_active.store(up, std::memory_order_relaxed);
        const int64_t now = now_ms();
        tokens += (int32_t)((now - last_ms) * RATE_PER_S);
        if (tokens > BURST * 1000) tokens = BURST * 1000;
        last_ms = now;
        if (!up) continue;

        // Core dump of the previous crash: once, then erased when idle.
        if (!dump_done && tokens >= 1000) {
            dump_done = true;
            char *dump_buf = static_cast<char *>(malloc(400));
            if (dump_buf && coredump_line(dump_buf, 400)) {
                if (mqtt::publish_log(dump_buf, strlen(dump_buf))) {
                    ota::erase_coredump_when_idle();
                } else {
                    dump_done = false;          // retry on the next connection
                }
                tokens -= 1000;
            }
            free(dump_buf);
        }

        if (s_level_note.exchange(false) && tokens >= 1000) {
            snprintf(msg, sizeof(msg), "I (%lu) remote_log: level set to %s",
                     (unsigned long)esp_log_timestamp(), level_name(s_level.load()));
            mqtt::publish_log(msg, strlen(msg));
            tokens -= 1000;
        }

        while (tokens >= 1000 && mqtt::connected()) {
            const uint32_t dropped = s_dropped.load(std::memory_order_relaxed);
            if (dropped != reported) {
                snprintf(msg, sizeof(msg), "W (%lu) remote_log: %lu lines dropped",
                         (unsigned long)esp_log_timestamp(),
                         (unsigned long)(dropped - reported));
                reported = dropped;
                mqtt::publish_log(msg, strlen(msg));
                tokens -= 1000;
                continue;
            }
            Slot &s = s_ring[s_tail];
            if (s.state.load(std::memory_order_acquire) != SLOT_READY) break;
            if (s.len > 0 && !mqtt::publish_log(s.text, s.len)) {
                s_dropped.fetch_add(1, std::memory_order_relaxed);
            }
            s.state.store(SLOT_FREE, std::memory_order_release);
            s_tail = (s_tail + 1) % SLOTS;
            tokens -= 1000;
        }
    }
}

} // namespace

void init()
{
    static bool done = false;
    if (done) return;
    done = true;
    // Zeroed = every slot SLOT_FREE. The hook is installed only once the
    // ring exists, so it never sees a null ring.
    s_ring = static_cast<Slot *>(heap_caps_calloc(SLOTS, sizeof(Slot),
                                                  MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (!s_ring) {
        ESP_LOGE("remote_log", "no memory for the log ring - remote logging off");
        return;
    }
    s_orig = esp_log_set_vprintf(hook);
    // Priority 2 on CPU1: below MQTT, Wi-Fi, OTA and the net task. Stack
    // covers a TLS write inside esp_mqtt_client_publish().
    xTaskCreatePinnedToCore(task, "net_log", 6144, nullptr, 2, nullptr, NET_CORE);
}

void note_mqtt_task(TaskHandle_t t)
{
    s_mqtt_task.store(t, std::memory_order_relaxed);
}

bool set_level(const char *name)
{
    static const struct { const char *name; uint8_t lvl; } k[] = {
        {"off", 0},
        {"error", ESP_LOG_ERROR}, {"warn", ESP_LOG_WARN},
        {"info", ESP_LOG_INFO},   {"debug", ESP_LOG_DEBUG},
    };
    if (!name) return false;
    for (const auto &e : k) {
        if (strcmp(name, e.name) == 0) {
            s_level.store(e.lvl);
            s_level_note.store(true);
#if CONFIG_LOG_MAXIMUM_LEVEL >= 4
            // Debug lines are compiled in: let esp_log produce them only
            // while remote debug is requested (they also reach the console).
            esp_log_level_set("*", e.lvl == ESP_LOG_DEBUG
                                       ? ESP_LOG_DEBUG
                                       : (esp_log_level_t)CONFIG_LOG_DEFAULT_LEVEL);
#endif
            return true;
        }
    }
    return false;
}

} // namespace hat::net::rlog

// ---------------------------------------------------------------------
// Control loop side (hat_net.hpp) — never blocks
// ---------------------------------------------------------------------
namespace hat::net {

void on_panel_log(const uint8_t *text, size_t len)
{
    using namespace rlog;
    if (!s_active.load(std::memory_order_relaxed) || !text || len == 0) return;
    if (len > PANEL_MAX) len = PANEL_MAX;
    Slot *s = claim();
    if (!s) return;
    constexpr size_t P = sizeof(PANEL_PREFIX) - 1;
    static_assert(P + PANEL_MAX < TEXT_MAX, "slot too small for a panel line");
    memcpy(s->text, PANEL_PREFIX, P);
    for (size_t i = 0; i < len; ++i) {           // one line: no control chars
        const char c = (char)text[i];
        s->text[P + i] = ((unsigned char)c < 0x20) ? ' ' : c;
    }
    commit(s, P + len);
}

bool take_log_ctrl(uint8_t *level, bool force)
{
    static uint8_t last = 0;   // control loop only; the panel starts "off"
    const uint8_t cur = rlog::s_active.load(std::memory_order_relaxed)
                            ? rlog::s_level.load(std::memory_order_relaxed) : 0;
    if (!force && cur == last) return false;
    last = cur;
    *level = cur;
    return true;
}

} // namespace hat::net

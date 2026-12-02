// Serial console on the USB-Serial-JTAG port: a line-oriented command set
// with a fixed output contract, so host tools (provisioning, firmware
// update scripts) can drive it without screen-scraping.
//
// Output contract: every result line is `key=value`; the last line of every
// command is `ok` or `error=<reason>`. Log lines may interleave; parsers
// skip everything else.
//
// Line editor (own, not linenoise): echo, prompt "<id>> ", left/right,
// Home/End, Backspace/Delete, up/down history (8 lines, RAM), Ctrl-C /
// Ctrl-U drop the line, Tab completes the command name. Every keystroke
// redraws "\r<prompt><line>\x1b[K" (host tools count the "\x1b[K" to pace
// their typing). Log lines from other tasks are printed above the prompt:
// an esp_log vprintf hook clears the input line, lets the previous hook
// (remote logs, net_log.cpp) print, and redraws prompt + half-typed line.
//
// Threading: the console task runs on CPU1 and is not watchdog-supervised
// (commands such as `ping` or `wifi scan` block for seconds). The log hook
// runs on the logging task: on CPU0 (control loop) it never waits for the
// output lock, it only redraws when the lock is free.
//
// Security: unauthenticated, physical USB access = full control. Secrets
// are never printed (`***`), but can be overwritten.

#include <atomic>
#include <cinttypes>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "nvs.h"
#include "sdkconfig.h"
#include "net_internal.hpp"

// =====================================================================
// sys: boot counter, reset reason, restart
// =====================================================================
namespace hat::net::sys {

namespace {
const char *TAG = "sys";
constexpr const char *SYS_NS = "hat_sys";
uint32_t s_boot_count = 0;
} // namespace

void init()
{
    static bool done = false;
    if (done) return;
    done = true;
    nvs_handle_t h;
    if (nvs_open(SYS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    uint32_t n = 0;
    nvs_get_u32(h, "boot_count", &n);
    s_boot_count = n + 1;
    if (nvs_set_u32(h, "boot_count", s_boot_count) == ESP_OK) nvs_commit(h);
    nvs_close(h);
}

uint32_t boot_count() { return s_boot_count; }

const char *reset_reason()
{
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON:    return "poweron";
    case ESP_RST_EXT:        return "ext";
    case ESP_RST_SW:         return "sw";
    case ESP_RST_PANIC:      return "panic";
    case ESP_RST_INT_WDT:    return "int_wdt";
    case ESP_RST_TASK_WDT:   return "task_wdt";
    case ESP_RST_WDT:        return "wdt";
    case ESP_RST_DEEPSLEEP:  return "deepsleep";
    case ESP_RST_BROWNOUT:   return "brownout";
    case ESP_RST_SDIO:       return "sdio";
    case ESP_RST_USB:        return "usb";
    case ESP_RST_JTAG:       return "jtag";
    case ESP_RST_EFUSE:      return "efuse";
    case ESP_RST_PWR_GLITCH: return "pwr_glitch";
    case ESP_RST_CPU_LOCKUP: return "cpu_lockup";
    default:                 return "unknown";
    }
}

void restart(const char *why)
{
    ESP_LOGW(TAG, "restart: %s", why);
    mqtt::before_restart();
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(100));     // let the log line and `ok` out
    esp_restart();
}

} // namespace hat::net::sys

// =====================================================================
// console
// =====================================================================
namespace hat::net::console {

namespace {

const char *TAG = "console";

constexpr size_t LINE_LEN    = 256;   // incl. NUL; host tools stay below 250
constexpr int    HIST_LEN    = 8;
constexpr int    MAX_ARGS    = 32;
constexpr int    TASK_STACK  = 6144;
constexpr int    TASK_PRIO   = 2;     // below net (4), MQTT (4), OTA (3)
constexpr size_t SCAN_MAX    = 32;
constexpr int    SCAN_WAIT_MS = 20000;
constexpr int    PORTAL_WAIT_MS = 5000;

struct Editor {
    char   line[LINE_LEN];
    size_t len;
    size_t pos;
    char   hist[HIST_LEN][LINE_LEN];  // [0] = newest
    int    hist_n;
    int    hist_idx;                  // -1 = editing a new line
    char   saved[LINE_LEN];           // the new line while browsing history
};

Editor           *s_ed = nullptr;     // heap: static RAM is scarce at boot
char              s_prompt[24] = "> ";
SemaphoreHandle_t s_out = nullptr;    // recursive; serialises editor + log output
std::atomic<bool> s_prompt_shown{false};   // prompt + line are on screen
std::atomic<bool> s_mid_line{false};       // a log line is half printed
vprintf_like_t    s_prev_vprintf = nullptr;

// ---------------------------------------------------------------------
// output helpers
// ---------------------------------------------------------------------
bool out_lock(TickType_t wait)
{
    return s_out && xSemaphoreTakeRecursive(s_out, wait) == pdTRUE;
}

void out_unlock() { xSemaphoreGiveRecursive(s_out); }

// Prompt + line + clear-to-end, cursor back to `pos`. No printf: this also
// runs on the stack of whatever task logged. Caller holds the lock.
void redraw()
{
    fputs("\r", stdout);
    fputs(s_prompt, stdout);
    fwrite(s_ed->line, 1, s_ed->len, stdout);
    fputs("\x1b[K", stdout);
    size_t back = s_ed->len - s_ed->pos;
    if (back > 0) {
        char seq[12];
        char digits[6];
        int nd = 0;
        do { digits[nd++] = (char)('0' + back % 10); back /= 10; } while (back && nd < 5);
        int k = 0;
        seq[k++] = '\x1b';
        seq[k++] = '[';
        while (nd) seq[k++] = digits[--nd];
        seq[k++] = 'D';
        fwrite(seq, 1, (size_t)k, stdout);
    }
    fflush(stdout);
    s_prompt_shown.store(true);
}

// esp_log hook. Chains to the previous hook (net_log's), which prints the
// line to the console itself.
int log_vprintf(const char *fmt, va_list ap)
{
    if (xPortInIsrContext() || xTaskGetSchedulerState() != taskSCHEDULER_RUNNING) {
        return s_prev_vprintf ? s_prev_vprintf(fmt, ap) : vprintf(fmt, ap);
    }
    // CPU0 is the control loop: never wait there.
    const bool locked = out_lock(xPortGetCoreID() == 0 ? 0 : pdMS_TO_TICKS(50));
    const bool clear = locked && s_prompt_shown.load() && !s_mid_line.load();
    if (clear) fputs("\r\x1b[K", stdout);
    const int n = s_prev_vprintf ? s_prev_vprintf(fmt, ap) : vprintf(fmt, ap);
    const size_t fl = fmt ? strlen(fmt) : 0;
    s_mid_line.store(fl == 0 || fmt[fl - 1] != '\n');
    if (locked) {
        if (s_prompt_shown.load() && !s_mid_line.load()) redraw();
        out_unlock();
    }
    return n;
}

int fail(const char *reason)
{
    printf("error=%s\n", reason);
    return 1;
}

// ---------------------------------------------------------------------
// argument splitting: whitespace separated, "double quotes" group,
// backslash escapes the next character (outside and inside quotes). A single
// quote is an ordinary character (same as esp_console's splitter).
// In place. Returns argc, -1 = too many arguments, -2 = open quote.
// ---------------------------------------------------------------------
int split_args(char *s, char **argv, int max)
{
    int argc = 0;
    char *r = s;
    char *w = s;
    while (true) {
        while (*r == ' ' || *r == '\t') ++r;
        if (*r == '\0') break;
        if (argc >= max) return -1;
        argv[argc++] = w;
        char q = 0;
        while (*r) {
            const char c = *r;
            if (q) {
                if (c == q) { q = 0; ++r; continue; }
                if (c == '\\' && r[1]) { ++r; *w++ = *r++; continue; }
                *w++ = c; ++r;
                continue;
            }
            if (c == ' ' || c == '\t') break;
            if (c == '"') { q = c; ++r; continue; }
            if (c == '\\' && r[1]) { ++r; *w++ = *r++; continue; }
            *w++ = c; ++r;
        }
        if (q) return -2;
        if (*r) ++r;            // the separator is consumed before w can reach it
        *w++ = '\0';
    }
    return argc;
}

// ---------------------------------------------------------------------
// commands
// ---------------------------------------------------------------------
using CmdFn = int (*)(int argc, char **argv);
struct Cmd {
    const char *name;
    const char *args;
    const char *help;
    CmdFn       fn;
};
extern const Cmd CMDS[];
extern const size_t N_CMDS;

int cmd_help(int, char **)
{
    for (size_t i = 0; i < N_CMDS; ++i) {
        printf("%s%s%s\n  %s\n", CMDS[i].name, CMDS[i].args[0] ? " " : "", CMDS[i].args,
               CMDS[i].help);
    }
    return 0;
}

int cmd_status(int, char **)
{
    const esp_app_desc_t *app = esp_app_get_description();
    char elf[17] = "";
    esp_app_get_elf_sha256(elf, sizeof(elf));
    printf("id=%s\n", config::device_id());
    printf("fw=%s\n", app->version);
    printf("fw_build=%s %s\n", app->date, app->time);
    printf("fw_elf=%.8s\n", elf);
    printf("uptime=%" PRIu32 "\n", (uint32_t)(esp_timer_get_time() / 1000000));
    printf("reset=%s\n", sys::reset_reason());
    printf("boot_count=%" PRIu32 "\n", sys::boot_count());
    fault::print_status();
    printf("heap=%" PRIu32 "\n", (uint32_t)esp_get_free_heap_size());
    printf("min_heap=%" PRIu32 "\n", (uint32_t)esp_get_minimum_free_heap_size());

    char buf[config::VALUE_MAX];
    printf("wifi=%s\n", wifi::status_state());
    wifi::status_ssid(buf, sizeof(buf));
    printf("ssid=%s\n", buf);
    int rssi = 0;
    if (wifi::status_rssi(&rssi)) printf("rssi=%d\n", rssi);
    if (wifi::status_ip(buf, sizeof(buf))) printf("ip=%s\n", buf);
    printf("wifi_reason=%d\n", wifi::status_reason());

    printf("mqtt=%s\n", mqtt::state_name());
    if (mqtt::broker(buf, sizeof(buf))) printf("broker=%s\n", buf);

    const time_t now = time(nullptr);
    const bool tvalid = wifi::time_synced() && now > 1700000000;
    printf("time_valid=%d\n", tvalid ? 1 : 0);
    if (tvalid) {
        struct tm lt;
        localtime_r(&now, &lt);
        if (strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &lt) > 0) printf("time=%s\n", buf);
    }
    printf("portal=%s\n", wifi::portal_open() ? "open" : "closed");
    printf("ota=%s\n", ota::status_str());
    // Light: the stored setting and what the control loop runs.
    config::get_str("light_type", buf, sizeof(buf));
    printf("light_type=%s\n", buf);
    DeskState desk;
    bridge::desk_snapshot(&desk);
    switch (payload::desk_light_type(desk)) {
    case HATBUS_LIGHT_TYPE_CCT:
        printf("light=%s\nlight_brightness=%u\nlight_cct=%u\n", desk.light.on ? "on" : "off",
               (unsigned)desk.light.brightness, (unsigned)desk.light.cct_k);
        break;
    case HATBUS_LIGHT_TYPE_DUAL:
        printf("light1=%s\nlight1_brightness=%u\nlight2=%s\nlight2_brightness=%u\n",
               desk.light.on ? "on" : "off", (unsigned)desk.light.brightness,
               desk.light.on2 ? "on" : "off", (unsigned)desk.light.brightness2);
        break;
    default:
        break;
    }
    return 0;
}

int cmd_config(int argc, char **argv)
{
    char v[config::VALUE_MAX];
    const char *sub = argc >= 2 ? argv[1] : "";

    if (argc == 2 && strcmp(sub, "list") == 0) {
        for (size_t i = 0; i < config::count(); ++i) {
            const config::Item &it = *config::item(i);
            config::format(it, v, sizeof(v));
            printf("%s=%s (%s)\n", it.key, v, config::source(it.key));
        }
        return 0;
    }
    if (argc == 2 && strcmp(sub, "schema") == 0) {
        for (size_t i = 0; i < config::count(); ++i) {
            const config::Item &it = *config::item(i);
            const bool secret = (it.flags & config::SECRET) != 0;
            printf("%s type=%s set=%d", it.key,
                   it.type == config::Type::Str ? "str"
                   : it.type == config::Type::Int ? "int" : "bool",
                   config::is_set(it.key) ? 1 : 0);
            if (it.type == config::Type::Str) {
                printf(" max_len=%u", (unsigned)it.max_len);
                if (!secret) printf(" default=\"%s\"", it.def_str ? it.def_str : "");
            } else if (it.type == config::Type::Int) {
                printf(" min=%ld max=%ld default=%ld", (long)it.min, (long)it.max,
                       (long)it.def_int);
            } else {
                printf(" default=%d", it.def_int ? 1 : 0);
            }
            if (secret) printf(" secret=1");
            if (it.flags & config::REBOOT) printf(" reboot=1");
            printf(" help=\"%s\"\n", it.help ? it.help : "");
        }
        return 0;
    }
    if (argc == 3 && strcmp(sub, "get") == 0) {
        const config::Item *it = config::find(argv[2]);
        if (!it) return fail("unknown_key");
        config::format(*it, v, sizeof(v));
        printf("%s=%s\nsource=%s\n", it->key, v, config::source(it->key));
        return 0;
    }
    if (argc == 3 && strcmp(sub, "reset") == 0) {
        const esp_err_t e = config::reset(argv[2]);
        return e == ESP_OK ? 0 : fail(config::err_str(e));
    }
    if (argc >= 4 && (argc - 2) % 2 == 0 && strcmp(sub, "set") == 0) {
        // All pairs in one transaction: all or nothing.
        esp_err_t e = config::begin();
        if (e != ESP_OK) return fail(config::err_str(e));
        for (int i = 2; i < argc; i += 2) {
            e = config::set(argv[i], argv[i + 1]);
            if (e != ESP_OK) {
                config::abort();
                printf("key=%s\n", argv[i]);
                return fail(config::err_str(e));
            }
        }
        e = config::commit();
        if (e != ESP_OK) return fail(config::err_str(e));
        for (int i = 2; i < argc; i += 2) {
            const config::Item *it = config::find(argv[i]);
            if (it && (it->flags & config::REBOOT)) printf("reboot_needed=%s\n", it->key);
        }
        return 0;
    }
    printf("usage: config list | schema | get <key> | set <key> <value> [<key> <value> ...]"
           " | reset <key>\n");
    return fail("usage");
}

int cmd_factory(int argc, char **argv)
{
    if (argc != 2 || strcmp(argv[1], "yes") != 0) {
        printf("info=erases all settings (Wi-Fi, MQTT, names, AP password) and reboots; "
               "confirm with: factory yes\n");
        return fail("confirm");
    }
    if (bridge::desk_moving()) return fail("desk_moving");
    const esp_err_t e = config::factory_reset();
    if (e != ESP_OK) return fail(esp_err_to_name(e));
    printf("ok\n");
    fflush(stdout);
    sys::restart("factory reset");
}

int cmd_reboot(int, char **)
{
    // The control loop stops dead on a restart; refuse while the desk moves.
    if (bridge::desk_moving()) return fail("desk_moving");
    printf("ok\n");
    fflush(stdout);
    sys::restart("console");
}

int cmd_wifi(int argc, char **argv)
{
    if (argc != 2 || strcmp(argv[1], "scan") != 0) {
        printf("usage: wifi scan\n");
        return fail("usage");
    }
    auto *aps = static_cast<wifi::ScanAp *>(calloc(SCAN_MAX, sizeof(wifi::ScanAp)));
    if (!aps) return fail("no_mem");
    size_t n = 0;
    const esp_err_t e = wifi::scan_blocking(aps, SCAN_MAX, &n, SCAN_WAIT_MS);
    if (e != ESP_OK) {
        free(aps);
        return fail(esp_err_to_name(e));
    }
    for (size_t i = 0; i < n; ++i) {
        const wifi::ScanAp &a = aps[i];
        printf("ap=%u ssid=\"%s\" rssi=%d ch=%u secure=%d "
               "bssid=%02x:%02x:%02x:%02x:%02x:%02x\n",
               (unsigned)i, a.ssid, a.rssi, a.channel, a.secure ? 1 : 0,
               a.bssid[0], a.bssid[1], a.bssid[2], a.bssid[3], a.bssid[4], a.bssid[5]);
    }
    printf("count=%u\n", (unsigned)n);
    free(aps);
    return 0;
}

// ---- ping: our own ICMP echo on the console task (CPU1). esp_ping would
// create an unpinned helper task that may land on CPU0.
constexpr uint16_t PING_ID          = 0x4843;
constexpr int      PING_INTERVAL_MS = 1000;
constexpr int      PING_TIMEOUT_MS  = 1000;

int cmd_ping(int argc, char **argv)
{
    if (argc < 2 || argc > 3) {
        printf("usage: ping <host|ip> [count]\n");
        return fail("usage");
    }
    const int count = argc == 3 ? atoi(argv[2]) : 4;
    if (count < 1 || count > 100) return fail("invalid_value");

    addrinfo hint = {};
    hint.ai_family = AF_INET;
    addrinfo *res = nullptr;
    if (getaddrinfo(argv[1], nullptr, &hint, &res) != 0 || !res) return fail("resolve_failed");
    const auto *sa = reinterpret_cast<const sockaddr_in *>(res->ai_addr);
    const uint32_t target = sa->sin_addr.s_addr;
    char ip[16];
    inet_ntop(AF_INET, &sa->sin_addr, ip, sizeof(ip));
    freeaddrinfo(res);
    printf("target=%s\n", ip);

    const int sock = wifi::icmp_open();
    if (sock < 0) return fail("ping_failed");
    uint32_t sent = 0, received = 0;
    for (int i = 1; i <= count; ++i) {
        const int64_t t0 = esp_timer_get_time();
        if (wifi::icmp_send(sock, target, PING_ID, (uint16_t)i)) sent++;
        bool ok = false;
        uint16_t seq = 0;
        int64_t left_ms = PING_TIMEOUT_MS;
        // Skip late replies to earlier requests.
        while (left_ms > 0 && wifi::icmp_recv(sock, target, PING_ID, (int)left_ms, &seq)) {
            if (seq == (uint16_t)i) { ok = true; break; }
            left_ms = PING_TIMEOUT_MS - (esp_timer_get_time() - t0) / 1000;
        }
        const uint32_t ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
        if (ok) {
            received++;
            printf("seq=%d time_ms=%" PRIu32 "\n", i, ms);
        } else {
            printf("seq=%d timeout\n", i);
        }
        fflush(stdout);
        if (i < count && ms < (uint32_t)PING_INTERVAL_MS) {
            vTaskDelay(pdMS_TO_TICKS(PING_INTERVAL_MS - ms));
        }
    }
    wifi::icmp_close(sock);
    printf("sent=%" PRIu32 "\nreceived=%" PRIu32 "\n", sent, received);
    return received > 0 ? 0 : fail("unreachable");
}

int cmd_portal(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "close") == 0) {
        wifi::request_portal(false);
        return 0;
    }
    if (argc != 1) {
        printf("usage: portal | portal close\n");
        return fail("usage");
    }
    wifi::request_portal(true);
    for (int waited = 0; waited < PORTAL_WAIT_MS; waited += 100) {
        if (wifi::portal_open()) return 0;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return fail("failed");
}

int cmd_ota(int argc, char **argv)
{
    bool force = false;
    const char *target = nullptr;
    bool ok = argc >= 3 && argc <= 5;
    for (int i = 3; ok && i < argc; ++i) {
        if (strcmp(argv[i], "force") == 0 && !force)      force = true;
        else if (strcmp(argv[i], "panel") == 0 && !target) target = "panel";
        else ok = false;
    }
    if (!ok) {
        printf("usage: ota <url> <sha256> [force] [panel]\n");
        return fail("usage");
    }
    char reason[48] = "failed";
    if (ota::request_from_console(argv[1], argv[2], force, target, reason, sizeof(reason)) != ESP_OK) {
        return fail(reason[0] ? reason : "failed");
    }
    printf("ota=started\n");
    return 0;
}

const Cmd CMDS[] = {
    { "help",    "", "List the commands", cmd_help },
    { "status",  "", "Device, network, MQTT, time and update state", cmd_status },
    { "config",  "list | schema | get <key> | set <key> <value> [...] | reset <key>",
      "Settings (one transaction per `set` line)", cmd_config },
    { "factory", "yes", "Erase all settings and reboot", cmd_factory },
    { "reboot",  "", "Restart the device", cmd_reboot },
    { "wifi",    "scan", "Networks in range, strongest first", cmd_wifi },
    { "ping",    "<host|ip> [count]", "ICMP ping from the device", cmd_ping },
    { "portal",  "[close]", "Open or close the provisioning portal", cmd_portal },
    { "ota",     "<url> <sha256> [force] [panel]", "Firmware update without MQTT", cmd_ota },
};
const size_t N_CMDS = sizeof(CMDS) / sizeof(CMDS[0]);

void run_line(char *line)
{
    char *argv[MAX_ARGS];
    const int argc = split_args(line, argv, MAX_ARGS);
    if (argc == 0) return;
    if (argc < 0) {
        printf("error=usage\n");
        return;
    }
    for (size_t i = 0; i < N_CMDS; ++i) {
        if (strcmp(argv[0], CMDS[i].name) == 0) {
            if (CMDS[i].fn(argc, argv) == 0) printf("ok\n");
            return;
        }
    }
    printf("error=unknown_command\n");
}

// ---------------------------------------------------------------------
// editor operations (console task, output lock held)
// ---------------------------------------------------------------------
void set_line(const char *text)
{
    strlcpy(s_ed->line, text, sizeof(s_ed->line));
    s_ed->len = s_ed->pos = strlen(s_ed->line);
}

void insert_char(char c)
{
    Editor &e = *s_ed;
    if (e.len + 1 >= sizeof(e.line)) return;
    memmove(&e.line[e.pos + 1], &e.line[e.pos], e.len - e.pos);
    e.line[e.pos++] = c;
    e.len++;
    e.line[e.len] = '\0';
}

void delete_at(size_t at)
{
    Editor &e = *s_ed;
    if (at >= e.len) return;
    memmove(&e.line[at], &e.line[at + 1], e.len - at - 1);
    e.len--;
    e.line[e.len] = '\0';
}

void hist_add(const char *line)
{
    Editor &e = *s_ed;
    if (line[0] == '\0' || (e.hist_n > 0 && strcmp(e.hist[0], line) == 0)) return;
    memmove(e.hist[1], e.hist[0], sizeof(e.hist[0]) * (HIST_LEN - 1));
    strlcpy(e.hist[0], line, sizeof(e.hist[0]));
    if (e.hist_n < HIST_LEN) e.hist_n++;
}

void hist_step(int dir)   // +1 = older, -1 = newer
{
    Editor &e = *s_ed;
    const int idx = e.hist_idx + dir;
    if (idx < -1 || idx >= e.hist_n) return;
    if (e.hist_idx == -1) strlcpy(e.saved, e.line, sizeof(e.saved));
    e.hist_idx = idx;
    set_line(idx == -1 ? e.saved : e.hist[idx]);
}

void complete()
{
    Editor &e = *s_ed;
    if (memchr(e.line, ' ', e.len)) return;      // first word only
    const Cmd *match = nullptr;
    int hits = 0;
    for (size_t i = 0; i < N_CMDS; ++i) {
        if (strncmp(CMDS[i].name, e.line, e.len) == 0) { match = &CMDS[i]; ++hits; }
    }
    if (hits == 1) {
        set_line(match->name);
        insert_char(' ');
    } else if (hits > 1) {
        fputs("\r\n", stdout);
        for (size_t i = 0; i < N_CMDS; ++i) {
            if (strncmp(CMDS[i].name, e.line, e.len) == 0) {
                fputs(CMDS[i].name, stdout);
                fputs("  ", stdout);
            }
        }
        fputs("\n", stdout);
    }
}

// Driver-backed, blocking stdin on the USB-Serial-JTAG port. Called from
// the console task: the driver's interrupt is allocated on the calling
// core, which must be CPU1 (CPU0 runs the control loop).
esp_err_t transport_init()
{
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    usb_serial_jtag_vfs_set_rx_line_endings(ESP_LINE_ENDINGS_LF);    // raw: CR stays CR
    usb_serial_jtag_vfs_set_tx_line_endings(ESP_LINE_ENDINGS_CRLF);
    fcntl(fileno(stdout), F_SETFL, 0);
    fcntl(fileno(stdin), F_SETFL, 0);
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    esp_err_t e = ESP_OK;
    if (!usb_serial_jtag_is_driver_installed()) e = usb_serial_jtag_driver_install(&cfg);
    if (e != ESP_OK) return e;
    usb_serial_jtag_vfs_use_driver();
    setvbuf(stdin, nullptr, _IONBF, 0);
    return ESP_OK;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

int read_char()
{
    unsigned char c;
    return read(fileno(stdin), &c, 1) == 1 ? c : -1;
}

void task(void *)
{
    enum { K_NONE, K_ESC, K_CSI } esc = K_NONE;
    int csi_num = 0;
    int prev = 0;
    char *cmd = static_cast<char *>(malloc(LINE_LEN));

    const esp_err_t te = transport_init();
    if (te != ESP_OK || !cmd) {
        ESP_LOGE(TAG, "transport: %s - console TX only",
                 te != ESP_OK ? esp_err_to_name(te) : "no memory");
        free(cmd);
        vTaskDelete(nullptr);
        return;
    }
    if (out_lock(portMAX_DELAY)) {
        fputs("\n", stdout);
        redraw();
        out_unlock();
    }
    for (;;) {
        const int c = read_char();
        if (c < 0) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        const bool locked = out_lock(pdMS_TO_TICKS(200));
        Editor &e = *s_ed;
        bool enter = false;

        if (esc == K_ESC) {
            esc = (c == '[' || c == 'O') ? K_CSI : K_NONE;
            csi_num = 0;
        } else if (esc == K_CSI) {
            if (c >= '0' && c <= '9') {
                csi_num = csi_num * 10 + (c - '0');
            } else if (c == ';') {
                csi_num = 0;                           // modifiers (ESC[1;5C): ignored
            } else {
                esc = K_NONE;
                switch (c) {
                case 'A': hist_step(+1); break;
                case 'B': hist_step(-1); break;
                case 'C': if (e.pos < e.len) e.pos++; break;
                case 'D': if (e.pos > 0) e.pos--; break;
                case 'H': e.pos = 0; break;
                case 'F': e.pos = e.len; break;
                case '~':
                    if (csi_num == 3) delete_at(e.pos);
                    else if (csi_num == 1 || csi_num == 7) e.pos = 0;
                    else if (csi_num == 4 || csi_num == 8) e.pos = e.len;
                    break;
                default: break;
                }
            }
        } else if (c == 0x1b) {
            esc = K_ESC;
        } else if (c == '\r' || c == '\n') {
            enter = !(c == '\n' && prev == '\r');      // CR LF = one Enter
        } else if (c == 0x7f || c == 0x08) {
            if (e.pos > 0) delete_at(--e.pos);
        } else if (c == 0x03 || c == 0x15) {           // Ctrl-C, Ctrl-U
            e.len = e.pos = 0;
            e.line[0] = '\0';
            e.hist_idx = -1;
        } else if (c == 0x01) {                        // Ctrl-A
            e.pos = 0;
        } else if (c == 0x05) {                        // Ctrl-E
            e.pos = e.len;
        } else if (c == '\t') {
            complete();
        } else if (c >= 0x20 && c < 0x7f) {
            insert_char((char)c);
        }
        prev = c;

        if (enter) {
            // Leave the typed command on screen; its output goes below.
            redraw();
            fputs("\n", stdout);
            fflush(stdout);
            s_prompt_shown.store(false);
            e.line[e.len] = '\0';
            strlcpy(cmd, e.line, LINE_LEN);
            hist_add(e.line);
            e.hist_idx = -1;
            e.len = e.pos = 0;
            e.line[0] = '\0';
            if (locked) out_unlock();
            run_line(cmd);
            fflush(stdout);
            if (out_lock(pdMS_TO_TICKS(200))) {
                redraw();
                out_unlock();
            }
            continue;
        }
        if (esc == K_NONE) redraw();
        if (locked) out_unlock();
    }
}

} // namespace

void start()
{
    static bool started = false;
    if (started) return;
    started = true;

    s_ed = static_cast<Editor *>(heap_caps_calloc(1, sizeof(Editor),
                                                  MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    s_out = xSemaphoreCreateRecursiveMutex();
    if (!s_ed || !s_out) {
        ESP_LOGE(TAG, "no memory - console off");
        return;
    }
    s_ed->hist_idx = -1;
    snprintf(s_prompt, sizeof(s_prompt), "%s> ", config::device_id());

    // The hook is inert until the task has drawn the prompt.
    s_prev_vprintf = esp_log_set_vprintf(log_vprintf);
    if (xTaskCreatePinnedToCore(task, "console", TASK_STACK, nullptr, TASK_PRIO, nullptr,
                                NET_CORE) != pdPASS) {
        esp_log_set_vprintf(s_prev_vprintf);
        ESP_LOGE(TAG, "task not started - console TX only");
    }
}

} // namespace hat::net::console

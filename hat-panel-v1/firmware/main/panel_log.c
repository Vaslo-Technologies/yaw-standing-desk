#include "panel_log.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/ringbuf.h"

#define LOG_LINE_MAX     160    // longer lines are cut
#define BUFFER_BYTES 4096   // lines waiting for the link task; overflow is dropped

static vprintf_like_t   s_prev;
static RingbufHandle_t  s_ring;
static volatile uint8_t s_level;      // 0 = off

// ESP-IDF log lines start with the level letter, optionally after an ANSI
// colour sequence: "\033[0;32mI (1234) tag: text\033[0m\n".
static uint8_t line_level(const char *p)
{
    switch (*p) {
    case 'E': return ESP_LOG_ERROR;
    case 'W': return ESP_LOG_WARN;
    case 'I': return ESP_LOG_INFO;
    case 'D': return ESP_LOG_DEBUG;
    case 'V': return ESP_LOG_VERBOSE;
    default:  return 0;               // not a log line (raw printf)
    }
}

static int hook(const char *fmt, va_list ap)
{
    const uint8_t want = s_level;
    if (want != 0 && s_ring) {
        char line[LOG_LINE_MAX];
        va_list copy;
        va_copy(copy, ap);
        int n = vsnprintf(line, sizeof(line), fmt, copy);
        va_end(copy);
        if (n > 0) {
            if (n >= (int)sizeof(line)) n = sizeof(line) - 1;
            const char *p = line;
            if (n > 2 && p[0] == '\033' && p[1] == '[') {       // leading colour
                const char *m = memchr(p, 'm', (size_t)n);
                if (m) { n -= (int)(m + 1 - p); p = m + 1; }
            }
            while (n > 0 && (p[n - 1] == '\n' || p[n - 1] == '\r')) n--;
            if (n >= 4 && memcmp(p + n - 4, "\033[0m", 4) == 0) n -= 4;  // trailing reset
            const uint8_t lvl = line_level(p);
            if (n > 0 && lvl != 0 && lvl <= want) {
                // Never blocks: a full buffer loses the line, not the caller's time.
                xRingbufferSend(s_ring, p, (size_t)n, 0);
            }
        }
    }
    return s_prev ? s_prev(fmt, ap) : vprintf(fmt, ap);
}

void panel_log_init(void)
{
    s_ring = xRingbufferCreate(BUFFER_BYTES, RINGBUF_TYPE_NOSPLIT);
    s_prev = esp_log_set_vprintf(hook);
}

void panel_log_set_level(uint8_t level)
{
    if (level > ESP_LOG_VERBOSE) level = ESP_LOG_VERBOSE;
    s_level = level;
    if (level == 0 && s_ring) {
        // Drop what was queued for a listener that is no longer there.
        size_t n;
        void *item;
        while ((item = xRingbufferReceive(s_ring, &n, 0)) != NULL) {
            vRingbufferReturnItem(s_ring, item);
        }
    }
}

size_t panel_log_pop(char *out, size_t max)
{
    if (!s_ring) return 0;
    size_t n = 0;
    void *item = xRingbufferReceive(s_ring, &n, 0);
    if (!item) return 0;
    if (n > max) n = max;
    memcpy(out, item, n);
    vRingbufferReturnItem(s_ring, item);
    return n;
}

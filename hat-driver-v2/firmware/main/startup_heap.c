// Start-up heap probe.
//
// Until the FreeRTOS scheduler runs, only the RAM below the ROM/bootloader
// area is usable as heap (see heap_init in the boot log, first "RAM" line,
// plus the small RTCRAM region). ESP-Hosted allocates its packet pools and
// task stacks from that window in a start-up constructor, and the system
// tasks (main, esp_timer, ipc, idle) must still fit afterwards. When they do
// not, the boot asserts in xTaskCreateStaticPinnedToCore
// (xPortcheckValidStackMem) - field crash 2026-11-19.
//
// This hook runs as the last secondary init function, i.e. after all
// constructors, and records what is left. startup_heap_log() prints it, so
// the margin is visible in every boot log.
#include "startup_heap.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_private/startup_internal.h"

// Still to be allocated after the probe: main, idle x2, ipc x2 stacks + TCBs.
#define STARTUP_HEAP_WARN_BYTES  (16 * 1024)

static size_t s_free;
static size_t s_largest;

ESP_SYSTEM_INIT_FN(startup_heap_probe, SECONDARY, BIT(0), 999)
{
    const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT;
    s_free    = heap_caps_get_free_size(caps);
    s_largest = heap_caps_get_largest_free_block(caps);
    return ESP_OK;
}

void startup_heap_log(void)
{
    static const char *TAG = "startup_heap";
    if (s_free < STARTUP_HEAP_WARN_BYTES) {
        ESP_LOGW(TAG, "before scheduler: %u B free (largest %u B) - LOW, "
                 "next firmware growth may fail to boot",
                 (unsigned)s_free, (unsigned)s_largest);
    } else {
        ESP_LOGI(TAG, "before scheduler: %u B free (largest %u B)",
                 (unsigned)s_free, (unsigned)s_largest);
    }
}

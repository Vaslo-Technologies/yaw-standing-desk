# Pull in the shared UI tree (../../ui/**/*.c, recursively — components/,
# screens/, state/, theme/fonts/). The sim build does the same thing —
# keeping the firmware glob in sync means no manual edits when screens or
# components are added.
file(GLOB_RECURSE UI_SOURCES "${CMAKE_CURRENT_LIST_DIR}/../../ui/*.c")

idf_component_register(
    SRCS
        "main.c"
        "touch_calib.c"
        "scr_calib.c"
        "hatbus_link.c"
        "display_power.c"
        "panel_prefs.c"
        "panel_log.c"
        "panel_ota.c"
        "scr_ota.c"
        "standing.c"
        "bsp/lcd_panel_ili9488.c"
        "bsp/touch_init.c"
        ${UI_SOURCES}
    INCLUDE_DIRS
        "."
        "bsp"
        # so shared code can `#include "ui/ui.h"`, `#include "state/ui_state.h"` etc.
        "../.."
        "../../ui"
    REQUIRES
        driver
        esp_lcd
        nvs_flash
        hatbus_proto
        app_update
        esp_app_format
        esp_partition
        esp_ringbuf
        esp_timer
        mbedtls
)

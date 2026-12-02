// LVGL config for the headless screenshot build. Mirrors sim/lv_conf.h
// (same colour depth and fonts) minus the SDL backend.
//
// LVGL version: 9.2.2 (the version the firmware pins)

#ifndef LV_CONF_H
#define LV_CONF_H

#include <stdint.h>

#define LV_COLOR_DEPTH              16

#define LV_USE_OS                   LV_OS_NONE
#define LV_DRAW_SW_COMPLEX          1

#define LV_MEM_SIZE                 (512 * 1024U)

#define LV_USE_SDL                  0

#define LV_USE_LOG                  1
#define LV_LOG_LEVEL                LV_LOG_LEVEL_WARN
#define LV_LOG_PRINTF               1

#define LV_USE_ASSERT_NULL          1
#define LV_USE_ASSERT_MALLOC        1
#define LV_USE_ASSERT_STYLE         0
#define LV_USE_ASSERT_MEM_INTEGRITY 0
#define LV_USE_ASSERT_OBJ           0

#define LV_FONT_MONTSERRAT_12       1
#define LV_FONT_MONTSERRAT_14       1
#define LV_FONT_MONTSERRAT_16       1
#define LV_FONT_MONTSERRAT_20       1
#define LV_FONT_MONTSERRAT_28       1
#define LV_FONT_MONTSERRAT_48       1

#define LV_FONT_DEFAULT             &lv_font_montserrat_16

#define LV_USE_LABEL                1
#define LV_LABEL_TEXT_SELECTION     0
#define LV_USE_BUTTON               1
#define LV_USE_FLEX                 1
#define LV_USE_GRID                 1

// Setup guide shows the Wi-Fi pairing code. Firmware: CONFIG_LV_USE_QRCODE=y.
#define LV_USE_QRCODE               1

#define LV_USE_THEME_DEFAULT        1
#define LV_THEME_DEFAULT_DARK       1
#define LV_USE_THEME_BASIC          1

#endif // LV_CONF_H

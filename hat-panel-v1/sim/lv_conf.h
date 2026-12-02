// LVGL config for the SDL simulator build. Mirror the firmware lv_conf as
// much as is practical — same fonts, same color depth, same memory layout
// rules — so behavior in sim matches HW.
//
// Reference: lv_conf_template.h in the LVGL sources.
// LVGL version: 9.2.2 (the version the firmware pins)

#ifndef LV_CONF_H
#define LV_CONF_H

#include <stdint.h>

// Color depth: ILI9488 path uses RGB565 (LV_COLOR_16_SWAP for big-endian).
// Sim renders to SDL surface, which is XRGB8888 internally — LVGL handles
// the conversion. Keep 16-bit for visual parity with HW.
#define LV_COLOR_DEPTH              16

#define LV_USE_OS                   LV_OS_NONE
#define LV_DRAW_SW_COMPLEX          1

#define LV_MEM_SIZE                 (256 * 1024U)

// SDL backend
#define LV_USE_SDL                  1
#define LV_SDL_INCLUDE_PATH         <SDL2/SDL.h>
#define LV_SDL_RENDER_MODE          LV_DISPLAY_RENDER_MODE_DIRECT
#define LV_SDL_BUF_COUNT            1
#define LV_SDL_FULLSCREEN           0
#define LV_SDL_MOUSEWHEEL_MODE      LV_SDL_MOUSEWHEEL_MODE_ENCODER

#define LV_USE_LOG                  1
#define LV_LOG_LEVEL                LV_LOG_LEVEL_WARN
#define LV_LOG_PRINTF               1

#define LV_USE_ASSERT_NULL          1
#define LV_USE_ASSERT_MALLOC        1
#define LV_USE_ASSERT_STYLE         0
#define LV_USE_ASSERT_MEM_INTEGRITY 0
#define LV_USE_ASSERT_OBJ           0

#define LV_TICK_CUSTOM              1
#define LV_TICK_CUSTOM_INCLUDE      "SDL2/SDL.h"
#define LV_TICK_CUSTOM_SYS_TIME_EXPR  (SDL_GetTicks())

// Fonts — keep enabled the sizes referenced by theme_font(). Disabling
// unused fonts saves binary size; the simulator keeps the same set as the firmware.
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

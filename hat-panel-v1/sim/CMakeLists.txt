cmake_minimum_required(VERSION 3.16)
project(hat_panel_sim C)

# Desktop simulator of the HAT Panel UI: the UI sources from ../ui, LVGL with
# its SDL2 backend and a fake driver (sim_driver.c). Use build.sh; it fetches
# LVGL into third_party/ first.

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Locate SDL2 via pkg-config (works with Homebrew on macOS)
find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL2 REQUIRED sdl2)

# LVGL uses SDL2 internally — propagate the SDL2 include dirs to its build
# so its lv_sdl_*.c files can resolve `#include <SDL2/SDL.h>`. Homebrew on
# Apple Silicon installs to /opt/homebrew/include/SDL2 which is not on the
# default search path.
include_directories(SYSTEM ${SDL2_INCLUDE_DIRS})

# LVGL — fetched as a sibling of this CMakeLists.txt under third_party/lvgl,
# populated by build.sh on first run.
set(LVGL_DIR "${CMAKE_CURRENT_LIST_DIR}/third_party/lvgl")
if(NOT EXISTS "${LVGL_DIR}/CMakeLists.txt")
    message(FATAL_ERROR
        "LVGL not found at ${LVGL_DIR}. Run build.sh to fetch it.")
endif()

# Point LVGL at our lv_conf.h. LV_CONF_INCLUDE_SIMPLE tells LVGL to use
# `#include "lv_conf.h"` with the regular include path resolution rather
# than its bundled template.
add_compile_definitions(LV_CONF_INCLUDE_SIMPLE)
set(LV_CONF_BUILD_DISABLE_EXAMPLES ON CACHE BOOL "" FORCE)
set(LV_CONF_BUILD_DISABLE_DEMOS ON CACHE BOOL "" FORCE)
include_directories(BEFORE "${CMAKE_CURRENT_LIST_DIR}")  # for lv_conf.h

add_subdirectory(${LVGL_DIR} lvgl_build)

# LVGL unconditionally adds ARM NEON / Helium .S assembler files to its sources
# regardless of host architecture. On Apple Silicon Macs the Apple clang asm
# driver chokes on them ("unrecognized instruction mnemonic"). Strip them out
# of the lvgl target's source list — the C fallback paths cover all blending.
get_target_property(_LVGL_SRCS lvgl SOURCES)
list(FILTER _LVGL_SRCS EXCLUDE REGEX ".*/blend/(neon|helium)/.*\\.S$")
set_target_properties(lvgl PROPERTIES SOURCES "${_LVGL_SRCS}")

# Shared UI code
file(GLOB_RECURSE UI_SOURCES
    "${CMAKE_CURRENT_LIST_DIR}/../ui/*.c"
)

add_executable(hat_panel_sim
    main.c
    sim_driver.c
    ${UI_SOURCES}
)

target_include_directories(hat_panel_sim PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/.."          # so #include "ui/ui.h" works
    "${CMAKE_CURRENT_LIST_DIR}/../ui"       # so #include "theme/theme.h" works
    "${CMAKE_CURRENT_LIST_DIR}"             # sim_driver.h
    ${SDL2_INCLUDE_DIRS}
)

target_link_libraries(hat_panel_sim PRIVATE
    lvgl
    ${SDL2_LIBRARIES}
    m
)

target_link_directories(hat_panel_sim PRIVATE ${SDL2_LIBRARY_DIRS})

target_compile_options(hat_panel_sim PRIVATE
    -Wall -Wextra -Wno-unused-parameter
    ${SDL2_CFLAGS_OTHER}
)

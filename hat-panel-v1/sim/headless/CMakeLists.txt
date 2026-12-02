cmake_minimum_required(VERSION 3.16)
project(hat_panel_headless C)

# Headless renderer for screenshots: the same ui/ sources as the SDL simulator
# and the firmware, but no SDL. LVGL draws into a memory framebuffer.
#
# LVGL_DIR must point at an LVGL 9.2.2 checkout (../build.sh passes it).

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

if(NOT LVGL_DIR OR NOT EXISTS "${LVGL_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "LVGL not found. Pass -DLVGL_DIR=<path to LVGL 9.2.2> or use ../build.sh shots.")
endif()

set(ROOT "${CMAKE_CURRENT_LIST_DIR}/../..")

add_compile_definitions(LV_CONF_INCLUDE_SIMPLE)
include_directories(BEFORE "${CMAKE_CURRENT_LIST_DIR}")   # this dir's lv_conf.h

set(LV_CONF_BUILD_DISABLE_EXAMPLES ON CACHE BOOL "" FORCE)
set(LV_CONF_BUILD_DISABLE_DEMOS ON CACHE BOOL "" FORCE)
add_subdirectory(${LVGL_DIR} lvgl_build)

# Same workaround as the SDL sim: drop the ARM assembler blend files.
get_target_property(_LVGL_SRCS lvgl SOURCES)
list(FILTER _LVGL_SRCS EXCLUDE REGEX ".*/blend/(neon|helium)/.*\\.S$")
set_target_properties(lvgl PROPERTIES SOURCES "${_LVGL_SRCS}")

file(GLOB_RECURSE UI_SOURCES "${ROOT}/ui/*.c")

add_executable(hat_panel_headless
    headless.c
    "${ROOT}/sim/sim_driver.c"
    ${UI_SOURCES}
)

target_include_directories(hat_panel_headless PRIVATE
    "${ROOT}"          # "ui/ui.h"
    "${ROOT}/ui"       # "theme/theme.h"
    "${ROOT}/sim"      # "sim_driver.h"
)

target_link_libraries(hat_panel_headless PRIVATE lvgl m)
target_compile_options(hat_panel_headless PRIVATE -Wall -Wextra -Wno-unused-parameter)

cmake_minimum_required(VERSION 3.16)

# Shared driver<->panel components (HAT Bus protocol) live in shared/ at
# the repo root so both firmwares compile the exact same wire format.
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../shared/components")

# ---- firmware version + build id --------------------------------------
# version.txt holds a plain semver (X.Y.Z) and is the single source of the
# app version (esp_app_desc_t::version, HELLO, MQTT, OTA version policy).
# `HAT_VERSION=0.2.1 idf.py -B build_v021 build` builds a test image of
# another version (env is read at configure time: use a fresh build dir).
if(DEFINED ENV{HAT_VERSION} AND NOT "$ENV{HAT_VERSION}" STREQUAL "")
    set(PROJECT_VER "$ENV{HAT_VERSION}")
else()
    file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/version.txt" PROJECT_VER LIMIT_COUNT 1)
    string(STRIP "${PROJECT_VER}" PROJECT_VER)
endif()
if(NOT PROJECT_VER MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
    message(FATAL_ERROR "Firmware version \"${PROJECT_VER}\" is not a plain semver X.Y.Z "
                        "(version.txt or HAT_VERSION)")
endif()
# Build id: git short hash of this repository at configure time, "-dirty"
# with uncommitted changes to tracked files. Compile definition
# HAT_FW_BUILD="..." for every component.
find_package(Git QUIET)
set(HAT_FW_BUILD "nogit")
if(GIT_FOUND)
    execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --short HEAD
                    WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}"
                    OUTPUT_VARIABLE _hat_git OUTPUT_STRIP_TRAILING_WHITESPACE
                    RESULT_VARIABLE _hat_git_rc ERROR_QUIET)
    if(_hat_git_rc EQUAL 0 AND NOT _hat_git STREQUAL "")
        set(HAT_FW_BUILD "${_hat_git}")
        execute_process(COMMAND "${GIT_EXECUTABLE}" diff-index --quiet HEAD --
                        WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}"
                        RESULT_VARIABLE _hat_dirty ERROR_QUIET)
        if(NOT _hat_dirty EQUAL 0)
            set(HAT_FW_BUILD "${HAT_FW_BUILD}-dirty")
        endif()
    endif()
endif()
message(STATUS "Firmware version ${PROJECT_VER}, build ${HAT_FW_BUILD}")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/version.txt")
idf_build_set_property(COMPILE_DEFINITIONS "HAT_FW_BUILD=\"${HAT_FW_BUILD}\"" APPEND)
# `HAT_OTA_NO_CONFIRM=1` builds an image that never confirms itself after an
# OTA (hat_net rolls it back after 180 s) - for the rollback test only.
if(DEFINED ENV{HAT_OTA_NO_CONFIRM} AND NOT "$ENV{HAT_OTA_NO_CONFIRM}" STREQUAL "")
    idf_build_set_property(COMPILE_DEFINITIONS "HAT_OTA_TEST_NO_CONFIRM=1" APPEND)
    message(WARNING "HAT_OTA_NO_CONFIRM: test image that never confirms an OTA")
endif()

project(hat_driver)

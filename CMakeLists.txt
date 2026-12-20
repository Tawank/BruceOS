# The following five lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.22)

set(EXTRA_COMPONENT_DIRS src)

# Keep each board's (and the emulator's) sdkconfig isolated from the others.
# ESP-IDF's project.cmake always resolves SDKCONFIG to
# ${CMAKE_SOURCE_DIR}/sdkconfig regardless of -B, so every non-default build
# dir must redirect it explicitly to get its own persistent config. Build
# directory naming convention: build-qemu for the QEMU test image,
# build-board/<board> for a board under boards/<board>/sdkconfig.defaults
# (nested under one build-board/ parent so it's a single .gitignore entry;
# see tools/board.py, which drives this from board ids).
get_filename_component(BRUCE_BUILD_DIR_NAME "${CMAKE_BINARY_DIR}" NAME)
get_filename_component(BRUCE_BUILD_DIR_PARENT "${CMAKE_BINARY_DIR}" DIRECTORY)
get_filename_component(BRUCE_BUILD_DIR_PARENT_NAME "${BRUCE_BUILD_DIR_PARENT}" NAME)
if(BRUCE_BUILD_DIR_NAME STREQUAL "build-qemu")
    set(SDKCONFIG "${CMAKE_BINARY_DIR}/sdkconfig")
    set(SDKCONFIG_DEFAULTS "sdkconfig.defaults;sdkconfig.defaults.qemu")
elseif(BRUCE_BUILD_DIR_PARENT_NAME STREQUAL "build-board")
    set(BRUCE_BOARD_ID "${BRUCE_BUILD_DIR_NAME}")
    set(BRUCE_BOARD_DIR "${CMAKE_CURRENT_LIST_DIR}/boards/${BRUCE_BOARD_ID}")
    if(EXISTS "${BRUCE_BOARD_DIR}/sdkconfig.defaults")
        set(SDKCONFIG "${CMAKE_BINARY_DIR}/sdkconfig")
        # Keep in sync with tools/board.py's board_defaults(). A board's `common`
        # file names the boards/ directory whose sdkconfig.defaults it shares.
        set(BRUCE_BOARD_DEFAULTS "boards/${BRUCE_BOARD_ID}/sdkconfig.defaults")
        if(EXISTS "${BRUCE_BOARD_DIR}/common")
            file(STRINGS "${BRUCE_BOARD_DIR}/common" BRUCE_BOARD_COMMON LIMIT_COUNT 1)
            list(PREPEND BRUCE_BOARD_DEFAULTS "boards/${BRUCE_BOARD_COMMON}/sdkconfig.defaults")
        endif()
        # sdkconfig.defaults.psram or .no-psram, by whether the board sets CONFIG_SPIRAM=y.
        set(BRUCE_MEMORY_DEFAULTS "sdkconfig.defaults.no-psram")
        foreach(defaults ${BRUCE_BOARD_DEFAULTS})
            file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/${defaults}" BRUCE_BOARD_PSRAM REGEX "^CONFIG_SPIRAM=y")
            if(BRUCE_BOARD_PSRAM)
                set(BRUCE_MEMORY_DEFAULTS "sdkconfig.defaults.psram")
            endif()
        endforeach()
        set(SDKCONFIG_DEFAULTS "sdkconfig.defaults;${BRUCE_MEMORY_DEFAULTS};${BRUCE_BOARD_DEFAULTS}")
    endif()
endif()

# Optimization comes from sdkconfig. IDEs (VS Code's CMake Tools) configure
# build/ as Debug, which makes mbedTLS add -O0 and overflows the app partition.
set(CMAKE_BUILD_TYPE "" CACHE STRING "Unused: sdkconfig sets the optimization" FORCE)

if("$ENV{IDF_PATH}" STREQUAL "" OR NOT EXISTS "$ENV{IDF_PATH}/tools/cmake/project.cmake")
    message(FATAL_ERROR
        "ESP-IDF is not active (IDF_PATH='$ENV{IDF_PATH}'). "
        "Source the export.sh from your ESP-IDF installation before running CMake. "
        "For VS Code CMake Tools, start VS Code from the activated shell."
    )
endif()
include("$ENV{IDF_PATH}/tools/cmake/project.cmake")

# ESP32-P4 chips before v3.0 (CONFIG_ESP32P4_SELECTS_REV_LESS_V3, e.g. the
# T-Display-P4 V1.0) need older Espressif audio libraries than the rest, as
# picked in src/idf_component.yml. The component manager resolves
# dependencies before Kconfig runs on a fresh build dir, so that choice is
# made here from the config files and handed over as
# BRUCE_ESP32P4_PRE_V3 (0/1). Those builds keep their own lock file: one
# lock solved for the other versions would otherwise be reused as is.
if(DEFINED SDKCONFIG)
    set(BRUCE_SDKCONFIG_FILE "${SDKCONFIG}")
else()
    set(BRUCE_SDKCONFIG_FILE "${CMAKE_CURRENT_LIST_DIR}/sdkconfig")
endif()
if(EXISTS "${BRUCE_SDKCONFIG_FILE}")
    set(BRUCE_CONFIG_FILES "${BRUCE_SDKCONFIG_FILE}")
else()
    set(BRUCE_CONFIG_FILES "")
    foreach(defaults ${SDKCONFIG_DEFAULTS})
        if(NOT IS_ABSOLUTE "${defaults}")
            set(defaults "${CMAKE_CURRENT_LIST_DIR}/${defaults}")
        endif()
        list(APPEND BRUCE_CONFIG_FILES "${defaults}")
    endforeach()
endif()
set(BRUCE_ESP32P4_PRE_V3 0)
foreach(config_file ${BRUCE_CONFIG_FILES})
    if(EXISTS "${config_file}")
        # The last file to set it wins, as in Kconfig's defaults.
        file(STRINGS "${config_file}" pre_v3 REGEX "^(# )?CONFIG_ESP32P4_SELECTS_REV_LESS_V3[= ]")
        if(pre_v3)
            list(GET pre_v3 -1 pre_v3)
        endif()
        if(pre_v3 MATCHES "=y$")
            set(BRUCE_ESP32P4_PRE_V3 1)
        elseif(pre_v3)
            set(BRUCE_ESP32P4_PRE_V3 0)
        endif()
    endif()
endforeach()
set(ENV{BRUCE_ESP32P4_PRE_V3} "${BRUCE_ESP32P4_PRE_V3}")
if(BRUCE_ESP32P4_PRE_V3)
    idf_build_set_property(DEPENDENCIES_LOCK "${CMAKE_CURRENT_LIST_DIR}/dependencies.esp32p4-pre-v3.lock")
endif()

# LVGL reads only src/core_sdk/lvgl/lv_conf.h, never ESP-IDF's Kconfig, so
# apps built against the same file get the same configuration.
idf_build_set_property(COMPILE_OPTIONS "-I${CMAKE_CURRENT_LIST_DIR}/src/core_sdk/lvgl" APPEND)
idf_build_set_property(COMPILE_DEFINITIONS "LV_KCONFIG_IGNORE" APPEND)
# The board's HAL device list, boards/<id>/board.c (see src/CMakeLists.txt).
idf_build_set_property(BRUCE_BOARD_ID "${BRUCE_BOARD_ID}")
project(BruceIDF)

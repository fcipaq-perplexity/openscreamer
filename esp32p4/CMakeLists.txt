cmake_minimum_required(VERSION 3.16)

# OpenScreamer for the ESP32-P4 (port/src built over an SDL2 stand-in).
#
# Target board, implemented by the "board" component in boards/<name>/board:
#   pico_held  Pico Held 2 v1.2 / 1.3 / 1.4, chosen at runtime (720x720 DSI, buttons + stick, USB CDC console) - default
#   p4evb      ESP32-P4 Function EV Board with the 7" 1024x600 panel, USB keyboard
# Use a separate build directory per board, e.g.
#   idf.py -B build_p4evb -DOS_BOARD=p4evb build
set(OS_BOARD "pico_held" CACHE STRING "Target board (pico_held, p4evb)")
if(NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/boards/${OS_BOARD}/board/CMakeLists.txt")
    message(FATAL_ERROR "Unknown OS_BOARD '${OS_BOARD}' (see boards/)")
endif()
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/boards/${OS_BOARD}/board")

# Per-board configuration: common defaults + board defaults, kept in sdkconfig.<board>
# so switching boards does not mix configurations.
if(NOT DEFINED SDKCONFIG_DEFAULTS)
    set(SDKCONFIG_DEFAULTS "sdkconfig.defaults;sdkconfig.defaults.${OS_BOARD}")
endif()
if(NOT DEFINED SDKCONFIG)
    set(SDKCONFIG "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.${OS_BOARD}")
endif()

# Trim the build to main and what it depends on.
set(COMPONENTS main)

# The component manager's check for newer versions reads their manifests; a newer
# esp_video (pulled in by the dev board's BSP) asks for a Kconfig option the locked
# one does not define, and the configuration then stops ("Missing required kconfig
# option after retry"). The lock files decide the versions: no check.
set(ENV{IDF_COMPONENT_CHECK_NEW_VERSION} 0)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(DEPENDENCIES_LOCK "${CMAKE_CURRENT_LIST_DIR}/dependencies.lock.${OS_BOARD}")
project(openscreamer_esp32p4)

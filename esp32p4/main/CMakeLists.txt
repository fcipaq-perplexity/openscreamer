idf_component_register(
    SRCS "main.c" "os_exit.c" "crash_report.c" "stall_monitor.c" "battery_ui.c" "sd_missing_screen.c"
         "screen_image.c" "sd_missing_image.c"
    INCLUDE_DIRS "."
    REQUIRES board_api board pc_sampler fb_present sdl_esp openscreamer esp_lcd esp_timer pthread espcoredump
             esp_mm
)
# exit() ends in the firmware's hook (os_exit.c), not in abort()
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=_exit")
# the board has a built-in controller (the handheld) or not (the dev board: USB keyboard)
if(OS_BOARD STREQUAL "pico_held")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE BOARD_HAS_PAD=1)
else()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE BOARD_HAS_PAD=0)
endif()

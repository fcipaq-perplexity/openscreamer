# Board support for the Pico Held 2 (PCB rev 1.3): power latch, HD395003C30
# MIPI-DSI display, SD card, built-in buttons, USB CDC console.
# Implements components/board_api/include/board.h.
idf_component_register(
    SRCS "board.c" "board_display.c" "board_storage.c" "board_buttons.c" "board_console.c" "board_audio.c"
         "board_adc.c" "board_battery.c" "boot_logo.c"
    REQUIRES board_api esp_lcd
    PRIV_REQUIRES esp_driver_gpio esp_driver_i2s esp_adc esp_driver_ledc esp_driver_sdmmc sdmmc fatfs esp_hw_support esp_timer
                  vfs espressif__esp_tinyusb
)

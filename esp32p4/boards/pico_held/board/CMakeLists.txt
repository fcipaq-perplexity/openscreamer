# Board support for the Pico Held 2 v1.2 / v1.3 / v1.4 (chosen at runtime, pico_hw.h): power latch,
# MIPI-DSI display (prototype panel or HD395003C30), SD card, built-in buttons, USB CDC console.
# Implements components/board_api/include/board.h.
idf_component_register(
    SRCS "board.c" "board_display.c" "board_storage.c" "board_buttons.c" "board_console.c" "board_audio.c"
         "board_adc.c" "board_battery.c" "boot_logo.c" "pico_hw.c"
    REQUIRES board_api esp_lcd
    PRIV_REQUIRES esp_driver_gpio esp_driver_i2s esp_adc esp_driver_ledc esp_driver_sdmmc sdmmc fatfs esp_hw_support esp_timer nvs_flash
                  vfs espressif__esp_tinyusb
)

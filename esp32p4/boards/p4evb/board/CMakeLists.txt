# Board support for the ESP32-P4 Function EV Board (dev board): display (BSP),
# SD card, USB keyboard. Implements components/board_api/include/board.h.
idf_component_register(
    SRCS "board.c" "board_display.c" "board_storage.c" "usb_keyboard.c"
    REQUIRES board_api esp_lcd
    PRIV_REQUIRES espressif__esp32_p4_function_ev_board_noglib espressif__usb_host_hid usb esp_timer
)

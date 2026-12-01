# SDL2 stand-in for the ESP32-P4: the part of SDL2 that port/src uses (include/SDL.h).
idf_component_register(
    SRCS "sdl_esp.c"
    INCLUDE_DIRS "include"
    REQUIRES fb_present esp_lcd
    PRIV_REQUIRES board_api esp_timer
)

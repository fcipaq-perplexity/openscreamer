#pragma once
#include <stdint.h>
#include "esp_err.h"

esp_err_t board_backlight_set(uint8_t duty);

#define BOARD_SD_MOUNT "/sdcard"

/* Backlight brightness in BRIGHTNESS_STEPS steps, stored on the SD card
 * (BOARD_SD_MOUNT/pico_held.cfg; nothing is written to flash). */
#define BRIGHTNESS_STEPS 10
void board_brightness_init(void);   /* display up: the default level */
void board_brightness_load(void);   /* SD card mounted: apply the stored level */
void board_brightness_step(int delta);
void board_brightness_poll(void);   /* input task: save a changed level once it settles */
void board_brightness_save(void);   /* save a changed level now */
esp_err_t board_console_init(void);

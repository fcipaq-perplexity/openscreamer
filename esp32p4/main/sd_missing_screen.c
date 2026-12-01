/*
 * "Insert the SD card" screen: shown when the SD card cannot be mounted or the
 * game data on it is missing. The picture (assets/sd_missing.png, embedded as
 * RGB565 in sd_missing_image.c) is shown centred on white (screen_image.c) for
 * 5 seconds, then the device switches off.
 */
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "board.h"
#include "fb_present.h"

extern const uint16_t sd_missing_w, sd_missing_h;
extern const uint16_t sd_missing_px[];

static const char *TAG = "sdcard";

void screen_show_image(const board_display_t *disp, const uint16_t *img, uint32_t w, uint32_t h, uint16_t bg);

void sd_missing_screen(const board_display_t *disp)
{
    ESP_LOGE(TAG, "SD card or game data missing: showing the SD card screen, then switching off");
    /* Battery icon off, and give the presenter time to take it down before
     * the frame buffers are overwritten. */
    fbp_set_overlay(NULL, 0, 0, 0, 0, 0, 1, 0);
    vTaskDelay(pdMS_TO_TICKS(200));

    screen_show_image(disp, sd_missing_px, sd_missing_w, sd_missing_h, 0xFFFF);
    vTaskDelay(pdMS_TO_TICKS(5000));
    board_power_off();
    /* Still running: on USB power. Keep the picture up. */
    for (;;) {
        vTaskDelay(portMAX_DELAY);
    }
}

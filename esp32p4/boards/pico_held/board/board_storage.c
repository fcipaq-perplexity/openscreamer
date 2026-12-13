/* Pico Held 2 SD card: SDMMC slot 0, 4-bit, IO MUX pins, powered from on-chip LDO 4
 * like the dev board. SD_DET (GPIO 47) doubles as card power switch: as a floating
 * input the card is powered and the pin reads low when a card is inserted. */
#include "board.h"
#include "board_priv.h"
#include "pins.h"

#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_vfs_fat.h"
#include "driver/sdmmc_host.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "sdcard";
#define MOUNT_POINT BOARD_SD_MOUNT

esp_err_t board_sdcard_mount(const char **mount_point)
{
    if (mount_point) {
        *mount_point = MOUNT_POINT;
    }
    gpio_reset_pin(PIN_SD_DET);
    gpio_set_direction(PIN_SD_DET, GPIO_MODE_INPUT);
    gpio_set_pull_mode(PIN_SD_DET, GPIO_FLOATING);
    vTaskDelay(pdMS_TO_TICKS(10));
    if (gpio_get_level(PIN_SD_DET) != 0) {
        ESP_LOGW(TAG, "card detect reports no card; trying anyway");
    }

    static sd_pwr_ctrl_handle_t pwr;
    const sd_pwr_ctrl_ldo_config_t ldo = { .ldo_chan_id = 4 };
    ESP_RETURN_ON_ERROR(sd_pwr_ctrl_new_on_chip_ldo(&ldo, &pwr), TAG, "SD LDO");

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_0;
    host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;
    host.pwr_ctrl_handle = pwr;
    /* The card's reads need a DMA buffer in internal RAM. Without one given here the driver takes
     * one for every read, and once the game's many small pieces fill internal RAM there is none:
     * files "not found" half way through loading a race. */
    host.dma_aligned_buffer = heap_caps_aligned_alloc(128, 8 * 1024, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);

    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 4; /* slot 0 uses its IO MUX pins, no GPIO matrix routing */
    slot.cd = SDMMC_SLOT_NO_CD;
    slot.wp = SDMMC_SLOT_NO_WP;

    const esp_vfs_fat_sdmmc_mount_config_t mount = {
        .format_if_mount_failed = false,
        .max_files = 10,
        .allocation_unit_size = 64 * 1024,
    };
    sdmmc_card_t *card = NULL;
    ESP_RETURN_ON_ERROR(esp_vfs_fat_sdmmc_mount(MOUNT_POINT, &host, &slot, &mount, &card), TAG,
                        "mount at %s", MOUNT_POINT);
    ESP_LOGI(TAG, "SD card mounted at %s (%llu MB)", MOUNT_POINT,
             (unsigned long long)card->csd.capacity * card->csd.sector_size / (1024 * 1024));
    board_brightness_load(); /* settings live on the card */
    return ESP_OK;
}

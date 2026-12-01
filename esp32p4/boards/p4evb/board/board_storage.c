#include "board.h"

#include "esp_check.h"
#include "esp_vfs_fat.h"
#include "bsp/esp-bsp.h"

static const char *TAG = "board";

esp_err_t board_sdcard_mount(const char **mount_point)
{
    if (mount_point) {
        *mount_point = BSP_SD_MOUNT_POINT;
    }
    /* The BSP's own mount allows 5 open files; the game opens more at times. */
    const esp_vfs_fat_sdmmc_mount_config_t mount = {
        .format_if_mount_failed = false,
        .max_files = 10,
        .allocation_unit_size = 64 * 1024,
    };
    bsp_sdcard_cfg_t cfg = {0};
    cfg.mount = &mount;
    ESP_RETURN_ON_ERROR(bsp_sdcard_sdmmc_mount(&cfg), TAG, "SD card mount at %s", BSP_SD_MOUNT_POINT);
    ESP_LOGI(TAG, "SD card mounted at %s", BSP_SD_MOUNT_POINT);
    return ESP_OK;
}

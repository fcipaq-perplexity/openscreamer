#include "board.h"

#include "esp_check.h"
#include "esp_heap_caps.h"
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
    static sdmmc_host_t host;
    bsp_sdcard_get_sdmmc_host(SDMMC_HOST_SLOT_0, &host);
    /* The card's reads need a DMA buffer in internal RAM. Without one given here the driver takes
     * one for every read, and once the game's many small pieces fill internal RAM there is none:
     * files "not found" half way through loading a race. */
    host.dma_aligned_buffer = heap_caps_aligned_alloc(128, 8 * 1024, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    bsp_sdcard_cfg_t cfg = {0};
    cfg.mount = &mount;
    cfg.host = &host;
    ESP_RETURN_ON_ERROR(bsp_sdcard_sdmmc_mount(&cfg), TAG, "SD card mount at %s", BSP_SD_MOUNT_POINT);
    ESP_LOGI(TAG, "SD card mounted at %s", BSP_SD_MOUNT_POINT);
    return ESP_OK;
}

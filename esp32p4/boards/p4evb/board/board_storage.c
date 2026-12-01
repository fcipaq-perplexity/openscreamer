#include "board.h"

#include "esp_check.h"
#include "bsp/esp-bsp.h"

static const char *TAG = "board";

esp_err_t board_sdcard_mount(const char **mount_point)
{
    if (mount_point) {
        *mount_point = BSP_SD_MOUNT_POINT;
    }
    ESP_RETURN_ON_ERROR(bsp_sdcard_mount(), TAG, "SD card mount at %s", BSP_SD_MOUNT_POINT);
    ESP_LOGI(TAG, "SD card mounted at %s", BSP_SD_MOUNT_POINT);
    return ESP_OK;
}

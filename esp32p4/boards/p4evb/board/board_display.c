#include "board.h"

#include "esp_check.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "hal/axi_icm_ll.h"

static const char *TAG = "board";

esp_err_t board_display_init(board_display_t *out)
{
    ESP_RETURN_ON_FALSE(out, ESP_ERR_INVALID_ARG, TAG, "out");
    const bsp_display_config_t cfg = {
        .hdmi_resolution = BSP_HDMI_RES_NONE,
        .dsi_bus = {
            .phy_clk_src = MIPI_DSI_PHY_CLK_SRC_DEFAULT,
            .lane_bit_rate_mbps = BSP_LCD_MIPI_DSI_LANE_BITRATE_MBPS,
        },
    };
    esp_lcd_panel_io_handle_t io = NULL;
    /* Also initialises the backlight PWM. */
    ESP_RETURN_ON_ERROR(bsp_display_new(&cfg, &out->panel, &io), TAG, "display");
    ESP_RETURN_ON_ERROR(bsp_display_backlight_on(), TAG, "backlight");

    /* The DPI panel's DMA (DW-GDMA) streams the frame buffer from PSRAM at a fixed
     * rate; if the CPU cache and the PPA (DMA2D) win the AXI arbitration too often,
     * the DSI bridge runs dry ("underrun", cyan screen). Give the DW-GDMA master
     * ports the highest read QoS; all masters default to 0. */
    axi_icm_ll_set_dw_gdma_qos_arbiter_prio(0, 0, 15);
    axi_icm_ll_set_dw_gdma_qos_arbiter_prio(1, 0, 15);

    out->width = BSP_LCD_H_RES;
    out->height = BSP_LCD_V_RES;
    out->rotation_cw = CONFIG_P4EVB_ROTATION_CW;
    ESP_LOGI(TAG, "display %ux%u ready", (unsigned)out->width, (unsigned)out->height);
    return ESP_OK;
}

/*
 * Pico Held 2 display, 720x720 MIPI-DSI, 2 lanes, driven through the stock esp_lcd DSI/DPI driver:
 * - v1.3 / v1.4: HD395003C30 @ 600 Mbps (snes9x_esp32 components/lcd/lcd_hd395003c30.h);
 * - v1.2: prototype panel (model unknown) @ 750 Mbps (launcher components/lcd/lcd_prototype.h).
 * Both refresh at the same rate: the same pixel clock and the same total of 1006 x 764.
 */
#include "board.h"
#include "board_priv.h"
#include "pins.h"

#include "esp_check.h"
#include "esp_ldo_regulator.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "driver/ledc.h"
#include "hal/axi_icm_ll.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "display";

#define LCD_H_RES 720
#define LCD_V_RES 720
#define DSI_LANES 2
#define DSI_PHY_LDO_CHAN 3
#define DSI_PHY_LDO_MV 2500

#define BL_LEDC_TIMER LEDC_TIMER_0
#define BL_LEDC_CHANNEL LEDC_CHANNEL_0

typedef struct {
    uint8_t cmd;
    const uint8_t *data;
    uint8_t len;
    uint16_t delay_ms;
} init_cmd_t;

#define CMD(c, d_ms, ...) {c, (const uint8_t[]){__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__}), d_ms}
#define CMD0(c, d_ms) {c, NULL, 0, d_ms}

/* Vendor init sequence (lcd_hd395003c30.h vendor_specific_init_default). */
static const init_cmd_t s_init_hd395003c30[] = {
    CMD(0xB9, 0, 0xF1, 0x12, 0x87),
    CMD(0xB2, 0, 0xB4, 0x03, 0x70),
    CMD(0xB3, 0, 0x10, 0x10, 0x28, 0x28, 0x03, 0xFF, 0x00, 0x00, 0x00, 0x00),
    CMD(0xB4, 0, 0x80),
    CMD(0xB5, 0, 0x0A, 0x0A),
    CMD(0xB6, 0, 0x8D, 0x8D),
    CMD(0xB8, 0, 0x26, 0x22, 0xF0, 0x13),
    CMD(0xBA, 0, 0x31, 0x81, 0x05, 0xF9, 0x0E, 0x0E, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x44, 0x25, 0x00, 0x91, 0x0A, 0x00, 0x00, 0x01, 0x4F, 0x01, 0x00, 0x00, 0x37),
    CMD(0xBC, 0, 0x47),
    CMD(0xBF, 0, 0x02, 0x10, 0x00, 0x80, 0x04),
    CMD(0xC0, 0, 0x73, 0x73, 0x50, 0x50, 0x00, 0x00, 0x12, 0x73, 0x00),
    CMD(0xC1, 0, 0x36, 0x00, 0x32, 0x32, 0x77, 0xE1, 0x77, 0x77, 0xCC, 0xCC, 0xFF, 0xFF, 0x11, 0x11,
        0x00, 0x00, 0x32),
    CMD(0xC7, 0, 0x10, 0x00, 0x0A, 0x00, 0x00, 0x00, 0x00, 0x00, 0xED, 0xC5, 0x00, 0xA5),
    CMD(0xC8, 0, 0x10, 0x40, 0x1E, 0x03),
    CMD(0xCC, 0, 0x0B),
    CMD(0xE0, 0, 0x00, 0x0A, 0x0F, 0x2A, 0x33, 0x3F, 0x44, 0x39, 0x06, 0x0C, 0x0E, 0x14, 0x15, 0x13,
        0x15, 0x10, 0x18, 0x00, 0x0A, 0x0F, 0x2A, 0x33, 0x3F, 0x44, 0x39, 0x06, 0x0C, 0x0E, 0x14,
        0x15, 0x13, 0x15, 0x10, 0x18),
    CMD(0xE1, 0, 0x11, 0x11, 0x91, 0x00, 0x00, 0x00, 0x00),
    CMD(0xE3, 0, 0x07, 0x07, 0x0B, 0x0B, 0x0B, 0x0B, 0x00, 0x00, 0x00, 0x00, 0xFF, 0x04, 0xC0, 0x10),
    CMD(0xE9, 0, 0xC8, 0x10, 0x0A, 0x00, 0x00, 0x80, 0x81, 0x12, 0x31, 0x23, 0x4F, 0x86, 0xA0, 0x00,
        0x47, 0x08, 0x00, 0x00, 0x0C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x00, 0x00, 0x00, 0x98,
        0x02, 0x8B, 0xAF, 0x46, 0x02, 0x88, 0x88, 0x88, 0x88, 0x88, 0x98, 0x13, 0x8B, 0xAF, 0x57,
        0x13, 0x88, 0x88, 0x88, 0x88, 0x88, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00),
    CMD(0xEA, 0, 0x97, 0x0C, 0x09, 0x09, 0x09, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x9F, 0x31,
        0x8B, 0xA8, 0x31, 0x75, 0x88, 0x88, 0x88, 0x88, 0x88, 0x9F, 0x20, 0x8B, 0xA8, 0x20, 0x64,
        0x88, 0x88, 0x88, 0x88, 0x88, 0x23, 0x00, 0x00, 0x02, 0x71, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x80, 0x81, 0x00, 0x00,
        0x00, 0x00),
    CMD(0xEF, 0, 0xFF, 0xFF, 0x01),
    CMD0(0x11, 250), /* sleep out */
    CMD0(0x29, 50),  /* display on */
};

/* Vendor init sequence (lcd_prototype.h vendor_specific_init_default): sleep out first, as in
 * Linux' st7703 driver. */
static const init_cmd_t s_init_prototype[] = {
    CMD0(0x11, 250),
    CMD(0xB9, 0, 0xF1, 0x12, 0x83),
    CMD(0xBA, 0, 0x31, 0x81, 0x05, 0xF9, 0x0E, 0x0E, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x44, 0x25,
        0x00, 0x90, 0x0A, 0x00, 0x00, 0x01, 0x4F, 0x01, 0x00, 0x00, 0x37),
    CMD(0xB8, 0, 0x25, 0x22, 0xF0, 0x63),
    CMD(0xBF, 0, 0x02, 0x11, 0x00),
    CMD(0xB3, 0, 0x10, 0x10, 0x28, 0x28, 0x03, 0xFF, 0x00, 0x00, 0x00, 0x00),
    CMD(0xC0, 0, 0x73, 0x73, 0x50, 0x50, 0x00, 0x00, 0x12, 0x70, 0x00),
    CMD(0xBC, 0, 0x46),
    CMD(0xCC, 0, 0x0B),
    CMD(0xB4, 0, 0x80),
    CMD(0xB2, 0, 0x3C, 0x12, 0x30),
    CMD(0xE3, 0, 0x07, 0x07, 0x0B, 0x0B, 0x03, 0x0B, 0x00, 0x00, 0x00, 0x00, 0xFF, 0x00, 0xC0, 0x10),
    CMD(0xC1, 0, 0x36, 0x00, 0x32, 0x32, 0x77, 0xF1, 0xCC, 0xCC, 0x77, 0x77, 0x33, 0x33),
    CMD(0xB5, 0, 0x0A, 0x0A),
    CMD(0xB6, 0, 0x88, 0x88),
    CMD(0xE9, 0, 0xC8, 0x10, 0x0A, 0x10, 0x0F, 0xA1, 0x80, 0x12, 0x31, 0x23, 0x47, 0x86, 0xA1, 0x80, 0x47, 0x08,
        0x00, 0x00, 0x0D, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0D, 0x00, 0x00, 0x00, 0x48, 0x02, 0x8B, 0xAF,
        0x46, 0x02, 0x88, 0x88, 0x88, 0x88, 0x88, 0x48, 0x13, 0x8B, 0xAF, 0x57, 0x13, 0x88, 0x88, 0x88,
        0x88, 0x88, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00),
    CMD(0xEA, 0, 0x96, 0x12, 0x01, 0x01, 0x01, 0x78, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x4F, 0x31, 0x8B, 0xA8,
        0x31, 0x75, 0x88, 0x88, 0x88, 0x88, 0x88, 0x4F, 0x20, 0x8B, 0xA8, 0x20, 0x64, 0x88, 0x88, 0x88,
        0x88, 0x88, 0x23, 0x00, 0x00, 0x01, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0xA1, 0x80, 0x00, 0x00, 0x00, 0x00),
    CMD(0xE0, 10, 0x00, 0x0A, 0x0F, 0x29, 0x3B, 0x3F, 0x42, 0x39, 0x06, 0x0D, 0x10, 0x13, 0x15, 0x14, 0x15, 0x10,
        0x17, 0x00, 0x0A, 0x0F, 0x29, 0x3B, 0x3F, 0x42, 0x39, 0x06, 0x0D, 0x10, 0x13, 0x15, 0x14, 0x15,
        0x10, 0x17),
    CMD0(0x11, 120),
    CMD0(0x29, 20),
};

typedef struct {
    const char *name;
    const init_cmd_t *init;
    size_t init_count;
    uint32_t lane_mbps;
    esp_lcd_video_timing_t timing;
} panel_t;

#define PANEL_TIMING(hpw, hbp, hfp, vpw, vbp, vfp) \
    { .h_size = LCD_H_RES, .v_size = LCD_V_RES, \
      .hsync_pulse_width = (hpw), .hsync_back_porch = (hbp), .hsync_front_porch = (hfp), \
      .vsync_pulse_width = (vpw), .vsync_back_porch = (vbp), .vsync_front_porch = (vfp) }

static const panel_t s_hd395003c30 = {
    "HD395003C30", s_init_hd395003c30, sizeof(s_init_hd395003c30) / sizeof(s_init_hd395003c30[0]), 600,
    PANEL_TIMING(60, 120, 106, 4, 20, 20),
};
static const panel_t s_prototype = {
    "prototype panel", s_init_prototype, sizeof(s_init_prototype) / sizeof(s_init_prototype[0]), 750,
    /* longer front porches than the panel needs: the same 1006 x 764 as the HD395003C30 */
    PANEL_TIMING(20, 80, 186, 4, 12, 28),
};
_Static_assert(60 + 120 + 106 == 20 + 80 + 186 && 4 + 20 + 20 == 4 + 12 + 28, "same refresh rate");

/* Hardware reset. RST has an external pull-up to the 1.8 V IOVCC: never drive it
 * high, release it as a floating input instead. */
static void panel_reset(void)
{
    gpio_reset_pin(PIN_LCD_RST);
    gpio_set_direction(PIN_LCD_RST, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_LCD_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_direction(PIN_LCD_RST, GPIO_MODE_INPUT);
    gpio_set_pull_mode(PIN_LCD_RST, GPIO_FLOATING);
    vTaskDelay(pdMS_TO_TICKS(150));
}

static esp_err_t backlight_init(void)
{
    const ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_8_BIT,
        .timer_num = BL_LEDC_TIMER,
        .freq_hz = 100000,
        .clk_cfg = LEDC_USE_XTAL_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer), TAG, "backlight timer");
    const ledc_channel_config_t ch = {
        .gpio_num = PIN_LCD_BL_PWM,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = BL_LEDC_CHANNEL,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = BL_LEDC_TIMER,
        .duty = 0, /* dark until the panel shows something */
        .hpoint = 0,
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&ch), TAG, "backlight channel");
    gpio_reset_pin(PIN_LCD_BL_EN);
    gpio_set_direction(PIN_LCD_BL_EN, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_LCD_BL_EN, 0);
    return ESP_OK;
}

esp_err_t board_backlight_set(uint8_t duty)
{
    ESP_RETURN_ON_ERROR(ledc_set_duty(LEDC_LOW_SPEED_MODE, BL_LEDC_CHANNEL, duty), TAG, "duty");
    return ledc_update_duty(LEDC_LOW_SPEED_MODE, BL_LEDC_CHANNEL);
}

esp_err_t board_display_init(board_display_t *out)
{
    ESP_RETURN_ON_FALSE(out, ESP_ERR_INVALID_ARG, TAG, "out");
    const panel_t *p = pico_hw()->lcd == PICO_LCD_PROTOTYPE   ? &s_prototype
                     : pico_hw()->lcd == PICO_LCD_HD395003C30 ? &s_hd395003c30 : NULL;
    ESP_RETURN_ON_FALSE(p, ESP_ERR_NOT_SUPPORTED, TAG, "no display driver for %s", pico_hw()->name);
    ESP_RETURN_ON_ERROR(backlight_init(), TAG, "backlight");

    /* DSI PHY supply: takes the PHY from "no power" to "shutdown" */
    static esp_ldo_channel_handle_t phy_ldo;
    const esp_ldo_channel_config_t ldo = { .chan_id = DSI_PHY_LDO_CHAN, .voltage_mv = DSI_PHY_LDO_MV };
    ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo, &phy_ldo), TAG, "DSI PHY LDO");

    esp_lcd_dsi_bus_handle_t bus;
    const esp_lcd_dsi_bus_config_t bus_cfg = {
        .bus_id = 0,
        .num_data_lanes = DSI_LANES,
        .phy_clk_src = MIPI_DSI_PHY_CLK_SRC_DEFAULT, /* as snes9x */
        .lane_bit_rate_mbps = p->lane_mbps,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_cfg, &bus), TAG, "DSI bus");

    esp_lcd_panel_io_handle_t io;
    const esp_lcd_dbi_io_config_t dbi = { .virtual_channel = 0, .lcd_cmd_bits = 8, .lcd_param_bits = 8 };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(bus, &dbi, &io), TAG, "panel IO");

    /* ~53 Hz: 41 MHz / (1006 x 764) */
    const esp_lcd_dpi_panel_config_t dpi = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = CONFIG_PICO_HELD_DPI_CLOCK_MHZ,
        .in_color_format = LCD_COLOR_FMT_RGB565,
        .num_fbs = 2, /* page flipping in fb_present */
        .video_timing = p->timing,
    };
    esp_lcd_panel_handle_t panel;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_dpi(bus, &dpi, &panel), TAG, "DPI panel");

    panel_reset();
    for (size_t i = 0; i < p->init_count; i++) {
        const init_cmd_t *c = &p->init[i];
        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, c->cmd, c->data, c->len), TAG, "init command 0x%02x", c->cmd);
        if (c->delay_ms) {
            vTaskDelay(pdMS_TO_TICKS(c->delay_ms));
        }
    }
    /* Starts the DPI stream (frame buffers are cleared by the driver). */
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "DPI start");

#if CONFIG_PICO_HELD_DSI_TEST_PATTERN
    esp_lcd_dpi_panel_set_pattern(panel, MIPI_DSI_PATTERN_BAR_VERTICAL);
#endif

    gpio_set_level(PIN_LCD_BL_EN, 1);
    board_brightness_init();

    /* As on the dev board: the DPI DMA must win the AXI arbitration against the CPU
     * cache and the PPA, or the DSI bridge underruns. */
    axi_icm_ll_set_dw_gdma_qos_arbiter_prio(0, 0, 15);
    axi_icm_ll_set_dw_gdma_qos_arbiter_prio(1, 0, 15);

    out->panel = panel;
    out->width = LCD_H_RES;
    out->height = LCD_V_RES;
    out->rotation_cw = CONFIG_PICO_HELD_ROTATION_CW;
    ESP_LOGI(TAG, "%s %ux%u ready, image rotated %u deg CW", p->name, LCD_H_RES, LCD_V_RES,
             (unsigned)out->rotation_cw);
    return ESP_OK;
}

/* ---- Brightness: BRIGHTNESS_STEPS levels up to CONFIG_PICO_HELD_BACKLIGHT_MAX ---- */

#define SETTINGS_FILE BOARD_SD_MOUNT "/pico_held.cfg"
#define SAVE_DELAY_US (2 * 1000 * 1000) /* after the last change: one write per adjustment */

static int s_level = CONFIG_PICO_HELD_BRIGHTNESS_DEFAULT;
static volatile bool s_card;     /* settings file usable (card mounted) */
static volatile int s_saved = -1; /* level in the file, -1 unknown */
static volatile int64_t s_changed_us;

static void brightness_apply(void)
{
    int duty = (CONFIG_PICO_HELD_BACKLIGHT_MAX * s_level + BRIGHTNESS_STEPS / 2) / BRIGHTNESS_STEPS;
    board_backlight_set((uint8_t)(duty < 1 ? 1 : duty));
}

void board_brightness_init(void)
{
    brightness_apply();
}

void board_brightness_load(void)
{
    FILE *f = fopen(SETTINGS_FILE, "r");
    if (f) {
        char line[64];
        while (fgets(line, sizeof(line), f)) {
            if (strncmp(line, "brightness=", 11) == 0) {
                int v = atoi(line + 11);
                if (v >= 1 && v <= BRIGHTNESS_STEPS) {
                    s_level = v;
                    s_saved = v;
                }
            }
        }
        fclose(f);
        brightness_apply();
    }
    s_card = true;
}

void board_brightness_save(void)
{
    int level = s_level;
    if (!s_card || level == s_saved) {
        return;
    }
    FILE *f = fopen(SETTINGS_FILE, "w");
    if (!f) {
        ESP_LOGW(TAG, "cannot write %s", SETTINGS_FILE);
        s_saved = level; /* do not retry every poll */
        return;
    }
    fprintf(f, "brightness=%d\n", level);
    fclose(f);
    s_saved = level;
    ESP_LOGI(TAG, "brightness %d saved", level);
}

void board_brightness_poll(void)
{
    if (s_level != s_saved && esp_timer_get_time() - s_changed_us >= SAVE_DELAY_US) {
        board_brightness_save();
    }
}

void board_brightness_step(int delta)
{
    int level = s_level + delta;
    level = level < 1 ? 1 : (level > BRIGHTNESS_STEPS ? BRIGHTNESS_STEPS : level);
    if (level == s_level) {
        return;
    }
    s_level = level;
    s_changed_us = esp_timer_get_time();
    brightness_apply();
    ESP_LOGI(TAG, "brightness %d/%d", level, BRIGHTNESS_STEPS);
}

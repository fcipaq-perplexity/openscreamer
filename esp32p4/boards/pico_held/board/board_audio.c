/* Pico Held 2 sound: I2S (Philips, 16-bit stereo frames) to a mono amplifier
 * (BCK 28, WS 29, DOUT 25), enabled with SND_EN 30. */
#include "board.h"
#include "pins.h"

#include "esp_check.h"
#include "driver/i2s_std.h"
#include "freertos/FreeRTOS.h"

static const char *TAG = "audio";
static i2s_chan_handle_t s_tx;

esp_err_t board_audio_init(uint32_t sample_rate)
{
    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
    chan.dma_desc_num = 4;
    chan.dma_frame_num = 512; /* ~46 ms queued at 44.1 kHz */
    chan.auto_clear = true;   /* silence, not a loop, if the mixer is late */
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan, &s_tx, NULL), TAG, "channel");

    const i2s_std_config_t std = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = PIN_I2S_BCK,
            .ws = PIN_I2S_WS,
            .dout = PIN_I2S_DOUT,
            .din = I2S_GPIO_UNUSED,
        },
    };
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(s_tx, &std), TAG, "std mode");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_tx), TAG, "enable");
    gpio_set_level(PIN_SND_EN, 1); /* amplifier on (configured muted in board_init) */
    ESP_LOGI(TAG, "I2S %u Hz", (unsigned)sample_rate);
    return ESP_OK;
}

void board_audio_write(const int16_t *stereo, size_t frames)
{
    size_t written = 0;
    i2s_channel_write(s_tx, stereo, frames * 2 * sizeof(int16_t), &written, portMAX_DELAY);
}

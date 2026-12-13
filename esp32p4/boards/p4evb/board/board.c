#include "board.h"

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

const char *board_name(void) { return "ESP32-P4 Function EV Board"; }

/* Console on UART0 (USB-UART bridge on the board), nothing to set up early. */
esp_err_t board_init(void) { return ESP_OK; }

/* No power control on the dev board. */
void board_power_off(void) {}

/* UART console: nothing is lost before a terminal connects. */
void board_console_hold(uint32_t timeout_ms) { (void)timeout_ms; }

/* The dev board's ES8311 codec is not wired up (yet). With P4EVB_SILENT_SOUND the
 * sound is made at the right pace and thrown away (measurements). */
#if CONFIG_P4EVB_SILENT_SOUND
static uint32_t s_rate;
static int64_t s_played_until; /* when the device would have played all it was given */

esp_err_t board_audio_init(uint32_t sample_rate)
{
    s_rate = sample_rate;
    return ESP_OK;
}

void board_audio_write(const int16_t *stereo, size_t frames)
{
    (void)stereo;
    const int64_t queue_us = 2048 * 1000000LL / s_rate; /* as the handheld's I2S queue */
    const int64_t now = esp_timer_get_time();
    if (s_played_until < now) {
        s_played_until = now; /* (late: a gap) */
    }
    s_played_until += (int64_t)frames * 1000000 / s_rate;
    const int64_t ahead = s_played_until - now - queue_us;
    if (ahead > 0) {
        vTaskDelay(pdMS_TO_TICKS(ahead / 1000) + 1);
    }
}
#else
esp_err_t board_audio_init(uint32_t sample_rate)
{
    (void)sample_rate;
    return ESP_ERR_NOT_SUPPORTED;
}

void board_audio_write(const int16_t *stereo, size_t frames)
{
    (void)stereo;
    (void)frames;
}
#endif

/* Powered over USB, no battery. */
bool board_has_battery(void) { return false; }

bool board_battery_read(board_battery_t *out)
{
    (void)out;
    return false;
}

bool board_boot_logo(const uint16_t **pixels, uint32_t *w, uint32_t *h)
{
    (void)pixels;
    (void)w;
    (void)h;
    return false;
}

/* No built-in controller: the USB keyboard is the input. */
bool board_pad_read(board_pad_t *out)
{
    (void)out;
    return false;
}

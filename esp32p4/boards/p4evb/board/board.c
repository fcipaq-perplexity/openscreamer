#include "board.h"

const char *board_name(void) { return "ESP32-P4 Function EV Board"; }

/* Console on UART0 (USB-UART bridge on the board), nothing to set up early. */
esp_err_t board_init(void) { return ESP_OK; }

/* No power control on the dev board. */
void board_power_off(void) {}

/* UART console: nothing is lost before a terminal connects. */
void board_console_hold(uint32_t timeout_ms) { (void)timeout_ms; }

/* The dev board's ES8311 codec is not wired up (yet). */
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

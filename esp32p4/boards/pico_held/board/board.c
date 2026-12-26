/* Pico Held 2 (v1.2 / v1.3 / v1.4, pico_hw.h): power latch, amplifier, console, power off. */
#include "board.h"
#include "board_priv.h"
#include "pins.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "board";

const char *board_name(void) { return pico_hw()->name; }

esp_err_t board_init(void)
{
    /* The revision: the launcher's NVS entry, else the build's default (reads NVS once). */
    if (pico_hw()->lcd == PICO_LCD_NONE) {
        ESP_LOGE(TAG, "%s: this build is for the Pico Held 2", board_name());
        return ESP_ERR_NOT_SUPPORTED;
    }

    /* Hold the power latch first: on battery the device switches itself off
     * again once the power button is released unless PWR_EN is high. */
    /* No gpio_reset_pin(): after a software reset (e.g. panic) the pad is still
     * held high from the previous run; configure output-high first, then
     * re-latch the hold so the device stays on through the next reset too. */
    gpio_set_level(PIN_PWR_EN, 1);
    gpio_set_direction(PIN_PWR_EN, GPIO_MODE_OUTPUT);
    gpio_hold_dis(PIN_PWR_EN);
    gpio_set_level(PIN_PWR_EN, 1);
    gpio_hold_en(PIN_PWR_EN);

    /* Amplifier muted until board_audio_init() starts I2S. */
    gpio_reset_pin(PIN_SND_EN);
    gpio_set_direction(PIN_SND_EN, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_SND_EN, 0);

    gpio_reset_pin(PIN_CHG_STAT);
    gpio_set_direction(PIN_CHG_STAT, GPIO_MODE_INPUT);
    gpio_set_pull_mode(PIN_CHG_STAT, GPIO_PULLUP_ONLY);

    /* No UART on this device: log over a USB CDC-ACM device on the HS port
     * (buffered: output from before the terminal opens is replayed). */
    esp_err_t err = board_console_init();
    ESP_LOGI(TAG, "%s", board_name());
    return err;
}

void board_power_off(void)
{
    ESP_LOGW(TAG, "power off");
    board_brightness_save(); /* a change from the last seconds */
    board_backlight_set(0);
    gpio_set_level(PIN_LCD_BL_EN, 0);
    vTaskDelay(pdMS_TO_TICKS(50)); /* let the log drain */
    gpio_hold_dis(PIN_PWR_EN);
    gpio_set_level(PIN_PWR_EN, 0);
    /* Still running: powered over USB. */
    vTaskDelay(pdMS_TO_TICKS(500));
    ESP_LOGW(TAG, "still powered (USB?)");
}

/* assets/pico_held_logo.png (boot_logo.c, tools/img2rgb565.py) */
extern const uint16_t pico_held_logo_w, pico_held_logo_h;
extern const uint16_t pico_held_logo_px[];

bool board_boot_logo(const uint16_t **pixels, uint32_t *w, uint32_t *h)
{
    *pixels = pico_held_logo_px;
    *w = pico_held_logo_w;
    *h = pico_held_logo_h;
    return true;
}

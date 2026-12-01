/* Pico Held 2 battery: VBAT on GPIO 19 behind a 1:2 divider (12 dB), charger
 * status on CHG_STAT (low = on external power / charging), as snes9x. */
#include "board.h"
#include "board_adc.h"
#include "pins.h"

#include "esp_log.h"

#define BAT_MIN_MV 3400 /* 0 % */
#define BAT_MAX_MV 4050 /* 100 % */

static const char *TAG = "battery";
static adc_pin_t s_vbat;
static bool s_ready;

bool board_has_battery(void) { return true; }

bool board_battery_read(board_battery_t *out)
{
    if (!s_ready) {
        esp_err_t err = board_adc_setup(PIN_ANA_VBAT, ADC_ATTEN_DB_12, &s_vbat);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "VBAT ADC setup failed: %s", esp_err_to_name(err));
            return false;
        }
        s_ready = true;
    }
    int pin_mv = board_adc_read_mv(&s_vbat, 16, 50);
    if (pin_mv <= 0) {
        ESP_LOGW(TAG, "VBAT reading failed (%d)", pin_mv);
        return false;
    }
    out->mv = pin_mv * 2;
    int pct = (out->mv - BAT_MIN_MV) * 100 / (BAT_MAX_MV - BAT_MIN_MV);
    out->percent = pct < 0 ? 0 : (pct > 100 ? 100 : pct);
    out->charging = gpio_get_level(PIN_CHG_STAT) == 0;
    return true;
}

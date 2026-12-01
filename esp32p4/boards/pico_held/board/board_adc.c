#include "board_adc.h"

#include "esp_check.h"
#include "esp_log.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "adc";

static adc_oneshot_unit_handle_t s_unit[2];
static SemaphoreHandle_t s_lock;

esp_err_t board_adc_setup(gpio_num_t pin, adc_atten_t atten, adc_pin_t *out)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
        ESP_RETURN_ON_FALSE(s_lock, ESP_ERR_NO_MEM, TAG, "lock");
    }
    adc_unit_t unit;
    adc_channel_t chan;
    ESP_RETURN_ON_ERROR(adc_oneshot_io_to_channel(pin, &unit, &chan), TAG, "GPIO %d not an ADC pin", pin);
    ESP_RETURN_ON_FALSE((int)unit < 2, ESP_ERR_INVALID_ARG, TAG, "ADC unit");
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t err = ESP_OK;
    if (!s_unit[unit]) {
        const adc_oneshot_unit_init_cfg_t ucfg = { .unit_id = unit };
        err = adc_oneshot_new_unit(&ucfg, &s_unit[unit]);
    }
    if (err == ESP_OK) {
        const adc_oneshot_chan_cfg_t ccfg = { .atten = atten, .bitwidth = ADC_BITWIDTH_12 };
        err = adc_oneshot_config_channel(s_unit[unit], chan, &ccfg);
    }
    xSemaphoreGive(s_lock);
    ESP_RETURN_ON_ERROR(err, TAG, "ADC%d channel %d", (int)unit + 1, (int)chan);
    /* No internal pulls on analog pins: they would load the source. */
    gpio_pullup_dis(pin);
    gpio_pulldown_dis(pin);
    out->unit_id = unit;
    out->unit = s_unit[unit];
    out->chan = chan;
    out->atten = atten;
    return ESP_OK;
}

int board_adc_read(const adc_pin_t *p, int n, int settle_us)
{
    int raw = 0, sum = 0, got = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    adc_oneshot_read(p->unit, p->chan, &raw); /* discarded: lets the sample cap settle */
    for (int k = 0; k < n; k++) {
        if (settle_us) {
            esp_rom_delay_us(settle_us);
        }
        if (adc_oneshot_read(p->unit, p->chan, &raw) == ESP_OK) {
            sum += raw;
            got++;
        }
    }
    xSemaphoreGive(s_lock);
    return got ? sum / got : -1;
}

int board_adc_read_mv(const adc_pin_t *p, int n, int settle_us)
{
    static adc_cali_handle_t cali[2][10];
    static bool tried[2][10];
    int raw = board_adc_read(p, n, settle_us);
    if (raw < 0) {
        return -1;
    }
    if ((int)p->chan < 10 && !tried[p->unit_id][p->chan]) {
        tried[p->unit_id][p->chan] = true;
        const adc_cali_curve_fitting_config_t cfg = {
            .unit_id = p->unit_id, .chan = p->chan, .atten = p->atten, .bitwidth = ADC_BITWIDTH_12,
        };
        if (adc_cali_create_scheme_curve_fitting(&cfg, &cali[p->unit_id][p->chan]) != ESP_OK) {
            ESP_LOGW(TAG, "ADC%d ch%d: no eFuse calibration, using nominal scale", (int)p->unit_id + 1,
                     (int)p->chan);
        }
    }
    int mv;
    adc_cali_handle_t h = (int)p->chan < 10 ? cali[p->unit_id][p->chan] : NULL;
    if (!h || adc_cali_raw_to_voltage(h, raw, &mv) != ESP_OK) {
        /* nominal full scale per attenuation (snes9x adc.cpp) */
        int fs = p->atten == ADC_ATTEN_DB_0 ? 1100 : p->atten == ADC_ATTEN_DB_2_5 ? 1467
               : p->atten == ADC_ATTEN_DB_6 ? 2200 : 4400;
        mv = raw * fs / 4095;
    }
    return mv;
}

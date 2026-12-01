/* Shared ADC access for the handheld (Start button, analog stick, battery).
 * Reads are serialised: the button task and the battery check run in
 * different tasks and share the ADC units. */
#pragma once

#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_err.h"

typedef struct {
    adc_unit_t unit_id;
    adc_oneshot_unit_handle_t unit;
    adc_channel_t chan;
    adc_atten_t atten;
} adc_pin_t;

/* Configure an ADC pin (no internal pulls). */
esp_err_t board_adc_setup(gpio_num_t pin, adc_atten_t atten, adc_pin_t *out);

/* Average of n raw readings after a discarded one, settle_us apart; -1 on error. */
int board_adc_read(const adc_pin_t *p, int n, int settle_us);

/* Same, converted to millivolts at the pin (eFuse calibration if available). */
int board_adc_read_mv(const adc_pin_t *p, int n, int settle_us);

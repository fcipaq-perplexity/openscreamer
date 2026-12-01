/*
 * Pico Held 2 built-in controls as a game controller, polled every 5 ms:
 *
 * - buttons: a change counts once it is stable for two samples;
 * - analog stick: its centre is measured at boot (the stick must not be
 *   touched then); the extremes are learned while it is used, so it
 *   calibrates itself (as in esp32-quake-p2's control.c). It is reported as
 *   an analog axis pair (board_pad_read); the game applies its own dead zone.
 *
 * Stick click held + L / R: backlight darker / brighter (L and R are then not
 * reported as held).
 */
#include "board.h"
#include "pins.h"

#include <stdlib.h>
#include <string.h>
#include "esp_check.h"
#include "board_adc.h"
#include "esp_rom_sys.h"
#include "board_priv.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "buttons";

#define POLL_MS 5

typedef struct {
    gpio_num_t pin;
    bool active_high; /* pull-down, pressed = high; otherwise pull-up, pressed = low */
    bool analog;      /* read through the ADC: pressed when above BTN_ANALOG_THRESHOLD */
    uint32_t bit;     /* BOARD_PAD_* */
    const char *name;
} button_t;

static const button_t s_buttons[] = {
    {PIN_BTN_UP, false, false, BOARD_PAD_UP, "Up"},
    {PIN_BTN_DOWN, false, false, BOARD_PAD_DOWN, "Down"},
    {PIN_BTN_LEFT, false, false, BOARD_PAD_LEFT, "Left"},
    {PIN_BTN_RIGHT, false, false, BOARD_PAD_RIGHT, "Right"},
    {PIN_BTN_A, false, false, BOARD_PAD_A, "A"},
    {PIN_BTN_B, false, false, BOARD_PAD_B, "B"},
    {PIN_BTN_X, false, false, BOARD_PAD_X, "X"},
    {PIN_BTN_Y, false, false, BOARD_PAD_Y, "Y"},
    {PIN_BTN_L, false, false, BOARD_PAD_L, "L"},
    {PIN_BTN_R, false, false, BOARD_PAD_R, "R"},
    {PIN_BTN_SELECT, BTN_SELECT_ACTIVE_HIGH, false, BOARD_PAD_SELECT, "Select"},
    {PIN_BTN_START, BTN_START_ACTIVE_HIGH, BTN_START_ANALOG, BOARD_PAD_START, "Start"},
    {PIN_BTN_SW, false, false, BOARD_PAD_STICK, "Stick"},
};
#define NUM_BUTTONS (sizeof(s_buttons) / sizeof(s_buttons[0]))
#define SW_INDEX (NUM_BUTTONS - 1) /* stick click: last entry */

#if CONFIG_OS_DIAGNOSTICS
#define LOG_INPUT(...) ESP_LOGI(TAG, __VA_ARGS__)
#else
#define LOG_INPUT(...) ESP_LOGD(TAG, __VA_ARGS__)
#endif

/* The controller as last polled (written by the task, read by board_pad_read). */
static portMUX_TYPE s_pad_lock = portMUX_INITIALIZER_UNLOCKED;
static board_pad_t s_pad;
static bool s_started;

/* ---- Buttons ------------------------------------------------------------ */

#define BTN_ADC_SAMPLES 4
#define BTN_ADC_SETTLE_US 50
static adc_pin_t s_btn_adc[NUM_BUTTONS];

static bool read_button(size_t i)
{
    const button_t *b = &s_buttons[i];
    if (b->analog) {
        int raw = board_adc_read(&s_btn_adc[i], BTN_ADC_SAMPLES, BTN_ADC_SETTLE_US);
        return raw > BTN_ANALOG_THRESHOLD;
    }
    int level = gpio_get_level(b->pin);
    return b->active_high ? level != 0 : level == 0;
}

/* ---- Analog stick ------------------------------------------------------- */

#define STICK_SAMPLES 8
#define STICK_INITIAL_RANGE 300 /* assumed extent until the real one is learned */

typedef struct {
    adc_pin_t adc;
    int center, min, max;
} axis_t;

static axis_t s_axis_x, s_axis_y; /* ADC axes as wired (PIN_ANA_X / PIN_ANA_Y) */
static bool s_stick_ok;

/* Centre: average of samples that all stay within +-10 % of it; start over
 * while the stick is moving (gives up after ~1 s and takes the last average). */
static int axis_measure_center(const adc_pin_t *p)
{
    const int n = 20, tolerance = 10;
    int avg = 0;
    for (int attempt = 0; attempt < 50; attempt++) {
        bool steady = true;
        avg = 0;
        for (int i = 0; i < n; i++) {
            int v = board_adc_read(p, 1, 0);
            avg = (avg * i + v) / (i + 1);
            if (v * 100 > avg * (100 + tolerance) || v * 100 < avg * (100 - tolerance)) {
                steady = false;
                break;
            }
            esp_rom_delay_us(200);
        }
        if (steady) {
            return avg;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    ESP_LOGW(TAG, "stick moved during calibration, centre may be off");
    return avg;
}

/* -100..100 relative to the centre, using the extremes seen so far. */
static int axis_read_pct(axis_t *a)
{
    int v = board_adc_read(&a->adc, STICK_SAMPLES, 0);
    if (v < 0) {
        return 0;
    }
    if (v < a->min) {
        a->min = v;
    }
    if (v > a->max) {
        a->max = v;
    }
    int pct;
    if (v >= a->center) {
        pct = (v - a->center) * 100 / (a->max - a->center);
    } else {
        pct = -((a->center - v) * 100 / (a->center - a->min));
    }
    return pct > 100 ? 100 : (pct < -100 ? -100 : pct);
}

static esp_err_t stick_init(void)
{
    /* 12 dB: full supply range. (At 0 dB, as esp32-quake-p2 uses, the ADC
     * saturates around 1.1 V: here the centre already read full scale, so
     * only the directions that lower the voltage worked.) */
    ESP_RETURN_ON_ERROR(board_adc_setup(PIN_ANA_X, ADC_ATTEN_DB_12, &s_axis_x.adc), TAG, "stick X");
    ESP_RETURN_ON_ERROR(board_adc_setup(PIN_ANA_Y, ADC_ATTEN_DB_12, &s_axis_y.adc), TAG, "stick Y");
    axis_t *axes[2] = {&s_axis_x, &s_axis_y};
    for (int i = 0; i < 2; i++) {
        axis_t *a = axes[i];
        a->center = axis_measure_center(&a->adc);
        a->min = a->center - STICK_INITIAL_RANGE;
        a->max = a->center + STICK_INITIAL_RANGE;
    }
    ESP_LOGI(TAG, "stick centre x %d, y %d", s_axis_x.center, s_axis_y.center);
    for (int i = 0; i < 2; i++) {
        if (axes[i]->center < 200 || axes[i]->center > 3895) {
            ESP_LOGW(TAG, "stick %c centre %d is at the end of the ADC range: one direction cannot work",
                     i ? 'y' : 'x', axes[i]->center);
        }
    }
    s_stick_ok = true;
    return ESP_OK;
}

/* Stick position in screen directions. The stick is mounted rotated (as in
 * esp32-quake-p2: screen x = ADC y, screen y up = ADC x); menuconfig can swap
 * or invert the axes. */
static void stick_read(int *sx, int *sy_up)
{
    int ax = axis_read_pct(&s_axis_x);
    int ay = axis_read_pct(&s_axis_y);
#if CONFIG_PICO_HELD_STICK_SWAP_XY
    int h = ax, v = ay;
#else
    int h = ay, v = ax;
#endif
#if CONFIG_PICO_HELD_STICK_INVERT_H
    h = -h;
#endif
#if CONFIG_PICO_HELD_STICK_INVERT_V
    v = -v;
#endif
    *sx = h;
    *sy_up = v;
}

/* ---- Polling ------------------------------------------------------------ */

/* -100..100 percent to the controller's -32767..32767. */
static int16_t pct_to_axis(int pct)
{
    return (int16_t)(pct * 32767 / 100);
}

static void buttons_task(void *arg)
{
    bool state[NUM_BUTTONS] = {0}; /* debounced */
    bool last[NUM_BUTTONS] = {0};  /* previous raw sample */
    bool swallowed[NUM_BUTTONS] = {0}; /* pressed as part of a brightness combo */
    TickType_t wake = xTaskGetTickCount();

    for (;;) {
        for (size_t i = 0; i < NUM_BUTTONS; i++) {
            bool raw = read_button(i);
            if (raw == last[i] && raw != state[i]) {
                state[i] = raw;
                LOG_INPUT("%s %s", s_buttons[i].name, raw ? "down" : "up");
                /* Stick click + L / R: brightness. */
                bool is_l = s_buttons[i].pin == PIN_BTN_L, is_r = s_buttons[i].pin == PIN_BTN_R;
                if ((is_l || is_r) && raw && state[SW_INDEX]) {
                    board_brightness_step(is_r ? 1 : -1);
                    swallowed[i] = true;
                } else if (swallowed[i] && !raw) {
                    swallowed[i] = false;
                }
            }
            last[i] = raw;
        }
        board_pad_t pad = {0};
        for (size_t i = 0; i < NUM_BUTTONS; i++) {
            if (state[i] && !swallowed[i]) {
                pad.buttons |= s_buttons[i].bit;
            }
        }
        if (s_stick_ok) {
            int h, v;
            stick_read(&h, &v);
            pad.stick_x = pct_to_axis(h);
            pad.stick_y = pct_to_axis(-v);
        }
        portENTER_CRITICAL(&s_pad_lock);
        s_pad = pad;
        portEXIT_CRITICAL(&s_pad_lock);
        board_brightness_poll();
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(POLL_MS));
    }
}

bool board_pad_read(board_pad_t *out)
{
    if (!s_started) {
        *out = (board_pad_t){0};
        return true;
    }
    portENTER_CRITICAL(&s_pad_lock);
    *out = s_pad;
    portEXIT_CRITICAL(&s_pad_lock);
    return true;
}

esp_err_t board_input_start(board_key_cb_t cb, void *ctx)
{
    (void)cb; /* the handheld reports a controller, not keys */
    (void)ctx;
    for (size_t i = 0; i < NUM_BUTTONS; i++) {
        const button_t *b = &s_buttons[i];
        if (!b->analog) {
            gpio_reset_pin(b->pin);
            gpio_set_direction(b->pin, GPIO_MODE_INPUT);
            gpio_set_pull_mode(b->pin, b->active_high ? GPIO_PULLDOWN_ONLY : GPIO_PULLUP_ONLY);
        } else {
            ESP_RETURN_ON_ERROR(board_adc_setup(b->pin, ADC_ATTEN_DB_12, &s_btn_adc[i]), TAG, "%s", b->name);
        }
    }
    /* Report the initial state: a button that reads pressed at boot is suspect. */
    for (size_t i = 0; i < NUM_BUTTONS; i++) {
        if (read_button(i)) {
            ESP_LOGW(TAG, "%s reads pressed at start", s_buttons[i].name);
        }
    }
    ESP_RETURN_ON_FALSE(s_buttons[SW_INDEX].pin == PIN_BTN_SW, ESP_ERR_INVALID_STATE, TAG, "button table");
    if (stick_init() != ESP_OK) {
        ESP_LOGE(TAG, "analog stick not available");
    }
    BaseType_t ok = xTaskCreatePinnedToCore(buttons_task, "buttons", 6144, /* stdio + FATFS: saving brightness */ NULL, 5, NULL, 1); /* below the presenter (6) */
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, TAG, "task");
    s_started = true;
    ESP_LOGI(TAG, "buttons ready");
    return ESP_OK;
}

/* Pico Held 2 hardware revision, chosen at runtime.
 *
 * One binary runs on every Pico Held 2 revision: the launcher stores the hardware number in NVS
 * (namespace "system", key "hw_config", see board_hw.h), pico_hw() reads it once. Without an entry
 * (app flashed directly, NVS erased) the default from menuconfig is used ("Pico Held 2 board" ->
 * "Hardware when NVS has no entry", normally v1.4).
 *
 * The tables are those of the launcher (components/board/board.c), which follows snes9x_esp32's
 * hwcfg.h. The dev board (hardware 0) has no buttons: it has its own build (boards/p4evb). */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "board_hw.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PICO_LCD_NONE = 0,       /* dev board: not driven by this build */
    PICO_LCD_PROTOTYPE,      /* Pico Held 2 v1.2, 720 x 720 (model unknown) */
    PICO_LCD_HD395003C30,    /* Pico Held 2 v1.3 and v1.4, 720 x 720 */
} pico_lcd_t;

/* Buttons, in the launcher's order (board.h BOARD_BTN_*) */
enum {
    PICO_BTN_A = 0,
    PICO_BTN_B,
    PICO_BTN_X,
    PICO_BTN_Y,
    PICO_BTN_LEFT,
    PICO_BTN_RIGHT,
    PICO_BTN_UP,
    PICO_BTN_DOWN,
    PICO_BTN_START,
    PICO_BTN_SELECT,
    PICO_BTN_L,
    PICO_BTN_R,
    PICO_BTN_SW, /* stick click */
    PICO_BTN_COUNT
};

typedef struct {
    gpio_num_t pin;      /* GPIO_NUM_NC: not present */
    bool active_high;    /* pull-down, pressed = high; otherwise pull-up, pressed = low */
    bool analog;         /* read through the ADC (12 dB): pressed when above threshold */
    uint16_t threshold;  /* raw 12-bit ADC value */
} pico_button_t;

typedef struct {
    int hw;              /* BOARD_HW_* */
    const char *name;
    pico_lcd_t lcd;
    gpio_num_t pwr_en;   /* power latch: high = stay on */
    gpio_num_t chg_stat; /* low = charging (input, pull-up) */
    gpio_num_t ana_vbat; /* battery voltage, 1:2 divider */
    gpio_num_t ana_vext;
    gpio_num_t lcd_rst;  /* active low; release = input (external pull-up to 1.8 V IOVCC) */
    gpio_num_t lcd_bl_en;
    gpio_num_t lcd_bl_pwm;
    gpio_num_t snd_en;   /* amplifier enable, low = muted */
    gpio_num_t i2s_bck, i2s_ws, i2s_dout;
    gpio_num_t sd_det;   /* input: low = card present; driven high = card power off */
    gpio_num_t ana_x, ana_y; /* analog stick */
    gpio_num_t stat_led;
    pico_button_t buttons[PICO_BTN_COUNT];
} pico_hw_t;

/* The hardware this app runs on: NVS entry, else BOARD_HW_DEFAULT. Reads NVS on the first call
 * (initializes the NVS library, never erases the partition: it belongs to the launcher). */
const pico_hw_t *pico_hw(void);

/* True if pico_hw() came from the NVS entry, false if it is the build's default. */
bool pico_hw_from_nvs(void);

#ifdef __cplusplus
}
#endif

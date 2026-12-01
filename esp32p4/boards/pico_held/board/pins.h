/* Pico Held 2, PCB rev 1.3 / 1.4 (snes9x_esp32 components/engine/hwcfg.h,
 * HW_CONFIG 2 / 3; they differ only in Start/Select). */
#pragma once

#include "driver/gpio.h"
#include "sdkconfig.h"

#define PIN_PWR_EN      GPIO_NUM_52 /* power latch: high = stay on */
#define PIN_CHG_STAT    GPIO_NUM_53 /* low = charging (input, pull-up) */
#define PIN_ANA_VBAT    GPIO_NUM_19
#define PIN_ANA_VEXT    GPIO_NUM_18

#define PIN_LCD_RST     GPIO_NUM_23 /* active low; release = input (external pull-up to 1.8 V IOVCC) */
#define PIN_LCD_BL_EN   GPIO_NUM_7
#define PIN_LCD_BL_PWM  GPIO_NUM_22

#define PIN_SND_EN      GPIO_NUM_30 /* amplifier enable, low = muted */
#define PIN_I2S_BCK     GPIO_NUM_28
#define PIN_I2S_WS      GPIO_NUM_29
#define PIN_I2S_DOUT    GPIO_NUM_25

/* SD card: SDMMC slot 0 on its IO MUX pins (D0 39, D1 40, D2 41, D3 42, CLK 43, CMD 44). */
#define PIN_SD_DET      GPIO_NUM_47 /* input: low = card present; driven high = card power off */

#define PIN_BTN_A       GPIO_NUM_31
#define PIN_BTN_B       GPIO_NUM_5
#define PIN_BTN_X       GPIO_NUM_32
#define PIN_BTN_Y       GPIO_NUM_54
#define PIN_BTN_LEFT    GPIO_NUM_14
#define PIN_BTN_RIGHT   GPIO_NUM_12
#define PIN_BTN_UP      GPIO_NUM_13
#define PIN_BTN_DOWN    GPIO_NUM_15
#define PIN_BTN_L       GPIO_NUM_11
#define PIN_BTN_R       GPIO_NUM_4
#define PIN_BTN_SW      GPIO_NUM_1  /* stick click */
#if CONFIG_PICO_HELD_REV_1_3
/* Rev 1.3 has Start/Select swapped in the PCB naming: */
#define PIN_BTN_START   GPIO_NUM_35 /* pull-up, active low */
#define PIN_BTN_SELECT  GPIO_NUM_45 /* pull-down, active HIGH */
#define BTN_START_ACTIVE_HIGH  false
#define BTN_START_ANALOG       false
#define BTN_SELECT_ACTIVE_HIGH true
#else
/* Rev 1.4 */
#define PIN_BTN_START   GPIO_NUM_49 /* analog (ADC), pull-down: pressed when > BTN_ANALOG_THRESHOLD */
#define PIN_BTN_SELECT  GPIO_NUM_35 /* pull-up, active low */
#define BTN_START_ACTIVE_HIGH  true
#define BTN_START_ANALOG       true
#define BTN_SELECT_ACTIVE_HIGH false
#endif
#define BTN_ANALOG_THRESHOLD 1300 /* raw 12-bit ADC: ~500 released, ~2500 pressed (snes9x: 3500) */

#define PIN_ANA_X       GPIO_NUM_16
#define PIN_ANA_Y       GPIO_NUM_17

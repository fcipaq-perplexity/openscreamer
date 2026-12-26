/* Pico Held 2 pins of the revision this app runs on (pico_hw.h: NVS entry, else the build's
 * default). Every revision is built in; these are read at runtime. Buttons: pico_hw()->buttons. */
#pragma once

#include "driver/gpio.h"
#include "sdkconfig.h"
#include "pico_hw.h"

#define PIN_PWR_EN      (pico_hw()->pwr_en)     /* power latch: high = stay on */
#define PIN_CHG_STAT    (pico_hw()->chg_stat)   /* low = charging (input, pull-up) */
#define PIN_ANA_VBAT    (pico_hw()->ana_vbat)
#define PIN_ANA_VEXT    (pico_hw()->ana_vext)

#define PIN_LCD_RST     (pico_hw()->lcd_rst)    /* active low; release = input (external pull-up to 1.8 V IOVCC) */
#define PIN_LCD_BL_EN   (pico_hw()->lcd_bl_en)
#define PIN_LCD_BL_PWM  (pico_hw()->lcd_bl_pwm)

#define PIN_SND_EN      (pico_hw()->snd_en)     /* amplifier enable, low = muted */
#define PIN_I2S_BCK     (pico_hw()->i2s_bck)
#define PIN_I2S_WS      (pico_hw()->i2s_ws)
#define PIN_I2S_DOUT    (pico_hw()->i2s_dout)

/* SD card: SDMMC slot 0 on its IO MUX pins (D0 39, D1 40, D2 41, D3 42, CLK 43, CMD 44). */
#define PIN_SD_DET      (pico_hw()->sd_det)     /* input: low = card present; driven high = card power off */

#define PIN_ANA_X       (pico_hw()->ana_x)
#define PIN_ANA_Y       (pico_hw()->ana_y)

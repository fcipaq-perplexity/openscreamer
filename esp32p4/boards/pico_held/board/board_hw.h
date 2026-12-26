/* Pico Held 2 hardware revisions: numbers and power pins.
 * Plain macros without includes, so that the launcher's bootloader can use this file, too.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

// The hardware number is stored in NVS (namespace "system", key "hw_config", u8) by the
// launcher. Never renumber: apps and launchers of different ages have to agree.
#define BOARD_HW_DEVBOARD (0)  // ESP32-P4-Function-EV-Board by Espressif
#define BOARD_HW_V1_2     (1)  // Pico Held 2 v1.2, prototype
#define BOARD_HW_V1_3     (2)  // Pico Held 2 v1.3, prototype
#define BOARD_HW_V1_4     (3)  // Pico Held 2 v1.4, released version
#define BOARD_HW_COUNT    (4)

// Hardware used when NVS holds no (valid) entry. Set in menuconfig ("Pico Held 2 board"):
// v1.4 for apps; the launcher is built with the hardware it runs on and stores that in NVS.
#ifdef CONFIG_PICOHELD_DEFAULT_HW
#define BOARD_HW_DEFAULT (CONFIG_PICOHELD_DEFAULT_HW)
#else
#define BOARD_HW_DEFAULT BOARD_HW_V1_4
#endif

// GPIO that keeps the device switched on (high = on), -1 if there is none
#define BOARD_PIN_PWR_EN(hw) ((hw) == BOARD_HW_V1_2 ? 53 : \
                              ((hw) == BOARD_HW_V1_3 || (hw) == BOARD_HW_V1_4) ? 52 : -1)

#define BOARD_NVS_NAMESPACE "system"
#define BOARD_NVS_KEY       "hw_config"

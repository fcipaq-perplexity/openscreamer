/*
 * Board support API. Each target implements it in its own component named
 * "board" under boards/<name>/board; the top-level CMakeLists picks one with
 * -DOS_BOARD=<name>. The game port only sees a panel handle, a mount point
 * and key events.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_lcd_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Board name for logs. */
const char *board_name(void);

/* First thing in app_main: power latch, console, pins that must not float. */
esp_err_t board_init(void);

typedef struct {
    esp_lcd_panel_handle_t panel; /* MIPI-DSI DPI panel with 2 frame buffers */
    uint32_t width, height;       /* panel resolution as scanned out (frame buffer layout) */
    uint16_t rotation_cw;         /* 0/90/180/270: how far the image must be turned clockwise
                                     in the frame buffer to appear upright on the device */
} board_display_t;

/* Bring up the MIPI-DSI panel and the backlight. */
esp_err_t board_display_init(board_display_t *out);

/* The board's boot logo (RGB565), if it has one: shown right after the
 * display is up, until the game presents. */
bool board_boot_logo(const uint16_t **pixels, uint32_t *w, uint32_t *h);

/* Mount the SD card; returns its mount point in *mount_point (may be NULL). */
esp_err_t board_sdcard_mount(const char **mount_point);

/* Key callback: usage = USB HID keyboard usage ID (0x04 = A ... 0xE7 = Right GUI),
 * which is also SDL's scancode. Called from the board's input task. */
typedef void (*board_key_cb_t)(uint8_t usage, bool pressed, void *ctx);

/* Start the board's input source: a USB keyboard on the dev board (keys go to
 * cb), the built-in controller on the handheld (read with board_pad_read; cb
 * is not called there). */
esp_err_t board_input_start(board_key_cb_t cb, void *ctx);

/* A game controller built into the board (the handheld's buttons and stick).
 * Bits of board_pad_t.buttons: */
enum {
    BOARD_PAD_A = 1 << 0,
    BOARD_PAD_B = 1 << 1,
    BOARD_PAD_X = 1 << 2,
    BOARD_PAD_Y = 1 << 3,
    BOARD_PAD_UP = 1 << 4,
    BOARD_PAD_DOWN = 1 << 5,
    BOARD_PAD_LEFT = 1 << 6,
    BOARD_PAD_RIGHT = 1 << 7,
    BOARD_PAD_L = 1 << 8,
    BOARD_PAD_R = 1 << 9,
    BOARD_PAD_START = 1 << 10,
    BOARD_PAD_SELECT = 1 << 11,
    BOARD_PAD_STICK = 1 << 12, /* stick click */
};

typedef struct {
    uint32_t buttons;  /* BOARD_PAD_* held (debounced) */
    int16_t stick_x;   /* -32767 (left) .. 32767 (right), in screen directions */
    int16_t stick_y;   /* -32767 (up) .. 32767 (down) */
} board_pad_t;

/* Read the built-in controller as it is now (after board_input_start).
 * Returns false on boards without one. */
bool board_pad_read(board_pad_t *out);

/* Sound output: start it at sample_rate (16-bit stereo frames). Returns
 * ESP_ERR_NOT_SUPPORTED on boards without one. */
esp_err_t board_audio_init(uint32_t sample_rate);

/* Play frames (L,R interleaved); blocks until the device has taken them. */
void board_audio_write(const int16_t *stereo, size_t frames);

typedef struct {
    int mv;        /* battery voltage */
    int percent;   /* 0..100 over the battery's usable range */
    bool charging; /* on external power */
} board_battery_t;

/* True if the board runs on a battery. */
bool board_has_battery(void);

/* Read the battery (a few ms). Returns false if the reading failed (or the
 * board has no battery). */
bool board_battery_read(board_battery_t *out);

/* Wait (up to timeout_ms) until a host has the console open and has received
 * everything logged so far. For reports that must not be missed, e.g. before a
 * likely reboot. No-op on boards with a UART console. */
void board_console_hold(uint32_t timeout_ms);

/* Switch the device off (handheld: release the power latch). Returns only if
 * the board cannot do that (e.g. powered over USB, or no latch). */
void board_power_off(void);

#ifdef __cplusplus
}
#endif

/*
 * Setting up the SDL stand-in (SDL.h) from the firmware: the display, the
 * sound output and the input sources it works with.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_lcd_types.h"
#include "fb_present.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    /* display: a DPI panel with two frame buffers (fb_present) */
    esp_lcd_panel_handle_t panel;
    uint32_t panel_w, panel_h;
    uint16_t rotation_cw;
    fbp_mode_t present_mode;
    int present_core;               /* presenter task's core */
    /* sound: NULL = no sound device (SDL_OpenAudio fails) */
    esp_err_t (*audio_init)(uint32_t sample_rate);
    void (*audio_write)(const int16_t *stereo, size_t frames);
    int volume_pct;                 /* master volume, 100 = as mixed */
    /* the board has a built-in controller (board_pad_read) */
    bool has_pad;
    /* core for threads the game starts (its triangle-filling helper) */
    int thread_core;
} sdl_esp_config_t;

/* Take the big blocks of internal RAM the race's pictures are made in (SDL_ESP_FastBlock). To be
 * called early, while there is a piece that large. */
void sdl_esp_reserve(void);

esp_err_t sdl_esp_init(const sdl_esp_config_t *cfg);

/* A key of the board's keyboard (USB HID usage = SDL scancode); any task. */
void sdl_esp_key(uint8_t usage, bool pressed);

/* Ask the game to close (an SDL_QUIT event). */
void sdl_esp_quit(void);

/* Diagnostics: time of the last presented picture (esp_timer us), 0 = none yet. */
int64_t sdl_esp_last_present_us(void);

#ifdef __cplusplus
}
#endif

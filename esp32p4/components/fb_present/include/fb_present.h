/*
 * Direct-to-framebuffer presentation for 8-bit indexed frames on ESP32-P4 MIPI-DSI.
 *
 * Bypasses the SDL renderer: the indexed frame is palette-converted to RGB565 and
 * written (optionally via the PPA hardware scaler) straight into the back DPI frame
 * buffer, then the panel is flipped to it. Requires the DPI panel to be created with
 * 2 frame buffers (CONFIG_BSP_LCD_DPI_BUFFER_NUMS=2).
 *
 * The work runs asynchronously in a presenter task (normally pinned to the second
 * core). This matches LBA2's video protocol:
 *
 *   LockVideoSurface()   -> fbp_wait_source_released()  (before writing Phys)
 *   ... blit dirty boxes Log -> Phys ...
 *   UnlockVideoSurface() -> fbp_submit(Phys)            (returns immediately)
 *
 * The source pixels must stay unchanged from fbp_submit() until
 * fbp_wait_source_released() returns. The palette is copied at submit time.
 *
 * (Written for the LBA2 port; LBA2's protocol below is one way to drive it.)
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"
#include "esp_lcd_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    FBP_MODE_PPA_STRIPS, /* convert strips into internal RAM, PPA-scale each strip into the
                            frame buffer asynchronously while the next strip is converted */
    FBP_MODE_PPA_SCALE,  /* convert the whole frame to a PSRAM staging buffer, then PPA-scale */
    FBP_MODE_DIRECT_1X,  /* convert straight into the frame buffer, unscaled, centred */
    FBP_MODE_CPU_SCALE,  /* the CPU converts, scales (nearest) and turns in one pass straight into
                            the frame buffer, no PPA: used for a turned panel, where the PPA's
                            scaler stalled for good (seen on the handheld) */
} fbp_mode_t;

typedef struct {
    esp_lcd_panel_handle_t panel; /* DPI panel with 2 frame buffers */
    uint32_t panel_w, panel_h;    /* panel resolution */
    uint32_t src_w, src_h;        /* initial indexed frame size; 0 = set later with fbp_set_source */
    fbp_mode_t mode;              /* used whenever the source differs from the panel size;
                                     a source equal to the panel size is presented directly
                                     by the CPU (rotating while converting if needed) */
    float scale;                  /* PPA modes only: horizontal scale; <= 0 picks the largest 1/16 step that fits */
    float pixel_aspect;           /* PPA modes only: a source pixel's shown height over its width
                                     (0 or 1 = square; 320x200 shown 4:3 = 1.2): the vertical scale
                                     is the horizontal one times this, to the nearest 1/16 */
    uint16_t rotation_cw;         /* 0/90/180/270: turn the image clockwise in the frame buffer
                                     (panel mounted rotated). Done by the CPU; the PPA only scales.
                                     Source and output geometry are in the rotated ("logical")
                                     orientation: a 90/270 rotation swaps panel_w and panel_h. */
    uint32_t strip_reserve_w;     /* PPA strips: take the strip buffers at init for strips this
                                     wide (the source's width, or its height when rotated 90/270);
                                     0 = when the first source comes */
    int core;                     /* core for the presenter task (0/1), -1 = no affinity */
    int priority;                 /* presenter task priority */
} fbp_config_t;

typedef struct {
    const uint8_t *pixels;      /* 8-bit palette indices */
    uint32_t width, height, pitch;
    const uint8_t *palette_rgb; /* 256 * {r,g,b}, 8 bits per channel */
} fbp_frame_t;

typedef struct {
    uint32_t frames;     /* frames put on screen */
    uint64_t vsync_us;   /* presenter waiting for its flip to reach the panel */
    uint64_t convert_us; /* palette lookup + write (CPU of the presenter core) */
    uint64_t scale_us;   /* presenter blocked on the PPA (strip mode: non-overlapped part) */
    uint64_t flip_us;    /* cache write-back + buffer switch */
    uint64_t busy_us;    /* presenter total per frame, excluding waiting for work */
} fbp_stats_t;

esp_err_t fbp_init(const fbp_config_t *cfg);

/* Change the source frame size (e.g. a runtime resolution switch). Waits until the
 * presenter is idle, then reallocates its buffers and clears the panel. Scaled
 * modes accept sources larger than the panel (downscaling); direct needs a fit. */
esp_err_t fbp_set_source(uint32_t src_w, uint32_t src_h);

/* The same, with a new pixel_aspect (see fbp_config_t). */
esp_err_t fbp_set_source_aspect(uint32_t src_w, uint32_t src_h, float pixel_aspect);

/* Queue a frame for presentation. Blocks only while the previous frame's source
 * is still being read. The palette is copied; the pixels are not.
 * *seq (may be NULL) receives the frame's sequence number for fbp_wait_shown(). */
esp_err_t fbp_submit(const fbp_frame_t *frame, uint32_t *seq);

/* Block until frame `seq` (or a later one) is on screen. Pacing a game with
 * fbp_wait_shown(seq - 1) after each submit gives vsync at the panel refresh rate
 * with one frame in flight. */
void fbp_wait_shown(uint32_t seq);

/* Block until the presenter no longer reads the last submitted source pixels. */
void fbp_wait_source_released(void);

/* Returns the stats gathered since the last call and resets them. */
void fbp_take_stats(fbp_stats_t *out);

/* Output rectangle on the display in logical (rotated) coordinates, after
 * scaling, and the current source size. */
void fbp_get_output_rect(uint32_t *x, uint32_t *y, uint32_t *w, uint32_t *h);
void fbp_get_source_size(uint32_t *w, uint32_t *h);

/* Overlay image (e.g. a battery icon), blended over every presented frame in
 * logical (rotated) display coordinates; also redrawn by the presenter while
 * no frames come in, so changes (blinking) show on a static screen.
 * pixels: w x h RGB565, `key` = transparent colour; it must stay valid and
 * unchanged while set - pass another buffer to change the image. NULL hides
 * it. scale: integer pixel scaling; alpha_pct: opacity 0..100. */
void fbp_set_overlay(const uint16_t *pixels, uint16_t w, uint16_t h, uint16_t key, int x, int y, int scale,
                     int alpha_pct);

/* Presenter counters (diagnostics): frames submitted, finished, shown. */
void fbp_get_counters(uint32_t *submitted, uint32_t *done, uint32_t *shown);

/* Display size in logical (rotated) orientation. */
void fbp_get_display_size(uint32_t *w, uint32_t *h);

#ifdef __cplusplus
}
#endif

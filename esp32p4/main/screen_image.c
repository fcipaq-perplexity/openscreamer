/*
 * Full-screen picture outside the game (boot logo, SD card screen): drawn
 * centred on a background colour straight into both DPI frame buffers, rotated
 * for the panel - works whether or not the presenter is running.
 */
#include "esp_cache.h"
#include "esp_lcd_mipi_dsi.h"
#include "board.h"

static void draw(uint16_t *fb, const board_display_t *d, const uint16_t *img, uint32_t iw, uint32_t ih,
                 uint16_t bg)
{
    const uint32_t pw = d->width, ph = d->height;
    const bool swap = d->rotation_cw == 90 || d->rotation_cw == 270;
    const uint32_t W = swap ? ph : pw, H = swap ? pw : ph; /* logical size */
    for (size_t i = 0; i < (size_t)pw * ph; i++) {
        fb[i] = bg;
    }
    const uint32_t ox = W > iw ? (W - iw) / 2 : 0, oy = H > ih ? (H - ih) / 2 : 0;
    for (uint32_t y = 0; y < ih && oy + y < H; y++) {
        for (uint32_t x = 0; x < iw && ox + x < W; x++) {
            uint32_t lx = ox + x, ly = oy + y, px, py;
            switch (d->rotation_cw) {
            case 90:  px = H - 1 - ly; py = lx; break;
            case 180: px = W - 1 - lx; py = H - 1 - ly; break;
            case 270: px = ly; py = W - 1 - lx; break;
            default:  px = lx; py = ly; break;
            }
            fb[py * pw + px] = img[y * iw + x];
        }
    }
    esp_cache_msync(fb, (size_t)pw * ph * sizeof(uint16_t),
                    ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
}

void screen_show_image(const board_display_t *disp, const uint16_t *img, uint32_t w, uint32_t h, uint16_t bg)
{
    void *fb[2] = {NULL, NULL};
    if (esp_lcd_dpi_panel_get_frame_buffer(disp->panel, 2, &fb[0], &fb[1]) == ESP_OK) {
        draw(fb[0], disp, img, w, h, bg);
        draw(fb[1], disp, img, w, h, bg);
    }
}

/*
 * Battery status on screen (boards with a battery; nothing on the dev board).
 *
 * - Below 25 %: the red (empty) battery top right, until a charger is
 *   connected. (Above that nothing is shown: the game's screens are left as
 *   they are.)
 * - At 10 %: the red icon blinks (1 s on / 1 s off) for 2 minutes so the
 *   player can finish the race, then the device switches off. Connecting a
 *   charger stops the countdown.
 *
 * Icons as in snes9x_esp32 (emumgr.cpp draw_battery), scaled 3x and blended
 * by the presenter (fbp_set_overlay).
 */
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "board.h"
#include "fb_present.h"
#include "battery_icons.h"

static const char *TAG = "battery";

#define KEY 0xF81F
#define ICON_W BATTERY_NORMAL_W
#define ICON_H BATTERY_NORMAL_H
#define SCALE 3
#define MARGIN 12
#define ALPHA 40          /* opacity, as snes9x */
#define ALPHA_CRITICAL 80
#define LOW_PCT 25
#define CRITICAL_PCT 10
#define COUNTDOWN_S 120
#define PERIOD_MS 500
#define FILTER_SHIFT 3    /* exponential average over ~8 readings (~4 s) */

/* Icons, composed once: 0-3 bars, charging. The empty one is used as is. */
static uint16_t s_bars[4][ICON_W * ICON_H];
static uint16_t s_charging[ICON_W * ICON_H];

static uint16_t rgb565(int r, int g, int b) { return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)); }

static void compose_icons(void)
{
    const uint16_t bar = rgb565(200, 200, 200);
    for (int level = 0; level < 4; level++) {
        memcpy(s_bars[level], battery_normal_px, sizeof(battery_normal_px));
        for (int i = 0; i < level; i++) { /* as snes9x: draw_rect_fill(17-5i, 3, 14-5i, 8) */
            for (int y = 3; y <= 8; y++) {
                for (int x = 14 - i * 5; x <= 17 - i * 5; x++) {
                    s_bars[level][y * ICON_W + x] = bar;
                }
            }
        }
    }
    memcpy(s_charging, battery_normal_px, sizeof(battery_normal_px));
    for (int y = 0; y < FLASH_H; y++) { /* blit at (5, 3), transparent key */
        for (int x = 0; x < FLASH_W; x++) {
            uint16_t c = flash_px[y * FLASH_W + x];
            if (c != KEY) {
                s_charging[(y + 3) * ICON_W + (x + 5)] = c;
            }
        }
    }
}

static void show(const uint16_t *icon, int alpha)
{
    uint32_t dw = 0, dh = 0;
    fbp_get_display_size(&dw, &dh);
    if (!icon || dw == 0) {
        fbp_set_overlay(NULL, 0, 0, KEY, 0, 0, 1, 0);
        return;
    }
    fbp_set_overlay(icon, ICON_W, ICON_H, KEY, (int)dw - ICON_W * SCALE - MARGIN, MARGIN, SCALE, alpha);
}

static void battery_task(void *arg)
{
    int filtered = -1;      /* percent << FILTER_SHIFT */
    bool low = false;       /* latched below LOW_PCT until a charger is connected */
    int64_t countdown_start = 0;
    int last_logged = -100;
    const uint16_t *last_icon = (const uint16_t *)1; /* force the first log */
    bool last_menu = false, last_charging = false;

    int failures = 0;
    for (;;) {
        board_battery_t b;
        if (!board_battery_read(&b)) {
            /* No usable reading: do not leave a stale icon on screen. */
            if (++failures == 3) {
                ESP_LOGW(TAG, "no battery reading, icon hidden");
                show(NULL, 0);
                last_icon = NULL;
            }
        } else {
            failures = 0;
            int64_t now = esp_timer_get_time();
            filtered = filtered < 0 ? b.percent << FILTER_SHIFT
                                    : filtered + b.percent - (filtered >> FILTER_SHIFT);
            int pct = filtered >> FILTER_SHIFT;
            if (pct / 5 != last_logged / 5) {
                ESP_LOGI(TAG, "%d %% (%d mV)%s", pct, b.mv, b.charging ? ", charging" : "");
                last_logged = pct;
            }

            const uint16_t *icon = NULL;
            int alpha = ALPHA;
            if (b.charging) {
                if (low || countdown_start) {
                    ESP_LOGI(TAG, "charger connected");
                }
                low = false;
                countdown_start = 0;
                icon = NULL;
            } else {
                if (pct < CRITICAL_PCT && !countdown_start) {
                    countdown_start = now;
                    ESP_LOGW(TAG, "battery critical: switching off in %d s - save your game", COUNTDOWN_S);
                }
                if (pct < LOW_PCT) {
                    low = true;
                }
                if (countdown_start) {
                    int64_t elapsed_ms = (now - countdown_start) / 1000;
                    if (elapsed_ms >= COUNTDOWN_S * 1000) {
                        ESP_LOGW(TAG, "battery empty: switching off");
                        show(NULL, 0);
                        board_power_off();
                    }
                    icon = (elapsed_ms / 1000) % 2 == 0 ? battery_empty_px : NULL;
                    alpha = ALPHA_CRITICAL;
                } else if (low) {
                    icon = battery_empty_px;
                }
            }
            bool menu = false;
            if (icon != last_icon || menu != last_menu || b.charging != last_charging) {
                const char *what = !icon ? "none"
                                   : icon == s_charging ? "charging"
                                   : icon == battery_empty_px ? "empty (red)"
                                   : "bars";
                ESP_LOGI(TAG, "icon %s (in menu %d, charging %d, %d %%, %d mV%s)", what, menu, b.charging, pct,
                         b.mv, countdown_start ? ", countdown" : low ? ", low" : "");
                last_icon = icon;
                last_menu = menu;
                last_charging = b.charging;
            }
            show(icon, alpha);
        }
        vTaskDelay(pdMS_TO_TICKS(PERIOD_MS));
    }
}

void battery_ui_start(void)
{
    if (!board_has_battery()) {
        return;
    }
    compose_icons();
    /* Short bursts every 500 ms; above the presenter so a busy display core
     * cannot starve it. */
    xTaskCreatePinnedToCore(battery_task, "battery", 4096, NULL, 8, NULL, 1);
}

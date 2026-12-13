/*
 * OpenScreamer for the ESP32-P4 - firmware entry point.
 *
 * Board support (boards/<board>/board, API in components/board_api) brings up
 * power, console, display, SD card and the input source. The game (port/src,
 * built as components/openscreamer) runs as it does on the PC, over an SDL2
 * stand-in (components/sdl_esp): its pictures go to the display presenter
 * (components/fb_present) on core 1, its sound to the board's output.
 *
 * Game data: a copy of Screamer (the folder with DATA and GFX) on the SD card
 * as <mount>/screamer; settings, records and replays in <mount>/openscreamer.
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_pthread.h"
#include "esp_system.h"
#include "sdkconfig.h"
#include "board.h"
#include "sdl_esp.h"
#if CONFIG_OS_PROFILER
#include "pc_sampler.h"
#endif

static const char *TAG = "main";

int openscreamer_main(int argc, char **argv); /* port/src/main.c's main() */
void game_end_set_hook(void (*hook)(int code)); /* os_exit.c */

void sd_missing_screen(const board_display_t *disp);
void screen_show_image(const board_display_t *disp, const uint16_t *img, uint32_t w, uint32_t h, uint16_t bg);
void crash_report(void);
void stall_monitor_start(void);
void battery_ui_start(void);

static board_display_t s_disp;
static char s_data_dir[96], s_home_dir[96];

/* The game has ended (main() returned, or exit()): the player quit -> switch
 * off; the game's files were not found before anything was shown -> the SD
 * card screen; otherwise keep the reason readable (diagnostics), restart. */
static void on_game_end(int code)
{
    if (code == 0) {
        ESP_LOGI(TAG, "the game ended: switching off");
        board_power_off();
        return; /* (on USB power: restarted by the caller) */
    }
    ESP_LOGE(TAG, "the game stopped (code %d), the reason is in the lines above", code);
    ESP_LOGE(TAG, "PSRAM free %u KB, largest block %u KB; internal free %u KB",
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
    if (sdl_esp_last_present_us() == 0) {
        sd_missing_screen(&s_disp); /* (the start-up check failed: files missing) does not return */
    }
#if CONFIG_OS_DIAGNOSTICS
    ESP_LOGE(TAG, "restarting after a terminal has read this (or in 60 s)");
    board_console_hold(60000);
#endif
}

/* The port's switches (OS_FRAMELOG, OS_NOMUSIC, ...) from <home>/env.txt on the SD
 * card, one NAME=VALUE a line ('#' starts a comment): tried without a new build. */
static void set_env_file(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        return;
    }
    char line[160];
    while (fgets(line, sizeof line, f)) {
        char *e = line + strcspn(line, "#\r\n");
        *e = 0;
        while (e > line && (e[-1] == ' ' || e[-1] == '\t')) {
            *--e = 0;
        }
        char *s = line;
        while (*s == ' ' || *s == '\t') {
            s++;
        }
        char *eq = strchr(s, '=');
        if (!eq || eq == s) {
            continue;
        }
        *eq = 0;
        setenv(s, eq + 1, 1);
        ESP_LOGI(TAG, "%s: %s=%s", path, s, eq + 1);
    }
    fclose(f);
}

/* "NAME=VALUE;NAME=VALUE" from menuconfig into the environment: the port's
 * switches (OS_FRAMELOG, OS_NOSOUND, ...) */
static void set_env_list(const char *list)
{
    char buf[256];
    snprintf(buf, sizeof buf, "%s", list);
    for (char *save = NULL, *item = strtok_r(buf, ";", &save); item; item = strtok_r(NULL, ";", &save)) {
        char *eq = strchr(item, '=');
        if (!eq || eq == item) {
            continue;
        }
        *eq = 0;
        setenv(item, eq + 1, 1);
        ESP_LOGI(TAG, "%s=%s", item, eq + 1);
    }
}

static void *game_thread(void *arg)
{
    (void)arg;
    static char a0[] = "openscreamer", a1[] = "-data", a3[] = "-home", a5[] = "-game", a6[] = "1";
    char *argv[16] = {a0, a1, s_data_dir, a3, s_home_dir, a5, a6};
    int argc = 7;
    /* OS_ARGS: more of the command line, e.g. "build/dec/MAP1 1" for straight into a race on track 1 */
    static char more[96];
    snprintf(more, sizeof more, "%s", getenv("OS_ARGS") ? getenv("OS_ARGS") : "");
    for (char *save = NULL, *a = strtok_r(more, " ", &save); a && argc < 15; a = strtok_r(NULL, " ", &save)) {
        argv[argc++] = a;
    }
    ESP_LOGI(TAG, "starting OpenScreamer: data %s, home %s (free PSRAM %u KB, internal %u KB)", s_data_dir,
             s_home_dir, (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
    int rc = openscreamer_main(argc, argv);
    fflush(stdout);
    on_game_end(rc);
    esp_restart();
    return NULL;
}

static void on_key(uint8_t usage, bool pressed, void *ctx)
{
    (void)ctx;
    sdl_esp_key(usage, pressed);
}

static esp_err_t audio_init(uint32_t rate)
{
    return board_audio_init(rate);
}

static void audio_write(const int16_t *stereo, size_t frames)
{
    board_audio_write(stereo, frames);
}

static void game_start(const board_display_t *disp)
{
    s_disp = *disp;
    set_env_list(CONFIG_OS_ENV);
    sdl_esp_reserve();
    const char *mount = NULL;
    if (board_sdcard_mount(&mount) != ESP_OK) {
        ESP_LOGE(TAG, "SD card not mounted; the game is expected in %s/%s", mount ? mount : "/sdcard",
                 CONFIG_OS_DATA_DIR);
        sd_missing_screen(disp); /* does not return */
    }
    if (!mount) {
        mount = "/sdcard";
    }
    snprintf(s_data_dir, sizeof s_data_dir, "%s/%s", mount, CONFIG_OS_DATA_DIR);
    snprintf(s_home_dir, sizeof s_home_dir, "%s/%s", mount, CONFIG_OS_HOME_DIR);
    struct stat st;
    if (stat(s_data_dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
        ESP_LOGE(TAG, "No game folder %s on the SD card (a copy of Screamer: the folder with DATA and GFX)",
                 s_data_dir);
        sd_missing_screen(disp);
    }

    const sdl_esp_config_t sc = {
        .panel = disp->panel,
        .panel_w = disp->width,
        .panel_h = disp->height,
        .rotation_cw = disp->rotation_cw,
#if CONFIG_OS_PRESENT_PPA_SCALE
        .present_mode = FBP_MODE_PPA_SCALE,
#else
        .present_mode = FBP_MODE_PPA_STRIPS,
#endif
        .present_core = 1,
        .audio_init = audio_init,
        .audio_write = audio_write,
        .volume_pct = CONFIG_OS_AUDIO_VOLUME,
        .has_pad = BOARD_HAS_PAD,
        .thread_core = 1,
    };
    ESP_ERROR_CHECK(sdl_esp_init(&sc));
    if (board_input_start(on_key, NULL) != ESP_OK) {
        ESP_LOGE(TAG, "Input could not be started");
    }

#if !CONFIG_OS_FILL_HELPER
    setenv("OS_ONETHREAD", "1", 1); /* triangles filled by the game's core alone */
#endif
    char env_file[128];
    snprintf(env_file, sizeof env_file, "%s/env.txt", s_home_dir);
    set_env_file(env_file);
    game_end_set_hook(on_game_end);

    esp_pthread_cfg_t pcfg = esp_pthread_get_default_config();
    pcfg.stack_size = CONFIG_OS_GAME_STACK_KB * 1024;
    pcfg.stack_alloc_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT; /* (internal RAM: the cache and the pictures) */
    pcfg.pin_to_core = 0;
    pcfg.prio = 5;
    pcfg.thread_name = "game";
    esp_pthread_set_cfg(&pcfg);
    pthread_t th;
    if (pthread_create(&th, NULL, game_thread, NULL) != 0) {
        ESP_LOGE(TAG, "Failed to create the game thread");
        return;
    }
    pthread_detach(th);
    battery_ui_start();
#if CONFIG_OS_DIAGNOSTICS
    stall_monitor_start();
#endif
}

void app_main(void)
{
    ESP_ERROR_CHECK(board_init());
    crash_report();
    board_display_t disp;
    ESP_ERROR_CHECK(board_display_init(&disp));
    /* a white screen as soon as the panel is up: the game is loading; it stays until the game's
       first picture (the presenter leaves the panel as it is until then) */
    screen_show_image(&disp, NULL, 0, 0, 0xFFFF);
#if CONFIG_OS_PROFILER
    pc_sampler_start(CONFIG_OS_PROFILER_CORE, !CONFIG_OS_PROFILER_CORE, 15);
#endif
    game_start(&disp);
}

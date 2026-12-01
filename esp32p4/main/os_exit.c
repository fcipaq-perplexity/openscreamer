/*
 * The game's exit(): ESP-IDF turns _exit() into abort(). It is wrapped
 * (-Wl,--wrap=_exit, main/CMakeLists.txt) so that, after exit() has run the
 * atexit handlers and flushed the files, the firmware decides what happens:
 * switch off after the player quit, the SD card screen when the game's files
 * are missing, else a restart.
 */
#include <stdio.h>
#include "esp_system.h"

static void (*s_hook)(int code);

void game_end_set_hook(void (*hook)(int code))
{
    s_hook = hook;
}

void __wrap__exit(int code)
{
    printf("OpenScreamer ended (exit code %d)\n", code);
    fflush(stdout);
    if (s_hook) {
        s_hook(code); /* returns only if the device cannot switch itself off */
    }
    esp_restart();
}

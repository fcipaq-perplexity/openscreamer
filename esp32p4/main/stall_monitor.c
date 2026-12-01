/*
 * Diagnostics for "the game stops rendering": a low-priority task on core 1
 * watches the game. When no frame was presented for STALL_MS it logs
 *   STALL: ... game task state, presenter counters
 *   STALL-PC <addr> x<count> ...   where core 0 (the game) is executing
 * and repeats every REPEAT_MS while the stall lasts. Every STATS_MS it also
 * logs the presenter's frame rate and timings.
 * Decode STALL-PC addresses with addr2line on the same build's ELF.
 */
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "fb_present.h"
#include "sdl_esp.h"
#include "pc_sampler.h"

static const char *TAG = "stall";

#define STALL_MS 3000
#define REPEAT_MS 5000
#define NUM_SAMPLES 64
#define STATS_MS 10000

static const char *state_name(TaskHandle_t t)
{
    if (!t) {
        return "?";
    }
    switch (eTaskGetState(t)) {
    case eRunning: return "running";
    case eReady: return "ready";
    case eBlocked: return "blocked";
    case eSuspended: return "suspended";
    case eDeleted: return "deleted";
    default: return "?";
    }
}

static void report_stall(int64_t idle_ms)
{
    uint32_t sub, done, shown;
    fbp_get_counters(&sub, &done, &shown);
    ESP_LOGW(TAG, "STALL: no frame for %lld ms; game task %s, presenter %s; frames submitted %lu done %lu shown %lu",
             idle_ms, state_name(xTaskGetHandle("game")), state_name(xTaskGetHandle("fbp")),
             (unsigned long)sub, (unsigned long)done, (unsigned long)shown);
    int pos;

    /* Sample core 0's PC and print the distinct values with their counts. */
    uint32_t pc[NUM_SAMPLES];
    uint8_t cnt[NUM_SAMPLES];
    int n = 0;
    for (int i = 0; i < NUM_SAMPLES; i++) {
        uint32_t p = pc_sampler_read(0);
        int j = 0;
        while (j < n && pc[j] != p) {
            j++;
        }
        if (j == n) {
            pc[n] = p;
            cnt[n++] = 0;
        }
        cnt[j]++;
        vTaskDelay(1);
    }
    char line[200];
    pos = snprintf(line, sizeof(line), "STALL-PC");
    for (int j = 0; j < n; j++) {
        if (pos > (int)sizeof(line) - 20) {
            ESP_LOGW(TAG, "%s", line);
            pos = snprintf(line, sizeof(line), "STALL-PC");
        }
        pos += snprintf(line + pos, sizeof(line) - pos, " 0x%08lx x%u", (unsigned long)pc[j], cnt[j]);
    }
    ESP_LOGW(TAG, "%s", line);
}

static void monitor_task(void *arg)
{
    int64_t next_report = 0;
    int64_t next_stats = esp_timer_get_time() + (int64_t)STATS_MS * 1000;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(500));
        int64_t now = esp_timer_get_time();

        /* Presentation summary: frame rate and where the presenter's time goes
         * (per frame, ms). The game runs at the presented frame rate (vsync). */
        if (now >= next_stats) {
            fbp_stats_t st;
            fbp_take_stats(&st);
            if (st.frames) {
                uint32_t src_w, src_h;
                fbp_get_source_size(&src_w, &src_h);
                ESP_LOGI("fbp", "%lux%lu: %.1f fps; per frame: convert %.1f ms, PPA wait %.1f ms, flip %.1f ms, vsync %.1f ms, busy %.1f ms",
                         (unsigned long)src_w, (unsigned long)src_h, st.frames * 1000.0f / STATS_MS,
                         st.convert_us / 1000.0f / st.frames, st.scale_us / 1000.0f / st.frames,
                         st.flip_us / 1000.0f / st.frames, st.vsync_us / 1000.0f / st.frames,
                         st.busy_us / 1000.0f / st.frames);
            }
            next_stats = now + (int64_t)STATS_MS * 1000;
        }
        int64_t last = sdl_esp_last_present_us();
        if (last > 0) { /* the game presented at least once */
            int64_t idle_ms = (now - last) / 1000;
            if (idle_ms >= STALL_MS && now >= next_report) {
                report_stall(idle_ms);
                next_report = now + (int64_t)REPEAT_MS * 1000;
            } else if (idle_ms < STALL_MS) {
                next_report = 0;
            }
        }

    }
}

void stall_monitor_start(void)
{
    pc_sampler_enable(0);
    xTaskCreatePinnedToCore(monitor_task, "stallmon", 4096, NULL, 1, NULL, 1);
}

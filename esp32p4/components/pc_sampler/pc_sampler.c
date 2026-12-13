#include "pc_sampler.h"

#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/soc.h"
#include "soc/assist_debug_reg.h"
#include "sdkconfig.h"
#if CONFIG_OS_PROFILER
#include "memtrace.h"
#endif

static const char *TAG = "prof";

#define TABLE_BITS 13
#define TABLE_SIZE (1u << TABLE_BITS)
#define TOP_N 600 /* (fewer leave out most of the port's long loops) */
#define MIN_BUSY_SAMPLES 200

typedef struct {
    uint32_t pc;
    uint32_t count;
} entry_t;

static entry_t *s_table;
static int s_core, s_report_s;
static uint32_t s_busy, s_idle, s_dropped;

static inline uint32_t read_pc(int core)
{
    return REG_READ(core ? ASSIST_DEBUG_CORE_1_RCD_PDEBUGPC_REG : ASSIST_DEBUG_CORE_0_RCD_PDEBUGPC_REG);
}

static void add(uint32_t pc)
{
    uint32_t h = (pc >> 1) * 2654435761u >> (32 - TABLE_BITS);
    for (uint32_t i = 0; i < 64; i++) {
        entry_t *e = &s_table[(h + i) & (TABLE_SIZE - 1)];
        if (e->pc == pc) {
            e->count++;
            return;
        }
        if (e->pc == 0) {
            e->pc = pc;
            e->count = 1;
            return;
        }
    }
    s_dropped++;
}

static int by_count_desc(const void *a, const void *b)
{
    const entry_t *x = a, *y = b;
    return (x->count < y->count) - (x->count > y->count);
}

static void report(void)
{
    uint32_t total = s_busy + s_idle;
    qsort(s_table, TABLE_SIZE, sizeof(entry_t), by_count_desc);
    ESP_LOGI(TAG, "core %d: %u samples, busy %u (%u%%), dropped %u -- top PCs:", s_core, (unsigned)total,
             (unsigned)s_busy, (unsigned)(total ? s_busy * 100 / total : 0), (unsigned)s_dropped);
    for (int i = 0; i < TOP_N && s_table[i].count; i++) {
        printf("PROF %08x %u\n", (unsigned)s_table[i].pc, (unsigned)s_table[i].count);
    }
    memset(s_table, 0, TABLE_SIZE * sizeof(entry_t));
    s_busy = s_idle = s_dropped = 0;
#if CONFIG_OS_PROFILER
    memtrace_report(25);
#endif
}

static void sampler_task(void *arg)
{
    TickType_t last_report = xTaskGetTickCount();
    uint32_t prev = 0, unchanged = 0;
    for (;;) {
        vTaskDelay(1);
        if (xTaskGetCurrentTaskHandleForCore(s_core) == xTaskGetIdleTaskHandleForCore(s_core)) {
            s_idle++;
        } else {
            uint32_t pc = read_pc(s_core) & ~15u; /* (by 16 bytes: long loops would be lost in the tail) */
            unchanged = (pc == prev) ? unchanged + 1 : 0;
            prev = pc;
            if (unchanged == 1000) {
                ESP_LOGW(TAG, "recorded PC has not changed for 1000 samples - PC recording may not be live");
            }
            add(pc);
            s_busy++;
        }
        if (xTaskGetTickCount() - last_report >= pdMS_TO_TICKS(s_report_s * 1000)) {
            last_report = xTaskGetTickCount();
            if (s_busy >= MIN_BUSY_SAMPLES) {
                report();
            } else {
                memset(s_table, 0, TABLE_SIZE * sizeof(entry_t));
                s_busy = s_idle = s_dropped = 0;
            }
        }
    }
}

void pc_sampler_enable(int core)
{
    REG_SET_BIT(core ? ASSIST_DEBUG_CORE_1_RCD_EN_REG : ASSIST_DEBUG_CORE_0_RCD_EN_REG,
                ASSIST_DEBUG_CORE_0_RCD_PDEBUGEN | ASSIST_DEBUG_CORE_0_RCD_RECORDEN);
}

uint32_t pc_sampler_read(int core) { return read_pc(core); }

esp_err_t pc_sampler_start(int profiled_core, int sampler_core, int report_s)
{
    s_core = profiled_core;
    s_report_s = report_s > 0 ? report_s : 5;
    s_table = heap_caps_calloc(TABLE_SIZE, sizeof(entry_t), MALLOC_CAP_SPIRAM);
    ESP_RETURN_ON_FALSE(s_table, ESP_ERR_NO_MEM, TAG, "table");
    /* Enable PC recording ("pdebug") for the profiled core. */
    REG_SET_BIT(profiled_core ? ASSIST_DEBUG_CORE_1_RCD_EN_REG : ASSIST_DEBUG_CORE_0_RCD_EN_REG,
                ASSIST_DEBUG_CORE_0_RCD_PDEBUGEN | ASSIST_DEBUG_CORE_0_RCD_RECORDEN);
    /* (above everything that may keep the core for long: it needs a moment every tick) */
    ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCore(sampler_task, "prof", 3072, NULL, 7, NULL, sampler_core) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "task");
    ESP_LOGI(TAG, "sampling core %d every tick, report every %d s", profiled_core, s_report_s);
    return ESP_OK;
}

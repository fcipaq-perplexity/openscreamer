/*
 * After a crash the panic handler saves a core dump to the "coredump" flash
 * partition and reboots. On the next boot this prints a summary to the console
 * (the handheld has no UART, so the panic output itself is not visible there):
 * task, PC, cause and the code addresses found on the crashed task's stack.
 * Decode them with:
 *   riscv32-esp-elf-addr2line -pfiaC -e build_<board>/openscreamer_esp32p4.elf <addresses>
 */
#include "sdkconfig.h"
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
#include <stdio.h>
#include <string.h>
#include "esp_core_dump.h"
#include "esp_log.h"
#include "esp_system.h"
#include "board.h"

/* With diagnostics on: time to open a terminal after a crash before going on
 * (the report is in the console buffer either way). */
#if CONFIG_OS_DIAGNOSTICS
#define HOLD_MS 60000
#else
#define HOLD_MS 0
#endif

static const char *TAG = "crash";

/* Instruction address ranges on the P4: flash-mapped code and internal RAM code. */
static bool is_code_addr(uint32_t a)
{
    return (a >= 0x40000000 && a < 0x44000000) || (a >= 0x4FF00000 && a < 0x4FFC0000);
}

void crash_report(void)
{
    esp_reset_reason_t why = esp_reset_reason();
    ESP_LOGI(TAG, "reset reason %d", (int)why);
    bool abnormal = why == ESP_RST_PANIC || why == ESP_RST_INT_WDT || why == ESP_RST_TASK_WDT ||
                    why == ESP_RST_WDT || why == ESP_RST_BROWNOUT;
    if (esp_core_dump_image_check() != ESP_OK) {
        if (abnormal) {
            ESP_LOGE(TAG, "previous run ended abnormally (reset reason %d), no core dump", (int)why);
            if (HOLD_MS) {
                ESP_LOGE(TAG, "waiting up to %d s for a terminal...", HOLD_MS / 1000);
                board_console_hold(HOLD_MS);
            }
        }
        return;
    }
    static esp_core_dump_summary_t sum;
    if (esp_core_dump_get_summary(&sum) == ESP_OK) {
        ESP_LOGE(TAG, "==== previous run crashed ====");
        ESP_LOGE(TAG, "task '%s' PC 0x%08lx RA 0x%08lx SP 0x%08lx", sum.exc_task, (unsigned long)sum.exc_pc,
                 (unsigned long)sum.ex_info.ra, (unsigned long)sum.ex_info.sp);
        ESP_LOGE(TAG, "mcause 0x%08lx mtval 0x%08lx", (unsigned long)sum.ex_info.mcause,
                 (unsigned long)sum.ex_info.mtval);
        ESP_LOGE(TAG, "a0..a7 %08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx",
                 (unsigned long)sum.ex_info.exc_a[0], (unsigned long)sum.ex_info.exc_a[1],
                 (unsigned long)sum.ex_info.exc_a[2], (unsigned long)sum.ex_info.exc_a[3],
                 (unsigned long)sum.ex_info.exc_a[4], (unsigned long)sum.ex_info.exc_a[5],
                 (unsigned long)sum.ex_info.exc_a[6], (unsigned long)sum.ex_info.exc_a[7]);
        /* Candidate return addresses (stack words that point into code), innermost first. */
        char line[160];
        int pos = snprintf(line, sizeof(line), "CRASH-ADDR 0x%08lx 0x%08lx", (unsigned long)sum.exc_pc,
                           (unsigned long)sum.ex_info.ra);
        for (uint32_t off = 0; off + 4 <= sum.exc_bt_info.dump_size; off += 4) {
            uint32_t w;
            memcpy(&w, &sum.exc_bt_info.stackdump[off], 4);
            if (!is_code_addr(w)) {
                continue;
            }
            if (pos > (int)sizeof(line) - 12) {
                ESP_LOGE(TAG, "%s", line);
                pos = snprintf(line, sizeof(line), "CRASH-ADDR");
            }
            pos += snprintf(line + pos, sizeof(line) - pos, " 0x%08lx", (unsigned long)w);
        }
        ESP_LOGE(TAG, "%s", line);
        ESP_LOGE(TAG, "decode: riscv32-esp-elf-addr2line -pfiaC -e openscreamer_esp32p4.elf <CRASH-ADDR values>");
    } else {
        ESP_LOGE(TAG, "previous run crashed (core dump present, summary unreadable)");
    }
    esp_core_dump_image_erase(); /* report once */
    /* A crash right after boot would reboot before a terminal can connect:
     * keep the report on hold until one has read it (or give up after a while). */
    if (HOLD_MS) {
        ESP_LOGE(TAG, "waiting up to %d s for a terminal...", HOLD_MS / 1000);
        board_console_hold(HOLD_MS);
    }
}
#else
void crash_report(void) {}
#endif

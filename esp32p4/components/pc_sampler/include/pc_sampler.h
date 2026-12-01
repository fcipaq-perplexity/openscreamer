/*
 * Statistical CPU profiler for the ESP32-P4: a low-priority task on one core
 * reads the other core's current program counter from the debug-assist unit
 * (ASSIST_DEBUG_CORE_n_RCD_PDEBUGPC) once per tick and keeps a histogram.
 * Samples taken while the profiled core runs its idle task are not counted.
 *
 * Every report_s seconds, if enough busy samples were collected, the top
 * addresses are printed as "PROF <pc> <count>" lines. Map them to functions
 * with addr2line on the same ELF (e.g. riscv32-esp-elf-addr2line -pfiaC -e build/<app>.elf).
 */
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t pc_sampler_start(int profiled_core, int sampler_core, int report_s);

/* Enable PC recording for a core, then read its current program counter. */
void pc_sampler_enable(int core);
uint32_t pc_sampler_read(int core);

#ifdef __cplusplus
}
#endif

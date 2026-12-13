// Workaround for an ESP-IDF bug on the ESP32-P4: PSRAM can be corrupt after the CPU clock
// switch at startup, when there are many static variables in PSRAM (here about 12 MB).
// Remove it when ESP-IDF contains the commit "lower MSPI speed during boot CPU freq switch"
// (bd10527c4d76); v6.0.3 does not.
#include <stdbool.h>
#include "esp_attr.h"
#include "esp_rom_sys.h"
#include "soc/rtc.h"

void __real_rtc_clk_cpu_freq_set_config(const rtc_cpu_freq_config_t *config);

void IRAM_ATTR __wrap_rtc_clk_cpu_freq_set_config(const rtc_cpu_freq_config_t *config)
{
    static DRAM_ATTR bool startup_done;

    if (!startup_done) {
        startup_done = true;
        esp_rom_delay_us(2000); /* the cache's pending writes to PSRAM finish before the switch */
    }
    __real_rtc_clk_cpu_freq_set_config(config);
}

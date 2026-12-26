/* Pico Held 2 hardware tables (as the launcher's components/board/board.c) and the NVS entry. */
#include "pico_hw.h"

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "pico_hw";

#define NC GPIO_NUM_NC
#define DIG_LO(p) { (p), false, false, 0 }
#define DIG_HI(p) { (p), true, false, 0 }
#define ANA_HI(p, threshold) { (p), true, true, (threshold) }

/* Same on every Pico Held 2 revision */
#define COMMON_PINS                                                                             \
    .ana_vbat = GPIO_NUM_19, .ana_vext = GPIO_NUM_18,                                           \
    .lcd_rst = GPIO_NUM_23, .lcd_bl_en = GPIO_NUM_7, .lcd_bl_pwm = GPIO_NUM_22,                 \
    .snd_en = GPIO_NUM_30, .i2s_bck = GPIO_NUM_28, .i2s_ws = GPIO_NUM_29, .i2s_dout = GPIO_NUM_25, \
    .sd_det = GPIO_NUM_47, .ana_x = GPIO_NUM_16, .ana_y = GPIO_NUM_17

/*            A                   B                    X                    Y */
#define ABXY  DIG_LO(GPIO_NUM_5), DIG_LO(GPIO_NUM_54), DIG_LO(GPIO_NUM_31), DIG_LO(GPIO_NUM_32)
/*            LEFT                 RIGHT                UP                   DOWN */
#define DPAD  DIG_LO(GPIO_NUM_14), DIG_LO(GPIO_NUM_12), DIG_LO(GPIO_NUM_13), DIG_LO(GPIO_NUM_15)
/*            L                    R                   SW */
#define LRSW  DIG_LO(GPIO_NUM_11), DIG_LO(GPIO_NUM_4), DIG_LO(GPIO_NUM_1)

static const pico_hw_t s_table[BOARD_HW_COUNT] = {
    [BOARD_HW_DEVBOARD] = {
        .hw = BOARD_HW_DEVBOARD,
        .name = "ESP32-P4-Function-EV-Board (use the p4evb build)",
        .lcd = PICO_LCD_NONE,
        .pwr_en = NC, .chg_stat = NC, .ana_vbat = NC, .ana_vext = NC,
        .lcd_rst = NC, .lcd_bl_en = NC, .lcd_bl_pwm = NC,
        .snd_en = NC, .i2s_bck = NC, .i2s_ws = NC, .i2s_dout = NC,
        .sd_det = NC, .ana_x = NC, .ana_y = NC, .stat_led = NC,
        .buttons = {
            DIG_LO(NC), DIG_LO(NC), DIG_LO(NC), DIG_LO(NC), DIG_LO(NC), DIG_LO(NC), DIG_LO(NC),
            DIG_LO(NC), DIG_LO(NC), DIG_LO(NC), DIG_LO(NC), DIG_LO(NC), DIG_LO(NC),
        },
    },
    [BOARD_HW_V1_2] = {
        .hw = BOARD_HW_V1_2,
        .name = "Pico Held 2 v1.2",
        .lcd = PICO_LCD_PROTOTYPE,
        .pwr_en = GPIO_NUM_53, .chg_stat = GPIO_NUM_52, .stat_led = GPIO_NUM_33,
        COMMON_PINS,
        /* START and SELECT are swapped compared to the PCB naming (as in v1.3) */
        .buttons = { ABXY, DPAD, DIG_LO(GPIO_NUM_35) /* START */, DIG_HI(GPIO_NUM_45) /* SELECT */, LRSW },
    },
    [BOARD_HW_V1_3] = {
        .hw = BOARD_HW_V1_3,
        .name = "Pico Held 2 v1.3",
        .lcd = PICO_LCD_HD395003C30,
        .pwr_en = GPIO_NUM_52, .chg_stat = GPIO_NUM_53, .stat_led = NC,
        COMMON_PINS,
        /* START and SELECT are swapped compared to the PCB naming */
        .buttons = { ABXY, DPAD, DIG_LO(GPIO_NUM_35) /* START */, DIG_HI(GPIO_NUM_45) /* SELECT */, LRSW },
    },
    [BOARD_HW_V1_4] = {
        .hw = BOARD_HW_V1_4,
        .name = "Pico Held 2 v1.4",
        .lcd = PICO_LCD_HD395003C30,
        .pwr_en = GPIO_NUM_52, .chg_stat = GPIO_NUM_53, .stat_led = NC,
        COMMON_PINS,
        .buttons = { ABXY, DPAD, ANA_HI(GPIO_NUM_49, 1500) /* START */, DIG_LO(GPIO_NUM_35) /* SELECT */, LRSW },
    },
};

_Static_assert(BOARD_PIN_PWR_EN(BOARD_HW_V1_2) == 53 && BOARD_PIN_PWR_EN(BOARD_HW_V1_3) == 52 &&
               BOARD_PIN_PWR_EN(BOARD_HW_V1_4) == 52 && BOARD_PIN_PWR_EN(BOARD_HW_DEVBOARD) == -1,
               "board_hw.h and the tables disagree on the power pin");
_Static_assert(BOARD_HW_DEFAULT >= 0 && BOARD_HW_DEFAULT < BOARD_HW_COUNT, "invalid default hardware");

static const pico_hw_t *s_hw;
static bool s_from_nvs;

/* Hardware number from NVS, -1 if there is none (or no valid one) */
static int nvs_read(void)
{
    esp_err_t err = nvs_flash_init(); /* never erased here: the partition is the launcher's */
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "NVS not usable: %s", esp_err_to_name(err));
        return -1;
    }
    nvs_handle_t handle;
    if (nvs_open(BOARD_NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        return -1;
    }
    uint8_t value = 0xff;
    err = nvs_get_u8(handle, BOARD_NVS_KEY, &value);
    nvs_close(handle);
    return err == ESP_OK && value < BOARD_HW_COUNT ? value : -1;
}

const pico_hw_t *pico_hw(void)
{
    if (!s_hw) {
        int hw = nvs_read();
        s_from_nvs = hw >= 0;
        s_hw = &s_table[s_from_nvs ? hw : BOARD_HW_DEFAULT];
        ESP_LOGI(TAG, "%s (%s)", s_hw->name, s_from_nvs ? "NVS entry" : "no NVS entry: build default");
    }
    return s_hw;
}

bool pico_hw_from_nvs(void)
{
    pico_hw();
    return s_from_nvs;
}

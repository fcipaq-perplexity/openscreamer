/*
 * USB HID boot-protocol keyboard on the board's USB-A host port.
 *
 * A boot keyboard report is 8 bytes: modifier bits, reserved, 6 key usages.
 * Successive reports are diffed into key down/up callbacks. Modifier bit n
 * corresponds to usage 0xE0 + n (LCtrl, LShift, LAlt, LGUI, RCtrl, ...).
 */
#include "board.h"

#include <string.h>
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "bsp/esp-bsp.h"
#include "usb/hid_host.h"
#include "usb/hid_usage_keyboard.h"

static const char *TAG = "usbkbd";

typedef struct {
    hid_host_device_handle_t dev;
    hid_host_driver_event_t event;
} dev_event_t;

static board_key_cb_t s_cb;
static void *s_ctx;
static QueueHandle_t s_dev_events;
static uint8_t s_prev[8];

static void emit(uint8_t usage, bool pressed)
{
    if (s_cb) {
        s_cb(usage, pressed, s_ctx);
    }
}

static bool contains(const uint8_t *keys, uint8_t usage)
{
    for (int i = 0; i < 6; i++) {
        if (keys[i] == usage) {
            return true;
        }
    }
    return false;
}

static void release_all(void)
{
    for (int b = 0; b < 8; b++) {
        if (s_prev[0] & (1 << b)) {
            emit(0xE0 + b, false);
        }
    }
    for (int i = 2; i < 8; i++) {
        if (s_prev[i] > HID_KEY_ERROR_UNDEFINED) {
            emit(s_prev[i], false);
        }
    }
    memset(s_prev, 0, sizeof(s_prev));
}

static void handle_report(const uint8_t *r, size_t len)
{
    if (len < 8) {
        return;
    }
    /* Phantom state (too many keys held): every key slot reports ErrorRollOver. */
    if (r[2] == HID_KEY_ROLLOVER) {
        return;
    }
    uint8_t changed = r[0] ^ s_prev[0];
    for (int b = 0; b < 8; b++) {
        if (changed & (1 << b)) {
            emit(0xE0 + b, (r[0] >> b) & 1);
        }
    }
    for (int i = 2; i < 8; i++) {
        uint8_t k = s_prev[i];
        if (k > HID_KEY_ERROR_UNDEFINED && !contains(&r[2], k)) {
            emit(k, false);
        }
    }
    for (int i = 2; i < 8; i++) {
        uint8_t k = r[i];
        if (k > HID_KEY_ERROR_UNDEFINED && !contains(&s_prev[2], k)) {
            emit(k, true);
        }
    }
    memcpy(s_prev, r, 8);
}

static void interface_cb(hid_host_device_handle_t dev, const hid_host_interface_event_t event, void *arg)
{
    uint8_t data[64];
    size_t len = 0;
    switch (event) {
    case HID_HOST_INTERFACE_EVENT_INPUT_REPORT:
        if (hid_host_device_get_raw_input_report_data(dev, data, sizeof(data), &len) == ESP_OK) {
            handle_report(data, len);
        }
        break;
    case HID_HOST_INTERFACE_EVENT_DISCONNECTED:
        ESP_LOGI(TAG, "keyboard disconnected");
        release_all();
        hid_host_device_close(dev);
        break;
    case HID_HOST_INTERFACE_EVENT_TRANSFER_ERROR:
        ESP_LOGW(TAG, "transfer error");
        break;
    default:
        break;
    }
}

/* Driver callback runs in the HID driver task; open devices from our own task. */
static void driver_cb(hid_host_device_handle_t dev, const hid_host_driver_event_t event, void *arg)
{
    const dev_event_t ev = { .dev = dev, .event = event };
    xQueueSend(s_dev_events, &ev, 0);
}

static void open_device(hid_host_device_handle_t dev)
{
    hid_host_dev_params_t params;
    if (hid_host_device_get_params(dev, &params) != ESP_OK) {
        return;
    }
    if (params.proto != HID_PROTOCOL_KEYBOARD) {
        ESP_LOGI(TAG, "ignoring HID interface %u (protocol %u)", params.iface_num, params.proto);
        return;
    }
    const hid_host_device_config_t cfg = { .callback = interface_cb, .callback_arg = NULL };
    if (hid_host_device_open(dev, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "open failed");
        return;
    }
    if (params.sub_class == HID_SUBCLASS_BOOT_INTERFACE) {
        /* Fixed 8-byte reports regardless of the keyboard's report descriptor. */
        hid_class_request_set_protocol(dev, HID_REPORT_PROTOCOL_BOOT);
        hid_class_request_set_idle(dev, 0, 0);
    } else {
        ESP_LOGW(TAG, "keyboard without boot interface; reports may not parse");
    }
    memset(s_prev, 0, sizeof(s_prev));
    if (hid_host_device_start(dev) == ESP_OK) {
        ESP_LOGI(TAG, "keyboard connected (address %u, interface %u)", params.addr, params.iface_num);
    }
}

static void device_task(void *arg)
{
    dev_event_t ev;
    for (;;) {
        if (xQueueReceive(s_dev_events, &ev, portMAX_DELAY) == pdTRUE &&
            ev.event == HID_HOST_DRIVER_EVENT_CONNECTED) {
            open_device(ev.dev);
        }
    }
}

/* Input source on the dev board: a boot-protocol keyboard on the USB-A host port. */
esp_err_t board_input_start(board_key_cb_t cb, void *ctx)
{
    s_cb = cb;
    s_ctx = ctx;
    s_dev_events = xQueueCreate(4, sizeof(dev_event_t));
    ESP_RETURN_ON_FALSE(s_dev_events, ESP_ERR_NO_MEM, TAG, "queue");

    /* Installs the USB host library and its event task; VBUS comes from the board. */
    ESP_RETURN_ON_ERROR(bsp_usb_host_start(BSP_USB_HOST_POWER_MODE_USB_DEV, true), TAG, "USB host");

    const hid_host_driver_config_t hid_cfg = {
        .create_background_task = true,
        .task_priority = 5,
        .stack_size = 4096,
        .core_id = 0,
        .callback = driver_cb,
        .callback_arg = NULL,
    };
    ESP_RETURN_ON_ERROR(hid_host_install(&hid_cfg), TAG, "HID host");
    ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCore(device_task, "usbkbd", 4096, NULL, 5, NULL, 0) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "task");
    ESP_LOGI(TAG, "waiting for a USB keyboard on the USB-A port");
    return ESP_OK;
}

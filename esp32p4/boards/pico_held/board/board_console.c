/*
 * Console over USB: TinyUSB CDC-ACM device on the P4's high-speed OTG port.
 *
 * Everything written (ESP_LOG, printf, stdout/stderr) goes into a RAM ring
 * buffer first; a task sends it to the host whenever a terminal has the port
 * open (DTR set). So boot messages logged before the terminal was opened are
 * replayed when it connects, and nothing ever blocks while no host listens
 * (the oldest output is dropped when the buffer is full).
 */
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>
#include "esp_vfs.h"
#include "esp_timer.h"
#include "board_priv.h"

#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_cdc_acm.h"
#include "class/cdc/cdc_device.h"

static const char *TAG = "console";

#define RING_SIZE (64 * 1024)
#define CHUNK 512

static char *s_ring;
static size_t s_head, s_count; /* write position, bytes buffered */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t s_task;

static void ring_put(const char *data, size_t len)
{
    if (!s_ring) {
        return;
    }
    portENTER_CRITICAL_SAFE(&s_lock);
    for (size_t i = 0; i < len; i++) {
        char c = data[i];
        for (int k = (c == '\n') ? 2 : 1; k > 0; k--) { /* LF -> CRLF for terminals */
            s_ring[s_head] = (k == 2) ? '\r' : c;
            s_head = (s_head + 1) % RING_SIZE;
            if (s_count < RING_SIZE) {
                s_count++;
            }
        }
    }
    portEXIT_CRITICAL_SAFE(&s_lock);
    if (s_task && !xPortInIsrContext()) {
        xTaskNotifyGive(s_task);
    }
}

/* Copy up to max of the oldest buffered bytes without consuming them. */
static size_t ring_peek(char *out, size_t max)
{
    portENTER_CRITICAL(&s_lock);
    size_t n = s_count < max ? s_count : max;
    size_t tail = (s_head + RING_SIZE - s_count) % RING_SIZE;
    for (size_t i = 0; i < n; i++) {
        out[i] = s_ring[(tail + i) % RING_SIZE];
    }
    portEXIT_CRITICAL(&s_lock);
    return n;
}

static void ring_consume(size_t n)
{
    portENTER_CRITICAL(&s_lock);
    s_count = n < s_count ? s_count - n : 0;
    portEXIT_CRITICAL(&s_lock);
}

static void console_task(void *arg)
{
    static char chunk[CHUNK];
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20));
        while (tud_cdc_n_connected(TINYUSB_CDC_ACM_0)) {
            size_t n = ring_peek(chunk, sizeof(chunk));
            if (n == 0) {
                break;
            }
            size_t queued = tinyusb_cdcacm_write_queue(TINYUSB_CDC_ACM_0, (const uint8_t *)chunk, n);
            tinyusb_cdcacm_write_flush(TINYUSB_CDC_ACM_0, 0);
            ring_consume(queued);
            if (queued < n) {
                vTaskDelay(1); /* USB FIFO full: let the host read */
            }
        }
    }
}

static int log_vprintf(const char *fmt, va_list ap)
{
    char buf[384];
    int len = vsnprintf(buf, sizeof(buf), fmt, ap);
    if (len > 0) {
        ring_put(buf, len < (int)sizeof(buf) ? (size_t)len : sizeof(buf) - 1);
    }
    return len;
}

/* A tiny VFS device for stdout/stderr (redirected with freopen, as TinyUSB's own
 * console does): every write lands in the ring buffer. */
#define DEV_PATH "/dev/ringcon"

static ssize_t dev_write(int fd, const void *data, size_t size)
{
    (void)fd;
    ring_put(data, size);
    return size;
}

static int dev_open(const char *path, int flags, int mode)
{
    (void)path; (void)flags; (void)mode;
    return 0;
}

static int dev_close(int fd)
{
    (void)fd;
    return 0;
}

static int dev_fstat(int fd, struct stat *st)
{
    (void)fd;
    memset(st, 0, sizeof(*st));
    st->st_mode = S_IFCHR; /* character device: line buffered */
    return 0;
}

static void redirect_stdio(void)
{
    static const esp_vfs_t vfs = {
        .flags = ESP_VFS_FLAG_DEFAULT,
        .write = dev_write,
        .open = dev_open,
        .close = dev_close,
        .fstat = dev_fstat,
    };
    if (esp_vfs_register(DEV_PATH, &vfs, NULL) != ESP_OK) {
        ESP_LOGW(TAG, "no stdout device");
        return;
    }
    /* stdout and stderr share one FILE in ESP-IDF's picolibc setup */
    if (freopen(DEV_PATH, "w", stdout) == NULL) {
        ESP_LOGW(TAG, "stdout not redirected");
    }
}

void board_console_hold(uint32_t timeout_ms)
{
    int64_t end = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (esp_timer_get_time() < end) {
        if (tud_cdc_n_connected(TINYUSB_CDC_ACM_0)) {
            portENTER_CRITICAL(&s_lock);
            size_t left = s_count;
            portEXIT_CRITICAL(&s_lock);
            if (left == 0) {
                vTaskDelay(pdMS_TO_TICKS(100)); /* let the host read the last USB packets */
                return;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

esp_err_t board_console_init(void)
{
    /* PSRAM: internal RAM is needed for the presenter's DMA strip buffers. */
    s_ring = heap_caps_malloc(RING_SIZE, MALLOC_CAP_SPIRAM);
    ESP_RETURN_ON_FALSE(s_ring, ESP_ERR_NO_MEM, TAG, "ring buffer");

    /* All output into the ring buffer from here on. */
    esp_log_set_vprintf(log_vprintf);
    redirect_stdio();

    const tinyusb_config_t tusb = TINYUSB_DEFAULT_CONFIG(); /* HS port on the P4, default descriptors */
    ESP_RETURN_ON_ERROR(tinyusb_driver_install(&tusb), TAG, "TinyUSB");
    const tinyusb_config_cdcacm_t acm = { .cdc_port = TINYUSB_CDC_ACM_0 };
    ESP_RETURN_ON_ERROR(tinyusb_cdcacm_init(&acm), TAG, "CDC-ACM");

    /* 5: as TinyUSB's own task, above the game's sound and helper thread on this core */
    BaseType_t ok = xTaskCreatePinnedToCore(console_task, "console", 3072, NULL, 5, &s_task, 1);
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, TAG, "task");
    return ESP_OK;
}

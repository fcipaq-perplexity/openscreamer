#include "fb_present.h"

#include <string.h>
#include "esp_log.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_cache.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_mipi_dsi.h"
#include "driver/ppa.h"
#include "esp_private/gdma.h"
#include "hal/dma_types.h"
#include "soc/ext_mem_defs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "fbp";

/* Strip mode: rows per strip. A multiple of 16 keeps the scaled strip height an
 * integer for any PPA scale (resolution 1/16), so strips tile without gaps.
 * Wide sources use shorter strips to bound the internal RAM used. */
#define STRIP_ROWS_MAX 32
#define NUM_STRIP_BUFS 2

static struct {
    fbp_config_t cfg;
    uint16_t *fb[2];
    size_t fb_size;
    int back;               /* index of the buffer we draw into next */
    SemaphoreHandle_t refresh_sem;

    /* logical (rotated) display size and the PPA rotation for it */
    uint32_t log_w, log_h;
    ppa_srm_rotation_angle_t ppa_rot;

    /* current source configuration */
    uint32_t src_w, src_h;
    fbp_mode_t mode;        /* effective mode for this source */
    float scale_x, scale_y; /* PPA scale along the source's x and y */
    uint32_t strip_rows;
    uint32_t out_x, out_y, out_w, out_h; /* logical */
    uint32_t flip_y, flip_h;             /* panel rows covered by the output */

    ppa_client_handle_t ppa;
    uint16_t *staging;      /* FBP_MODE_PPA_SCALE: RGB565 src_w x src_h in PSRAM */
    uint16_t *strip[NUM_STRIP_BUFS];         /* FBP_MODE_PPA_STRIPS: internal RAM; kept (and only
                                                grown) across source changes: internal RAM is
                                                scarce once the application runs */
    size_t strip_size;                       /* bytes of each strip buffer */
    SemaphoreHandle_t strip_free[NUM_STRIP_BUFS];

    uint16_t lut[256];

    /* hand-off between the game (submit) and the presenter task */
    fbp_frame_t job;                 /* frame being presented */
    uint8_t job_palette[256 * 3];    /* palette snapshot taken at submit */
    SemaphoreHandle_t src_free;      /* given when the presenter stopped reading job.pixels */
    SemaphoreHandle_t job_ready;     /* given by fbp_submit */
    volatile uint32_t jobs_submitted, jobs_done;
    uint32_t job_seq;                /* sequence number of s.job */
    volatile uint32_t frames_shown;  /* sequence number of the newest frame on screen */
    SemaphoreHandle_t shown_sem;     /* given whenever frames_shown advances */
    TaskHandle_t task;

    fbp_stats_t stats;
    portMUX_TYPE stats_lock;
} s = { .stats_lock = portMUX_INITIALIZER_UNLOCKED };

/* ---- Overlay -------------------------------------------------------------- */

typedef struct {
    const uint16_t *pixels; /* NULL: hidden */
    uint16_t w, h, key;
    int x, y, scale, alpha;
    uint32_t gen;           /* bumped on every change */
} overlay_t;

#define OV_MAX_PIXELS (160 * 96)

static overlay_t s_ov;                 /* requested */
static SemaphoreHandle_t s_fb_lock;    /* idle overlay patching vs fbp_set_source */
static portMUX_TYPE s_ov_lock = portMUX_INITIALIZER_UNLOCKED;
static struct {
    bool on;                           /* overlay drawn into this buffer */
    uint32_t gen;
    uint32_t px, py, pw, ph;           /* panel rectangle it covers */
    uint16_t *bg;                      /* pixels it covered */
} s_ov_buf[2];

static void to_panel_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                          uint32_t *px, uint32_t *py, uint32_t *pw, uint32_t *ph);

static overlay_t overlay_snapshot(void)
{
    portENTER_CRITICAL(&s_ov_lock);
    overlay_t o = s_ov;
    portEXIT_CRITICAL(&s_ov_lock);
    return o;
}

static void ov_sync_rows(int i)
{
    uint16_t *start = s.fb[i] + s_ov_buf[i].py * s.cfg.panel_w;
    esp_cache_msync(start, s_ov_buf[i].ph * s.cfg.panel_w * sizeof(uint16_t),
                    ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
}

/* Put back what the overlay covered in buffer i. */
static void ov_restore(int i)
{
    if (!s_ov_buf[i].on) {
        return;
    }
    uint16_t *fb = s.fb[i];
    const uint16_t *bg = s_ov_buf[i].bg;
    for (uint32_t r = 0; r < s_ov_buf[i].ph; r++) {
        memcpy(fb + (s_ov_buf[i].py + r) * s.cfg.panel_w + s_ov_buf[i].px, bg + r * s_ov_buf[i].pw,
               s_ov_buf[i].pw * sizeof(uint16_t));
    }
    ov_sync_rows(i);
    s_ov_buf[i].on = false;
}

static inline uint16_t blend565(uint16_t a, uint16_t b, int alpha)
{
    int r = (((a >> 11) & 31) * alpha + ((b >> 11) & 31) * (100 - alpha)) / 100;
    int g = (((a >> 5) & 63) * alpha + ((b >> 5) & 63) * (100 - alpha)) / 100;
    int bl = ((a & 31) * alpha + (b & 31) * (100 - alpha)) / 100;
    return (uint16_t)((r << 11) | (g << 5) | bl);
}

/* Draw overlay o into buffer i (which must not hold an overlay already). */
static void ov_draw(int i, const overlay_t *o)
{
    s_ov_buf[i].gen = o->gen;
    if (!o->pixels) {
        return;
    }
    uint32_t lw = o->w * o->scale, lh = o->h * o->scale;
    if (o->x < 0 || o->y < 0 || o->x + lw > s.log_w || o->y + lh > s.log_h || lw * lh > OV_MAX_PIXELS) {
        return;
    }
    if (!s_ov_buf[i].bg) {
        s_ov_buf[i].bg = heap_caps_malloc(OV_MAX_PIXELS * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
        if (!s_ov_buf[i].bg) {
            return;
        }
    }
    uint32_t px, py, pw, ph;
    to_panel_rect(o->x, o->y, lw, lh, &px, &py, &pw, &ph);
    uint16_t *fb = s.fb[i];
    for (uint32_t r = 0; r < ph; r++) {
        memcpy(s_ov_buf[i].bg + r * pw, fb + (py + r) * s.cfg.panel_w + px, pw * sizeof(uint16_t));
    }
    s_ov_buf[i].px = px;
    s_ov_buf[i].py = py;
    s_ov_buf[i].pw = pw;
    s_ov_buf[i].ph = ph;
    s_ov_buf[i].on = true;
    for (uint32_t ly = 0; ly < lh; ly++) {
        const uint16_t *row = o->pixels + (ly / o->scale) * o->w;
        for (uint32_t lx = 0; lx < lw; lx++) {
            uint16_t c = row[lx / o->scale];
            if (c == o->key) {
                continue;
            }
            uint32_t qx, qy, qw, qh;
            to_panel_rect(o->x + lx, o->y + ly, 1, 1, &qx, &qy, &qw, &qh);
            uint16_t *d = fb + qy * s.cfg.panel_w + qx;
            *d = blend565(c, *d, o->alpha);
        }
    }
    ov_sync_rows(i);
}

void fbp_set_overlay(const uint16_t *pixels, uint16_t w, uint16_t h, uint16_t key, int x, int y, int scale,
                     int alpha_pct)
{
    portENTER_CRITICAL(&s_ov_lock);
    if (s_ov.pixels != pixels || s_ov.x != x || s_ov.y != y || s_ov.scale != scale || s_ov.alpha != alpha_pct ||
        s_ov.w != w || s_ov.h != h) {
        s_ov.pixels = pixels;
        s_ov.w = w;
        s_ov.h = h;
        s_ov.key = key;
        s_ov.x = x;
        s_ov.y = y;
        s_ov.scale = scale < 1 ? 1 : scale;
        s_ov.alpha = alpha_pct < 0 ? 0 : (alpha_pct > 100 ? 100 : alpha_pct);
        s_ov.gen++;
    }
    portEXIT_CRITICAL(&s_ov_lock);
}

static void presenter_task(void *arg);

/*
 * Called when the DPI DMA restarts a frame. The restart picks up the frame buffer
 * selected by the last draw_bitmap(), so after the first callback following a flip
 * the previous front buffer is no longer scanned out and may be reused.
 * (On P4 < rev 3 this comes from the DMA "trans done"; on rev 3+ from the bridge VSYNC.)
 */
static bool IRAM_ATTR on_refresh_done(esp_lcd_panel_handle_t panel, esp_lcd_dpi_panel_event_data_t *edata, void *ctx)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s.refresh_sem, &woken);
    return woken == pdTRUE;
}

/* PPA finished scaling a strip: its input buffer may be refilled. */
static bool IRAM_ATTR on_ppa_done(ppa_client_handle_t client, ppa_event_data_t *edata, void *user_data)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s.strip_free[(uintptr_t)user_data], &woken);
    return woken == pdTRUE;
}

/* Output size the PPA produces for an input length (same arithmetic as the driver). */
static uint32_t scaled_len(uint32_t len, float scale)
{
    uint32_t i = (uint32_t)scale;
    uint32_t frag = (uint32_t)(scale * 16) & 15;
    return i * len + frag * len / 16;
}

/* PPA scales for an image the CPU has already turned by rotation_cw. */
static bool rot_swaps(void)
{
    return s.cfg.rotation_cw == 90 || s.cfg.rotation_cw == 270;
}
static float rot_scale_x(void)
{
    return rot_swaps() ? s.scale_y : s.scale_x;
}
static float rot_scale_y(void)
{
    return rot_swaps() ? s.scale_x : s.scale_y;
}

/* Logical rectangle -> panel (frame buffer) rectangle for the configured rotation. */
static void to_panel_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                          uint32_t *px, uint32_t *py, uint32_t *pw, uint32_t *ph)
{
    switch (s.cfg.rotation_cw) {
    case 90:
        *px = s.log_h - y - h; *py = x; *pw = h; *ph = w;
        break;
    case 180:
        *px = s.log_w - x - w; *py = s.log_h - y - h; *pw = w; *ph = h;
        break;
    case 270:
        *px = y; *py = s.log_w - x - w; *pw = h; *ph = w;
        break;
    default:
        *px = x; *py = y; *pw = w; *ph = h;
        break;
    }
}

static void free_source_buffers(void)
{
    heap_caps_free(s.staging);
    s.staging = NULL;
}

/* Strip buffers of at least sz bytes each (kept from before when they are big enough). */
static bool strips_reserve(size_t sz)
{
    if (s.strip[0] && s.strip_size >= sz) {
        return true;
    }
    uint16_t *b[NUM_STRIP_BUFS] = {0};
    for (int i = 0; i < NUM_STRIP_BUFS; i++) {
        b[i] = heap_caps_aligned_calloc(128, 1, sz, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA); /* (128: the cache line, for DMA) */
        if (!b[i]) {
            for (int k = 0; k < i; k++) {
                heap_caps_free(b[k]);
            }
            return false;
        }
    }
    for (int i = 0; i < NUM_STRIP_BUFS; i++) {
        heap_caps_free(s.strip[i]);
        s.strip[i] = b[i];
    }
    s.strip_size = sz;
    return true;
}

static void clear_frame_buffers(void)
{
    for (int i = 0; i < 2; i++) {
        s_ov_buf[i].on = false;
        s_ov_buf[i].gen = (uint32_t)-1;
        memset(s.fb[i], 0, s.fb_size);
        esp_cache_msync(s.fb[i], s.fb_size, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    }
}

/* Allocate buffers and compute geometry for a source size. Presenter must be idle. */
/* ---- CPU scaling (FBP_MODE_CPU_SCALE) -------------------------------------
 * Every panel pixel of the output rectangle reads source[row_off[py] + col_off[px]]:
 * for an upright panel a source row and column, for a turned one a source column
 * and row -- the tables hold both the scaling and the turn. */
#define CPU_TAB_MAX 1280
static uint32_t s_row_off[CPU_TAB_MAX], s_col_off[CPU_TAB_MAX];
/* turned panels (90 / 270): a panel row is a source COLUMN, read once into s_col565 (in
   screen colours) and spread out by s_col_idx (the source row of each panel pixel) */
static uint16_t s_col_idx[CPU_TAB_MAX];
static uint16_t s_col565[CPU_TAB_MAX];
/* the same as runs: how many panel pixels each source row takes, in the panel's order (from
   source row s_run_first, s_run_dir on); s_run_n 0 = cannot be told so (a row left out, or over 4) */
static uint8_t s_run[CPU_TAB_MAX];
static uint32_t s_run_n, s_run_first;
static int s_run_dir;
static uint32_t s_cpu_px0, s_cpu_py0, s_cpu_pw, s_cpu_ph;

/* source column / row for a logical output position */
static uint32_t src_x_at(uint32_t lx) { return (uint32_t)((uint64_t)(lx - s.out_x) * s.src_w / s.out_w); }
static uint32_t src_y_at(uint32_t ly) { return (uint32_t)((uint64_t)(ly - s.out_y) * s.src_h / s.out_h); }

static void cpu_scale_tables(void)
{
    to_panel_rect(s.out_x, s.out_y, s.out_w, s.out_h, &s_cpu_px0, &s_cpu_py0, &s_cpu_pw, &s_cpu_ph);
    const uint32_t W = s.log_w, H = s.log_h, pitch = s.src_w;
    for (uint32_t i = 0; i < s_cpu_ph && i < CPU_TAB_MAX; i++) {
        const uint32_t py = s_cpu_py0 + i;
        switch (s.cfg.rotation_cw) {
        case 90:  s_row_off[i] = src_x_at(py); break;                 /* lx = py */
        case 270: s_row_off[i] = src_x_at(W - 1 - py); break;         /* lx = W-1-py */
        case 180: s_row_off[i] = src_y_at(H - 1 - py) * pitch; break; /* ly = H-1-py */
        default:  s_row_off[i] = src_y_at(py) * pitch; break;         /* ly = py */
        }
    }
    for (uint32_t i = 0; i < s_cpu_pw && i < CPU_TAB_MAX; i++) {
        const uint32_t px = s_cpu_px0 + i;
        switch (s.cfg.rotation_cw) {
        case 90:  s_col_idx[i] = (uint16_t)src_y_at(H - 1 - px); s_col_off[i] = s_col_idx[i] * pitch; break; /* ly = H-1-px */
        case 270: s_col_idx[i] = (uint16_t)src_y_at(px); s_col_off[i] = s_col_idx[i] * pitch; break;         /* ly = px */
        case 180: s_col_off[i] = src_x_at(W - 1 - px); break;         /* lx = W-1-px */
        default:  s_col_off[i] = src_x_at(px); break;                 /* lx = px */
        }
    }
}

static void cpu_scale_runs(void)
{
    s_run_n = 0;
    if ((s.cfg.rotation_cw != 90 && s.cfg.rotation_cw != 270) || s_cpu_pw > CPU_TAB_MAX || s.src_h < 2) {
        return;
    }
    const int dir = s.cfg.rotation_cw == 270 ? 1 : -1;
    uint32_t n = 0;
    s_run[0] = 1;
    for (uint32_t i = 1; i < s_cpu_pw; i++) {
        const int d = (int)s_col_idx[i] - (int)s_col_idx[i - 1];
        if (d == 0) {
            if (++s_run[n] > 4) {
                return;
            }
        } else if (d == dir) {
            s_run[++n] = 1;
        } else {
            return;
        }
    }
    s_run_first = s_col_idx[0];
    s_run_dir = dir;
    s_run_n = n + 1;
}

/* A turned panel's row: source column `src` (its row 0) in screen colours, each source row as
 * many times as s_run says. Four pixels are always written and the next row's go over what was
 * too many; the last row's are written one by one. */
static inline void cpu_turned_row(const uint8_t *src, int pitch, uint16_t *d)
{
    typedef uint32_t __attribute__((may_alias, aligned(2))) two_t; /* (the P4 writes these in one go) */
    const uint16_t *lut = s.lut;
    const int step = s_run_dir * pitch;
    const uint32_t last = s_run_n - 1;
    src += (size_t)s_run_first * pitch;
    for (uint32_t j = 0; j < last; j++, src += step) {
        uint32_t c = lut[*src];
        c |= c << 16;
        ((two_t *)d)[0] = c;
        ((two_t *)d)[1] = c;
        d += s_run[j];
    }
    const uint16_t c = lut[*src];
    for (uint32_t k = 0; k < s_run[last]; k++) {
        d[k] = c;
    }
}

/* One panel row's output pixels (pw of them) from source row/column offset `off`. */
static inline void cpu_scale_row(const uint8_t *pixels, uint32_t i, uint16_t *d, uint32_t pw)
{
    const uint16_t *lut = s.lut;
    const uint8_t *src = pixels + s_row_off[i];
    uint32_t k = 0;
    for (; k + 4 <= pw; k += 4) {
        d[k] = lut[src[s_col_off[k]]];
        d[k + 1] = lut[src[s_col_off[k + 1]]];
        d[k + 2] = lut[src[s_col_off[k + 2]]];
        d[k + 3] = lut[src[s_col_off[k + 3]]];
    }
    for (; k < pw; k++) {
        d[k] = lut[src[s_col_off[k]]];
    }
}

/* DMA copies of panel rows from internal RAM into the frame buffer: the CPU writes the
 * rows into fast internal strips, the DMA moves them to PSRAM while the next strip is made
 * (written straight into PSRAM by the CPU, a picture took 17 ms on the handheld: every write
 * first fetched its cache line).
 *
 * The DMA is given its lists of rows directly, not through esp_async_memcpy, which makes and
 * frees such a list for every copy (3.4 ms of a picture). One entry is one panel row, and a row
 * that is the same as the one before is the same memory once more: only the rows that differ
 * (one per source column) are made at all. Nor are the black borders copied, but for what it
 * takes to begin and end on a whole DMA burst. */
#define DMA_STRIP_ROWS 16              /* whole panel rows a strip has room for (strips_reserve) */
#define DMA_LIST_MAX 64                /* panel rows in one list */
#define DMA_NC(p) ((dma_descriptor_align8_t *)((uintptr_t)(p) + SOC_NON_CACHEABLE_OFFSET)) /* past the cache */
static gdma_channel_handle_t s_dma_tx, s_dma_rx;
static SemaphoreHandle_t s_dma_idle;   /* taken while a list is being copied */
static dma_descriptor_align8_t *s_dma_list[NUM_STRIP_BUFS][2]; /* [strip][0 = from, 1 = to] */
static size_t s_dma_burst;
static uint32_t s_dma_x0, s_dma_w;     /* the panel columns copied */
static bool s_dma_ok;                  /* the strips and the geometry allow it (cpu_scale_dma_check) */

static bool IRAM_ATTR on_copy_done(gdma_channel_handle_t chan, gdma_event_data_t *event, void *arg)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_dma_idle, &woken);
    return woken == pdTRUE;
}

static esp_err_t dma_init(void)
{
    s_dma_idle = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(s_dma_idle, ESP_ERR_NO_MEM, TAG, "DMA semaphore");
    xSemaphoreGive(s_dma_idle);
    /* (whole cache lines of their own: they are written past the cache) */
    const size_t bytes = (DMA_LIST_MAX * sizeof(dma_descriptor_align8_t) + 127) & ~(size_t)127;
    for (int i = 0; i < NUM_STRIP_BUFS * 2; i++) {
        dma_descriptor_align8_t *d = heap_caps_aligned_calloc(128, 1, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
        ESP_RETURN_ON_FALSE(d, ESP_ERR_NO_MEM, TAG, "DMA lists");
        esp_cache_msync(d, bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
        s_dma_list[i / 2][i % 2] = d;
    }
    const gdma_channel_alloc_config_t cc = {0};
    ESP_RETURN_ON_ERROR(gdma_new_axi_channel(&cc, &s_dma_tx, &s_dma_rx), TAG, "DMA channels");
    gdma_trigger_t trig = GDMA_MAKE_TRIGGER(GDMA_TRIG_PERIPH_M2M, 0);
    uint32_t free_ids = 0;
    gdma_get_free_m2m_trig_id_mask(s_dma_tx, &free_ids);
    ESP_RETURN_ON_FALSE(free_ids, ESP_ERR_NOT_FOUND, TAG, "no free DMA trigger");
    trig.instance_id = __builtin_ctz(free_ids);
    ESP_RETURN_ON_ERROR(gdma_connect(s_dma_rx, trig), TAG, "DMA rx");
    ESP_RETURN_ON_ERROR(gdma_connect(s_dma_tx, trig), TAG, "DMA tx");
    const gdma_strategy_config_t strategy = { .owner_check = false, .auto_update_desc = false, .eof_till_data_popped = true };
    gdma_apply_strategy(s_dma_tx, &strategy);
    gdma_apply_strategy(s_dma_rx, &strategy);
    /* a panel row is one entry: it must begin on a burst in memory, whatever row it is */
    const size_t row_bytes = (size_t)s.cfg.panel_w * sizeof(uint16_t);
    s_dma_burst = 64;
    while (row_bytes % s_dma_burst) {
        s_dma_burst /= 2;
    }
    ESP_RETURN_ON_FALSE(s_dma_burst >= 16, ESP_ERR_NOT_SUPPORTED, TAG, "panel rows of %u bytes", (unsigned)row_bytes);
    const gdma_transfer_config_t tc = { .max_data_burst_size = s_dma_burst, .access_ext_mem = true };
    ESP_RETURN_ON_ERROR(gdma_config_transfer(s_dma_tx, &tc), TAG, "DMA tx bursts");
    ESP_RETURN_ON_ERROR(gdma_config_transfer(s_dma_rx, &tc), TAG, "DMA rx bursts");
    gdma_rx_event_callbacks_t cbs = { .on_recv_eof = on_copy_done };
    return gdma_register_rx_event_callbacks(s_dma_rx, &cbs, NULL);
}

static void cpu_scale_dma_check(void)
{
    const uint32_t step = s_dma_burst / sizeof(uint16_t), W = s.cfg.panel_w;
    s_dma_ok = s_dma_burst && ((uintptr_t)s.fb[0] % 128) == 0 && ((uintptr_t)s.fb[1] % 128) == 0 &&
               s_cpu_pw <= CPU_TAB_MAX && s_cpu_ph <= CPU_TAB_MAX &&
               strips_reserve((size_t)W * sizeof(uint16_t) * DMA_STRIP_ROWS);
    if (s_dma_ok) {
        s_dma_x0 = s_cpu_px0 / step * step;
        s_dma_w = (s_cpu_px0 + s_cpu_pw + step - 1) / step * step - s_dma_x0; /* (the panel's row ends on a burst too) */
        s_dma_ok = s_dma_w * sizeof(uint16_t) <= DMA_DESCRIPTOR_BUFFER_MAX_SIZE;
        /* the strips' columns outside the picture stay black: cleared once here */
        for (int i = 0; i < NUM_STRIP_BUFS; i++) {
            memset(s.strip[i], 0, s.strip_size);
        }
    }
    if (!s_dma_ok) {
        ESP_LOGW(TAG, "no DMA for this picture: burst %u, frame buffers %p %p, strips of %u bytes", (unsigned)s_dma_burst,
                 s.fb[0], s.fb[1], (unsigned)s.strip_size);
    }
    ESP_LOGI(TAG, "CPU scaling %s", s_dma_ok ? "through internal strips + DMA" : "straight into the frame buffer");
}

/* one panel row of the picture, from source column (turned) or row `s_row_off[i]` */
static inline void cpu_make_row(const fbp_frame_t *f, uint32_t i, uint16_t *d, bool turned)
{
    if (!turned) {
        cpu_scale_row(f->pixels, i, d, s_cpu_pw);
    } else if (s_run_n) {
        cpu_turned_row(f->pixels + s_row_off[i], (int)f->pitch, d);
    } else {
        /* the column once, in screen colours, then spread over the row */
        const uint16_t *lut = s.lut;
        const uint8_t *src = f->pixels + s_row_off[i];
        for (uint32_t j = 0; j < s.src_h; j++, src += f->pitch) {
            s_col565[j] = lut[*src];
        }
        for (uint32_t k = 0; k < s_cpu_pw; k++) {
            d[k] = s_col565[s_col_idx[k]];
        }
    }
}

static esp_err_t present_cpu_scale_dma(const fbp_frame_t *f, uint16_t *back, uint64_t *wait_us)
{
    const uint32_t W = s.cfg.panel_w, ph = s_cpu_ph, w = s_dma_w;
    const bool turned = (s.cfg.rotation_cw == 90 || s.cfg.rotation_cw == 270) && s.src_h <= CPU_TAB_MAX;
    const uint32_t room = s.strip_size / (w * sizeof(uint16_t));
    const uint32_t bytes = w * sizeof(uint16_t);
    uint16_t *const first = back + (size_t)s_cpu_py0 * W;
    const size_t area = (size_t)ph * W * sizeof(uint16_t);
    /* no dirty cache lines of the frame buffer may be written back over the DMA's rows later */
    esp_cache_msync(first, area, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    int64_t t0;
    int b = 0;
    for (uint32_t i = 0; i < ph; b ^= 1) {
        /* (strip b is free: the copy waited for below is the one before last) */
        uint16_t *strip = s.strip[b];
        dma_descriptor_align8_t *from = DMA_NC(s_dma_list[b][0]), *to = DMA_NC(s_dma_list[b][1]);
        uint32_t made = 0, n = 0;
        for (; i < ph && n < DMA_LIST_MAX; i++, n++) {
            if (n == 0 || s_row_off[i] != s_row_off[i - 1]) {
                if (made == room) {
                    break;
                }
                cpu_make_row(f, i, strip + (size_t)made * w + (s_cpu_px0 - s_dma_x0), turned);
                made++;
            }
            from[n] = (dma_descriptor_align8_t) {
                .dw0 = { .size = bytes, .length = bytes, .owner = DMA_DESCRIPTOR_BUFFER_OWNER_DMA },
                .buffer = strip + (size_t)(made - 1) * w,
                .next = s_dma_list[b][0] + n + 1,
            };
            to[n] = (dma_descriptor_align8_t) {
                .dw0 = { .size = bytes, .length = bytes, .owner = DMA_DESCRIPTOR_BUFFER_OWNER_DMA },
                .buffer = first + (size_t)i * W + s_dma_x0,
                .next = s_dma_list[b][1] + n + 1,
            };
        }
        from[n - 1].dw0.suc_eof = 1; /* the end */
        from[n - 1].next = NULL;
        to[n - 1].next = NULL;
        esp_cache_msync(strip, (size_t)made * bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
        if (i >= ph) {
            xSemaphoreGive(s.src_free); /* the source is no longer read */
        }
        t0 = esp_timer_get_time();
        const bool idle = xSemaphoreTake(s_dma_idle, pdMS_TO_TICKS(100)) == pdTRUE;
        *wait_us += esp_timer_get_time() - t0;
        if (!idle) {
            goto stalled;
        }
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        gdma_start(s_dma_rx, (intptr_t)s_dma_list[b][1]);
        gdma_start(s_dma_tx, (intptr_t)s_dma_list[b][0]);
    }
    t0 = esp_timer_get_time();
    if (xSemaphoreTake(s_dma_idle, pdMS_TO_TICKS(100)) != pdTRUE) {
        goto stalled;
    }
    xSemaphoreGive(s_dma_idle);
    *wait_us += esp_timer_get_time() - t0;
    /* what the CPU reads there next (the overlay) comes from memory */
    esp_cache_msync(first, area, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    return ESP_OK;

stalled:
    {
        /* both channels from the start again, and this picture by the CPU; for good if it goes on */
        static int stalls;
        stalls++;
        gdma_stop(s_dma_tx);
        gdma_stop(s_dma_rx);
        gdma_reset(s_dma_tx);
        gdma_reset(s_dma_rx);
        xSemaphoreTake(s_dma_idle, 0);
        xSemaphoreGive(s_dma_idle);
        s_dma_ok = stalls < 5;
        ESP_LOGE(TAG, "a DMA copy did not complete within 0.1 s (%d so far)%s", stalls,
                 s_dma_ok ? "" : "; CPU scaling straight into the frame buffer from now on");
    }
    return ESP_ERR_TIMEOUT;
}

static void present_cpu_scale(const fbp_frame_t *f, uint16_t *back)
{
    const uint16_t *lut = s.lut;
    const uint32_t pw = s_cpu_pw < CPU_TAB_MAX ? s_cpu_pw : CPU_TAB_MAX;
    const uint32_t ph = s_cpu_ph < CPU_TAB_MAX ? s_cpu_ph : CPU_TAB_MAX;
    for (uint32_t i = 0; i < ph; i++) {
        const uint8_t *src = f->pixels + s_row_off[i];
        uint16_t *d = back + (size_t)(s_cpu_py0 + i) * s.cfg.panel_w + s_cpu_px0;
        uint32_t k = 0;
        for (; k + 4 <= pw; k += 4) {
            d[k] = lut[src[s_col_off[k]]];
            d[k + 1] = lut[src[s_col_off[k + 1]]];
            d[k + 2] = lut[src[s_col_off[k + 2]]];
            d[k + 3] = lut[src[s_col_off[k + 3]]];
        }
        for (; k < pw; k++) {
            d[k] = lut[src[s_col_off[k]]];
        }
    }
}

static esp_err_t configure_source(uint32_t w, uint32_t h)
{
    ESP_RETURN_ON_FALSE(w > 0 && h > 0, ESP_ERR_INVALID_ARG, TAG, "empty source");
    free_source_buffers();
    s.src_w = s.src_h = 0;

    const fbp_config_t *cfg = &s.cfg;
    const uint32_t dw = s.log_w, dh = s.log_h;
    fbp_mode_t mode = cfg->mode;
    if (w == dw && h == dh) {
        /* Native resolution: nothing to scale. A rotation is done by the CPU while
         * converting - not by the PPA, whose SRM can stall for good on rotated
         * strips (seen on the handheld; cf. the DIG-734 workaround in ppa_srm.c,
         * which only considers the unrotated output). */
        mode = FBP_MODE_DIRECT_1X;
    } else if (cfg->rotation_cw != 0) {
        /* Rotated and scaled: the CPU does it all. The PPA scaling strips the
         * CPU had turned stalled for good after some seconds on the handheld
         * ("PPA transaction did not complete"), as its rotation had before. */
        mode = FBP_MODE_CPU_SCALE;
    }

    if (mode == FBP_MODE_DIRECT_1X) {
        ESP_RETURN_ON_FALSE(w <= dw && h <= dh, ESP_ERR_INVALID_ARG, TAG,
                            "%ux%u does not fit the %ux%u panel unscaled", (unsigned)w, (unsigned)h,
                            (unsigned)dw, (unsigned)dh);
        s.scale_x = s.scale_y = 1.0f;
        s.out_w = w;
        s.out_h = h;
    } else if (mode == FBP_MODE_CPU_SCALE) {
        /* any size: as large as fits, the shape kept (320x200 shown 4:3 on 720x720: 720x540) */
        const float aspect = cfg->pixel_aspect > 0 ? cfg->pixel_aspect : 1.0f;
        const float shown_h = (float)h * aspect;
        if ((float)dw * shown_h <= (float)dh * (float)w) {
            s.out_w = dw;
            s.out_h = (uint32_t)((float)dw * shown_h / (float)w + 0.5f);
        } else {
            s.out_h = dh;
            s.out_w = (uint32_t)((float)dh * (float)w / shown_h + 0.5f);
        }
        if (s.out_w > dw) s.out_w = dw;
        if (s.out_h > dh) s.out_h = dh;
        s.scale_x = (float)s.out_w / w;
        s.scale_y = (float)s.out_h / h;
    } else {
        ESP_RETURN_ON_FALSE(s.ppa, ESP_ERR_INVALID_STATE, TAG, "PPA not set up");
        /* pixel_aspect: a source pixel's height over its width as shown (320x200
         * shown 4:3: 1.2). The PPA scales in 1/16 steps on each axis. */
        const float aspect = cfg->pixel_aspect > 0 ? cfg->pixel_aspect : 1.0f;
        float scale = cfg->scale;
        if (scale <= 0) {
            /* largest 1/16 step that fits (PPA SRM scale resolution is 1/16) */
            float sx = (float)dw / w, sy = (float)dh / (h * aspect);
            /* (+ a little: 600 / (200 * 1.2f) is a hair under 2.5 in floats) */
            scale = (float)(int)((sx < sy ? sx : sy) * 16 + 0.001f) / 16.0f;
        }
        ESP_RETURN_ON_FALSE(scale >= 1.0f / 16, ESP_ERR_INVALID_ARG, TAG, "source too large to scale");
        float scale_y = scale * aspect;
        if (scale_y * h > dh) {
            scale_y = (float)dh / h;
        }
        scale_y = (float)(int)(scale_y * 16 + 0.5f) / 16.0f;
        while (scaled_len(h, scale_y) > dh) {
            scale_y -= 1.0f / 16;
        }
        s.scale_x = scale;
        s.scale_y = scale_y;
        s.out_w = scaled_len(w, scale);
        s.out_h = scaled_len(h, scale_y);
        ESP_RETURN_ON_FALSE(s.out_w <= dw && s.out_h <= dh, ESP_ERR_INVALID_ARG, TAG,
                            "scaled output larger than the panel");

        if (mode == FBP_MODE_PPA_STRIPS) {
            /* strips run along the rotated image when the panel is rotated */
            bool swap = cfg->rotation_cw == 90 || cfg->rotation_cw == 270;
            uint32_t sw = swap ? h : w;
            s.strip_rows = sw > 800 ? STRIP_ROWS_MAX / 2 : STRIP_ROWS_MAX;
            size_t sz = sw * s.strip_rows * sizeof(uint16_t);
            if (!strips_reserve(sz)) {
                /* no internal RAM for strips this wide: the whole frame through PSRAM instead */
                ESP_LOGW(TAG, "no internal RAM for %u-byte strips: full-frame scaling via PSRAM", (unsigned)sz);
                mode = FBP_MODE_PPA_SCALE;
            }
        }
        if (mode != FBP_MODE_PPA_STRIPS) {
            /* 128 = largest P4 cache line; keeps the PPA's input write-back tight. */
            s.staging = heap_caps_aligned_calloc(128, 1, w * h * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
            ESP_RETURN_ON_FALSE(s.staging, ESP_ERR_NO_MEM, TAG, "staging buffer");
        }
    }
    s.mode = mode;
    s.out_x = (dw - s.out_w) / 2;
    s.out_y = (dh - s.out_h) / 2;
    uint32_t px, pw;
    to_panel_rect(s.out_x, s.out_y, s.out_w, s.out_h, &px, &s.flip_y, &pw, &s.flip_h);
    s.src_w = w;
    s.src_h = h;
    if (mode == FBP_MODE_CPU_SCALE) {
        cpu_scale_tables();
        cpu_scale_runs();
        cpu_scale_dma_check();
    }
    clear_frame_buffers();

    static const char *names[] = {"PPA strips", "PPA full frame", "direct 1x (CPU)", "CPU scaling"};
    ESP_LOGI(TAG, "%s: %ux%u -> %ux%u at (%u,%u) on %ux%u display, rotated %u deg CW", names[mode],
             (unsigned)w, (unsigned)h, (unsigned)s.out_w, (unsigned)s.out_h, (unsigned)s.out_x,
             (unsigned)s.out_y, (unsigned)dw, (unsigned)dh, (unsigned)cfg->rotation_cw);
    return ESP_OK;
}

esp_err_t fbp_init(const fbp_config_t *cfg)
{
    ESP_RETURN_ON_FALSE(cfg && cfg->panel, ESP_ERR_INVALID_ARG, TAG, "no panel");
    ESP_RETURN_ON_FALSE(!s.task, ESP_ERR_INVALID_STATE, TAG, "already initialised");
    s.cfg = *cfg;
    s.fb_size = cfg->panel_w * cfg->panel_h * sizeof(uint16_t);
    switch (cfg->rotation_cw) {
    case 0:   s.ppa_rot = PPA_SRM_ROTATION_ANGLE_0; break;
    case 90:  s.ppa_rot = PPA_SRM_ROTATION_ANGLE_270; break; /* PPA angles are counter-clockwise */
    case 180: s.ppa_rot = PPA_SRM_ROTATION_ANGLE_180; break;
    case 270: s.ppa_rot = PPA_SRM_ROTATION_ANGLE_90; break;
    default:
        ESP_RETURN_ON_FALSE(false, ESP_ERR_INVALID_ARG, TAG, "rotation %u", (unsigned)cfg->rotation_cw);
    }
    bool swap = cfg->rotation_cw == 90 || cfg->rotation_cw == 270;
    s.log_w = swap ? cfg->panel_h : cfg->panel_w;
    s.log_h = swap ? cfg->panel_w : cfg->panel_h;

    void *fb0 = NULL, *fb1 = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_get_frame_buffer(cfg->panel, 2, &fb0, &fb1), TAG,
                        "need 2 DPI frame buffers (CONFIG_BSP_LCD_DPI_BUFFER_NUMS=2)");
    s.fb[0] = fb0;
    s.fb[1] = fb1;
    s.back = 1; /* the DPI driver scans out fb[0] after init */

    s.refresh_sem = xSemaphoreCreateBinary();
    s.src_free = xSemaphoreCreateBinary();
    s.job_ready = xSemaphoreCreateBinary();
    s.shown_sem = xSemaphoreCreateBinary();
    s_fb_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s.refresh_sem && s.src_free && s.job_ready && s.shown_sem && s_fb_lock, ESP_ERR_NO_MEM, TAG,
                        "sems");

    /* Note: replaces any callbacks registered before (e.g. by SDL's framebuffer path),
     * so SDL must not create a renderer/window surface for this window. */
    const esp_lcd_dpi_panel_event_callbacks_t cbs = { .on_refresh_done = on_refresh_done };
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_register_event_callbacks(cfg->panel, &cbs, NULL), TAG, "callbacks");

    if (cfg->mode != FBP_MODE_DIRECT_1X || cfg->rotation_cw != 0) {
        bool strips = cfg->mode != FBP_MODE_PPA_SCALE; /* direct + rotation -> strips */
        const ppa_client_config_t pc = {
            .oper_type = PPA_OPERATION_SRM,
            .max_pending_trans_num = strips ? NUM_STRIP_BUFS : 1,
        };
        ESP_RETURN_ON_ERROR(ppa_register_client(&pc, &s.ppa), TAG, "PPA client");
        if (strips) {
            for (int i = 0; i < NUM_STRIP_BUFS; i++) {
                s.strip_free[i] = xSemaphoreCreateBinary();
                ESP_RETURN_ON_FALSE(s.strip_free[i], ESP_ERR_NO_MEM, TAG, "strip sems");
                xSemaphoreGive(s.strip_free[i]);
            }
            const ppa_event_callbacks_t pcbs = { .on_trans_done = on_ppa_done };
            ESP_RETURN_ON_ERROR(ppa_client_register_event_callbacks(s.ppa, &pcbs), TAG, "PPA callbacks");
        }
    }

    if (cfg->rotation_cw != 0 && s.strip_free[0]) {
        /* a turned panel is scaled by the CPU (FBP_MODE_CPU_SCALE): its strips go to the frame
           buffer by DMA; strips of whole panel rows taken now, while internal RAM is free */
        if (dma_init() != ESP_OK) {
            ESP_LOGW(TAG, "no DMA for copies: CPU scaling will write the frame buffer itself");
            s_dma_burst = 0;
        } else if (!strips_reserve((size_t)cfg->panel_w * sizeof(uint16_t) * DMA_STRIP_ROWS)) {
            ESP_LOGW(TAG, "could not reserve strip buffers for DMA copies");
        }
    }
    if (s.ppa && cfg->mode == FBP_MODE_PPA_STRIPS && cfg->strip_reserve_w) {
        /* taken now, while internal RAM is still free */
        if (!strips_reserve((size_t)cfg->strip_reserve_w * STRIP_ROWS_MAX * sizeof(uint16_t))) {
            ESP_LOGW(TAG, "could not reserve strip buffers for %u-pixel strips", (unsigned)cfg->strip_reserve_w);
        }
    }
    if (cfg->src_w && cfg->src_h) {
        ESP_RETURN_ON_ERROR(configure_source(cfg->src_w, cfg->src_h), TAG, "source");
    } else {
        /* what is on the panel stays (a boot screen) until the first source is set */
        for (int i = 0; i < 2; i++) {
            s_ov_buf[i].on = false;
            s_ov_buf[i].gen = (uint32_t)-1;
        }
    }

    xSemaphoreGive(s.src_free);
    BaseType_t ok = xTaskCreatePinnedToCore(presenter_task, "fbp", 4096, NULL, cfg->priority, &s.task,
                                            cfg->core < 0 ? tskNO_AFFINITY : cfg->core);
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, TAG, "presenter task");
    ESP_LOGI(TAG, "presenter on core %d, frame buffers %p/%p", cfg->core, s.fb[0], s.fb[1]);
    return ESP_OK;
}

esp_err_t fbp_set_source(uint32_t w, uint32_t h)
{
    return fbp_set_source_aspect(w, h, s.cfg.pixel_aspect);
}

esp_err_t fbp_set_source_aspect(uint32_t w, uint32_t h, float pixel_aspect)
{
    ESP_RETURN_ON_FALSE(s.task, ESP_ERR_INVALID_STATE, TAG, "not initialised");
    if (w == s.src_w && h == s.src_h && pixel_aspect == s.cfg.pixel_aspect) {
        return ESP_OK;
    }
    /* Holding src_free blocks new submissions; then wait for the job in flight. */
    xSemaphoreTake(s.src_free, portMAX_DELAY);
    while (s.jobs_done != s.jobs_submitted) {
        vTaskDelay(1);
    }
    xSemaphoreTake(s_fb_lock, portMAX_DELAY);
    s.cfg.pixel_aspect = pixel_aspect;
    esp_err_t err = configure_source(w, h);
    xSemaphoreGive(s_fb_lock);
    xSemaphoreGive(s.src_free);
    return err;
}

static inline uint16_t rgb565(const uint8_t *rgb)
{
    return (uint16_t)(((rgb[0] & 0xF8) << 8) | ((rgb[1] & 0xFC) << 3) | (rgb[2] >> 3));
}

/* Convert rows [y0, y0+rows) of the frame to dst (dst_pitch in pixels).
 * 4 pixels per step when source and destination are word aligned. */
static void convert_rows(const fbp_frame_t *f, uint32_t y0, uint32_t rows, uint16_t *dst, uint32_t dst_pitch)
{
    const uint16_t *lut = s.lut;
    for (uint32_t y = 0; y < rows; y++) {
        const uint8_t *src = f->pixels + (size_t)(y0 + y) * f->pitch;
        uint16_t *d = dst + (size_t)y * dst_pitch;
        uint32_t x = 0;
        if ((((uintptr_t)src | (uintptr_t)d) & 3) == 0) {
            const uint32_t *s4 = (const uint32_t *)src;
            uint32_t *d2 = (uint32_t *)d;
            for (; x + 4 <= f->width; x += 4) {
                uint32_t p = *s4++;
                d2[0] = lut[p & 0xFF] | ((uint32_t)lut[(p >> 8) & 0xFF] << 16);
                d2[1] = lut[(p >> 16) & 0xFF] | ((uint32_t)lut[p >> 24] << 16);
                d2 += 2;
            }
        }
        for (; x < f->width; x++) {
            d[x] = lut[src[x]];
        }
    }
}

/* Scale (and rotate) in_h source rows into the back buffer at logical row out_y. */
/* Convert the whole frame into the back buffer, rotated by the CPU. A logical
 * pixel (out_x + x, out_y + y) lands at dst index c + x * sx + y * sy. Works
 * in 64x64 tiles so the strided side (source columns or destination rows)
 * stays in the cache; the inner loop runs along the destination's contiguous
 * direction. */
#define ROT_TILE 64
/* fb: destination with row pitch pw (pixels), holding the rotated image of a
 * logical W x H area; the frame goes to logical (ox, oy). */
static void convert_rotated(const fbp_frame_t *f, uint16_t *fb, int32_t pw, int32_t W, int32_t H, int32_t ox,
                            int32_t oy)
{
    int32_t c, sx, sy;
    switch (s.cfg.rotation_cw) {
    case 90:  /* (lx, ly) -> (H - 1 - ly, lx) */
        c = (H - 1 - oy) + ox * pw; sx = pw; sy = -1;
        break;
    case 180: /* -> (W - 1 - lx, H - 1 - ly) */
        c = (W - 1 - ox) + (H - 1 - oy) * pw; sx = -1; sy = -pw;
        break;
    case 270: /* -> (ly, W - 1 - lx) */
        c = oy + (W - 1 - ox) * pw; sx = -pw; sy = 1;
        break;
    default:
        c = ox + oy * pw; sx = 1; sy = pw;
        break;
    }
    const uint16_t *lut = s.lut;
    const uint32_t fw = f->width, fh = f->height;
    for (uint32_t ty = 0; ty < fh; ty += ROT_TILE) {
        uint32_t th = fh - ty < ROT_TILE ? fh - ty : ROT_TILE;
        for (uint32_t tx = 0; tx < fw; tx += ROT_TILE) {
            uint32_t tw = fw - tx < ROT_TILE ? fw - tx : ROT_TILE;
            if (sy == 1 || sy == -1) {
                /* destination rows follow source columns: walk y innermost */
                for (uint32_t x = tx; x < tx + tw; x++) {
                    const uint8_t *src = f->pixels + (size_t)ty * f->pitch + x;
                    uint16_t *d = fb + c + (int32_t)x * sx + (int32_t)ty * sy;
                    for (uint32_t y = 0; y < th; y++) {
                        *d = lut[*src];
                        src += f->pitch;
                        d += sy;
                    }
                }
            } else {
                for (uint32_t y = ty; y < ty + th; y++) {
                    const uint8_t *src = f->pixels + (size_t)y * f->pitch + tx;
                    uint16_t *d = fb + c + (int32_t)tx * sx + (int32_t)y * sy;
                    for (uint32_t x = 0; x < tw; x++) {
                        *d = lut[src[x]];
                        d += sx;
                    }
                }
            }
        }
    }
}

/* Wait for a PPA strip transaction; never silently forever. */
static void wait_strip(int b)
{
    while (xSemaphoreTake(s.strip_free[b], pdMS_TO_TICKS(1000)) != pdTRUE) {
        ESP_LOGE(TAG, "PPA transaction did not complete within 1 s (strip buffer %d)", b);
    }
}

static esp_err_t ppa_scale(const void *in, uint32_t in_h, uint16_t *back, uint32_t out_y,
                           ppa_trans_mode_t mode, void *user_data)
{
    uint32_t px, py, pw, ph;
    to_panel_rect(s.out_x, out_y, s.out_w, scaled_len(in_h, s.scale_y), &px, &py, &pw, &ph);
    const ppa_srm_oper_config_t op = {
        .in = {
            .buffer = in,
            .pic_w = s.src_w, .pic_h = in_h,
            .block_w = s.src_w, .block_h = in_h,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .out = {
            .buffer = back,
            .buffer_size = s.fb_size,
            .pic_w = s.cfg.panel_w, .pic_h = s.cfg.panel_h,
            .block_offset_x = px, .block_offset_y = py,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .rotation_angle = s.ppa_rot,
        .scale_x = s.scale_x,
        .scale_y = s.scale_y,
        .mode = mode,
        .user_data = user_data,
    };
    return ppa_do_scale_rotate_mirror(s.ppa, &op);
}

/* Scale the staging buffer, already rotated by the CPU, into the back buffer:
 * no PPA rotation. */
static esp_err_t ppa_scale_prerotated(uint16_t *back)
{
    bool swap = s.cfg.rotation_cw == 90 || s.cfg.rotation_cw == 270;
    uint32_t rw = swap ? s.src_h : s.src_w, rh = swap ? s.src_w : s.src_h;
    uint32_t px, py, pw, ph;
    to_panel_rect(s.out_x, s.out_y, s.out_w, s.out_h, &px, &py, &pw, &ph);
    const ppa_srm_oper_config_t op = {
        .in = {
            .buffer = s.staging,
            .pic_w = rw, .pic_h = rh,
            .block_w = rw, .block_h = rh,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .out = {
            .buffer = back,
            .buffer_size = s.fb_size,
            .pic_w = s.cfg.panel_w, .pic_h = s.cfg.panel_h,
            .block_offset_x = px, .block_offset_y = py,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_0,
        .scale_x = rot_scale_x(),
        .scale_y = rot_scale_y(),
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    return ppa_do_scale_rotate_mirror(s.ppa, &op);
}

/* Rows [r0, r0 + n) of the frame rotated by rotation_cw (rotated size rw x rh),
 * palette-converted into dst (pitch rw). Reads the source along its rows (the
 * cache-friendly direction); the strided writes go to internal RAM. */
static void fill_rotated_strip(const fbp_frame_t *f, uint32_t r0, uint32_t n, uint16_t *dst, uint32_t rw)
{
    const uint16_t *lut = s.lut;
    const uint32_t W = f->width, H = f->height;
    switch (s.cfg.rotation_cw) {
    case 90: /* rotated (rx, ry) = source (ry, H - 1 - rx) */
        for (uint32_t rx = 0; rx < rw; rx++) {
            const uint8_t *src = f->pixels + (size_t)(H - 1 - rx) * f->pitch + r0;
            uint16_t *d = dst + rx;
            for (uint32_t k = 0; k < n; k++) {
                d[k * rw] = lut[src[k]];
            }
        }
        break;
    case 270: /* rotated (rx, ry) = source (W - 1 - ry, rx) */
        for (uint32_t rx = 0; rx < rw; rx++) {
            const uint8_t *src = f->pixels + (size_t)rx * f->pitch + (W - 1 - r0);
            uint16_t *d = dst + rx;
            for (uint32_t k = 0; k < n; k++) {
                d[k * rw] = lut[*(src - k)];
            }
        }
        break;
    default: /* 180: rotated (rx, ry) = source (W - 1 - rx, H - 1 - ry) */
        for (uint32_t k = 0; k < n; k++) {
            const uint8_t *src = f->pixels + (size_t)(H - 1 - (r0 + k)) * f->pitch + (W - 1);
            uint16_t *d = dst + k * rw;
            for (uint32_t rx = 0; rx < rw; rx++) {
                d[rx] = lut[*(src - rx)];
            }
        }
        break;
    }
}

/* Scale (no rotation) a strip of in_w x in_h pixels to panel position (px, py). */
static esp_err_t ppa_scale_strip_at(const void *in, uint32_t in_w, uint32_t in_h, uint16_t *back, uint32_t px,
                                    uint32_t py, void *user_data)
{
    const ppa_srm_oper_config_t op = {
        .in = {
            .buffer = in,
            .pic_w = in_w, .pic_h = in_h,
            .block_w = in_w, .block_h = in_h,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .out = {
            .buffer = back,
            .buffer_size = s.fb_size,
            .pic_w = s.cfg.panel_w, .pic_h = s.cfg.panel_h,
            .block_offset_x = px, .block_offset_y = py,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_0,
        .scale_x = rot_scale_x(),
        .scale_y = rot_scale_y(),
        .mode = PPA_TRANS_MODE_NON_BLOCKING,
        .user_data = user_data,
    };
    return ppa_do_scale_rotate_mirror(s.ppa, &op);
}

/* Strip pipeline: CPU converts strip n+1 while the PPA scales strip n. */
static esp_err_t present_strips(const fbp_frame_t *f, uint16_t *back, uint64_t *cpu_us, uint64_t *ppa_wait_us)
{
    const bool rotated = s.cfg.rotation_cw != 0;
    const bool swap = s.cfg.rotation_cw == 90 || s.cfg.rotation_cw == 270;
    /* Rotated: strips run along the rotated image, placed in panel coordinates. */
    const uint32_t rw = swap ? f->height : f->width, rh = swap ? f->width : f->height;
    uint32_t px = 0, py = 0, pw, ph;
    if (rotated) {
        to_panel_rect(s.out_x, s.out_y, s.out_w, s.out_h, &px, &py, &pw, &ph);
    }
    uint32_t out_y = s.out_y;
    int b = 0;
    for (uint32_t y = 0; y < rh; y += s.strip_rows, b ^= 1) {
        uint32_t rows = rh - y < s.strip_rows ? rh - y : s.strip_rows;

        int64_t t0 = esp_timer_get_time();
        wait_strip(b);
        int64_t t1 = esp_timer_get_time();
        if (rotated) {
            fill_rotated_strip(f, y, rows, s.strip[b], rw);
        } else {
            convert_rows(f, y, rows, s.strip[b], f->width);
        }
        *cpu_us += esp_timer_get_time() - t1;
        *ppa_wait_us += t1 - t0;

        if (y + rows >= rh) {
            xSemaphoreGive(s.src_free); /* last strip converted: source no longer needed */
        }
        if (rotated) {
            ESP_RETURN_ON_ERROR(ppa_scale_strip_at(s.strip[b], rw, rows, back, px, py, (void *)(uintptr_t)b),
                                TAG, "PPA SRM strip");
            py += scaled_len(rows, rot_scale_y());
        } else {
            ESP_RETURN_ON_ERROR(ppa_scale(s.strip[b], rows, back, out_y, PPA_TRANS_MODE_NON_BLOCKING,
                                          (void *)(uintptr_t)b), TAG, "PPA SRM strip");
            out_y += scaled_len(rows, s.scale_y);
        }
    }
    /* Wait until every strip is in the frame buffer, then release the buffers again. */
    int64_t t0 = esp_timer_get_time();
    for (int i = 0; i < NUM_STRIP_BUFS; i++) {
        wait_strip(i);
    }
    for (int i = 0; i < NUM_STRIP_BUFS; i++) {
        xSemaphoreGive(s.strip_free[i]);
    }
    *ppa_wait_us += esp_timer_get_time() - t0;
    return ESP_OK;
}

/* Presenter side: put s.job on screen. Gives s.src_free as soon as the source
 * pixels have been read (before scaling/flipping finishes). */
static esp_err_t present_one(void)
{
    /* Local copy: once src_free is given, fbp_submit() may overwrite s.job.
     * (The palette snapshot is only read below, before src_free is given.) */
    const fbp_frame_t job = s.job;
    const fbp_frame_t *f = &job;
    int64_t t0 = esp_timer_get_time();

    /* The back buffer is free: every flip is confirmed before the next job starts. */
    int64_t t1 = t0;

    for (int i = 0; i < 256; i++) {
        s.lut[i] = rgb565(f->palette_rgb + i * 3);
    }

    uint16_t *back = s.fb[s.back];
    ov_restore(s.back); /* the new frame may not cover all of it */
    uint64_t cpu_us = 0, ppa_us = 0;
    esp_err_t err = ESP_OK;
    switch (s.mode) {
    case FBP_MODE_PPA_STRIPS:
        err = present_strips(f, back, &cpu_us, &ppa_us);
        break;
    case FBP_MODE_PPA_SCALE: {
        if (s.cfg.rotation_cw != 0) {
            bool swap = s.cfg.rotation_cw == 90 || s.cfg.rotation_cw == 270;
            convert_rotated(f, s.staging, swap ? (int32_t)s.src_h : (int32_t)s.src_w, (int32_t)s.src_w,
                            (int32_t)s.src_h, 0, 0);
        } else {
            convert_rows(f, 0, f->height, s.staging, s.src_w);
        }
        xSemaphoreGive(s.src_free);
        int64_t t2 = esp_timer_get_time();
        cpu_us = t2 - t1;
        err = s.cfg.rotation_cw != 0 ? ppa_scale_prerotated(back)
                                     : ppa_scale(s.staging, f->height, back, s.out_y, PPA_TRANS_MODE_BLOCKING, NULL);
        ppa_us = esp_timer_get_time() - t2;
        break;
    }
    case FBP_MODE_CPU_SCALE:
        if (s_dma_ok && present_cpu_scale_dma(f, back, &ppa_us) == ESP_OK) {
            cpu_us = esp_timer_get_time() - t1 - ppa_us; /* ("scaler": waiting for the DMA) */
            break;
        }
        present_cpu_scale(f, back);
        xSemaphoreGive(s.src_free);
        cpu_us = esp_timer_get_time() - t1;
        break;
    case FBP_MODE_DIRECT_1X:
        if (s.cfg.rotation_cw != 0) {
            convert_rotated(f, back, (int32_t)s.cfg.panel_w, (int32_t)s.log_w, (int32_t)s.log_h,
                            (int32_t)s.out_x, (int32_t)s.out_y);
        } else {
            convert_rows(f, 0, f->height, back + s.out_y * s.cfg.panel_w + s.out_x, s.cfg.panel_w);
        }
        xSemaphoreGive(s.src_free);
        cpu_us = esp_timer_get_time() - t1;
        break;
    }
    if (err != ESP_OK) {
        /* make sure the game is never left waiting for the source */
        xSemaphoreGive(s.src_free);
        return err;
    }
    int64_t t3 = esp_timer_get_time();

    overlay_t ov = overlay_snapshot();
    ov_draw(s.back, &ov);

    /* Drop a refresh event that may be left over, then flip. draw_bitmap() with a
     * pointer inside a frame buffer only writes back the cache and selects that
     * buffer for the next DMA restart - no copy. */
    xSemaphoreTake(s.refresh_sem, 0);
    ESP_RETURN_ON_ERROR(esp_lcd_panel_draw_bitmap(s.cfg.panel, 0, s.flip_y, s.cfg.panel_w,
                                                  s.flip_y + s.flip_h, back + s.flip_y * s.cfg.panel_w),
                        TAG, "flip");
    s.back ^= 1;
    int64_t t4 = esp_timer_get_time();

    /* Wait until the panel scans out the new buffer: the old front buffer is then
     * free for the next job, and the frame counts as shown (vsync for the game). */
    if (xSemaphoreTake(s.refresh_sem, pdMS_TO_TICKS(100)) != pdTRUE) {
        ESP_LOGW(TAG, "no refresh event within 100 ms");
    }
    int64_t t5 = esp_timer_get_time();

    portENTER_CRITICAL(&s.stats_lock);
    s.stats.frames++;
    s.stats.vsync_us += t5 - t4;
    s.stats.convert_us += cpu_us;
    s.stats.scale_us += ppa_us;
    s.stats.flip_us += t4 - t3;
    s.stats.busy_us += t5 - t0;
    portEXIT_CRITICAL(&s.stats_lock);
    return ESP_OK;
}

static void presenter_task(void *arg)
{
    for (;;) {
        if (xSemaphoreTake(s.job_ready, pdMS_TO_TICKS(50)) != pdTRUE) {
            /* No frame coming in: bring the overlay on screen up to date by
             * patching the buffer being scanned out. */
            overlay_t ov = overlay_snapshot();
            if (xSemaphoreTake(s_fb_lock, 0) == pdTRUE) { /* skip while the source is reconfigured */
                int front = s.back ^ 1;
                if (s.src_w && ov.gen != s_ov_buf[front].gen) {
                    ov_restore(front);
                    ov_draw(front, &ov);
                }
                xSemaphoreGive(s_fb_lock);
            }
            continue;
        }
        uint32_t seq = s.job_seq; /* stable until present_one releases the source */
        esp_err_t err = present_one();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "present failed: %s", esp_err_to_name(err));
        }
        s.jobs_done++;
        s.frames_shown = seq; /* also on error, so nobody waits forever */
        xSemaphoreGive(s.shown_sem);
    }
}

esp_err_t fbp_submit(const fbp_frame_t *f, uint32_t *seq_out)
{
    ESP_RETURN_ON_FALSE(f && f->pixels && f->palette_rgb && f->pitch >= f->width,
                        ESP_ERR_INVALID_ARG, TAG, "invalid frame");
    /* Previous source must be released before the job slot is reused. */
    xSemaphoreTake(s.src_free, portMAX_DELAY);
    if (f->width != s.src_w || f->height != s.src_h) {
        xSemaphoreGive(s.src_free);
        ESP_RETURN_ON_FALSE(false, ESP_ERR_INVALID_ARG, TAG, "frame %ux%u, source configured %ux%u",
                            (unsigned)f->width, (unsigned)f->height, (unsigned)s.src_w, (unsigned)s.src_h);
    }
    s.job = *f;
    memcpy(s.job_palette, f->palette_rgb, sizeof(s.job_palette));
    s.job.palette_rgb = s.job_palette;
    s.jobs_submitted++;
    s.job_seq = s.jobs_submitted;
    if (seq_out) {
        *seq_out = s.job_seq;
    }
    xSemaphoreGive(s.job_ready);
    return ESP_OK;
}

void fbp_wait_shown(uint32_t seq)
{
    if (!s.task) {
        return;
    }
    while ((int32_t)(s.frames_shown - seq) < 0) {
        xSemaphoreTake(s.shown_sem, pdMS_TO_TICKS(50));
    }
}

void fbp_wait_source_released(void)
{
    if (!s.task) {
        return;
    }
    xSemaphoreTake(s.src_free, portMAX_DELAY);
    xSemaphoreGive(s.src_free);
}

void fbp_take_stats(fbp_stats_t *out)
{
    portENTER_CRITICAL(&s.stats_lock);
    *out = s.stats;
    memset(&s.stats, 0, sizeof(s.stats));
    portEXIT_CRITICAL(&s.stats_lock);
}

void fbp_get_output_rect(uint32_t *x, uint32_t *y, uint32_t *w, uint32_t *h)
{
    *x = s.out_x;
    *y = s.out_y;
    *w = s.out_w;
    *h = s.out_h;
}

void fbp_get_source_size(uint32_t *w, uint32_t *h)
{
    *w = s.src_w;
    *h = s.src_h;
}

void fbp_get_display_size(uint32_t *w, uint32_t *h)
{
    *w = s.log_w;
    *h = s.log_h;
}

void fbp_get_counters(uint32_t *submitted, uint32_t *done, uint32_t *shown)
{
    *submitted = s.jobs_submitted;
    *done = s.jobs_done;
    *shown = s.frames_shown;
}

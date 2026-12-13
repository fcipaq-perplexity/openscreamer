/*
 * The SDL2 stand-in for the ESP32-P4 (see include/SDL.h).
 */
#include "SDL.h"
#include "sdl_esp.h"

#include <ctype.h>
#include <strings.h>
#include "board.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG = "sdl";

static sdl_esp_config_t s_cfg;
static Uint32 s_inited;

/* ===================================================================== */
/* basics                                                                 */

int SDL_Init(Uint32 flags)
{
    s_inited |= flags;
    return 0;
}

int SDL_InitSubSystem(Uint32 flags)
{
    s_inited |= flags;
    return 0;
}

Uint32 SDL_WasInit(Uint32 flags)
{
    return flags ? (s_inited & flags) : s_inited;
}

void SDL_Quit(void) {}

static const char *s_error = "";

const char *SDL_GetError(void)
{
    return s_error;
}

SDL_bool SDL_SetHint(const char *name, const char *value)
{
    (void)name;
    (void)value;
    return SDL_FALSE;
}

void *SDL_malloc(size_t size)
{
    return malloc(size);
}

void *SDL_calloc(size_t n, size_t size)
{
    return calloc(n, size);
}

void SDL_free(void *p)
{
    free(p);
}

/* ===================================================================== */
/* time                                                                   */

Uint32 SDL_GetTicks(void)
{
    return (Uint32)(esp_timer_get_time() / 1000);
}

Uint64 SDL_GetTicks64(void)
{
    return (Uint64)(esp_timer_get_time() / 1000);
}

Uint64 SDL_GetPerformanceCounter(void)
{
    return (Uint64)esp_timer_get_time();
}

Uint64 SDL_GetPerformanceFrequency(void)
{
    return 1000000u;
}

void SDL_Delay(Uint32 ms)
{
    TickType_t t = pdMS_TO_TICKS(ms);
    if (t == 0) {
        t = 1; /* (SDL_Delay(0) still gives the others a turn) */
    }
    vTaskDelay(t);
}

/* ===================================================================== */
/* threads and semaphores                                                 */

struct SDL_Thread {
    SDL_ThreadFunction fn;
    void *data;
    TaskHandle_t task;
    SemaphoreHandle_t done;
    int status;
};

static void thread_main(void *arg)
{
    SDL_Thread *t = arg;
    t->status = t->fn(t->data);
    xSemaphoreGive(t->done);
    vTaskDelete(NULL);
}

SDL_Thread *SDL_CreateThread(SDL_ThreadFunction fn, const char *name, void *data)
{
    SDL_Thread *t = heap_caps_calloc(1, sizeof *t, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!t) {
        return NULL;
    }
    t->fn = fn;
    t->data = data;
    t->done = xSemaphoreCreateBinary();
    /* below the presenter (6) and USB / buttons / console (5); the same as the sound (4): the two
       take turns rather than one starving the other */
    if (!t->done || xTaskCreatePinnedToCore(thread_main, name ? name : "sdl_thread", 16384, t, 4, &t->task,
                                            s_cfg.thread_core) != pdPASS) {
        if (t->done) {
            vSemaphoreDelete(t->done);
        }
        heap_caps_free(t);
        s_error = "no thread";
        return NULL;
    }
    return t;
}

void SDL_WaitThread(SDL_Thread *t, int *status)
{
    if (!t) {
        return;
    }
    xSemaphoreTake(t->done, portMAX_DELAY);
    if (status) {
        *status = t->status;
    }
    vSemaphoreDelete(t->done);
    heap_caps_free(t);
}

void SDL_DetachThread(SDL_Thread *t)
{
    (void)t; /* (the record stays: the threads the port starts live as long as the program) */
}

#define FAST_BLOCKS 2
static void *s_fast[FAST_BLOCKS];
static size_t s_fast_size[FAST_BLOCKS];

void sdl_esp_reserve(void)
{
    /* the port's 320x200 picture (8 bits a pixel), and whose each pixel is (16 bits) */
    static const size_t want[FAST_BLOCKS] = {320 * 200, 320 * 200 * 2};
    for (int i = FAST_BLOCKS - 1; i >= 0; i--) { /* the biggest first */
        const size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        const size_t all = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        s_fast[i] = heap_caps_aligned_alloc(128, want[i], MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        s_fast_size[i] = s_fast[i] ? want[i] : 0;
        ESP_LOGI(TAG, "fast block %d: %u bytes %s (internal RAM was %u KB, largest block %u KB)", i, (unsigned)want[i],
                 s_fast[i] ? "set aside" : "NOT to be had", (unsigned)(all / 1024), (unsigned)(largest / 1024));
    }
}

void *SDL_ESP_FastBlock(int id, size_t n)
{
    return id >= 0 && id < FAST_BLOCKS && n <= s_fast_size[id] ? s_fast[id] : NULL;
}

void SDL_ESP_HoldCore(void)
{
    vTaskSuspendAll(); /* (this core's scheduler only; interrupts go on) */
}

void SDL_ESP_ReleaseCore(void)
{
    xTaskResumeAll();
}

struct SDL_semaphore {
    SemaphoreHandle_t h;
};

SDL_sem *SDL_CreateSemaphore(Uint32 initial_value)
{
    SDL_sem *s = heap_caps_calloc(1, sizeof *s, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!s) {
        return NULL;
    }
    s->h = xSemaphoreCreateCounting(0x7fff, initial_value);
    if (!s->h) {
        heap_caps_free(s);
        return NULL;
    }
    return s;
}

void SDL_DestroySemaphore(SDL_sem *s)
{
    if (s) {
        vSemaphoreDelete(s->h);
        heap_caps_free(s);
    }
}

int SDL_SemWait(SDL_sem *s)
{
    return xSemaphoreTake(s->h, portMAX_DELAY) == pdTRUE ? 0 : -1;
}

int SDL_SemTryWait(SDL_sem *s)
{
    return xSemaphoreTake(s->h, 0) == pdTRUE ? 0 : 1;
}

int SDL_SemPost(SDL_sem *s)
{
    return xSemaphoreGive(s->h) == pdTRUE ? 0 : -1;
}

/* ===================================================================== */
/* keyboard                                                               */

static Uint8 s_keys[SDL_NUM_SCANCODES];

const Uint8 *SDL_GetKeyboardState(int *numkeys)
{
    if (numkeys) {
        *numkeys = SDL_NUM_SCANCODES;
    }
    return s_keys;
}

SDL_Keymod SDL_GetModState(void)
{
    int m = 0;
    if (s_keys[SDL_SCANCODE_LSHIFT]) m |= KMOD_LSHIFT;
    if (s_keys[SDL_SCANCODE_RSHIFT]) m |= KMOD_RSHIFT;
    if (s_keys[SDL_SCANCODE_LCTRL]) m |= KMOD_LCTRL;
    if (s_keys[SDL_SCANCODE_RCTRL]) m |= KMOD_RCTRL;
    if (s_keys[SDL_SCANCODE_LALT]) m |= KMOD_LALT;
    if (s_keys[SDL_SCANCODE_RALT]) m |= KMOD_RALT;
    if (s_keys[SDL_SCANCODE_LGUI]) m |= KMOD_LGUI;
    if (s_keys[SDL_SCANCODE_RGUI]) m |= KMOD_RGUI;
    return (SDL_Keymod)m;
}

SDL_Keycode SDL_GetKeyFromScancode(SDL_Scancode sc)
{
    static const char punct[] = "\r\x1b\b\t -=[]\\#;'`,./"; /* RETURN .. SLASH (40 .. 56) */
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) {
        return 'a' + (sc - SDL_SCANCODE_A);
    }
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9) {
        return '1' + (sc - SDL_SCANCODE_1);
    }
    if (sc == SDL_SCANCODE_0) {
        return '0';
    }
    if (sc >= SDL_SCANCODE_RETURN && sc <= SDL_SCANCODE_SLASH) {
        return (unsigned char)punct[sc - SDL_SCANCODE_RETURN];
    }
    if (sc == SDL_SCANCODE_DELETE) {
        return SDLK_DELETE;
    }
    if (sc <= SDL_SCANCODE_UNKNOWN || sc >= SDL_NUM_SCANCODES) {
        return SDLK_UNKNOWN;
    }
    return SDL_SCANCODE_TO_KEYCODE(sc);
}

SDL_Scancode SDL_GetScancodeFromKey(SDL_Keycode key)
{
    if (key & SDLK_SCANCODE_MASK) {
        return (SDL_Scancode)(key & ~SDLK_SCANCODE_MASK);
    }
    for (int sc = SDL_SCANCODE_A; sc <= SDL_SCANCODE_RGUI; sc++) {
        if (SDL_GetKeyFromScancode((SDL_Scancode)sc) == key) {
            return (SDL_Scancode)sc;
        }
    }
    return SDL_SCANCODE_UNKNOWN;
}

/* SDL2's names for the keys */
static const struct {
    SDL_Scancode sc;
    const char *name;
} s_names[] = {
    {SDL_SCANCODE_RETURN, "Return"}, {SDL_SCANCODE_ESCAPE, "Escape"}, {SDL_SCANCODE_BACKSPACE, "Backspace"},
    {SDL_SCANCODE_TAB, "Tab"}, {SDL_SCANCODE_SPACE, "Space"}, {SDL_SCANCODE_MINUS, "-"},
    {SDL_SCANCODE_EQUALS, "="}, {SDL_SCANCODE_LEFTBRACKET, "["}, {SDL_SCANCODE_RIGHTBRACKET, "]"},
    {SDL_SCANCODE_BACKSLASH, "\\"}, {SDL_SCANCODE_NONUSHASH, "#"}, {SDL_SCANCODE_SEMICOLON, ";"},
    {SDL_SCANCODE_APOSTROPHE, "'"}, {SDL_SCANCODE_GRAVE, "`"}, {SDL_SCANCODE_COMMA, ","},
    {SDL_SCANCODE_PERIOD, "."}, {SDL_SCANCODE_SLASH, "/"}, {SDL_SCANCODE_CAPSLOCK, "CapsLock"},
    {SDL_SCANCODE_F1, "F1"}, {SDL_SCANCODE_F2, "F2"}, {SDL_SCANCODE_F3, "F3"}, {SDL_SCANCODE_F4, "F4"},
    {SDL_SCANCODE_F5, "F5"}, {SDL_SCANCODE_F6, "F6"}, {SDL_SCANCODE_F7, "F7"}, {SDL_SCANCODE_F8, "F8"},
    {SDL_SCANCODE_F9, "F9"}, {SDL_SCANCODE_F10, "F10"}, {SDL_SCANCODE_F11, "F11"}, {SDL_SCANCODE_F12, "F12"},
    {SDL_SCANCODE_PRINTSCREEN, "PrintScreen"}, {SDL_SCANCODE_SCROLLLOCK, "ScrollLock"},
    {SDL_SCANCODE_PAUSE, "Pause"}, {SDL_SCANCODE_INSERT, "Insert"}, {SDL_SCANCODE_HOME, "Home"},
    {SDL_SCANCODE_PAGEUP, "PageUp"}, {SDL_SCANCODE_DELETE, "Delete"}, {SDL_SCANCODE_END, "End"},
    {SDL_SCANCODE_PAGEDOWN, "PageDown"}, {SDL_SCANCODE_RIGHT, "Right"}, {SDL_SCANCODE_LEFT, "Left"},
    {SDL_SCANCODE_DOWN, "Down"}, {SDL_SCANCODE_UP, "Up"}, {SDL_SCANCODE_NUMLOCKCLEAR, "Numlock"},
    {SDL_SCANCODE_KP_DIVIDE, "Keypad /"}, {SDL_SCANCODE_KP_MULTIPLY, "Keypad *"},
    {SDL_SCANCODE_KP_MINUS, "Keypad -"}, {SDL_SCANCODE_KP_PLUS, "Keypad +"},
    {SDL_SCANCODE_KP_ENTER, "Keypad Enter"}, {SDL_SCANCODE_KP_1, "Keypad 1"}, {SDL_SCANCODE_KP_2, "Keypad 2"},
    {SDL_SCANCODE_KP_3, "Keypad 3"}, {SDL_SCANCODE_KP_4, "Keypad 4"}, {SDL_SCANCODE_KP_5, "Keypad 5"},
    {SDL_SCANCODE_KP_6, "Keypad 6"}, {SDL_SCANCODE_KP_7, "Keypad 7"}, {SDL_SCANCODE_KP_8, "Keypad 8"},
    {SDL_SCANCODE_KP_9, "Keypad 9"}, {SDL_SCANCODE_KP_0, "Keypad 0"}, {SDL_SCANCODE_KP_PERIOD, "Keypad ."},
    {SDL_SCANCODE_LCTRL, "Left Ctrl"}, {SDL_SCANCODE_LSHIFT, "Left Shift"}, {SDL_SCANCODE_LALT, "Left Alt"},
    {SDL_SCANCODE_LGUI, "Left GUI"}, {SDL_SCANCODE_RCTRL, "Right Ctrl"}, {SDL_SCANCODE_RSHIFT, "Right Shift"},
    {SDL_SCANCODE_RALT, "Right Alt"}, {SDL_SCANCODE_RGUI, "Right GUI"},
};

const char *SDL_GetScancodeName(SDL_Scancode sc)
{
    static char one[2][2];
    static int turn;
    if ((sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) || (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_0)) {
        char *b = one[turn ^= 1];
        b[0] = (char)toupper((int)SDL_GetKeyFromScancode(sc));
        b[1] = 0;
        return b;
    }
    for (size_t i = 0; i < sizeof s_names / sizeof s_names[0]; i++) {
        if (s_names[i].sc == sc) {
            return s_names[i].name;
        }
    }
    return "";
}

SDL_Scancode SDL_GetScancodeFromName(const char *name)
{
    if (!name || !name[0]) {
        return SDL_SCANCODE_UNKNOWN;
    }
    for (int sc = SDL_SCANCODE_A; sc <= SDL_SCANCODE_RGUI; sc++) {
        const char *n = SDL_GetScancodeName((SDL_Scancode)sc);
        if (n[0] && !strcasecmp(n, name)) {
            return (SDL_Scancode)sc;
        }
    }
    return SDL_SCANCODE_UNKNOWN;
}

const char *SDL_GetKeyName(SDL_Keycode key)
{
    return SDL_GetScancodeName(SDL_GetScancodeFromKey(key));
}

int SDL_SetRelativeMouseMode(SDL_bool enabled)
{
    (void)enabled;
    return -1;
}

int SDL_ShowCursor(int toggle)
{
    (void)toggle;
    return 0;
}

/* ===================================================================== */
/* events: the keyboard's keys come through a queue; the controller is    */
/* read when events are asked for, and its changes become events          */

static QueueHandle_t s_events;

static void queue_event(const SDL_Event *e)
{
    if (s_events && xQueueSend(s_events, e, 0) != pdTRUE) {
        ESP_LOGW(TAG, "event queue full, event %x dropped", (unsigned)e->type);
    }
}

void sdl_esp_key(uint8_t usage, bool pressed)
{
    if (usage == 0) {
        return;
    }
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = pressed ? SDL_KEYDOWN : SDL_KEYUP;
    e.key.timestamp = SDL_GetTicks();
    e.key.state = pressed ? SDL_PRESSED : SDL_RELEASED;
    e.key.keysym.scancode = (SDL_Scancode)usage;
    e.key.keysym.sym = SDL_GetKeyFromScancode((SDL_Scancode)usage);
    queue_event(&e);
}

void sdl_esp_quit(void)
{
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = SDL_QUIT;
    e.quit.timestamp = SDL_GetTicks();
    queue_event(&e);
}

/* ---- the built-in controller ---- */

struct SDL_GameController {
    int open;
};
struct SDL_Joystick {
    int id;
};
static SDL_GameController s_pad;
static SDL_Joystick s_joy;
static board_pad_t s_pad_now; /* as the game sees it (taken at SDL_GameControllerUpdate / SDL_PollEvent) */

/* the board's buttons as SDL's: the handheld's layout is a SNES pad's (A right, B
   below), the same places as SDL's A / B on an Xbox pad are not -- the names are
   kept, as the game's own controller layout talks of names */
static const struct {
    uint32_t bit;
    SDL_GameControllerButton button;
} s_pad_map[] = {
    {BOARD_PAD_A, SDL_CONTROLLER_BUTTON_A},
    {BOARD_PAD_B, SDL_CONTROLLER_BUTTON_B},
    {BOARD_PAD_X, SDL_CONTROLLER_BUTTON_X},
    {BOARD_PAD_Y, SDL_CONTROLLER_BUTTON_Y},
    {BOARD_PAD_UP, SDL_CONTROLLER_BUTTON_DPAD_UP},
    {BOARD_PAD_DOWN, SDL_CONTROLLER_BUTTON_DPAD_DOWN},
    {BOARD_PAD_LEFT, SDL_CONTROLLER_BUTTON_DPAD_LEFT},
    {BOARD_PAD_RIGHT, SDL_CONTROLLER_BUTTON_DPAD_RIGHT},
    {BOARD_PAD_L, SDL_CONTROLLER_BUTTON_LEFTSHOULDER},
    {BOARD_PAD_R, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER},
    {BOARD_PAD_START, SDL_CONTROLLER_BUTTON_START},
    {BOARD_PAD_SELECT, SDL_CONTROLLER_BUTTON_BACK},
    {BOARD_PAD_STICK, SDL_CONTROLLER_BUTTON_LEFTSTICK},
};
#define PAD_MAP_N (sizeof s_pad_map / sizeof s_pad_map[0])

/* The controller read again; what changed since it was last read is queued
   as events (when `events`). */
static void pad_update(bool events)
{
    if (!s_cfg.has_pad) {
        return;
    }
    board_pad_t p;
    if (!board_pad_read(&p)) {
        return;
    }
    const board_pad_t was = s_pad_now;
    s_pad_now = p;
    if (!events) {
        return;
    }
    SDL_Event e;
    const Uint32 now = SDL_GetTicks();
    for (size_t i = 0; i < PAD_MAP_N; i++) {
        bool down = p.buttons & s_pad_map[i].bit, before = was.buttons & s_pad_map[i].bit;
        if (down == before) {
            continue;
        }
        memset(&e, 0, sizeof e);
        e.type = down ? SDL_CONTROLLERBUTTONDOWN : SDL_CONTROLLERBUTTONUP;
        e.cbutton.timestamp = now;
        e.cbutton.which = 0;
        e.cbutton.button = (Uint8)s_pad_map[i].button;
        e.cbutton.state = down ? SDL_PRESSED : SDL_RELEASED;
        queue_event(&e);
    }
    const Sint16 axes[2][2] = {{was.stick_x, p.stick_x}, {was.stick_y, p.stick_y}};
    for (int a = 0; a < 2; a++) {
        int d = axes[a][1] - axes[a][0];
        if (d == 0 || (d < 512 && d > -512 && axes[a][1] != 0)) {
            continue; /* (small wobbles of the stick are not worth an event; back to 0 always is) */
        }
        memset(&e, 0, sizeof e);
        e.type = SDL_CONTROLLERAXISMOTION;
        e.caxis.timestamp = now;
        e.caxis.which = 0;
        e.caxis.axis = a == 0 ? SDL_CONTROLLER_AXIS_LEFTX : SDL_CONTROLLER_AXIS_LEFTY;
        e.caxis.value = axes[a][1];
        queue_event(&e);
    }
}

int SDL_NumJoysticks(void)
{
    return s_cfg.has_pad ? 1 : 0;
}

SDL_bool SDL_IsGameController(int index)
{
    return s_cfg.has_pad && index == 0 ? SDL_TRUE : SDL_FALSE;
}

SDL_GameController *SDL_GameControllerOpen(int index)
{
    if (!SDL_IsGameController(index)) {
        return NULL;
    }
    s_pad.open = 1;
    pad_update(false);
    return &s_pad;
}

void SDL_GameControllerClose(SDL_GameController *pad)
{
    if (pad) {
        pad->open = 0;
    }
}

void SDL_GameControllerUpdate(void)
{
    pad_update(true);
}

Uint8 SDL_GameControllerGetButton(SDL_GameController *pad, SDL_GameControllerButton button)
{
    if (!pad) {
        return 0;
    }
    for (size_t i = 0; i < PAD_MAP_N; i++) {
        if (s_pad_map[i].button == button) {
            return (s_pad_now.buttons & s_pad_map[i].bit) ? 1 : 0;
        }
    }
    return 0;
}

Sint16 SDL_GameControllerGetAxis(SDL_GameController *pad, SDL_GameControllerAxis axis)
{
    if (!pad) {
        return 0;
    }
    switch (axis) {
    case SDL_CONTROLLER_AXIS_LEFTX:
        return s_pad_now.stick_x;
    case SDL_CONTROLLER_AXIS_LEFTY:
        return s_pad_now.stick_y;
    default:
        return 0;
    }
}

int SDL_GameControllerRumble(SDL_GameController *pad, Uint16 low, Uint16 high, Uint32 ms)
{
    (void)pad;
    (void)low;
    (void)high;
    (void)ms;
    return -1;
}

SDL_Joystick *SDL_GameControllerGetJoystick(SDL_GameController *pad)
{
    return pad ? &s_joy : NULL;
}

SDL_JoystickID SDL_JoystickInstanceID(SDL_Joystick *joystick)
{
    return joystick ? joystick->id : -1;
}

const char *SDL_JoystickNameForIndex(int index)
{
    return index == 0 && s_cfg.has_pad ? "built-in controller" : NULL;
}

SDL_JoystickGUID SDL_JoystickGetDeviceGUID(int index)
{
    (void)index;
    SDL_JoystickGUID g;
    memset(&g, 0, sizeof g);
    return g;
}

void SDL_JoystickGetGUIDString(SDL_JoystickGUID guid, char *out, int out_size)
{
    (void)guid;
    if (out && out_size > 0) {
        snprintf(out, (size_t)out_size, "00000000000000000000000000000000");
    }
}

int SDL_GameControllerAddMapping(const char *mapping)
{
    (void)mapping;
    return 0;
}

/* ---- the queue ---- */

void SDL_PumpEvents(void)
{
    pad_update(true);
}

int SDL_PollEvent(SDL_Event *event)
{
    pad_update(true);
    SDL_Event e;
    if (!event) {
        return s_events && xQueuePeek(s_events, &e, 0) == pdTRUE; /* (asked only whether there is one) */
    }
    if (!s_events || xQueueReceive(s_events, &e, 0) != pdTRUE) {
        return 0;
    }
    if (e.type == SDL_KEYDOWN || e.type == SDL_KEYUP) {
        const SDL_Scancode sc = e.key.keysym.scancode;
        e.key.repeat = e.type == SDL_KEYDOWN && s_keys[sc];
        s_keys[sc] = e.type == SDL_KEYDOWN;
        e.key.keysym.mod = (Uint16)SDL_GetModState();
    }
    *event = e;
    return 1;
}

int SDL_PushEvent(SDL_Event *event)
{
    if (!s_events || xQueueSend(s_events, event, 0) != pdTRUE) {
        return -1;
    }
    return 1;
}

/* ===================================================================== */
/* video                                                                  */

struct SDL_Window {
    int w, h;
    Uint32 flags;
};
struct SDL_Renderer {
    int unused;
};
struct SDL_Texture {
    Uint32 format;
    int access, w, h;
};

static SDL_Window s_window;
static SDL_Renderer s_renderer;
static bool s_window_made, s_fbp_ready;
static uint8_t *s_frame;          /* the copy fb_present reads from */
static size_t s_frame_size;
static uint32_t s_frame_w, s_frame_h, s_last_seq;
static int64_t s_last_present_us;

SDL_Window *SDL_CreateWindow(const char *title, int x, int y, int w, int h, Uint32 flags)
{
    (void)title;
    (void)x;
    (void)y;
    if (s_window_made) {
        s_error = "one window only";
        return NULL;
    }
    s_window_made = true;
    s_window.w = w;
    s_window.h = h;
    s_window.flags = (flags & ~SDL_WINDOW_RESIZABLE) | SDL_WINDOW_SHOWN;
    return &s_window;
}

void SDL_DestroyWindow(SDL_Window *window)
{
    (void)window;
}

void SDL_SetWindowTitle(SDL_Window *window, const char *title)
{
    (void)window;
    (void)title;
}

void SDL_GetWindowSize(SDL_Window *window, int *w, int *h)
{
    if (w) *w = window ? window->w : 0;
    if (h) *h = window ? window->h : 0;
}

void SDL_SetWindowSize(SDL_Window *window, int w, int h)
{
    if (window) {
        window->w = w;
        window->h = h;
    }
}

Uint32 SDL_GetWindowFlags(SDL_Window *window)
{
    return window ? window->flags | SDL_WINDOW_FULLSCREEN_DESKTOP : 0; /* (always the whole screen) */
}

int SDL_SetWindowFullscreen(SDL_Window *window, Uint32 flags)
{
    (void)window;
    (void)flags;
    return 0;
}

SDL_Surface *SDL_GetWindowSurface(SDL_Window *window)
{
    (void)window;
    s_error = "no window surface";
    return NULL;
}

int SDL_UpdateWindowSurface(SDL_Window *window)
{
    (void)window;
    return -1;
}

int SDL_SetPaletteColors(SDL_Palette *palette, const SDL_Color *colors, int first, int n)
{
    if (!palette || !colors || first < 0 || first + n > palette->ncolors) {
        return -1;
    }
    memcpy(palette->colors + first, colors, (size_t)n * sizeof *colors);
    return 0;
}

Uint32 SDL_MapRGB(const SDL_PixelFormat *format, Uint8 r, Uint8 g, Uint8 b)
{
    (void)format;
    return 0xff000000u | (Uint32)r << 16 | (Uint32)g << 8 | b;
}

const char *SDL_GetCurrentVideoDriver(void)
{
    return "esp32p4";
}

SDL_Renderer *SDL_CreateRenderer(SDL_Window *window, int index, Uint32 flags)
{
    (void)index;
    (void)flags;
    return window ? &s_renderer : NULL;
}

int SDL_GetRendererInfo(SDL_Renderer *renderer, SDL_RendererInfo *info)
{
    (void)renderer;
    memset(info, 0, sizeof *info);
    info->name = "fb_present";
    info->flags = SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC;
    return 0;
}

int SDL_RenderSetLogicalSize(SDL_Renderer *renderer, int w, int h)
{
    (void)renderer;
    (void)w;
    (void)h;
    return 0;
}

int SDL_RenderClear(SDL_Renderer *renderer)
{
    (void)renderer;
    return 0;
}

int SDL_RenderCopy(SDL_Renderer *renderer, SDL_Texture *texture, const SDL_Rect *src, const SDL_Rect *dst)
{
    (void)renderer;
    (void)texture;
    (void)src;
    (void)dst;
    return 0;
}

/* vsync: the frame before the last one submitted is on the panel (one in flight) */
void SDL_RenderPresent(SDL_Renderer *renderer)
{
    (void)renderer;
    if (s_fbp_ready && s_last_seq > 1) {
        fbp_wait_shown(s_last_seq - 1);
    }
}

SDL_Texture *SDL_CreateTexture(SDL_Renderer *renderer, Uint32 format, int access, int w, int h)
{
    (void)renderer;
    SDL_Texture *t = heap_caps_calloc(1, sizeof *t, MALLOC_CAP_8BIT);
    if (t) {
        t->format = format;
        t->access = access;
        t->w = w;
        t->h = h;
    }
    return t;
}

void SDL_DestroyTexture(SDL_Texture *texture)
{
    heap_caps_free(texture);
}

int SDL_QueryTexture(SDL_Texture *texture, Uint32 *format, int *access, int *w, int *h)
{
    if (!texture) {
        return -1;
    }
    if (format) *format = texture->format;
    if (access) *access = texture->access;
    if (w) *w = texture->w;
    if (h) *h = texture->h;
    return 0;
}

int SDL_UpdateTexture(SDL_Texture *texture, const SDL_Rect *rect, const void *pixels, int pitch)
{
    /* (the port's pictures come through SDL_ESP_ShowIndexed instead) */
    (void)texture;
    (void)rect;
    (void)pixels;
    (void)pitch;
    return 0;
}

void SDL_ESP_ShowIndexed(const Uint8 *pixels, const Uint32 *palette, int width, int rows)
{
    if (!s_fbp_ready || width <= 0 || rows <= 0) {
        return;
    }
    const size_t n = (size_t)width * (size_t)rows;
    fbp_wait_source_released(); /* (the copy below is what the presenter reads) */
    if (n > s_frame_size) {
        heap_caps_free(s_frame);
        s_frame = heap_caps_aligned_alloc(128, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); /* (the cache holds all of it) */
        s_frame_size = s_frame ? n : 0;
        if (!s_frame) {
            ESP_LOGE(TAG, "no memory for a %dx%d picture", width, rows);
            return;
        }
    }
    if ((uint32_t)width != s_frame_w || (uint32_t)rows != s_frame_h) {
        /* every picture is shown 4:3, whatever its rows (200, 240, 400) */
        const float aspect = 0.75f * (float)width / (float)rows;
        static int failed_w, failed_h;
        if (width == failed_w && rows == failed_h) {
            return; /* (said once already) */
        }
        esp_err_t err = fbp_set_source_aspect((uint32_t)width, (uint32_t)rows, aspect);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "picture %dx%d cannot be shown (%s)", width, rows, esp_err_to_name(err));
            failed_w = width;
            failed_h = rows;
            return;
        }
        failed_w = failed_h = 0;
        uint32_t ox, oy, ow, oh;
        fbp_get_output_rect(&ox, &oy, &ow, &oh);
        ESP_LOGI(TAG, "picture %dx%d shown as %ux%u at %u,%u", width, rows, (unsigned)ow, (unsigned)oh,
                 (unsigned)ox, (unsigned)oy);
        s_frame_w = (uint32_t)width;
        s_frame_h = (uint32_t)rows;
    }
    memcpy(s_frame, pixels, n);
    uint8_t rgb[256 * 3];
    for (int i = 0; i < 256; i++) {
        rgb[3 * i] = (uint8_t)(palette[i] >> 16);
        rgb[3 * i + 1] = (uint8_t)(palette[i] >> 8);
        rgb[3 * i + 2] = (uint8_t)palette[i];
    }
    const fbp_frame_t f = {
        .pixels = s_frame,
        .width = (uint32_t)width,
        .height = (uint32_t)rows,
        .pitch = (uint32_t)width,
        .palette_rgb = rgb,
    };
    fbp_submit(&f, &s_last_seq);
    s_last_present_us = esp_timer_get_time();
#if !CONFIG_OS_DIAGNOSTICS
    {
        /* every 10 s: pictures a second and what the presenter spends on one (with diagnostics on,
           the stall monitor says it) */
        static int64_t since;
        if (!since) {
            since = s_last_present_us;
        } else if (s_last_present_us - since >= 10000000) {
            fbp_stats_t st;
            fbp_take_stats(&st);
            if (st.frames) {
                ESP_LOGI(TAG, "display: %.1f pictures a second; presenter per picture: convert %.1f ms, "
                         "scaler %.1f ms, busy %.1f ms",
                         st.frames * 1e6f / (float)(s_last_present_us - since), st.convert_us / 1000.0f / st.frames,
                         st.scale_us / 1000.0f / st.frames, st.busy_us / 1000.0f / st.frames);
            }
            since = s_last_present_us;
        }
    }
#endif
}

int64_t sdl_esp_last_present_us(void)
{
    return s_last_present_us;
}

/* ===================================================================== */
/* audio: the callback is run by a task of its own, block after block, into  */
/* the board's output                                                     */

static struct {
    SDL_AudioSpec spec;
    SemaphoreHandle_t lock;  /* recursive: SDL_LockAudio may nest */
    TaskHandle_t task;
    volatile bool open, paused;
    uint32_t device_rate;    /* the board's output, once started */
    Uint8 *buf;
    size_t buf_len;
} s_audio;

static void audio_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (!s_audio.open || s_audio.paused) {
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        xSemaphoreTakeRecursive(s_audio.lock, portMAX_DELAY);
        if (!s_audio.open || s_audio.paused) {
            xSemaphoreGiveRecursive(s_audio.lock);
            continue;
        }
        const int len = (int)s_audio.spec.size;
        memset(s_audio.buf, 0, (size_t)len);
        const int64_t t0 = esp_timer_get_time();
        s_audio.spec.callback(s_audio.spec.userdata, s_audio.buf, len);
        xSemaphoreGiveRecursive(s_audio.lock);
        {
            /* what the mixing costs: its time against the time the sound it made lasts */
            static int64_t busy_us, sound_us, since;
            const int64_t now = esp_timer_get_time();
            busy_us += now - t0;
            sound_us += (int64_t)(len / 4) * 1000000 / s_audio.device_rate;
            if (!since) {
                since = now;
            } else if (now - since >= 10000000) {
                ESP_LOGI(TAG, "sound: mixing takes %d %% of core %d (%lld ms of sound in %lld ms)",
                         (int)(busy_us * 100 / (sound_us ? sound_us : 1)), s_cfg.thread_core, sound_us / 1000,
                         (now - since) / 1000);
                busy_us = sound_us = 0;
                since = now;
            }
        }
        int16_t *smp = (int16_t *)s_audio.buf;
        const int n = len / 2;
        if (s_cfg.volume_pct != 100) {
            const int v = s_cfg.volume_pct * 256 / 100;
            for (int i = 0; i < n; i++) {
                int x = smp[i] * v / 256;
                smp[i] = (int16_t)(x > 32767 ? 32767 : x < -32768 ? -32768 : x);
            }
        }
        s_cfg.audio_write(smp, (size_t)n / 2); /* (blocks while the device is full: the pace) */
    }
}

int SDL_OpenAudio(SDL_AudioSpec *want, SDL_AudioSpec *have)
{
    if (!s_cfg.audio_init || !s_cfg.audio_write) {
        s_error = "no sound device on this board";
        return -1;
    }
    if (s_audio.open) {
        s_error = "audio already open";
        return -1;
    }
    if (want->format != AUDIO_S16SYS || want->channels != 2 || !want->callback) {
        s_error = "only 16-bit stereo with a callback";
        return -1;
    }
    if (s_audio.device_rate && s_audio.device_rate != (uint32_t)want->freq) {
        s_error = "the sound device runs at another rate";
        return -1;
    }
    if (!s_audio.device_rate) {
        if (s_cfg.audio_init((uint32_t)want->freq) != ESP_OK) {
            s_error = "the sound device did not start";
            return -1;
        }
        s_audio.device_rate = (uint32_t)want->freq;
        s_audio.lock = xSemaphoreCreateRecursiveMutex();
    }
    SDL_AudioSpec spec = *want;
    if (spec.samples == 0) {
        spec.samples = 1024;
    }
    spec.silence = 0;
    spec.size = (Uint32)spec.samples * spec.channels * 2;
    if (spec.size > s_audio.buf_len) {
        heap_caps_free(s_audio.buf);
        s_audio.buf = heap_caps_malloc(spec.size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        s_audio.buf_len = s_audio.buf ? spec.size : 0;
        if (!s_audio.buf) {
            s_error = "no memory for the sound buffer";
            return -1;
        }
    }
    xSemaphoreTakeRecursive(s_audio.lock, portMAX_DELAY);
    s_audio.spec = spec;
    s_audio.paused = true;
    s_audio.open = true;
    xSemaphoreGiveRecursive(s_audio.lock);
    if (!s_audio.task &&
        xTaskCreatePinnedToCore(audio_task, "sdl_audio", 8192, NULL, 5, &s_audio.task, s_cfg.thread_core) != pdPASS) {
        s_audio.open = false;
        s_error = "no sound task";
        return -1;
    }
    if (have) {
        *have = spec;
    }
    return 0;
}

void SDL_PauseAudio(int pause_on)
{
    s_audio.paused = pause_on != 0;
}

void SDL_LockAudio(void)
{
    if (s_audio.lock) {
        xSemaphoreTakeRecursive(s_audio.lock, portMAX_DELAY);
    }
}

void SDL_UnlockAudio(void)
{
    if (s_audio.lock) {
        xSemaphoreGiveRecursive(s_audio.lock);
    }
}

void SDL_CloseAudio(void)
{
    /* (the task and the device stay; the callback is not called any more) */
    SDL_LockAudio();
    s_audio.open = false;
    SDL_UnlockAudio();
}

/* ===================================================================== */

esp_err_t sdl_esp_init(const sdl_esp_config_t *cfg)
{
    s_cfg = *cfg;
    if (s_cfg.volume_pct <= 0) {
        s_cfg.volume_pct = 100;
    }
    s_events = xQueueCreate(64, sizeof(SDL_Event));
    if (!s_events) {
        return ESP_ERR_NO_MEM;
    }
    const fbp_config_t fc = {
        .panel = cfg->panel,
        .panel_w = cfg->panel_w,
        .panel_h = cfg->panel_h,
        .src_w = 0,
        .src_h = 0,
        .mode = cfg->present_mode,
        .scale = 0,
        .pixel_aspect = 1.2f,
        .rotation_cw = cfg->rotation_cw,
        .core = cfg->present_core,
        .priority = 6,
        .strip_reserve_w = 320, /* (taken now: internal RAM is scarce once the game runs) */
    };
    esp_err_t err = fbp_init(&fc);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "presenter: %s", esp_err_to_name(err));
        return err;
    }
    s_fbp_ready = true;
    return ESP_OK;
}

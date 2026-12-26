# OpenScreamer for the ESP32-P4

*Screamer* (1995) through OpenScreamer on the ESP32-P4: the **Pico Held 2** handheld and the
**ESP32-P4 Function EV Board**. The game is `port/src` as it is, built with ESP-IDF over a
small SDL2 stand-in; the board support (display, SD card, buttons, sound, battery) comes from
the [LBA2 port](https://github.com/fcipaq-perplexity/lba2_esp32p4).

**Status: first port, not yet tried on the hardware.** Both boards build. Screamer 2 is
compiled in but not a target yet (the firmware starts Screamer, `-game 1`).

## Boards

Selected at configure time with `-DOS_BOARD=<name>` (default `pico_held`); each has its own
`sdkconfig.<name>` and `dependencies.lock.<name>`, so use one build directory per board.

| `OS_BOARD` | Hardware | Picture | Input | Sound | Console |
|---|---|---|---|---|---|
| `pico_held` | **Pico Held 2** v1.2, v1.3 or v1.4 in one binary (the launcher's NVS entry `system`/`hw_config`, else menuconfig "Hardware when NVS has no entry", default v1.4), ESP32-P4 v0.1 and later (minimum revision v0.1), 32 MB PSRAM, 16 MB flash | 320x200 shown 4:3 as 720x540 (the CPU scales and turns it 90° for the panel) | buttons + analog stick as a game controller | I2S amplifier | USB CDC (TinyUSB, HS port) |
| `p4evb` | **ESP32-P4 Function EV Board**, chip v0.1 (minimum revision set to v0.1), with the 7" 1024x600 panel | 320x200 shown 4:3 as 800x600 | USB keyboard on the USB-A port | none (the codec is not wired up) | UART |

## Build

Requires **ESP-IDF v6.0** (built with v6.0.1).

```bash
cd esp32p4
. $IDF_PATH/export.sh
# Pico Held 2 (default board)
idf.py -B build_pico_held build
idf.py -B build_pico_held -p <port> flash
# dev board
idf.py -B build_p4evb -DOS_BOARD=p4evb build
idf.py -B build_p4evb -DOS_BOARD=p4evb -p /dev/ttyUSB0 flash monitor
```

After changing `sdkconfig.defaults*`, delete `sdkconfig.<board>` so the new defaults apply.
Managed components (dev-board BSP, USB HID host, TinyUSB) are fetched into
`managed_components/` by the first build.

## Game data

Not included: copy your Screamer folder (the one holding `DATA` and `GFX`) to the SD card
(FAT) as `/screamer`, so that `DATA/GEN.DAT` is at `/sdcard/screamer/DATA/GEN.DAT`. The
containers are read as they are. Settings, records, the championship and replays go to
`/sdcard/openscreamer/` (both names: menuconfig → OpenScreamer ESP32-P4). If the card or the
game is missing, or the game's start-up check fails, the "insert SD card" picture is shown
for 5 seconds and the device switches off.

**Boot:** the screen turns white as soon as the panel is up and stays white while the game
loads, until its first picture.

**Switches without a new build:** `/sdcard/openscreamer/env.txt`, one `NAME=VALUE` a line
(`#` starts a comment), read at every start: the port's environment switches, e.g.
`OS_NOMUSIC=1` (no FM music), `OS_NOSOUND=1`, `OS_FRAMELOG=1`; `OS_ARGS=build/dec/MAP1 1` adds
to the port's command line (here: straight into a race on track 1).

## Controls

**Pico Held 2:** the buttons and stick are a game controller to the game (`controls.c`'s
layout):

| Button | Menus | Race |
|---|---|---|
| D-pad, stick | move | steer (stick: analog) |
| A | Enter | accelerate |
| B | Escape | brake |
| R / L | – | gear up / down |
| Y | – | next view (key C) |
| X | – | radar zoom (key M; Screamer 2: mirror) |
| Start | Enter | pause |
| Select | Escape | Escape |
| Stick click + L / R | backlight darker / brighter (kept in `pico_held.cfg` on the card) | |

The stick's centre is measured at power-on (don't touch it then); its range is learned as it
is used. Axes / inversion: menuconfig "Pico Held 2 board".

**Dev board:** a USB keyboard, the game's keys as on the PC (`openscreamer --help`).

## How it fits together

| Path | What |
|---|---|
| `main/` | Firmware: board bring-up, the game thread (core 0), exit handling, crash report, battery icon, stall monitor |
| `components/openscreamer/` | Builds `../port/src` with `OS_ESP32`; `linker.lf` places the port's statics (below) |
| `components/sdl_esp/` | `SDL.h`: the part of SDL2 the port uses, on FreeRTOS and the board API |
| `components/fb_present/` | 8-bit frame + palette → RGB565, PPA scaling (separate x / y scale for 4:3) or, on a turned panel, CPU scaling and turning in one pass (the PPA stalled there), page flip, on core 1 |
| `components/board_api/` | Board API (`board.h`): display, SD card, keyboard keys or built-in controller, sound, battery |
| `boards/<board>/board/` | The two boards' support |

- **Pictures:** `show_pixels` (port/src/main.c) hands its 8-bit picture and palette to
  `SDL_ESP_ShowIndexed`; it is copied and given to the presenter on core 1, which converts
  and scales it while the game goes on. `SDL_RenderPresent` waits until the previous picture
  is on the panel (vsync, one picture in flight). Every picture is shown 4:3 whatever its
  rows (200, or 240 with `OS_TALL=1`).
- **The parts of the program** (intro, menu, race, ...) each start from the program's first
  state: `port.c` saves its statics once and puts them back between parts. Here that must
  cover the port's statics only, not FreeRTOS's or the drivers': `linker.lf` puts the
  library's initialised statics into `.iram0.data` and its zeroed ones into PSRAM, each run
  named by its ends (`_os_data_*`, `_os_bss_*`). The port is compiled without small-data
  sections or common symbols so that every static is in one of the two.
- **Screamer 2's 8 MB block** is taken when a part first needs it (`s2_mem_ready`), not kept
  for good: the port's zeroed statics are 12.6 MB of the 32 MB PSRAM.
- **Sound:** `SDL_OpenAudio`'s callback runs in a task on core 1 (44.1 kHz stereo blocks of
  1024 frames) into `board_audio_write`; the FM music is Nuked OPL3, in software, made in blocks
  (`port/src/nuked/opl3_blocks.c`: the same samples to the bit, several times as fast;
  `tools/test_opl3_blocks.c` compares the two). Every 10 s the log says what share of the core
  the mixing takes (`sound: mixing takes N %`; about 25 %, over 100 % the sound has gaps).
- **Core 1's priorities:** battery 8, presenter 6, TinyUSB / console / buttons / sound 5, the
  triangle helper 4: it takes what the others leave, and core 0 fills the rest itself.
- **Turned panel:** the presenter makes one row per source column in internal RAM and a DMA list
  copies it to PSRAM, a doubled row being the same memory twice.
- **Internal RAM:** the race's picture and "whose pixel" buffers are set aside at the start
  (`sdl_esp_reserve`); the port's own memory and the game thread's stack are PSRAM.
- **Threads:** the race's second triangle-filling thread runs on core 1 (menuconfig
  "Second core helps filling triangles").
- **exit()** is wrapped (`main/os_exit.c`): quitting switches the device off; missing game
  files show the SD card picture; another error restarts (with diagnostics on, after
  waiting up to 60 s for a terminal to read the log).

port/src is changed behind `OS_ESP32`, but for the voices' own lock in `sound.c` and smoke's own
loop in `raster_job`, which every build has (the picture's hand-over, the statics' ends, no
program path, newlib's cookie-stream seek type, Screamer 2's block on demand).

## Diagnostics

menuconfig → OpenScreamer ESP32-P4:

- **Diagnostics:** stall monitor (no picture for 3 s: game / presenter state and where core 0
  is executing), presenter frame rate and timings every 10 s, button events in the log.
- **CPU profiler:** one core's PC sampled every tick (menuconfig picks the core); `tools/prof_report.py monitor.log
  build_<board>/openscreamer_esp32p4.elf` summarises it.
- **Port switches:** environment variables for the port, e.g. `OS_FRAMELOG=1` (frames a
  second and the port's work per picture), `OS_NOSOUND=1`.
- **The dev board as a Pico Held:** menuconfig → ESP32-P4 Function EV Board: "Turn the picture"
  = 90 and "Mix the sound without playing it" give it the handheld's work. Measure with
  `OS_NOINTRO=1;OS_FRAMELOG=1;OS_DRIVE_DEMO=1500;OS_ARGS=build/dec/MAP1 1`: the robot drives the
  same 1500 pictures every time (set the home directory to a scratch one: it can write records).

Crashes: the core dump goes to the `coredump` partition and the next boot prints a summary;
decode the `CRASH-ADDR` values with
`riscv32-esp-elf-addr2line -pfiaC -e build_<board>/openscreamer_esp32p4.elf <addresses>`.

## Open questions, to measure on the hardware

- The Pico Held's own frame rate, in numbers, with the changes of 2026-12-13 (docs/NOTES.md
  section 33). It "runs really nice" there (Danik); measured was the dev board, turned and with
  the sound's work: from 9 to 29 pictures a second.
- 640x400 (the game's high resolution), once 320x200 is measured.

// The board: which panel, which touch controller, and how they are wired.
// Everything else (the dashboard, setup screens, hub link) only sees the
// screen size and these calls, so a new board is a new entry in board.c.
//
// The board is chosen in menuconfig (Home Automation Display -> Board), and
// each board has its own sdkconfig defaults under boards/.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "lvgl.h"

typedef struct {
    const char *id;         // short, sent to the hub: "cyd28", "sunton35c", ...
    const char *name;       // for people: "2.8\" Cheap Yellow Display"
    int w, h;               // the screen as LVGL sees it (landscape), in pixels
} board_info_t;

const board_info_t *board(void);
// The BOOT button's GPIO, read as a button once the board is up (hold it to
// recalibrate touch), or -1 where that pin is busy (the 7" RGB panel's pixel
// clock is GPIO 0).
int board_boot_button(void);

// Bring up the panel and add it to esp_lvgl_port. Call after lvgl_port_init(),
// without the LVGL lock. The backlight stays off until board_backlight().
lv_display_t *board_display_start(void);
void board_backlight(bool on);
// Brightness, 0-100 (0 is off). board_backlight(true) goes back to it.
void board_backlight_level(int pct);
// The frame on the glass, copied to dst (w x h RGB565, len bytes). Call with
// the LVGL lock held. ESP_ERR_NOT_SUPPORTED where there is no whole-screen
// frame buffer (the SPI boards draw in strips).
esp_err_t board_screen_copy(lv_display_t *d, void *dst, size_t len);
int  board_backlight_get(void);                     // the level set (0-100)

// Getting a dark screen back, to find out which part went dark (the 9"
// has gone black with the board still running). From any task.
void board_backlight_cycle(void);                   // PWM set up again, off 0.5 s, on
esp_err_t board_lcd_wake(void);                     // sleep out + display on (DSI panels)
esp_err_t board_lcd_reinit(void);                   // hardware reset and the panel's init again
// Reset the DSI panel and set it up again, from its own task (returns at
// once; the screen blinks for about 0.3 s). Nothing on the SPI boards.
void board_lcd_refresh(void);
// How many refreshes (fixes) and when the last was, in seconds after start.
typedef struct { uint32_t fixes, last_fix_s; } board_lcd_state_t;
board_lcd_state_t board_lcd_state(void);

// ---------------------------------------------------------------- audio

// A speaker (the 9" CrowPanel). The others have none and these do nothing.
bool board_has_audio(void);
// Play 16-bit mono samples at `rate` Hz: begin, write as many as there are,
// end (which lets the last ones out and turns the amplifier off). `vol` is
// 0-100. One caller at a time (the alert player).
esp_err_t board_audio_begin(int rate);
esp_err_t board_audio_write(const int16_t *mono, size_t n, int vol);
void board_audio_end(void);

// ---------------------------------------------------------------- video

// The SPI boards: draw w x h RGB565 pixels (byte-swapped, as the panel takes
// them) at x, y, past LVGL (video.c, while the player holds LVGL off). The
// pixels must stay as they are until the next call returns, so alternate two
// buffers. board_video_draw_done() waits for the last one. Nothing on the 9",
// whose frames go through LVGL.
void board_video_draw(int x, int y, int w, int h, const uint16_t *px);
void board_video_draw_done(void);
// Whether board_video_draw() wants its pixels byte-swapped (the SPI panels
// take RGB565 high byte first) or in the CPU's order (the RGB panel).
bool board_video_byteswap(void);

// ---------------------------------------------------------------- touch

esp_err_t board_touch_init(void);
// Resistive panels need a 3-point calibration (kept in NVS); capacitive ones
// report screen coordinates already.
bool board_touch_resistive(void);
bool board_touch_calibrated(void);
// Screen pixels. False if not touched (or a resistive panel not calibrated yet).
bool board_touch_read(int *x, int *y);
// How touch is going, since start (for /api/screen): reads answered and not,
// resets of the controller and how many brought it back, presses, and the
// press now, if any (down_since_us is 0 when nothing is touching).
typedef struct {
    bool ok;
    uint16_t addr;
    uint32_t polls, reads, failed, resets, recovered, presses;
    int stage, err;     // where setting it up last failed (1 bus, 2 IO, 3 no answer, 4 driver), and why
    int64_t down_since_us;
    int x, y;
} board_touch_stats_t;
board_touch_stats_t board_touch_stats(void);
// Resistive only: raw readings, for calibrating.
bool board_touch_read_raw(int *rx, int *ry);
// Screen points and the raw readings taken there. False if the three
// readings cannot define a map (too close together, or in a line).
bool board_touch_set_calibration(const int sx[3], const int sy[3], const int rx[3], const int ry[3]);

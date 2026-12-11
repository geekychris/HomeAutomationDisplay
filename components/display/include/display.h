// The touchscreen: the board's panel and touch (components/board), driven by LVGL.
// Starts nothing (and returns an error) if there is not enough RAM, rather
// than letting LVGL hang on a failed allocation.
#pragma once
#include <stdint.h>
#include "esp_err.h"
esp_err_t display_start(void);
// Full brightness now, as if touched (an alarm ringing, motion in the room).
void display_wake(void);
// When the screen was last touched (esp_timer_get_time()), or woken.
int64_t display_last_touch_us(void);

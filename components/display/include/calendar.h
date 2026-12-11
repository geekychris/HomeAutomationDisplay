// Calendar tiles and their full-screen view (calendar.c). Every function
// here reads the hub's events, which takes the hub lock: never call them
// with it held.
#pragma once
#include <stdbool.h>
#include "lvgl.h"

// Fill `box` (emptied first) with the calendar: now and next for a one-column
// tile (span 1), else the list of `days` days; `big` for a whole page.
void calendar_draw(lv_obj_t *box, const char *entity, int span, int days, bool big);
void calendar_open(const char *entity, const char *title, int days);
void calendar_tick(void);           // each watch tick: keeps the full-screen view current

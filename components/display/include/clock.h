// Timers, alarms and a stopwatch, kept on the display (clock.c). A clock
// tile opens the panel; the tile shows what is running or the next alarm.
#pragma once
#include <stdbool.h>
#include <stddef.h>

void clock_init(void);                          // once, with the LVGL lock: alarms from NVS, the tick
void clock_open(void);
void clock_status(char *buf, size_t n);         // for the tile: "Timer 4:59", "Alarm 07:00", "Open"
// Start a timer. "Sleep" stops the radio when done; "Focus" and "Break"
// alternate. False when all timers are in use.
bool clock_add_timer(int secs, const char *name);

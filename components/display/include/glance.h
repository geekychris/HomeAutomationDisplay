// The glance screen (docs/glance.md): a dashboard of the display's sensors
// and switches, laid out by the hub, shown while nobody is using the
// display. A tap goes back to the tiles.
#pragma once
#include <stdbool.h>
#include "lvgl.h"

// The screen the tiles are on (a tap goes back there).
void glance_init(lv_obj_t *main_screen);
// From the UI's 1 s timer: take new pages from the hub, turn the page, and
// open the glance once the display has been left alone long enough.
void glance_tick(void);
bool glance_showing(void);

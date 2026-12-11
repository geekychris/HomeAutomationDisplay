// Signs from the hub (signs.c): "QUIET - ON AIR" over the dashboard.
#pragma once

// Each watch tick, with the LVGL lock and NOT the hub lock: shows, changes
// and takes away the sign as the hub (and the clock) say.
void signs_tick(void);

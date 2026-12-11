// Signs from the hub (signs.c): "QUIET - ON AIR" over the dashboard.
#pragma once
#include <stddef.h>
#include <stdint.h>

// Each watch tick, with the LVGL lock and NOT the hub lock: shows, changes
// and takes away the sign as the hub (and the clock) say.
void signs_tick(void);
// The Signs panel (a Signs tile opens it): the signs on now, each to show,
// hide here or end everywhere, and quick starts.
void signs_open(void);
// For a Signs tile: "ON AIR", "ON AIR · hidden", "No sign", and the sign's
// accent colour (0 when none). Cached by signs_tick(): safe with any lock.
void signs_status(char *buf, size_t n, uint32_t *colour);

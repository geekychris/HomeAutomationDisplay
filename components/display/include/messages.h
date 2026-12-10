// Messages from the hub (messages.c): the list a Messages tile opens, and
// popups over whatever is on screen.
#pragma once
#include <stddef.h>
#include <stdint.h>

void messages_open(void);
// Each watch tick, with the LVGL lock and NOT the hub lock: new popups, closing ones acknowledged
// elsewhere, a critical one's repeated sound, and the open list kept current.
void messages_tick(void);
// For the tile: "2 to acknowledge", "1 new", "5 messages"; colour is the
// most severe of those (0: nothing needs attention). Safe with the hub lock
// held: it returns what messages_tick() last worked out.
void messages_status(char *buf, size_t n, uint32_t *colour);

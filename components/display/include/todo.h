// To-do tiles and their full-screen view (todo.c). Every function here
// reads the hub's items, which takes the hub lock: never call them with it
// held.
#pragma once
#include <stdbool.h>
#include "lvgl.h"

// Fill `box` (emptied first) with the list: a summary and what is due next
// for a one-column tile (span 1), else the items with tick boxes; `big` for
// a whole page or the full-screen view.
void todo_draw(lv_obj_t *box, const char *entity, int span, bool big);
void todo_open(const char *entity, const char *title);
void todo_tick(void);               // each watch tick: keeps the full-screen view current

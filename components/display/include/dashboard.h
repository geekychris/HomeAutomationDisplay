// The main screen: the tiles the hub assigned to this display, a page at a
// time, with page arrows, the clock, the hub link's status and a settings
// button in a bar across the top. Call once, with the LVGL lock held.
#pragma once
#include "lvgl.h"
void dashboard_build(lv_obj_t *scr, void (*on_settings)(void));
// Keep px under the top bar free (a sign's banner sits there): the tiles
// are laid out again below it. 0 gives the room back. Takes the hub lock.
void dashboard_inset_top(int px);
// The top bar's height, where a banner starts.
int dashboard_bar_height(void);
// A button in the top bar that opens the glance screen; NULL takes it away.
void dashboard_glance_button(void (*open)(void));
// Turn to the page with this tile (an index into hub_layout()->tiles) and
// outline it for a moment. Takes the hub lock.
void dashboard_show_tile(int idx);

// The video player's screen (player.c). The dashboard calls player_tick()
// from its watch timer; it opens the player when a video starts.
#pragma once
#include <stdbool.h>

void player_tick(void);
bool player_open(void);

// Between hub.c and ota.c.
#pragma once
#include <stdbool.h>

bool ota_start(const char *base_url, const char *path, const char *sha, int size, const char *ver);
void ota_mark_good(void);               // the hub answered: keep a new image
void ota_boot_check(void);              // at start: put a new image on trial
const char *ota_rolled_back_from(void); // the version that failed and was undone, or NULL
const char *ota_reset_reason(void);     // why the board last started: "power", "task_wdt", ...

// hub.c
bool hub_send_raw(const char *json, int len);
void hub_post_error(const char *msg);

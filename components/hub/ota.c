// Over-the-air updates. The hub offers an image ({"t":"ota"}, see
// docs/protocol.md); this downloads it over HTTP from the hub, writes it to
// the spare app slot, checks its SHA-256 and board tag, and restarts into it.
//
// The bootloader boots a new image once (CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE).
// It keeps itself when it reaches the hub and gets a layout, or after
// 5 minutes on the network (the hub may just be down). Without the network
// for those 5 minutes, or after any reset before then (a crash, the
// watchdog), the bootloader goes back to the image that worked.
#include "ota_priv.h"
#include "hub.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "mbedtls/sha256.h"
#include "netcfg.h"

static const char *TAG = "ota";

#define CHUNK         4096
#define CONFIRM_AFTER_US (5LL * 60 * 1000 * 1000)

extern const char had_board_tag[];      // boards.c: "HADBOARD:<board id>"

typedef struct {
    char url[160];
    char sha[65];
    char ver[32];
    int  size;
} job_t;

static volatile int s_pct = -1;         // -1 idle, 0-100 downloading, 101 restarting
static volatile bool s_busy;
static char s_ver[32];

int hub_ota_progress(void) { return s_pct; }
const char *hub_ota_version(void) { return s_ver; }

static void report(const char *st, int pct, const char *msg)
{
    char buf[160];
    int n = msg ? snprintf(buf, sizeof(buf), "{\"t\":\"ota\",\"st\":\"%s\",\"pct\":%d,\"msg\":\"%s\"}", st, pct, msg)
                : snprintf(buf, sizeof(buf), "{\"t\":\"ota\",\"st\":\"%s\",\"pct\":%d}", st, pct);
    if (n < (int)sizeof(buf)) hub_send_raw(buf, n);
}

static void fail(const char *why)
{
    ESP_LOGW(TAG, "update failed: %s", why);
    report("fail", s_pct < 0 ? 0 : s_pct, why);
    char msg[96];
    snprintf(msg, sizeof(msg), "Update failed: %s", why);
    hub_post_error(msg);
    s_pct = -1;
}

static void ota_task(void *arg)
{
    job_t *j = arg;
    esp_http_client_handle_t http = NULL;
    esp_ota_handle_t ota = 0;
    bool ota_open = false;
    uint8_t *buf = NULL;
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    const char *why = NULL;

    ESP_LOGI(TAG, "updating to %s from %s", j->ver, j->url);
    s_pct = 0;
    report("dl", 0, NULL);

    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    const esp_http_client_config_t hc = { .url = j->url, .timeout_ms = 15000, .buffer_size = 2048 };
    if (!part) { why = "no spare app slot (flash it by USB once)"; goto done; }
    if (j->size > 0 && (size_t)j->size > part->size) { why = "image too big for the slot"; goto done; }
    if (!(http = esp_http_client_init(&hc))) { why = "out of memory"; goto done; }
    if (esp_http_client_open(http, 0) != ESP_OK) { why = "could not reach the hub"; goto done; }
    const int64_t len = esp_http_client_fetch_headers(http);
    if (esp_http_client_get_status_code(http) != 200) { why = "the hub has no such image"; goto done; }
    const int total = len > 0 ? (int)len : j->size;
    if (j->size > 0 && total != j->size) { why = "size mismatch"; goto done; }
    if (!(buf = malloc(CHUNK))) { why = "out of memory"; goto done; }
    if (esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &ota) != ESP_OK) { why = "could not open the slot"; goto done; }
    ota_open = true;
    mbedtls_sha256_starts(&sha, 0);

    // The board tag, matched as it streams by (its first letter occurs
    // nowhere else in it, so a mismatch can just restart the match).
    const size_t tag_len = strlen(had_board_tag) + 1;   // with its NUL, so "cyd28" is not "cyd28x"
    size_t tag_at = 0;
    bool tag_seen = false;
    int got = 0, last_report = 0;
    for (;;) {
        const int n = esp_http_client_read(http, (char *)buf, CHUNK);
        if (n < 0) { why = "download interrupted"; goto done; }
        if (n == 0) {
            if (esp_http_client_is_complete_data_received(http) || (total > 0 && got >= total)) break;
            why = "download interrupted";
            goto done;
        }
        if (esp_ota_write(ota, buf, n) != ESP_OK) { why = "not a firmware image for this chip"; goto done; }
        mbedtls_sha256_update(&sha, buf, n);
        for (int i = 0; i < n && !tag_seen; i++) {
            if (buf[i] == (uint8_t)had_board_tag[tag_at]) { if (++tag_at == tag_len) tag_seen = true; }
            else tag_at = buf[i] == (uint8_t)had_board_tag[0] ? 1 : 0;
        }
        got += n;
        if (total > 0) {
            s_pct = (int)((int64_t)got * 100 / total);
            if (s_pct >= last_report + 5) { last_report = s_pct; report("dl", s_pct, NULL); }
        }
    }

    uint8_t digest[32];
    mbedtls_sha256_finish(&sha, digest);
    char hex[65];
    for (int i = 0; i < 32; i++) sprintf(hex + 2 * i, "%02x", digest[i]);
    if (j->sha[0] && strcasecmp(hex, j->sha)) { why = "checksum mismatch"; goto done; }
    if (!tag_seen) { why = "image is for a different board"; goto done; }
    ota_open = false;
    if (esp_ota_end(ota) != ESP_OK) { why = "image did not verify"; goto done; }
    if (esp_ota_set_boot_partition(part) != ESP_OK) { why = "could not select the new image"; goto done; }

    ESP_LOGI(TAG, "%d bytes written to %s; restarting into %s", got, part->label, j->ver);
    s_pct = 101;
    report("ok", 100, NULL);
    vTaskDelay(pdMS_TO_TICKS(1500));     // let the message and the screen get out
    esp_restart();

done:
    if (ota_open) esp_ota_abort(ota);
    mbedtls_sha256_free(&sha);
    if (http) { esp_http_client_close(http); esp_http_client_cleanup(http); }
    free(buf);
    if (why) fail(why);
    free(j);
    s_busy = false;
    vTaskDelete(NULL);
}

bool ota_start(const char *base, const char *path, const char *sha, int size, const char *ver)
{
    if (s_busy) return false;
    if (!base || !path || path[0] != '/') return false;
    job_t *j = calloc(1, sizeof(*j));
    if (!j) return false;
    if (snprintf(j->url, sizeof(j->url), "%s%s", base, path) >= (int)sizeof(j->url)) { free(j); return false; }
    snprintf(j->sha, sizeof(j->sha), "%s", sha ? sha : "");
    snprintf(j->ver, sizeof(j->ver), "%s", ver ? ver : "?");
    snprintf(s_ver, sizeof(s_ver), "%s", j->ver);
    j->size = size;
    s_busy = true;
    if (xTaskCreate(ota_task, "ota", 6144, j, 2, NULL) != pdPASS) { free(j); s_busy = false; return false; }
    return true;
}

// ---------------------------------------------------------------- keeping a new image

static bool pending(void)
{
    esp_ota_img_states_t st;
    return esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK
        && st == ESP_OTA_IMG_PENDING_VERIFY;
}

void ota_mark_good(void)
{
    if (!pending()) return;
    ESP_LOGI(TAG, "new firmware %s works; keeping it", esp_app_get_description()->version);
    esp_ota_mark_app_valid_cancel_rollback();
}

static void confirm_timeout(void *arg)
{
    if (!pending()) return;
    if (netcfg_connected()) {
        ESP_LOGW(TAG, "no hub for 5 minutes, but the network works: keeping the new firmware");
        esp_ota_mark_app_valid_cancel_rollback();
    } else {
        ESP_LOGE(TAG, "no network for 5 minutes on new firmware: going back to the old one");
        esp_ota_mark_app_invalid_rollback_and_reboot();
    }
}

void ota_boot_check(void)
{
    if (!pending()) return;
    ESP_LOGI(TAG, "first boot of new firmware %s: on trial until it reaches the hub",
             esp_app_get_description()->version);
    static esp_timer_handle_t t;
    const esp_timer_create_args_t a = { .callback = confirm_timeout, .name = "ota_confirm" };
    if (esp_timer_create(&a, &t) == ESP_OK) esp_timer_start_once(t, CONFIRM_AFTER_US);
}

const char *ota_rolled_back_from(void)
{
    static esp_app_desc_t d;
    const esp_partition_t *bad = esp_ota_get_last_invalid_partition();
    if (!bad || esp_ota_get_partition_description(bad, &d) != ESP_OK) return NULL;
    return d.version;
}

const char *ota_reset_reason(void)
{
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON:   return "power";
    case ESP_RST_EXT:       return "pin";
    case ESP_RST_SW:        return "restart";
    case ESP_RST_PANIC:     return "panic";
    case ESP_RST_INT_WDT:   return "int_wdt";
    case ESP_RST_TASK_WDT:  return "task_wdt";
    case ESP_RST_WDT:       return "wdt";
    case ESP_RST_BROWNOUT:  return "brownout";
    case ESP_RST_DEEPSLEEP: return "deepsleep";
    default:                return "other";
    }
}

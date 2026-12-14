// http://<name>.local/hub: this display's id, how the hub link is doing,
// and the hub address, for when mDNS cannot find it.
#include "hub.h"
#include <stdlib.h>
#include <string.h>
#include "esp_http_server.h"
#include "esp_log.h"
#include "cJSON.h"
#include "netcfg.h"
#include "board.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_core_dump.h"
#include "esp_flash.h"

static const char PAGE[] =
"<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width'>"
"<title>Hub</title><style>body{font:16px system-ui;margin:16px;max-width:32em}"
"input{font:inherit;width:100%;margin:.3em 0}code{font-size:1.1em}</style>"
"<h2>Hub</h2><p>This display is <code id=id></code>. Look for it in the hub's admin page.</p>"
"<p id=st></p><h3>Hub address</h3>"
"<p>Leave blank to find the hub automatically (mDNS).</p>"
"<form id=f><input id=u placeholder='ws://192.168.1.20:8390/ws'>"
"<button>Save</button></form><p id=msg></p><p><a href=/>WiFi setup</a></p>"
"<p style='font-size:12px;color:#888'>&copy; 2026 Chris Collins &middot; MIT License</p>"
"<script>const $=i=>document.getElementById(i);"
"async function load(){const j=await(await fetch('/api/hub')).json();$('id').textContent=j.id;"
"$('st').textContent=j.status;if(document.activeElement!==$('u'))$('u').value=j.url}"
"$('f').onsubmit=async e=>{e.preventDefault();const j=await(await fetch('/api/hub',"
"{method:'POST',body:JSON.stringify({url:$('u').value.trim()})})).json();"
"$('msg').textContent=j.ok?'Saved. Reconnecting...':j.err;load()};load();setInterval(load,3000)</script>";

static esp_err_t h_page(httpd_req_t *r) { return httpd_resp_send(r, PAGE, sizeof(PAGE) - 1); }

static esp_err_t reply(httpd_req_t *r, cJSON *j)
{
    char *s = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    if (!s) return httpd_resp_send_500(r);
    httpd_resp_set_type(r, "application/json");
    esp_err_t e = httpd_resp_sendstr(r, s);
    free(s);
    return e;
}

static esp_err_t h_get(httpd_req_t *r)
{
    char status[96], url[96];
    hub_status_text(status, sizeof(status));
    hub_get_url(url, sizeof(url));
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "id", hub_device_id());
    cJSON_AddStringToObject(j, "status", status);
    cJSON_AddStringToObject(j, "url", url);
    cJSON_AddBoolToObject(j, "online", hub_status() == HUB_ONLINE);
    return reply(r, j);
}

// {"url":"ws://..."} saves, {"url":""} goes back to finding it.
static esp_err_t h_post(httpd_req_t *r)
{
    char body[160];
    const int len = r->content_len;
    if (len <= 0 || len >= (int)sizeof(body)) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "bad body");
    for (int got = 0; got < len;) {
        const int k = httpd_req_recv(r, body + got, len - got);
        if (k <= 0) return ESP_FAIL;
        got += k;
    }
    body[len] = 0;
    cJSON *in = cJSON_Parse(body);
    const char *url = cJSON_GetStringValue(cJSON_GetObjectItem(in, "url"));
    const esp_err_t e = url ? hub_set_url(url) : ESP_ERR_INVALID_ARG;
    cJSON_Delete(in);
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "ok", e == ESP_OK);
    if (e != ESP_OK)
        cJSON_AddStringToObject(j, "err", e == ESP_ERR_INVALID_ARG ? "the address must start with ws:// or wss://"
                                        : e == ESP_ERR_INVALID_SIZE ? "that address is too long" : "could not save it");
    return reply(r, j);
}

// Getting a dark screen back, one part at a time (see board.h):
// {"do":"backlight"}, {"do":"wake"} or {"do":"reinit"}. GET reports the level.
static esp_err_t h_screen_get(httpd_req_t *r)
{
    cJSON *j = cJSON_CreateObject();
    cJSON_AddNumberToObject(j, "backlight", board_backlight_get());
    const board_lcd_state_t l = board_lcd_state();
    cJSON_AddNumberToObject(j, "refreshes", l.fixes);        // panel resets at a touch, since start
    cJSON_AddNumberToObject(j, "last_fix_s", l.last_fix_s);  // seconds after start
    const board_touch_stats_t t = board_touch_stats();
    cJSON *tj = cJSON_AddObjectToObject(j, "touch");
    cJSON_AddBoolToObject(tj, "ok", t.ok);
    cJSON_AddNumberToObject(tj, "addr", t.addr);
    cJSON_AddNumberToObject(tj, "polls", t.polls);
    cJSON_AddNumberToObject(tj, "reads", t.reads);
    cJSON_AddNumberToObject(tj, "stage", t.stage);
    cJSON_AddStringToObject(tj, "err", esp_err_to_name(t.err));
    cJSON_AddNumberToObject(tj, "failed", t.failed);
    cJSON_AddNumberToObject(tj, "resets", t.resets);
    cJSON_AddNumberToObject(tj, "recovered", t.recovered);
    cJSON_AddNumberToObject(tj, "presses", t.presses);
    cJSON_AddNumberToObject(tj, "held_ms", t.down_since_us ? (esp_timer_get_time() - t.down_since_us) / 1000 : 0);
    cJSON_AddNumberToObject(tj, "x", t.x);
    cJSON_AddNumberToObject(tj, "y", t.y);
    cJSON_AddNumberToObject(j, "up_s", (double)(esp_timer_get_time() / 1000000));
    return reply(r, j);
}

static esp_err_t h_screen_post(httpd_req_t *r)
{
    char body[64] = "";
    const int len = r->content_len < (int)sizeof(body) - 1 ? r->content_len : (int)sizeof(body) - 1;
    for (int got = 0; got < len;) {
        const int k = httpd_req_recv(r, body + got, len - got);
        if (k <= 0) return ESP_FAIL;
        got += k;
    }
    cJSON *in = cJSON_Parse(body);
    const char *what = cJSON_GetStringValue(cJSON_GetObjectItem(in, "do"));
    esp_err_t e = ESP_ERR_INVALID_ARG;
    if (what && !strcmp(what, "backlight")) { board_backlight_cycle(); e = ESP_OK; }
    else if (what && !strcmp(what, "wake")) e = board_lcd_wake();
    else if (what && !strcmp(what, "reinit")) {
        // Setting the 9"'s panel up again while it runs (IDF's DPI init,
        // or the panel's commands with the video paused) left the DSI output
        // stuck until a power cut. A restart sets it all up from the start.
        cJSON_Delete(in);
        httpd_resp_sendstr(r, "{\"ok\":true,\"restarting\":true}");
        vTaskDelay(pdMS_TO_TICKS(300));
        esp_restart();
    }
    else if (what && !strcmp(what, "dump")) {
        // A core dump of every task, then a restart: for a screen that has
        // stopped (GET /api/coredump after it is back).
        cJSON_Delete(in);
        httpd_resp_sendstr(r, "{\"ok\":true,\"restarting\":true}");
        vTaskDelay(pdMS_TO_TICKS(300));
        esp_system_abort("core dump asked for (/api/screen dump)");
    }
    cJSON_Delete(in);
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "ok", e == ESP_OK);
    cJSON_AddStringToObject(j, "result", esp_err_to_name(e));
    return reply(r, j);
}

// The last crash's core dump (ELF), as the board saved it to flash, for
// esp-coredump with the matching firmware's .elf:
//   curl -o core.elf http://<display>/api/coredump
//   esp-coredump info_corefile -t raw -c core.elf build-<board>/home_automation_display.elf
// 404 when there is none. DELETE erases it.
static esp_err_t h_coredump(httpd_req_t *r)
{
    size_t addr = 0, size = 0;
    if (esp_core_dump_image_check() != ESP_OK || esp_core_dump_image_get(&addr, &size) != ESP_OK || !size) {
        httpd_resp_set_status(r, "404 Not Found");
        return httpd_resp_sendstr(r, "no core dump");
    }
    httpd_resp_set_type(r, "application/octet-stream");
    char *buf = malloc(4096);
    if (!buf) return ESP_ERR_NO_MEM;
    esp_err_t err = ESP_OK;
    for (size_t off = 0; off < size && err == ESP_OK;) {
        const size_t n = size - off > 4096 ? 4096 : size - off;
        err = esp_flash_read(NULL, buf, addr + off, n);
        if (err == ESP_OK) err = httpd_resp_send_chunk(r, buf, n);
        off += n;
    }
    free(buf);
    if (err == ESP_OK) err = httpd_resp_send_chunk(r, NULL, 0);
    return err;
}

static esp_err_t h_coredump_delete(httpd_req_t *r)
{
    esp_core_dump_image_erase();
    return httpd_resp_sendstr(r, "erased");
}

void hub_web_start(void)
{
    httpd_handle_t srv = netcfg_httpd();
    if (!srv) return;
    const httpd_uri_t u[] = {
        { .uri = "/hub",     .method = HTTP_GET,  .handler = h_page },
        { .uri = "/api/hub", .method = HTTP_GET,  .handler = h_get  },
        { .uri = "/api/hub", .method = HTTP_POST, .handler = h_post },
        { .uri = "/api/screen", .method = HTTP_GET,  .handler = h_screen_get },
        { .uri = "/api/screen", .method = HTTP_POST, .handler = h_screen_post },
        { .uri = "/api/coredump", .method = HTTP_GET,    .handler = h_coredump },
        { .uri = "/api/coredump", .method = HTTP_DELETE, .handler = h_coredump_delete },
    };
    for (size_t i = 0; i < sizeof(u) / sizeof(u[0]); i++)
        if (httpd_register_uri_handler(srv, &u[i]) != ESP_OK) ESP_LOGW("hub", "could not add %s", u[i].uri);
}

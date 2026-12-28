// The link to the hub. See hub.h; the messages are in docs/protocol.md.
#include "hub.h"
#include "board.h"
#include "sdkconfig.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_mac.h"
#include "esp_websocket_client.h"
#include "cJSON.h"
#include "mdns.h"
#include "nvs.h"
#include "netcfg.h"
#include "ota_priv.h"
#include "alert_priv.h"

static const char *TAG = "hub";

void hub_web_start(void);         // hub_web.c
void hub_video_hello(char *buf, size_t n);   // video.c: what video this display takes

#define PROTO        11          // 2: graph, gauge, weather and media tiles, wide tiles; 3: calc tiles, alerts;
                                    // 4: messages; 5: calendars, signs; 6: signs tiles; 7: ready-made signs;
                                    // 8: to-do lists; 9: video; 10: the glance screen; 11: a seventh page (Recent)
#if CONFIG_HAD_LARGE_SCREEN
#define MAX_MSG      32768          // a long to-do list (80 items) is ~10 KB
#else
#define MAX_MSG      8192           // a full layout is ~3 KB
#endif
#define REDISCOVER_S 30             // offline this long: ask mDNS again (the hub may have moved)

// Static, so it exists before hub_start() and cannot fail to allocate.
static StaticSemaphore_t s_lock_buf;
static SemaphoreHandle_t s_lock;

static SemaphoreHandle_t lock_handle(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);   // first use is from app_main
    return s_lock;
}
#if CONFIG_HAD_LARGE_SCREEN
// On the P4 (and the 7" S3) the model lives in PSRAM, allocated by hub_start(). Kept static,
// its 10 KB pushes the early allocations ESP-Hosted makes from a constructor
// out of the first heap region and into the one still holding the startup
// stack, which corrupts it: a boot loop with a different assert each time.
static hub_layout_t *s_layout_p;
#define s_layout (*s_layout_p)
#else
static hub_layout_t s_layout;
#endif
static char s_id[16];
static char s_url[96];             // what we are connected (or connecting) to
static volatile hub_status_t s_status = HUB_NO_WIFI;
static volatile bool s_url_changed;
static volatile bool s_has_layout;
static volatile int s_identify;
static char s_error[96];
static char s_note[96];
static hub_alert_t s_alert;
static volatile int s_bright = -1, s_dim = 10, s_idle_s = 0;   // -1: the board's default
static volatile bool s_wake;
static int  s_timer_secs;               // a timer asked for by the hub, not yet taken
static char s_timer_name[24];
// The radio stations the hub offers (its options), from the layout.
static struct { char n[24]; char p[48]; } s_radio[HUB_MAX_RADIO];
static int s_nradio;
static volatile bool s_has_alert;
static esp_websocket_client_handle_t s_ws;

void hub_lock(void)   { xSemaphoreTake(lock_handle(), portMAX_DELAY); }
void hub_unlock(void) { xSemaphoreGive(lock_handle()); }
const hub_layout_t *hub_layout(void) { return &s_layout; }
const char *hub_device_id(void) { return s_id; }
hub_status_t hub_status(void) { return s_status; }

// ---------------------------------------------------------------- settings

void hub_get_url(char *buf, size_t n)
{
    buf[0] = 0;
    nvs_handle_t h;
    if (nvs_open("hub", NVS_READONLY, &h) != ESP_OK) return;
    size_t len = n;
    if (nvs_get_str(h, "url", buf, &len) != ESP_OK) buf[0] = 0;
    nvs_close(h);
}

esp_err_t hub_set_url(const char *url)
{
    if (strlen(url) >= sizeof(s_url)) return ESP_ERR_INVALID_SIZE;
    if (url[0] && strncmp(url, "ws://", 5) && strncmp(url, "wss://", 6)) return ESP_ERR_INVALID_ARG;
    nvs_handle_t h;
    esp_err_t e = nvs_open("hub", NVS_READWRITE, &h);
    if (e != ESP_OK) return e;
    e = url[0] ? nvs_set_str(h, "url", url) : nvs_erase_key(h, "url");
    if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    if (e == ESP_OK) s_url_changed = true;
    return e;
}

void hub_status_text(char *buf, size_t n)
{
    // "ws://192.168.1.20:8390/ws" -> "192.168.1.20:8390"
    char host[64] = "";
    const char *p = strstr(s_url, "://");
    if (p) {
        snprintf(host, sizeof(host), "%s", p + 3);
        char *slash = strchr(host, '/');
        if (slash) *slash = 0;
    }
    switch (s_status) {
    case HUB_NO_WIFI:    snprintf(buf, n, "hub: waiting for WiFi"); break;
    case HUB_SEARCHING:  snprintf(buf, n, "looking for the hub on the network"); break;
    case HUB_CONNECTING: snprintf(buf, n, "connecting to the hub at %s", host); break;
    case HUB_ONLINE:     snprintf(buf, n, "hub %s", host); break;
    }
}

int hub_take_identify(void) { int s = s_identify; s_identify = 0; return s; }

bool hub_take_error(char *buf, size_t n)
{
    hub_lock();
    const bool any = s_error[0] != 0;
    if (any) snprintf(buf, n, "%s", s_error);
    s_error[0] = 0;
    hub_unlock();
    return any;
}

bool hub_take_note(char *buf, size_t n)
{
    hub_lock();
    const bool any = s_note[0] != 0;
    if (any) snprintf(buf, n, "%s", s_note);
    s_note[0] = 0;
    hub_unlock();
    return any;
}

// ---------------------------------------------------------------- from the hub

static void copy_str(char *dst, size_t n, const cJSON *j)
{
    snprintf(dst, n, "%s", cJSON_IsString(j) ? j->valuestring : "");
}

static float num_or(const cJSON *j, float dflt)
{
    return cJSON_IsNumber(j) ? (float)j->valuedouble : dflt;
}

static void on_screen(const cJSON *j);

static void cal_forget(void);
static void todo_forget(void);
static void presets_from(const cJSON *layout);

static void on_layout(const cJSON *m)
{
    hub_lock();
    cal_forget();                       // the hub sends each calendar tile's events again
    todo_forget();                      // and each to-do tile's items
    presets_from(m);
    hub_layout_t *L = &s_layout;
    const uint32_t gen = L->gen + 1;
    memset(L, 0, sizeof(*L));
    L->gen = gen;
    copy_str(L->title, sizeof(L->title), cJSON_GetObjectItem(m, "title"));
    copy_str(L->msg, sizeof(L->msg), cJSON_GetObjectItem(m, "msg"));
    const cJSON *page;
    cJSON_ArrayForEach(page, cJSON_GetObjectItem(m, "pages")) {
        if (L->npages >= HUB_MAX_PAGES) break;
        copy_str(L->page[L->npages], HUB_PAGE_NAME_LEN, cJSON_GetObjectItem(page, "n"));
        L->recent[L->npages] = num_or(cJSON_GetObjectItem(page, "rc"), 0) > 0;
        const cJSON *t;
        cJSON_ArrayForEach(t, cJSON_GetObjectItem(page, "tiles")) {
            if (L->ntiles >= HUB_MAX_TILES) break;
            const char *k = cJSON_GetStringValue(cJSON_GetObjectItem(t, "k"));
            hub_tile_t *T = &L->tiles[L->ntiles];
            if (!k) continue;
            if (!strcmp(k, "light"))        T->kind = HUB_LIGHT;
            else if (!strcmp(k, "switch"))  T->kind = HUB_SWITCH;
            else if (!strcmp(k, "sensor"))  T->kind = HUB_SENSOR;
            else if (!strcmp(k, "climate")) T->kind = HUB_CLIMATE;
            else if (!strcmp(k, "button"))  T->kind = HUB_BUTTON;
            else if (!strcmp(k, "graph"))   T->kind = HUB_GRAPH;
            else if (!strcmp(k, "gauge"))   T->kind = HUB_GAUGE;
            else if (!strcmp(k, "weather")) T->kind = HUB_WEATHER;
            else if (!strcmp(k, "media"))   T->kind = HUB_MEDIA;
            else if (!strcmp(k, "calc"))    T->kind = HUB_BUTTON;
            else if (!strcmp(k, "speaker")) T->kind = HUB_BUTTON;
            else if (!strcmp(k, "clock"))   T->kind = HUB_BUTTON;
            else if (!strcmp(k, "messages")) T->kind = HUB_BUTTON;
            else if (!strcmp(k, "calendar")) T->kind = HUB_CALENDAR;
            else if (!strcmp(k, "todo"))     T->kind = HUB_TODO;
            else if (!strcmp(k, "signs"))    T->kind = HUB_BUTTON;
            else if (!strcmp(k, "video"))    T->kind = HUB_BUTTON;     // tap: the hub sends its video
            else continue;              // a kind this firmware does not know: skip it
            T->tool = !strcmp(k, "calc") ? HUB_TOOL_CALC : !strcmp(k, "speaker") ? HUB_TOOL_SPEAKER
                    : !strcmp(k, "clock") ? HUB_TOOL_CLOCK : !strcmp(k, "messages") ? HUB_TOOL_MSGS
                    : !strcmp(k, "signs") ? HUB_TOOL_SIGNS : HUB_TOOL_NONE;
            T->extra = -1;
            if (T->kind >= HUB_GRAPH && T->kind <= HUB_MEDIA) {
                // The newer tiles keep more than the state: give them a slot,
                // or draw them as a plain sensor if there are none left.
                if (L->nextra < HUB_MAX_EXTRA) {
                    T->extra = L->nextra++;
                    hub_extra_t *X = &L->extra[T->extra];
                    if (T->kind == HUB_GRAPH) {
                        X->graph.hours = (uint16_t)num_or(cJSON_GetObjectItem(t, "h"), 24);
                    } else if (T->kind == HUB_GAUGE) {
                        X->gauge.lo = num_or(cJSON_GetObjectItem(t, "lo"), 0);
                        X->gauge.hi = num_or(cJSON_GetObjectItem(t, "hi"), 100);
                        if (X->gauge.hi <= X->gauge.lo) X->gauge.hi = X->gauge.lo + 1;
                        X->gauge.wn = num_or(cJSON_GetObjectItem(t, "wn"), NAN);
                        X->gauge.bd = num_or(cJSON_GetObjectItem(t, "bd"), NAN);
                    }
                } else {
                    T->kind = HUB_SENSOR;
                }
            }
            const float w = num_or(cJSON_GetObjectItem(t, "w"), 1);
            T->span = w >= 4 && (T->kind == HUB_CALENDAR || T->kind == HUB_TODO) ? 4 : w >= 2 ? 2 : 1;
            T->days = (uint8_t)num_or(cJSON_GetObjectItem(t, "d"), 1);
            if (T->kind == HUB_CLIMATE) T->span = 2;    // older hubs do not say
            const char *ic = cJSON_GetStringValue(cJSON_GetObjectItem(t, "ic"));
            T->icon = !ic ? HUB_IC_POWER : !strcmp(ic, "fan") ? HUB_IC_FAN : !strcmp(ic, "cover") ? HUB_IC_COVER
                    : !strcmp(ic, "bell") ? HUB_IC_BELL : !strcmp(ic, "lock") ? HUB_IC_LOCK
                    : !strcmp(ic, "play") ? HUB_IC_PLAY : !strcmp(ic, "calc") ? HUB_IC_CALC : HUB_IC_POWER;
            if (T->tool == HUB_TOOL_CALC) T->icon = HUB_IC_CALC;
            if (T->tool == HUB_TOOL_SPEAKER) T->icon = HUB_IC_SPEAKER;
            if (T->tool == HUB_TOOL_CLOCK) T->icon = HUB_IC_CLOCK;
            if (T->tool == HUB_TOOL_MSGS) T->icon = HUB_IC_MSG;
            if (T->tool == HUB_TOOL_SIGNS) T->icon = HUB_IC_SIGN;
            if (!strcmp(k, "video")) T->icon = HUB_IC_VIDEO;
            copy_str(T->entity, sizeof(T->entity), cJSON_GetObjectItem(t, "e"));
            copy_str(T->name, sizeof(T->name), cJSON_GetObjectItem(t, "n"));
            T->dimmable = cJSON_IsTrue(cJSON_GetObjectItem(t, "dim"));
            T->page = L->npages;
            T->cur = T->tgt = T->num = NAN;
            T->hum = T->vol = -1;
            L->ntiles++;
        }
        L->npages++;
    }
    L->active = -1;                     // an "active" message follows
    const cJSON *sc;
    // The house's time zone (POSIX form), so clocks and alarms are local.
    const char *tz = cJSON_GetStringValue(cJSON_GetObjectItem(m, "tz"));
    if (tz && tz[0] && strlen(tz) < 64) {
        const char *cur = getenv("TZ");
        if (!cur || strcmp(cur, tz)) { setenv("TZ", tz, 1); tzset(); ESP_LOGI(TAG, "time zone %s", tz); }
    }
    on_screen(cJSON_GetObjectItem(m, "scr"));
    s_nradio = 0;
    const cJSON *st;
    cJSON_ArrayForEach(st, cJSON_GetObjectItem(m, "radio")) {
        if (s_nradio >= HUB_MAX_RADIO) break;
        copy_str(s_radio[s_nradio].n, sizeof(s_radio[0].n), cJSON_GetObjectItem(st, "n"));
        copy_str(s_radio[s_nradio].p, sizeof(s_radio[0].p), cJSON_GetObjectItem(st, "p"));
        if (s_radio[s_nradio].p[0] == '/') s_nradio++;
    }
    cJSON_ArrayForEach(sc, cJSON_GetObjectItem(m, "scenes")) {
        if (L->nscenes >= HUB_MAX_SCENES) break;
        hub_scene_t *S = &L->scenes[L->nscenes];
        copy_str(S->id, sizeof(S->id), cJSON_GetObjectItem(sc, "id"));
        copy_str(S->name, sizeof(S->name), cJSON_GetObjectItem(sc, "n"));
        S->locked = cJSON_IsTrue(cJSON_GetObjectItem(sc, "lk"));
        if (S->id[0]) L->nscenes++;
    }
    hub_unlock();
    s_has_layout = true;
    if (s_status == HUB_CONNECTING) s_status = HUB_ONLINE;
    ESP_LOGI(TAG, "layout \"%s\": %d pages, %d tiles", L->title, L->npages, L->ntiles);
    ota_mark_good();                    // a new image that got this far works
}

static void on_state(const cJSON *m)
{
    const char *e = cJSON_GetStringValue(cJSON_GetObjectItem(m, "e"));
    if (!e) return;
    hub_lock();
    for (int i = 0; i < s_layout.ntiles; i++) {
        hub_tile_t *T = &s_layout.tiles[i];
        if (strcmp(T->entity, e)) continue;
        T->ok = cJSON_IsTrue(cJSON_GetObjectItem(m, "ok"));
        T->on = cJSON_IsTrue(cJSON_GetObjectItem(m, "on"));
        T->bri = (uint8_t)num_or(cJSON_GetObjectItem(m, "bri"), T->on ? 100 : 0);
        copy_str(T->txt, sizeof(T->txt), cJSON_GetObjectItem(m, "txt"));
        copy_str(T->val, sizeof(T->val), cJSON_GetObjectItem(m, "val"));
        copy_str(T->unit, sizeof(T->unit), cJSON_GetObjectItem(m, "unit"));
        T->lvl = (uint8_t)num_or(cJSON_GetObjectItem(m, "lvl"), 0);
        T->cur = num_or(cJSON_GetObjectItem(m, "cur"), NAN);
        T->tgt = num_or(cJSON_GetObjectItem(m, "tgt"), NAN);
        T->tmin = num_or(cJSON_GetObjectItem(m, "min"), 7);
        T->tmax = num_or(cJSON_GetObjectItem(m, "max"), 35);
        T->step = num_or(cJSON_GetObjectItem(m, "step"), 0.5f);
        copy_str(T->mode, sizeof(T->mode), cJSON_GetObjectItem(m, "mode"));
        copy_str(T->act, sizeof(T->act), cJSON_GetObjectItem(m, "act"));
        T->nmodes = 0;
        const cJSON *x;
        cJSON_ArrayForEach(x, cJSON_GetObjectItem(m, "modes")) {
            if (T->nmodes >= HUB_MAX_MODES) break;
            copy_str(T->modes[T->nmodes++], sizeof(T->modes[0]), x);
        }
        T->num = num_or(cJSON_GetObjectItem(m, "num"), NAN);
        copy_str(T->cond, sizeof(T->cond), cJSON_GetObjectItem(m, "cond"));
        T->hum = (int8_t)num_or(cJSON_GetObjectItem(m, "hum"), -1);
        copy_str(T->wind, sizeof(T->wind), cJSON_GetObjectItem(m, "wind"));
        T->vol = (int8_t)num_or(cJSON_GetObjectItem(m, "vol"), -1);
        if (T->kind == HUB_MEDIA && T->extra >= 0) {
            hub_extra_t *X = &s_layout.extra[T->extra];
            copy_str(X->media.ti, sizeof(X->media.ti), cJSON_GetObjectItem(m, "ti"));
            copy_str(X->media.ar, sizeof(X->media.ar), cJSON_GetObjectItem(m, "ar"));
        }
        T->seq++;
    }
    hub_unlock();
}

// A graph's history ("hist") or a weather tile's forecast ("fc").
static void on_extra(const cJSON *m, bool hist)
{
    const char *e = cJSON_GetStringValue(cJSON_GetObjectItem(m, "e"));
    if (!e) return;
    hub_lock();
    for (int i = 0; i < s_layout.ntiles; i++) {
        hub_tile_t *T = &s_layout.tiles[i];
        if (strcmp(T->entity, e) || T->extra < 0) continue;
        hub_extra_t *X = &s_layout.extra[T->extra];
        const cJSON *x;
        if (hist && T->kind == HUB_GRAPH) {
            X->graph.n = 0;
            cJSON_ArrayForEach(x, cJSON_GetObjectItem(m, "v")) {
                if (X->graph.n >= HUB_HIST_POINTS) break;
                X->graph.v[X->graph.n++] = num_or(x, NAN);
            }
            X->graph.lo = num_or(cJSON_GetObjectItem(m, "lo"), NAN);
            X->graph.hi = num_or(cJSON_GetObjectItem(m, "hi"), NAN);
        } else if (!hist && T->kind == HUB_WEATHER) {
            X->weather.nd = 0;
            cJSON_ArrayForEach(x, cJSON_GetObjectItem(m, "d")) {
                if (X->weather.nd >= HUB_FORECAST_DAYS) break;
                hub_day_t *D = &X->weather.day[X->weather.nd++];
                copy_str(D->d, sizeof(D->d), cJSON_GetObjectItem(x, "d"));
                copy_str(D->c, sizeof(D->c), cJSON_GetObjectItem(x, "c"));
                D->hi = num_or(cJSON_GetObjectItem(x, "hi"), NAN);
                D->lo = num_or(cJSON_GetObjectItem(x, "lo"), NAN);
            }
        } else {
            continue;
        }
        T->seq++;
    }
    hub_unlock();
}

// http://host:port of the hub we are connected to, for files it serves.
static void hub_base(char *base, size_t n)
{
    const char *u = s_url, *scheme = "http://";
    if (!strncmp(u, "ws://", 5)) u += 5;
    else if (!strncmp(u, "wss://", 6)) { u += 6; scheme = "https://"; }
    const char *slash = strchr(u, '/');
    const int hostlen = slash ? (int)(slash - u) : (int)strlen(u);
    snprintf(base, n, "%s%.*s", scheme, hostlen, u);
}

// Screen settings, in the layout's "scr" or a "scr" message of their own.
static void on_screen(const cJSON *j)
{
    if (!cJSON_IsObject(j)) return;
    if (cJSON_GetObjectItem(j, "b")) s_bright = (int)num_or(cJSON_GetObjectItem(j, "b"), 80);
    if (cJSON_GetObjectItem(j, "dim")) s_dim = (int)num_or(cJSON_GetObjectItem(j, "dim"), 10);
    if (cJSON_GetObjectItem(j, "idle")) s_idle_s = (int)num_or(cJSON_GetObjectItem(j, "idle"), 0);
}

void hub_screen(int *bright, int *dim, int *idle_s) { *bright = s_bright; *dim = s_dim; *idle_s = s_idle_s; }
bool hub_take_wake(void) { const bool w = s_wake; s_wake = false; return w; }

// An alert: the banner for the dashboard, the sound and speech for alert.c.
static void on_alert(const cJSON *m)
{
    hub_lock();
    copy_str(s_alert.title, sizeof(s_alert.title), cJSON_GetObjectItem(m, "ttl"));
    copy_str(s_alert.msg, sizeof(s_alert.msg), cJSON_GetObjectItem(m, "msg"));
    s_alert.seconds = (int)num_or(cJSON_GetObjectItem(m, "s"), 15);
    s_has_alert = s_alert.title[0] || s_alert.msg[0];
    hub_unlock();
    const char *snd = cJSON_GetStringValue(cJSON_GetObjectItem(m, "snd"));
    const char *path = cJSON_GetStringValue(cJSON_GetObjectItem(m, "path"));
    char url[160] = "";
    if (path && path[0] == '/') {
        char base[96];
        hub_base(base, sizeof(base));
        snprintf(url, sizeof(url), "%s%s", base, path);
    }
    if ((snd && snd[0]) || url[0])
        alert_play(snd, url, (int)num_or(cJSON_GetObjectItem(m, "vol"), 70));
}

// The hub starts or stops the radio here (an automation, or another display).
static void on_play(const cJSON *m)
{
    const char *path = cJSON_GetStringValue(cJSON_GetObjectItem(m, "p"));
    const char *name = cJSON_GetStringValue(cJSON_GetObjectItem(m, "n"));
    if (cJSON_GetObjectItem(m, "vol")) alert_set_volume((int)num_or(cJSON_GetObjectItem(m, "vol"), 70), false);
    if (!path || path[0] != '/') return;
    char base[96], url[160];
    hub_base(base, sizeof(base));
    snprintf(url, sizeof(url), "%s%s", base, path);
    alert_stream(url, name ? name : "Radio");
}

// The hub sends a video converted for this display (video.c plays it).
static void on_video(const cJSON *m)
{
    const char *path = cJSON_GetStringValue(cJSON_GetObjectItem(m, "p"));
    const char *name = cJSON_GetStringValue(cJSON_GetObjectItem(m, "n"));
    if (!path) return;
    char url[256];
    if (path[0] == '/') {
        char base[96];
        hub_base(base, sizeof(base));
        snprintf(url, sizeof(url), "%s%s", base, path);
    } else if (!strncmp(path, "http://", 7) || !strncmp(path, "https://", 8)) {
        snprintf(url, sizeof(url), "%s", path);     // an MJPEG AVI served by something else
    } else {
        return;
    }
    const cJSON *vol = cJSON_GetObjectItem(m, "vol");
    if (!hub_video_play(url, name ? name : "Video", cJSON_IsNumber(vol) ? (int)vol->valuedouble : -1))
        hub_post_error("Cannot play video now");
}

int  hub_speaker_volume(void) { return alert_volume(); }
void hub_speaker_set_volume(int v, bool save) { alert_set_volume(v, save); }
void hub_speaker_test(const char *snd) { alert_play(snd, "", 100); }
void hub_speaker_sound(const char *snd, int vol) { alert_play(snd, "", vol); }

bool hub_take_timer(int *secs, char *name, size_t n)
{
    if (!s_timer_secs) return false;
    hub_lock();
    *secs = s_timer_secs;
    snprintf(name, n, "%s", s_timer_name);
    s_timer_secs = 0;
    hub_unlock();
    return true;
}
int  hub_radio_count(void) { return s_nradio; }
const char *hub_radio_name(int i) { return i >= 0 && i < s_nradio ? s_radio[i].n : ""; }
void hub_radio_stop(void) { alert_stream_stop(); }
const char *hub_radio_playing(void) { return alert_streaming(); }

bool hub_radio_play(int i)
{
    if (i < 0 || i >= s_nradio) return false;
    char base[96], url[160];
    hub_base(base, sizeof(base));
    snprintf(url, sizeof(url), "%s%s", base, s_radio[i].p);
    return alert_stream(url, s_radio[i].n);
}

bool hub_speaker_say(const char *text)
{
    char buf[200];
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "t", "say");
    cJSON_AddStringToObject(j, "msg", text);
    const bool ok = cJSON_PrintPreallocated(j, buf, sizeof(buf), false) && hub_send_raw(buf, strlen(buf));
    cJSON_Delete(j);
    return ok;
}

bool hub_take_alert(hub_alert_t *a)
{
    if (!s_has_alert) return false;
    hub_lock();
    *a = s_alert;
    s_has_alert = false;
    hub_unlock();
    return true;
}

// ---------------------------------------------------------------- messages

// The list, and popups and closings waiting for the dashboard. Allocated by
// hub_start (PSRAM on the P4), so no static memory: see s_layout_p.
#define MAX_POP 4
typedef struct {
    hub_msg_t   list[HUB_MAX_MSGS];
    int         n;
    uint32_t    seq;
    hub_popup_t pop[MAX_POP];
    int         npop;
    char        unpop[MAX_POP][24];
    int         nunpop;
} msgs_t;
static msgs_t *s_msgs;

static void msg_from(hub_msg_t *d, const cJSON *j)
{
    memset(d, 0, sizeof(*d));
    copy_str(d->id, sizeof(d->id), cJSON_GetObjectItem(j, "id"));
    copy_str(d->title, sizeof(d->title), cJSON_GetObjectItem(j, "ttl"));
    copy_str(d->text, sizeof(d->text), cJSON_GetObjectItem(j, "msg"));
    const cJSON *ts = cJSON_GetObjectItem(j, "ts");
    d->ts = cJSON_IsNumber(ts) ? (uint32_t)ts->valuedouble : 0;     // not num_or: a float loses seconds
    const int sv = (int)num_or(cJSON_GetObjectItem(j, "sv"), 0);
    d->sv = sv < 0 ? 0 : sv > 3 ? 3 : sv;
    d->ack = num_or(cJSON_GetObjectItem(j, "ack"), 0) != 0;
    d->acked = num_or(cJSON_GetObjectItem(j, "ad"), 0) != 0;
}

static void on_msgs(const cJSON *m)
{
    if (!s_msgs) return;
    hub_lock();
    s_msgs->n = 0;
    const cJSON *j;
    cJSON_ArrayForEach(j, cJSON_GetObjectItem(m, "l")) {
        if (s_msgs->n >= HUB_MAX_MSGS) break;
        msg_from(&s_msgs->list[s_msgs->n++], j);
    }
    s_msgs->seq++;
    hub_unlock();
}

static void on_pop(const cJSON *m)
{
    if (!s_msgs) return;
    hub_lock();
    if (s_msgs->npop == MAX_POP) {          // the oldest waiting gives way
        memmove(&s_msgs->pop[0], &s_msgs->pop[1], sizeof(hub_popup_t) * (MAX_POP - 1));
        s_msgs->npop--;
    }
    hub_popup_t *p = &s_msgs->pop[s_msgs->npop++];
    msg_from(&p->m, m);
    p->seconds = (int)num_or(cJSON_GetObjectItem(m, "s"), 15);
    copy_str(p->snd, sizeof(p->snd), cJSON_GetObjectItem(m, "snd"));
    p->vol = (int)num_or(cJSON_GetObjectItem(m, "vol"), 100);
    char snd[12];
    snprintf(snd, sizeof(snd), "%s", p->snd);
    const int vol = p->vol;
    hub_unlock();
    // The sound (or speech) now, as for an alert.
    const char *path = cJSON_GetStringValue(cJSON_GetObjectItem(m, "path"));
    char url[160] = "";
    if (path && path[0] == '/') {
        char base[96];
        hub_base(base, sizeof(base));
        snprintf(url, sizeof(url), "%s%s", base, path);
    }
    if (snd[0] || url[0]) alert_play(snd, url, vol);
}

static void on_unpop(const cJSON *m)
{
    if (!s_msgs) return;
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(m, "id"));
    if (!id) return;
    hub_lock();
    // Not shown yet: drop it. Shown: the dashboard closes it.
    for (int i = 0; i < s_msgs->npop; i++)
        if (!strcmp(s_msgs->pop[i].m.id, id)) {
            memmove(&s_msgs->pop[i], &s_msgs->pop[i + 1], sizeof(hub_popup_t) * (s_msgs->npop - i - 1));
            s_msgs->npop--;
            i--;
        }
    if (s_msgs->nunpop < MAX_POP) snprintf(s_msgs->unpop[s_msgs->nunpop++], 24, "%s", id);
    hub_unlock();
}

int hub_msgs(hub_msg_t *out, int max)
{
    if (!s_msgs) return 0;
    hub_lock();
    const int n = s_msgs->n < max ? s_msgs->n : max;
    memcpy(out, s_msgs->list, sizeof(hub_msg_t) * n);
    hub_unlock();
    return n;
}

uint32_t hub_msgs_seq(void) { return s_msgs ? s_msgs->seq : 0; }

bool hub_take_popup(hub_popup_t *p)
{
    if (!s_msgs || !s_msgs->npop) return false;
    hub_lock();
    const bool any = s_msgs->npop > 0;
    if (any) {
        *p = s_msgs->pop[0];
        memmove(&s_msgs->pop[0], &s_msgs->pop[1], sizeof(hub_popup_t) * (s_msgs->npop - 1));
        s_msgs->npop--;
    }
    hub_unlock();
    return any;
}

bool hub_take_unpop(char *id, size_t n)
{
    if (!s_msgs || !s_msgs->nunpop) return false;
    hub_lock();
    const bool any = s_msgs->nunpop > 0;
    if (any) {
        snprintf(id, n, "%s", s_msgs->unpop[0]);
        memmove(s_msgs->unpop[0], s_msgs->unpop[1], 24 * (s_msgs->nunpop - 1));
        s_msgs->nunpop--;
    }
    hub_unlock();
    return any;
}

bool hub_msg_ack(const char *id)
{
    char buf[80];
    const int n = snprintf(buf, sizeof(buf), "{\"t\":\"ack\",\"id\":\"%.23s\"}", id);
    if (!hub_send_raw(buf, n)) return false;
    // Shown at once; the hub's new list confirms it.
    hub_lock();
    for (int i = 0; s_msgs && i < s_msgs->n; i++)
        if (!strcmp(s_msgs->list[i].id, id)) { s_msgs->list[i].acked = true; s_msgs->seq++; }
    hub_unlock();
    return true;
}

bool hub_msg_remove(const char *id)
{
    char buf[80];
    const int n = snprintf(buf, sizeof(buf), "{\"t\":\"del\",\"id\":\"%.23s\"}", id);
    if (!hub_send_raw(buf, n)) return false;
    // Gone at once; the hub's new list confirms it.
    hub_lock();
    const bool acked = !strcmp(id, "acked");
    for (int i = 0; s_msgs && i < s_msgs->n; i++)
        if (acked ? s_msgs->list[i].acked : !strcmp(s_msgs->list[i].id, id)) {
            memmove(&s_msgs->list[i], &s_msgs->list[i + 1], sizeof(hub_msg_t) * (s_msgs->n - i - 1));
            s_msgs->n--;
            i--;
            s_msgs->seq++;
        }
    hub_unlock();
    return true;
}

// ---------------------------------------------------------------- calendars and signs

typedef struct {
    char        e[HUB_ENTITY_LEN];
    char        names[4][24];
    hub_event_t ev[HUB_CAL_EVENTS];
    int         n;
} cal_t;
typedef struct {
    cal_t      cal[HUB_MAX_CALS];
    int        ncal;
    uint32_t   seq;
    hub_sign_t sign[HUB_MAX_SIGNS];
    int        nsign;
    uint32_t   sseq;
    hub_preset_t preset[HUB_MAX_PRESETS];
    int        npreset;
    bool       here;                    // the hub can put a sign on this display only
} calsigns_t;
static calsigns_t *s_cs;

static uint32_t u32_of(const cJSON *j, uint32_t dflt)
{
    return cJSON_IsNumber(j) ? (uint32_t)j->valuedouble : dflt;
}

static void on_cal(const cJSON *m)
{
    const char *e = cJSON_GetStringValue(cJSON_GetObjectItem(m, "e"));
    if (!s_cs || !e) return;
    hub_lock();
    int k = 0;
    while (k < s_cs->ncal && strcmp(s_cs->cal[k].e, e)) k++;
    if (k == HUB_MAX_CALS) k = 0;                   // more calendar tiles than room: the first gives way
    if (k == s_cs->ncal) s_cs->ncal++;
    cal_t *C = &s_cs->cal[k];
    memset(C, 0, sizeof(*C));
    snprintf(C->e, sizeof(C->e), "%s", e);
    int i = 0;
    const cJSON *j;
    cJSON_ArrayForEach(j, cJSON_GetObjectItem(m, "cn")) {
        if (i >= 4) break;
        copy_str(C->names[i++], 24, j);
    }
    cJSON_ArrayForEach(j, cJSON_GetObjectItem(m, "l")) {
        if (C->n >= HUB_CAL_EVENTS) break;
        hub_event_t *E = &C->ev[C->n++];
        E->s = u32_of(cJSON_GetObjectItem(j, "s"), 0);
        E->e = u32_of(cJSON_GetObjectItem(j, "e"), E->s);
        copy_str(E->t, sizeof(E->t), cJSON_GetObjectItem(j, "t"));
        copy_str(E->loc, sizeof(E->loc), cJSON_GetObjectItem(j, "l"));
        E->c = (uint8_t)num_or(cJSON_GetObjectItem(j, "c"), 0) & 3;
        E->allday = num_or(cJSON_GetObjectItem(j, "a"), 0) != 0;
    }
    s_cs->seq++;
    hub_unlock();
}

int hub_cal_events(const char *entity, hub_event_t *out, int max, char names[4][24])
{
    if (!s_cs) return -1;
    int n = -1;
    hub_lock();
    for (int k = 0; k < s_cs->ncal; k++) {
        if (strcmp(s_cs->cal[k].e, entity)) continue;
        n = s_cs->cal[k].n < max ? s_cs->cal[k].n : max;
        memcpy(out, s_cs->cal[k].ev, sizeof(hub_event_t) * n);
        if (names) memcpy(names, s_cs->cal[k].names, sizeof(s_cs->cal[k].names));
    }
    hub_unlock();
    return n;                                       // -1: nothing received yet
}

uint32_t hub_cal_seq(void) { return s_cs ? s_cs->seq : 0; }

// With the lock held.
static void cal_forget(void)
{
    if (!s_cs) return;
    s_cs->ncal = 0;
    s_cs->seq++;
}

// ---------------------------------------------------------------- to-do lists

typedef struct {
    char       e[HUB_ENTITY_LEN];
    char       names[4][24];
    char       lists[4][HUB_ENTITY_LEN];
    hub_todo_t it[HUB_TODO_ITEMS];
    int        n;
    int        open, more;          // open items in all; open ones the hub left out
} todo_list_t;
typedef struct {
    todo_list_t l[HUB_MAX_TODOS];
    int         n;
    uint32_t    seq;
} todos_t;
static todos_t *s_todo;

static void on_todo(const cJSON *m)
{
    const char *e = cJSON_GetStringValue(cJSON_GetObjectItem(m, "e"));
    if (!s_todo || !e) return;
    hub_lock();
    int k = 0;
    while (k < s_todo->n && strcmp(s_todo->l[k].e, e)) k++;
    if (k == HUB_MAX_TODOS) k = 0;                  // more to-do tiles than room: the first gives way
    if (k == s_todo->n) s_todo->n++;
    todo_list_t *L = &s_todo->l[k];
    memset(L, 0, sizeof(*L));
    snprintf(L->e, sizeof(L->e), "%s", e);
    int i = 0;
    const cJSON *j;
    cJSON_ArrayForEach(j, cJSON_GetObjectItem(m, "cn")) {
        if (i >= 4) break;
        copy_str(L->names[i++], 24, j);
    }
    i = 0;
    cJSON_ArrayForEach(j, cJSON_GetObjectItem(m, "ce")) {
        if (i >= 4) break;
        copy_str(L->lists[i++], HUB_ENTITY_LEN, j);
    }
    if (!L->lists[0][0]) snprintf(L->lists[0], HUB_ENTITY_LEN, "%s", e);
    cJSON_ArrayForEach(j, cJSON_GetObjectItem(m, "l")) {
        if (L->n >= HUB_TODO_ITEMS) break;
        hub_todo_t *T = &L->it[L->n];
        copy_str(T->id, sizeof(T->id), cJSON_GetObjectItem(j, "i"));
        copy_str(T->t, sizeof(T->t), cJSON_GetObjectItem(j, "t"));
        if (!T->id[0]) continue;
        T->due = u32_of(cJSON_GetObjectItem(j, "d"), 0);
        T->st = (uint8_t)num_or(cJSON_GetObjectItem(j, "s"), 0);
        T->c = (uint8_t)num_or(cJSON_GetObjectItem(j, "c"), 0) & 3;
        T->allday = num_or(cJSON_GetObjectItem(j, "a"), 0) != 0;
        T->prio = num_or(cJSON_GetObjectItem(j, "p"), 0) != 0;
        L->n++;
    }
    int open = 0;
    for (int i = 0; i < L->n; i++) open += L->it[i].st == 0;
    L->open = (int)num_or(cJSON_GetObjectItem(m, "o"), open);
    // Left out by the hub, plus any beyond HUB_TODO_ITEMS here.
    L->more = L->open - open > 0 ? L->open - open : 0;
    s_todo->seq++;
    hub_unlock();
}

int hub_todo_items(const char *entity, hub_todo_t *out, int max, char names[4][24],
                   char lists[4][HUB_ENTITY_LEN])
{
    if (!s_todo) return -1;
    int n = -1;
    hub_lock();
    for (int k = 0; k < s_todo->n; k++) {
        const todo_list_t *L = &s_todo->l[k];
        if (strcmp(L->e, entity)) continue;
        n = L->n < max ? L->n : max;
        memcpy(out, L->it, sizeof(hub_todo_t) * n);
        if (names) memcpy(names, L->names, sizeof(L->names));
        if (lists) memcpy(lists, L->lists, sizeof(L->lists));
    }
    hub_unlock();
    return n;                                       // -1: nothing received yet
}

bool hub_todo_totals(const char *entity, int *open, int *more)
{
    if (!s_todo) return false;
    bool found = false;
    hub_lock();
    for (int k = 0; k < s_todo->n && !found; k++) {
        const todo_list_t *L = &s_todo->l[k];
        if (strcmp(L->e, entity)) continue;
        *open = L->open;
        *more = L->more;
        found = true;
    }
    hub_unlock();
    return found;
}

uint32_t hub_todo_seq(void) { return s_todo ? s_todo->seq : 0; }

// With the lock held.
static void todo_forget(void)
{
    if (!s_todo) return;
    s_todo->n = 0;
    s_todo->seq++;
}

static void on_signs(const cJSON *m)
{
    if (!s_cs) return;
    hub_lock();
    s_cs->nsign = 0;
    const cJSON *j;
    cJSON_ArrayForEach(j, cJSON_GetObjectItem(m, "l")) {
        if (s_cs->nsign >= HUB_MAX_SIGNS) break;
        hub_sign_t *S = &s_cs->sign[s_cs->nsign++];
        memset(S, 0, sizeof(*S));
        copy_str(S->id, sizeof(S->id), cJSON_GetObjectItem(j, "id"));
        copy_str(S->title, sizeof(S->title), cJSON_GetObjectItem(j, "ttl"));
        copy_str(S->snd, sizeof(S->snd), cJSON_GetObjectItem(j, "snd"));
        S->banner = num_or(cJSON_GetObjectItem(j, "lay"), 0) == 1;
        S->pulse = num_or(cJSON_GetObjectItem(j, "pl"), 0) != 0;
        S->bg = u32_of(cJSON_GetObjectItem(j, "bg"), 0x111315);
        S->fg = u32_of(cJSON_GetObjectItem(j, "fg"), 0xffffff);
        S->ac = u32_of(cJSON_GetObjectItem(j, "ac"), 0x9e9e9e);
        S->end = u32_of(cJSON_GetObjectItem(j, "end"), 0);
        S->vol = (int)num_or(cJSON_GetObjectItem(j, "vol"), 100);
        const cJSON *l;
        cJSON_ArrayForEach(l, cJSON_GetObjectItem(j, "ln")) {
            if (S->nln >= 4) break;
            hub_sign_line_t *L = &S->ln[S->nln++];
            copy_str(L->t, sizeof(L->t), cJSON_GetObjectItem(l, "t"));
            L->z = (uint8_t)num_or(cJSON_GetObjectItem(l, "z"), 2);
            L->a = (uint8_t)num_or(cJSON_GetObjectItem(l, "a"), 1);
            const cJSON *c = cJSON_GetObjectItem(l, "c");
            L->c = cJSON_IsNumber(c) ? (int32_t)c->valuedouble : -1;
        }
    }
    s_cs->sseq++;
    hub_unlock();
}

int hub_signs(hub_sign_t *out, int max)
{
    if (!s_cs) return 0;
    hub_lock();
    const int n = s_cs->nsign < max ? s_cs->nsign : max;
    memcpy(out, s_cs->sign, sizeof(hub_sign_t) * n);
    hub_unlock();
    return n;
}

uint32_t hub_signs_seq(void) { return s_cs ? s_cs->sseq : 0; }

// The glance screen (protocol 10, docs/glance.md): the hub lays the pages
// out, so the message is kept as it came and glance.c parses it to draw.
static char *s_glance;
static uint32_t s_glance_seq;

static void on_glance(const char *text)
{
    char *copy = strdup(text);
    if (!copy) { ESP_LOGW(TAG, "no memory for the glance pages"); return; }
    hub_lock();
    free(s_glance);
    s_glance = copy;
    s_glance_seq++;
    hub_unlock();
}

char *hub_glance_copy(void)
{
    hub_lock();
    char *out = s_glance ? strdup(s_glance) : NULL;
    hub_unlock();
    return out;
}

uint32_t hub_glance_seq(void) { return s_glance_seq; }

bool hub_glance_cadence(int secs)
{
    char buf[40];
    return hub_send_raw(buf, snprintf(buf, sizeof(buf), "{\"t\":\"glance\",\"s\":%d}", secs));
}

// With the lock held (from on_layout).
// The layout's ready-made signs ("sp") and whether a sign may go on this
// display only ("sh").
static void presets_from(const cJSON *layout)
{
    if (!s_cs) return;
    const cJSON *sp = cJSON_GetObjectItem(layout, "sp");
    s_cs->here = num_or(cJSON_GetObjectItem(layout, "sh"), 0) > 0;
    s_cs->npreset = 0;
    const cJSON *j;
    cJSON_ArrayForEach(j, sp) {
        if (s_cs->npreset >= HUB_MAX_PRESETS) break;
        hub_preset_t *P = &s_cs->preset[s_cs->npreset++];
        copy_str(P->k, sizeof(P->k), cJSON_GetObjectItem(j, "k"));
        copy_str(P->n, sizeof(P->n), cJSON_GetObjectItem(j, "n"));
        P->bg = u32_of(cJSON_GetObjectItem(j, "bg"), 0x2a2f35);
        P->ac = u32_of(cJSON_GetObjectItem(j, "ac"), 0xffffff);
    }
    s_cs->sseq++;                       // the Signs panel redraws
}

int hub_sign_presets(hub_preset_t *out, int max)
{
    if (!s_cs) return 0;
    hub_lock();
    const int n = s_cs->npreset < max ? s_cs->npreset : max;
    memcpy(out, s_cs->preset, sizeof(hub_preset_t) * n);
    hub_unlock();
    return n;
}

bool hub_sign_here_ok(void) { return s_cs && s_cs->here; }

bool hub_sign_preset_start(const char *key, int minutes, bool here)
{
    char buf[112];
    const int n = snprintf(buf, sizeof(buf), "{\"t\":\"sign\",\"preset\":\"%.15s\",\"minutes\":%d%s}", key, minutes,
                           here ? ",\"here\":1" : "");
    return hub_send_raw(buf, n);
}

bool hub_sign_start(const char *style, int minutes, bool here)
{
    char buf[112];
    const int n = snprintf(buf, sizeof(buf), "{\"t\":\"sign\",\"style\":\"%.20s\",\"minutes\":%d%s}", style, minutes,
                           here ? ",\"here\":1" : "");
    return hub_send_raw(buf, n);
}

// The hub offers firmware: fetch it from the hub we are connected to.
static void on_ota(const cJSON *m)
{
    char base[96];
    hub_base(base, sizeof(base));
    const char *path = cJSON_GetStringValue(cJSON_GetObjectItem(m, "path"));
    const char *sha = cJSON_GetStringValue(cJSON_GetObjectItem(m, "sha"));
    const char *ver = cJSON_GetStringValue(cJSON_GetObjectItem(m, "ver"));
    const int size = (int)num_or(cJSON_GetObjectItem(m, "size"), 0);
    if (!ota_start(base, path, sha, size, ver)) {
        const char *busy = "{\"t\":\"ota\",\"st\":\"fail\",\"pct\":0,\"msg\":\"busy or bad request\"}";
        hub_send_raw(busy, strlen(busy));
    }
}

static void on_message(const char *text)
{
    cJSON *m = cJSON_Parse(text);
    if (!m) { ESP_LOGW(TAG, "not JSON: %.40s", text); return; }
    const char *t = cJSON_GetStringValue(cJSON_GetObjectItem(m, "t"));
    if (!t) {
    } else if (!strcmp(t, "state")) {
        on_state(m);
    } else if (!strcmp(t, "layout")) {
        on_layout(m);
    } else if (!strcmp(t, "hist")) {
        on_extra(m, true);
    } else if (!strcmp(t, "fc")) {
        on_extra(m, false);
    } else if (!strcmp(t, "active")) {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(m, "s"));
        hub_lock();
        int8_t a = -1;
        for (int i = 0; id && i < s_layout.nscenes; i++)
            if (!strcmp(s_layout.scenes[i].id, id)) a = i;
        if (a != s_layout.active) { s_layout.active = a; s_layout.scene_seq++; }
        hub_unlock();
    } else if (!strcmp(t, "note")) {
        hub_lock();
        copy_str(s_note, sizeof(s_note), cJSON_GetObjectItem(m, "msg"));
        hub_unlock();
    } else if (!strcmp(t, "ota")) {
        on_ota(m);
    } else if (!strcmp(t, "alert")) {
        on_alert(m);
    } else if (!strcmp(t, "cal")) {
        on_cal(m);
    } else if (!strcmp(t, "todo")) {
        on_todo(m);
    } else if (!strcmp(t, "signs")) {
        on_signs(m);
    } else if (!strcmp(t, "glance")) {
        on_glance(text);
    } else if (!strcmp(t, "msgs")) {
        on_msgs(m);
    } else if (!strcmp(t, "pop")) {
        on_pop(m);
    } else if (!strcmp(t, "unpop")) {
        on_unpop(m);
    } else if (!strcmp(t, "scr")) {
        on_screen(m);
    } else if (!strcmp(t, "wake")) {
        s_wake = true;
    } else if (!strcmp(t, "timer")) {
        hub_lock();
        copy_str(s_timer_name, sizeof(s_timer_name), cJSON_GetObjectItem(m, "n"));
        s_timer_secs = (int)num_or(cJSON_GetObjectItem(m, "s"), 0);
        hub_unlock();
    } else if (!strcmp(t, "play")) {
        on_play(m);
    } else if (!strcmp(t, "stop")) {
        alert_stream_stop();
    } else if (!strcmp(t, "video")) {
        on_video(m);
    } else if (!strcmp(t, "vstop")) {
        hub_video_stop();
    } else if (!strcmp(t, "identify")) {
        s_identify = (int)num_or(cJSON_GetObjectItem(m, "s"), 10);
    } else if (!strcmp(t, "error")) {
        hub_lock();
        copy_str(s_error, sizeof(s_error), cJSON_GetObjectItem(m, "msg"));
        hub_unlock();
        ESP_LOGW(TAG, "hub says: %s", s_error);
    }
    cJSON_Delete(m);
}

static void send_hello(void)
{
    char buf[512], vid[96];
    hub_video_hello(vid, sizeof(vid));
    const board_info_t *bd = board();
    // rst: why the board last started, so the hub can tell crashes and hangs
    // (panic, task_wdt) from power cuts. rb: a version that was installed but
    // did not work and was undone. ota: this firmware takes {"t":"ota"}.
    const char *rb = ota_rolled_back_from();
    char rbj[48] = "";
    if (rb) snprintf(rbj, sizeof(rbj), ",\"rb\":\"%.32s\"", rb);
    const int n = snprintf(buf, sizeof(buf),
        "{\"t\":\"hello\",\"id\":\"%s\",\"name\":\"%s\",\"fw\":\"%s\",\"proto\":%d,"
        "\"w\":%d,\"h\":%d,\"board\":\"%s\",\"ota\":1,\"aud\":%d,\"rst\":\"%s\",\"up\":%lld,\"tdi\":%d,\"mm\":%d%s%s}",
        s_id, netcfg_hostname(), esp_app_get_description()->version, PROTO, bd->w, bd->h, bd->id,
        board_has_audio() ? 1 : 0, ota_reset_reason(), (long long)(esp_timer_get_time() / 1000000),
        HUB_TODO_ITEMS, MAX_MSG, rbj, vid);
    if (n < (int)sizeof(buf)) esp_websocket_client_send_text(s_ws, buf, n, pdMS_TO_TICKS(1000));
}

bool hub_send_raw(const char *json, int len)
{
    if (!s_ws || !esp_websocket_client_is_connected(s_ws)) return false;
    return esp_websocket_client_send_text(s_ws, json, len, pdMS_TO_TICKS(1000)) >= 0;
}

void hub_post_error(const char *msg)
{
    hub_lock();
    snprintf(s_error, sizeof(s_error), "%s", msg);
    hub_unlock();
}

// Text messages can arrive in pieces (payload_offset > 0); put them back
// together before parsing.
static char  *s_rx;
static size_t s_rx_len;

static void on_ws(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    const esp_websocket_event_data_t *d = data;
    switch (id) {
    case WEBSOCKET_EVENT_CONNECTED:
        ESP_LOGI(TAG, "connected to %s", s_url);
        s_status = HUB_CONNECTING;      // ONLINE once the layout arrives
        // Signs belong to the hub that sent them: a hub of protocol 5 sends
        // its own straight after the layout, an older one never would.
        if (s_cs) {
            hub_lock();
            s_cs->nsign = 0;
            s_cs->sseq++;
            hub_unlock();
        }
        send_hello();
        break;
    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
        if (s_status == HUB_ONLINE || s_status == HUB_CONNECTING) ESP_LOGW(TAG, "hub connection lost");
        s_status = HUB_CONNECTING;
        s_has_layout = false;
        break;
    case WEBSOCKET_EVENT_DATA:
        if (d->op_code != 0x1) break;   // text only; pings and closes are handled for us
        if (d->payload_offset == 0) {
            free(s_rx);
            s_rx = NULL;
            s_rx_len = d->payload_len;
            if (d->payload_len > MAX_MSG) { ESP_LOGW(TAG, "message too big (%d)", d->payload_len); break; }
            s_rx = malloc(d->payload_len + 1);
            if (!s_rx) { ESP_LOGE(TAG, "no memory for a %d byte message", d->payload_len); break; }
        }
        if (!s_rx || d->payload_offset + d->data_len > (int)s_rx_len) break;
        memcpy(s_rx + d->payload_offset, d->data_ptr, d->data_len);
        if (d->payload_offset + d->data_len == (int)s_rx_len) {
            s_rx[s_rx_len] = 0;
            on_message(s_rx);
            free(s_rx);
            s_rx = NULL;
        }
        break;
    default:
        break;
    }
}

// ---------------------------------------------------------------- to the hub

static bool send_act(const char *entity, const char *action, const char *value_json)
{
    if (!s_ws || !esp_websocket_client_is_connected(s_ws)) return false;
    char buf[160];
    const int n = value_json
        ? snprintf(buf, sizeof(buf), "{\"t\":\"act\",\"e\":\"%s\",\"a\":\"%s\",\"v\":%s}", entity, action, value_json)
        : snprintf(buf, sizeof(buf), "{\"t\":\"act\",\"e\":\"%s\",\"a\":\"%s\"}", entity, action);
    if (n >= (int)sizeof(buf)) return false;
    return esp_websocket_client_send_text(s_ws, buf, n, pdMS_TO_TICKS(300)) >= 0;
}

// Apply a guess to every tile showing `entity`, so the screen answers now.
typedef void (*guess_fn)(hub_tile_t *t, const void *arg);
static void guess(const char *entity, guess_fn fn, const void *arg)
{
    hub_lock();
    for (int i = 0; i < s_layout.ntiles; i++) {
        hub_tile_t *T = &s_layout.tiles[i];
        if (!strcmp(T->entity, entity)) { fn(T, arg); T->seq++; }
    }
    hub_unlock();
}

static void g_toggle(hub_tile_t *t, const void *a)
{
    t->on = !t->on;
    if (t->on && t->bri == 0) t->bri = 100;
    t->txt[0] = 0;                      // the hub's words were about the old state
}
static void g_bri(hub_tile_t *t, const void *a) { t->bri = *(const int *)a; t->on = t->bri > 0; t->txt[0] = 0; }
static void g_tgt(hub_tile_t *t, const void *a) { t->tgt = *(const float *)a; }
static void g_mode(hub_tile_t *t, const void *a) { snprintf(t->mode, sizeof(t->mode), "%s", (const char *)a); }

bool hub_toggle(const char *entity)
{
    if (!send_act(entity, "toggle", NULL)) return false;
    guess(entity, g_toggle, NULL);
    return true;
}

bool hub_brightness(const char *entity, int pct)
{
    char v[8];
    snprintf(v, sizeof(v), "%d", pct);
    if (!send_act(entity, "bri", v)) return false;
    guess(entity, g_bri, &pct);
    return true;
}

bool hub_target(const char *entity, float temp)
{
    char v[16];
    snprintf(v, sizeof(v), "%.1f", temp);
    if (!send_act(entity, "target", v)) return false;
    guess(entity, g_tgt, &temp);
    return true;
}

bool hub_mode(const char *entity, const char *mode)
{
    char v[16];
    if (snprintf(v, sizeof(v), "\"%s\"", mode) >= (int)sizeof(v)) return false;
    if (!send_act(entity, "mode", v)) return false;
    guess(entity, g_mode, mode);
    return true;
}

bool hub_todo_set(const char *list, const char *id, bool done)
{
    if (!s_ws || !esp_websocket_client_is_connected(s_ws) || !s_todo) return false;
    if (strpbrk(id, "\"\\") || strpbrk(list, "\"\\")) return false;     // not sent as JSON as it is
    char buf[200];
    const int n = snprintf(buf, sizeof(buf), "{\"t\":\"todo\",\"e\":\"%s\",\"i\":\"%s\",\"a\":\"%s\"}",
                           list, id, done ? "done" : "open");
    if (n >= (int)sizeof(buf) || esp_websocket_client_send_text(s_ws, buf, n, pdMS_TO_TICKS(300)) < 0) return false;
    // The guess: every tile showing that item, at once.
    hub_lock();
    for (int k = 0; k < s_todo->n; k++) {
        todo_list_t *L = &s_todo->l[k];
        for (int i = 0; i < L->n; i++)
            if (!strcmp(L->it[i].id, id) && !strcmp(L->lists[L->it[i].c], list)) {
                if ((L->it[i].st == 0) == done) L->open += done ? -1 : 1;     // the count follows at once
                L->it[i].st = done ? 1 : 0;
            }
    }
    s_todo->seq++;
    hub_unlock();
    return true;
}

bool hub_press(const char *entity)
{
    return send_act(entity, "press", NULL);         // nothing to guess: the hub's state says if it runs
}

static void g_play(hub_tile_t *t, const void *a) { t->on = !t->on; }
static void g_vol(hub_tile_t *t, const void *a) { t->vol = (int8_t)*(const int *)a; }

bool hub_media(const char *entity, const char *action)
{
    if (!send_act(entity, action, NULL)) return false;
    if (!strcmp(action, "play")) guess(entity, g_play, NULL);
    return true;
}

bool hub_volume(const char *entity, int pct)
{
    char v[8];
    snprintf(v, sizeof(v), "%d", pct);
    if (!send_act(entity, "vol", v)) return false;
    guess(entity, g_vol, &pct);
    return true;
}

static bool send_scene(const char *type, const char *scene_id)
{
    if (!s_ws || !esp_websocket_client_is_connected(s_ws)) return false;
    char buf[64];
    const int n = snprintf(buf, sizeof(buf), "{\"t\":\"%s\",\"s\":\"%s\"}", type, scene_id);
    if (n >= (int)sizeof(buf)) return false;
    return esp_websocket_client_send_text(s_ws, buf, n, pdMS_TO_TICKS(300)) >= 0;
}

bool hub_scene_apply(const char *scene_id)
{
    if (!send_scene("scene", scene_id)) return false;
    hub_lock();
    for (int i = 0; i < s_layout.nscenes; i++)
        if (!strcmp(s_layout.scenes[i].id, scene_id) && s_layout.active != i) {
            s_layout.active = i;
            s_layout.scene_seq++;
        }
    hub_unlock();
    return true;
}

bool hub_scene_save(const char *scene_id) { return send_scene("scene_save", scene_id); }

// ---------------------------------------------------------------- finding the hub

// Ask the LAN for _hadisplay._tcp. Fills s_url; false if nothing answered.
static bool discover(void)
{
    mdns_result_t *res = NULL;
    if (mdns_query_ptr("_hadisplay", "_tcp", 3000, 4, &res) != ESP_OK || !res) return false;
    bool found = false;
    for (const mdns_result_t *r = res; r && !found; r = r->next) {
        esp_ip4_addr_t ip = { 0 };
        for (const mdns_ip_addr_t *a = r->addr; a; a = a->next)
            if (a->addr.type == ESP_IPADDR_TYPE_V4) { ip = a->addr.u_addr.ip4; break; }
        if (!ip.addr && r->hostname) mdns_query_a(r->hostname, 2000, &ip);
        if (!ip.addr || !r->port) continue;
        const char *path = "/ws";
        for (size_t i = 0; i < r->txt_count; i++)
            if (!strcmp(r->txt[i].key, "path") && r->txt[i].value) path = r->txt[i].value;
        snprintf(s_url, sizeof(s_url), "ws://" IPSTR ":%u%s", IP2STR(&ip), r->port, path);
        ESP_LOGI(TAG, "found \"%s\" at %s", r->instance_name ? r->instance_name : "hub", s_url);
        found = true;
    }
    mdns_query_results_free(res);
    return found;
}

static void stop_client(void)
{
    if (!s_ws) return;
    esp_websocket_client_destroy(s_ws);     // stops it too
    s_ws = NULL;
    free(s_rx);
    s_rx = NULL;
    s_has_layout = false;
}

static bool start_client(void)
{
    const esp_websocket_client_config_t cfg = {
        .uri = s_url,
        .task_stack = 5120,
        .task_prio = 4,
        .buffer_size = 1024,
        .reconnect_timeout_ms = 5000,
        .network_timeout_ms = 10000,
        .ping_interval_sec = 20,
        .pingpong_timeout_sec = 45,
    };
    s_ws = esp_websocket_client_init(&cfg);
    if (!s_ws) { ESP_LOGE(TAG, "no memory for the WebSocket client"); return false; }
    esp_websocket_register_events(s_ws, WEBSOCKET_EVENT_ANY, on_ws, NULL);
    if (esp_websocket_client_start(s_ws) != ESP_OK) { stop_client(); return false; }
    s_status = HUB_CONNECTING;
    return true;
}

static void hub_task(void *arg)
{
    for (;;) {
        if (!netcfg_connected()) {
            if (s_ws && s_status != HUB_NO_WIFI) ESP_LOGI(TAG, "WiFi down");
            s_status = HUB_NO_WIFI;
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        // Where to: a saved address, then the build-time default, then mDNS.
        s_url_changed = false;
        hub_get_url(s_url, sizeof(s_url));
        bool from_mdns = false;
        if (!s_url[0]) snprintf(s_url, sizeof(s_url), "%s", CONFIG_HAD_HUB_URL);
        if (!s_url[0]) {
            s_status = HUB_SEARCHING;
            if (!discover()) { vTaskDelay(pdMS_TO_TICKS(5000)); continue; }
            from_mdns = true;
        }
        if (!start_client()) { vTaskDelay(pdMS_TO_TICKS(5000)); continue; }

        // The client reconnects by itself; step in only when the address
        // changed, or when a discovered hub has been gone a while.
        int offline_s = 0;
        while (!s_url_changed) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            if (!netcfg_connected()) { s_status = HUB_NO_WIFI; offline_s = 0; continue; }
            if (esp_websocket_client_is_connected(s_ws)) { offline_s = 0; continue; }
            if (s_status == HUB_NO_WIFI) s_status = HUB_CONNECTING;
            if (from_mdns && ++offline_s >= REDISCOVER_S) { ESP_LOGI(TAG, "looking for the hub again"); break; }
        }
        stop_client();
        hub_lock();
        s_layout.npages = s_layout.ntiles = s_layout.nscenes = s_layout.nextra = 0;
        s_layout.active = -1;
        snprintf(s_layout.msg, sizeof(s_layout.msg), "%s", "");
        s_layout.gen++;
        hub_unlock();
    }
}

// ---------------------------------------------------------------- start

esp_err_t hub_start(void)
{
    uint8_t mac[6];
    netcfg_mac(mac);                    // the same MAC the hostname is made from
    // "cyd-" on the classic ESP32 boards (kept for the ids hubs already know),
    // "p4-" on the ESP32-P4 ones.
#if CONFIG_IDF_TARGET_ESP32P4
    snprintf(s_id, sizeof(s_id), "p4-%02x%02x%02x", mac[3], mac[4], mac[5]);
#elif CONFIG_IDF_TARGET_ESP32S3
    snprintf(s_id, sizeof(s_id), "s3-%02x%02x%02x", mac[3], mac[4], mac[5]);
#else
    snprintf(s_id, sizeof(s_id), "cyd-%02x%02x%02x", mac[3], mac[4], mac[5]);
#endif
#if CONFIG_HAD_LARGE_SCREEN
    s_layout_p = heap_caps_calloc(1, sizeof(hub_layout_t), MALLOC_CAP_SPIRAM);
    if (!s_layout_p) return ESP_ERR_NO_MEM;
    s_msgs = heap_caps_calloc(1, sizeof(msgs_t), MALLOC_CAP_SPIRAM);
    s_cs = heap_caps_calloc(1, sizeof(calsigns_t), MALLOC_CAP_SPIRAM);
    s_todo = heap_caps_calloc(1, sizeof(todos_t), MALLOC_CAP_SPIRAM);
#else
    s_msgs = calloc(1, sizeof(msgs_t));
    s_cs = calloc(1, sizeof(calsigns_t));
    s_todo = calloc(1, sizeof(todos_t));
#endif
    if (!s_cs) ESP_LOGW(TAG, "no memory for calendars and signs");
    if (!s_msgs) ESP_LOGW(TAG, "no memory for messages: the list stays empty");
    lock_handle();
    ESP_LOGI(TAG, "display id %s (last start: %s)", s_id, ota_reset_reason());
    ota_boot_check();
    hub_web_start();
    return xTaskCreate(hub_task, "hub", 4096, NULL, 3, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

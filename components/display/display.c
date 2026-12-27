// The touchscreen: LVGL setup, and two screens. The main one is the
// dashboard (dashboard.c: the hub's tiles); the gear in its top bar opens
// Setup (WiFi, the hub link, memory, touch calibration). The panel and touch
// controller themselves are the board component's (components/board).
#include "display.h"
#include "board.h"
#include "ui.h"
#include "wifi_setup.h"
#include "dashboard.h"
#include "hub.h"
#include "netcfg.h"
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "esp_lvgl_port.h"
#include "esp_http_server.h"
#include "cJSON.h"
#include "lvgl.h"
#include "glance.h"

static const char *TAG = "display";

// Internal RAM that can be read a byte at a time. Plain MALLOC_CAP_INTERNAL
// on the classic ESP32 includes IRAM, where byte access faults.
#define RAM8 (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)

// What the screen takes (two draw buffers of 10 lines, LVGL's objects), plus
// room for WiFi and the web server to work afterwards.
#define DISPLAY_RAM_NEEDED(w) (36 * 1024 + (w) * 10 * 2 * 2)

static lv_display_t *s_disp;
static lv_obj_t *s_main, *s_setup;
static lv_obj_t *s_net, *s_hub, *s_heap;

// ---------------------------------------------------------------- actions

static void on_wifi(lv_event_t *e) { wifi_setup_open(s_setup); }
static void open_setup(void) { lv_screen_load(s_setup); }
static void on_back(lv_event_t *e) { lv_screen_load(s_main); }

static void calibrate_begin(void);
static void web_start(void);
static void on_calibrate(lv_event_t *e) { calibrate_begin(); }

// ---------------------------------------------------------------- refresh

// The UI task feeds the task watchdog from this 1 s timer. If the UI stops
// (a deadlock, a display that never finishes a frame) for
// CONFIG_ESP_TASK_WDT_TIMEOUT_S, the watchdog panics: a core dump, then a
// restart, rather than a frozen screen.
static esp_task_wdt_user_handle_t s_wdt;

// ---------------------------------------------------------------- brightness
//
// The hub says how bright (it may follow a light sensor or the sun), how dim
// when idle, and after how long. A touch, motion the hub reports, or an
// alarm brings it back. The touch that wakes a dimmed screen only wakes it:
// it does not also press whatever is under the finger.

static int64_t s_last_touch_us;
static bool s_dimmed, s_swallow;
static int s_applied = -1;

void display_wake(void) { s_last_touch_us = esp_timer_get_time(); }
int64_t display_last_touch_us(void) { return s_last_touch_us; }

static void brightness(void)
{
    int bright, dim, idle_s;
    hub_screen(&bright, &dim, &idle_s);
    if (hub_take_wake() || !s_last_touch_us) display_wake();    // and awake at start
    if (bright < 0) return;                         // nothing from the hub yet: the board's default
    const bool idle = idle_s > 0 && esp_timer_get_time() - s_last_touch_us > (int64_t)idle_s * 1000000;
    const int level = idle && dim < bright ? dim : bright;
    s_dimmed = idle && dim < bright;
    if (level != s_applied) {
        board_backlight_level(level);
        s_applied = level;
    }
}

// Frames drawn, logged every 10 s with the backlight level: when the screen
// goes dark, this says whether the panel is still drawing.
static volatile uint32_t s_frames;
static void on_frame(lv_event_t *e) { s_frames++; }

static void tick(lv_timer_t *t)
{
    if (s_wdt) esp_task_wdt_reset_user(s_wdt);
    brightness();
    web_start();
    glance_tick();
    static int n;
    if (++n % 10 == 0) {
        static uint32_t last;
        const board_touch_stats_t ts = board_touch_stats();
        ESP_LOGI("screen", "frames %u in 10 s, backlight %d%%; touch reads %u failed %u presses %u",
                 (unsigned)(s_frames - last), board_backlight_get(),
                 (unsigned)ts.reads, (unsigned)ts.failed, (unsigned)ts.presses);
        last = s_frames;
    }
    if (lv_screen_active() != s_setup) return;      // only Setup shows these
    char line[96];
    netcfg_summary(line, sizeof(line));
    lv_label_set_text(s_net, line);
    char hub[96];
    hub_status_text(hub, sizeof(hub));
    lv_label_set_text_fmt(s_hub, "%s\nThis display is %s - find it in the hub's admin page.", hub, hub_device_id());
    lv_label_set_text_fmt(s_heap, "free memory %u KB (lowest %u KB)",
                          (unsigned)(heap_caps_get_free_size(RAM8) / 1024),
                          (unsigned)(heap_caps_get_minimum_free_size(RAM8) / 1024));
}

// ---------------------------------------------------------------- building the screens

static lv_obj_t *button(lv_obj_t *parent, const char *text, lv_event_cb_t cb, void *arg)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, arg);
    return b;
}

static lv_obj_t *small(lv_obj_t *parent)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, UI.small, 0);
    lv_obj_set_style_text_color(l, lv_palette_lighten(LV_PALETTE_GREY, 1), 0);
    return l;
}

static void build_setup(lv_obj_t *scr)
{
    lv_obj_t *top = lv_obj_create(scr);
    lv_obj_remove_style_all(top);
    lv_obj_set_size(top, lv_pct(100), PX(36));
    lv_obj_t *back = button(top, LV_SYMBOL_LEFT "  Back", on_back, NULL);
    lv_obj_set_height(back, PX(32));
    lv_obj_t *title = lv_label_create(top);
    lv_label_set_text(title, "Setup");
    lv_obj_set_style_text_font(title, UI.mid, 0);
    lv_obj_align(title, LV_ALIGN_RIGHT_MID, -PX(4), 0);

    lv_obj_t *col = lv_obj_create(scr);
    lv_obj_remove_style_all(col);
    lv_obj_set_size(col, lv_pct(100), UI.h - PX(52));
    lv_obj_set_pos(col, 0, PX(40));
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, PX(6), 0);
    lv_obj_t *net = lv_obj_create(col);
    lv_obj_remove_style_all(net);
    lv_obj_set_size(net, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(net, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(net, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    s_net = lv_label_create(net);
    lv_label_set_long_mode(s_net, LV_LABEL_LONG_DOT);
    lv_obj_set_flex_grow(s_net, 1);
    lv_obj_t *wifi = button(net, LV_SYMBOL_WIFI "  WiFi", on_wifi, NULL);
    lv_obj_set_height(wifi, PX(38));
    s_hub = small(col);
    lv_obj_set_width(s_hub, lv_pct(100));
    lv_label_set_long_mode(s_hub, LV_LABEL_LONG_WRAP);
    s_heap = small(col);
    // Capacitive panels report screen positions already: nothing to calibrate.
    if (board_touch_resistive()) {
        lv_obj_t *b = button(col, "Calibrate touch", on_calibrate, NULL);
        lv_obj_set_height(b, PX(38));
    }
    lv_obj_t *t = small(col);
    lv_label_set_text_fmt(t, "%s"
                         "The hub address can be set at http://<name>.local/hub.\n"
                         "%s\n(c) 2026 Chris Collins - MIT License",
                         board_touch_resistive() ? "Holding the BOOT button also starts touch calibration. " : "",
                         board()->name);
    lv_obj_set_width(t, lv_pct(100));
    lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
}

// ---------------------------------------------------------------- touch calibration
//
// A crosshair at three points in turn; hold each until it turns green. While
// this runs the touch input reports nothing, so taps cannot reach the UI.
static int CAL_X[3], CAL_Y[3];      // set from the screen size when calibration starts
static lv_obj_t   *s_cal_scr, *s_cal_h, *s_cal_v, *s_cal_txt;
static lv_timer_t *s_cal_timer;
static volatile bool s_calibrating;
static int s_cal_i, s_cal_held, s_cal_free, s_cal_rx[3], s_cal_ry[3];
static long s_cal_sx, s_cal_sy;

static void cal_target(void)
{
    const lv_color_t c = lv_color_white();
    lv_obj_set_style_bg_color(s_cal_h, c, 0);
    lv_obj_set_style_bg_color(s_cal_v, c, 0);
    const int arm = PX(12), half = PX(3) / 2;
    lv_obj_set_pos(s_cal_h, CAL_X[s_cal_i] - arm, CAL_Y[s_cal_i] - half);
    lv_obj_set_pos(s_cal_v, CAL_X[s_cal_i] - half, CAL_Y[s_cal_i] - arm);
    s_cal_held = s_cal_free = 0;
    s_cal_sx = s_cal_sy = 0;
}

static void cal_tick(lv_timer_t *t)
{
    int rx, ry;
    const bool down = board_touch_read_raw(&rx, &ry);
    if (s_cal_held < 12) {                       // collecting: hold still on the cross
        if (!down) { s_cal_held = 0; s_cal_sx = s_cal_sy = 0; return; }
        if (++s_cal_held > 4) { s_cal_sx += rx; s_cal_sy += ry; }   // skip the first, while pressing
        if (s_cal_held == 12) {
            s_cal_rx[s_cal_i] = s_cal_sx / 8;
            s_cal_ry[s_cal_i] = s_cal_sy / 8;
            lv_obj_set_style_bg_color(s_cal_h, lv_palette_main(LV_PALETTE_GREEN), 0);
            lv_obj_set_style_bg_color(s_cal_v, lv_palette_main(LV_PALETTE_GREEN), 0);
        }
        return;
    }
    if (down) { s_cal_free = 0; return; }        // done here: wait for the finger to lift
    if (++s_cal_free < 4) return;
    ESP_LOGI(TAG, "cal point %d: screen %d,%d raw %d,%d", s_cal_i, CAL_X[s_cal_i], CAL_Y[s_cal_i],
             s_cal_rx[s_cal_i], s_cal_ry[s_cal_i]);
    if (++s_cal_i < 3) { cal_target(); return; }
    if (!board_touch_set_calibration(CAL_X, CAL_Y, s_cal_rx, s_cal_ry)) {
        lv_label_set_text(s_cal_txt, "That didn't line up - again, please.\nTap and hold each cross.");
        s_cal_i = 0;
        cal_target();
        return;
    }
    lv_timer_delete(s_cal_timer);
    s_cal_timer = NULL;
    lv_screen_load(s_main);
    lv_obj_delete(s_cal_scr);
    s_cal_scr = NULL;
    s_calibrating = false;
}

static void calibrate_begin(void)
{
    if (s_cal_scr || !board_touch_resistive()) return;
    const int m = PX(30);
    CAL_X[0] = m;  CAL_X[1] = UI.w - m;  CAL_X[2] = UI.w / 2;
    CAL_Y[0] = m;  CAL_Y[1] = UI.h / 2;  CAL_Y[2] = UI.h - m;
    s_calibrating = true;
    s_cal_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_cal_scr, lv_color_black(), 0);
    s_cal_txt = lv_label_create(s_cal_scr);
    lv_label_set_text(s_cal_txt, "Touch calibration\nTap and hold each cross until it turns green.");
    lv_obj_set_style_text_align(s_cal_txt, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_cal_txt, LV_ALIGN_CENTER, 0, -20);
    s_cal_h = lv_obj_create(s_cal_scr);
    s_cal_v = lv_obj_create(s_cal_scr);
    lv_obj_t *bars[2] = { s_cal_h, s_cal_v };
    for (int i = 0; i < 2; i++) {
        lv_obj_remove_style_all(bars[i]);
        lv_obj_set_style_bg_opa(bars[i], LV_OPA_COVER, 0);
    }
    lv_obj_set_size(s_cal_h, 2 * PX(12) + 1, PX(3));
    lv_obj_set_size(s_cal_v, PX(3), 2 * PX(12) + 1);
    s_cal_i = 0;
    cal_target();
    lv_screen_load(s_cal_scr);
    s_cal_timer = lv_timer_create(cal_tick, 30, NULL);
}

static void boot_button(lv_timer_t *t)
{
    static int held;
    held = gpio_get_level(board_boot_button()) ? 0 : held + 1;
    if (held == 2) calibrate_begin();
}

// ---------------------------------------------------------------- remote touch

// A tap or swipe from POST /api/tap, played back through the touch callback
// as if a finger did it. The web server's task sets it; touch_cb reads it.
static struct { volatile int64_t start, end; int x0, y0, x1, y1; } s_inj;

static bool injected(int *x, int *y)
{
    const int64_t now = esp_timer_get_time(), end = s_inj.end;
    if (!end || now >= end) return false;
    const int64_t len = end - s_inj.start;
    const int64_t at = now - s_inj.start;
    *x = s_inj.x0 + (int)((s_inj.x1 - s_inj.x0) * at / (len ? len : 1));
    *y = s_inj.y0 + (int)((s_inj.y1 - s_inj.y0) * at / (len ? len : 1));
    return true;
}

static void touch_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    int x, y;
    if (injected(&x, &y)) {
        s_swallow = false;
        if (s_dimmed) { s_dimmed = false; display_wake(); brightness(); }
        display_wake();
        data->point.x = x < 0 ? 0 : x >= UI.w ? UI.w - 1 : x;
        data->point.y = y < 0 ? 0 : y >= UI.h ? UI.h - 1 : y;
        data->state = LV_INDEV_STATE_PRESSED;
        return;
    }
    if (s_calibrating || !board_touch_read(&x, &y)) {
        s_swallow = false;
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    if (s_dimmed) {                                 // this touch only wakes the screen
        s_dimmed = false;
        s_swallow = true;
        display_wake();
        brightness();
    }
    display_wake();
    if (s_swallow) { data->state = LV_INDEV_STATE_RELEASED; return; }
    data->point.x = x < 0 ? 0 : x >= UI.w ? UI.w - 1 : x;
    data->point.y = y < 0 ? 0 : y >= UI.h ? UI.h - 1 : y;
    data->state = LV_INDEV_STATE_PRESSED;
}

// ---------------------------------------------------------------- web: screenshot and tap

// GET /api/screenshot: what is on the glass now, as a 24-bit BMP.
static esp_err_t h_shot(httpd_req_t *r)
{
    const int w = UI.w, h = UI.h;
    const size_t len = (size_t)w * h * 2;
    uint16_t *px = heap_caps_malloc(len, MALLOC_CAP_SPIRAM);
    if (!px) { httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory"); return ESP_FAIL; }
    esp_err_t e = ESP_ERR_TIMEOUT;
    if (lvgl_port_lock(2000)) {
        e = board_screen_copy(s_disp, px, len);
        lvgl_port_unlock();
    }
    if (e != ESP_OK) {
        free(px);
        httpd_resp_set_status(r, e == ESP_ERR_NOT_SUPPORTED ? "501 Not Implemented" : "503 Service Unavailable");
        return httpd_resp_sendstr(r, esp_err_to_name(e));
    }
    const int row = (w * 3 + 3) & ~3;
    const uint32_t size = 54 + (uint32_t)row * h;
    uint8_t hd[54] = { 'B', 'M' };
    #define LE32(o, v) do { uint32_t _v = (v); hd[o] = _v; hd[o+1] = _v >> 8; hd[o+2] = _v >> 16; hd[o+3] = _v >> 24; } while (0)
    LE32(2, size); LE32(10, 54); LE32(14, 40); LE32(18, w); LE32(22, h);
    hd[26] = 1; hd[28] = 24; LE32(34, (uint32_t)row * h); LE32(38, 2835); LE32(42, 2835);
    #undef LE32
    httpd_resp_set_type(r, "image/bmp");
    httpd_resp_set_hdr(r, "Cache-Control", "no-store");
    e = httpd_resp_send_chunk(r, (const char *)hd, sizeof(hd));
    enum { ROWS = 8 };
    uint8_t *out = malloc((size_t)row * ROWS);
    for (int y = h - 1; out && e == ESP_OK && y >= 0;) {           // BMP rows go bottom up
        int n = 0;
        for (; n < ROWS && y >= 0; n++, y--) {
            uint8_t *o = out + n * row;
            const uint16_t *p = px + (size_t)y * w;
            for (int x = 0; x < w; x++) {
                const uint16_t c = p[x];
                o[3 * x]     = (c & 0x1f) << 3 | (c & 0x1f) >> 2;              // blue
                o[3 * x + 1] = (c >> 5 & 0x3f) << 2 | (c >> 5 & 0x3f) >> 4;    // green
                o[3 * x + 2] = (c >> 11) << 3 | (c >> 11) >> 2;                // red
            }
            memset(o + 3 * w, 0, row - 3 * w);
        }
        e = httpd_resp_send_chunk(r, (const char *)out, (size_t)row * n);
    }
    free(out);
    free(px);
    if (e == ESP_OK) e = httpd_resp_send_chunk(r, NULL, 0);
    return e;
}

// POST /api/tap {"x":..,"y":..} taps; add "x2","y2" to swipe there, and
// "ms" for how long the finger is down (default 120, swipes 300).
static esp_err_t h_tap(httpd_req_t *r)
{
    char body[128] = "";
    const int len = r->content_len < (int)sizeof(body) - 1 ? r->content_len : (int)sizeof(body) - 1;
    for (int got = 0; got < len;) {
        const int k = httpd_req_recv(r, body + got, len - got);
        if (k <= 0) return ESP_FAIL;
        got += k;
    }
    cJSON *in = cJSON_Parse(body);
    const cJSON *x = cJSON_GetObjectItem(in, "x"), *y = cJSON_GetObjectItem(in, "y");
    const cJSON *x2 = cJSON_GetObjectItem(in, "x2"), *y2 = cJSON_GetObjectItem(in, "y2");
    const cJSON *ms = cJSON_GetObjectItem(in, "ms");
    bool ok = cJSON_IsNumber(x) && cJSON_IsNumber(y);
    if (ok) {
        const bool swipe = cJSON_IsNumber(x2) && cJSON_IsNumber(y2);
        int d = cJSON_IsNumber(ms) ? ms->valueint : swipe ? 300 : 120;
        d = d < 40 ? 40 : d > 3000 ? 3000 : d;
        s_inj.end = 0;
        s_inj.x0 = x->valueint; s_inj.y0 = y->valueint;
        s_inj.x1 = swipe ? x2->valueint : x->valueint;
        s_inj.y1 = swipe ? y2->valueint : y->valueint;
        s_inj.start = esp_timer_get_time();
        s_inj.end = s_inj.start + (int64_t)d * 1000;
    }
    cJSON_Delete(in);
    httpd_resp_set_type(r, "application/json");
    if (!ok) { httpd_resp_set_status(r, "400 Bad Request"); return httpd_resp_sendstr(r, "{\"ok\":false,\"error\":\"give x and y\"}"); }
    return httpd_resp_sendstr(r, "{\"ok\":true}");
}

static bool s_web;
static void web_start(void)
{
    httpd_handle_t srv = netcfg_httpd();
    if (s_web || !srv) return;
    s_web = true;
    const httpd_uri_t u[] = {
        { .uri = "/api/screenshot", .method = HTTP_GET,  .handler = h_shot },
        { .uri = "/api/tap",        .method = HTTP_POST, .handler = h_tap  },
    };
    for (size_t i = 0; i < sizeof(u) / sizeof(u[0]); i++)
        if (httpd_register_uri_handler(srv, &u[i]) != ESP_OK) ESP_LOGW(TAG, "could not add %s", u[i].uri);
}

// ---------------------------------------------------------------- start

esp_err_t display_start(void)
{
    ESP_LOGI(TAG, "starting: %u KB internal RAM free, largest block %u KB",
             (unsigned)(heap_caps_get_free_size(RAM8) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(RAM8) / 1024));
    // LVGL stops dead in an endless loop when an allocation fails. Better no
    // screen than a hung device.
    const board_info_t *b = board();
    ESP_LOGI(TAG, "board: %s, %dx%d", b->name, b->w, b->h);
    if (heap_caps_get_free_size(RAM8) < DISPLAY_RAM_NEEDED(b->w)) {
        ESP_LOGE(TAG, "not starting: needs ~%u KB of RAM and there is not that much free",
                 DISPLAY_RAM_NEEDED(b->w) / 1024);
        return ESP_ERR_NO_MEM;
    }
    ui_init(b->w, b->h);
    esp_err_t err;

    // Below the web server (5). Core 1, away from WiFi.
    lvgl_port_cfg_t lc = ESP_LVGL_PORT_INIT_CONFIG();
    lc.task_priority = 3;
    // 6 KB ran out drawing the clock's alarm editor (a deep tree of objects,
    // each drawn by a nested call), overwriting the next task's memory: a
    // crash in malloc (core dump, 0.12.8). The 9" has RAM to spare.
    lc.task_stack = UI.w >= 800 ? 16384 : 8192;
    lc.task_affinity = 1;
    if ((err = lvgl_port_init(&lc)) != ESP_OK) { ESP_LOGE(TAG, "LVGL: %s", esp_err_to_name(err)); return err; }
    s_disp = board_display_start();
    if (!s_disp) return ESP_FAIL;

    // The BOOT button (hold it to recalibrate touch), where its pin is free.
    const int boot_gpio = board_boot_button();
    if (boot_gpio >= 0) {
        gpio_config_t boot = { .pin_bit_mask = 1ULL << boot_gpio, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE };
        gpio_config(&boot);
    }
    board_touch_init();

    // LVGL holds its lock while it waits for the panel to finish a frame.
    // Once the DSI output stopped finishing frames, and only a power cut
    // brought it back (a restart in software didn't): say so in the log.
    while (!lvgl_port_lock(10000))
        ESP_LOGE(TAG, "the screen has not finished a frame in 10 s; unplug the board to reset it");
    lv_display_set_theme(s_disp, lv_theme_default_init(s_disp, lv_palette_main(LV_PALETTE_AMBER),
                                                       lv_palette_main(LV_PALETTE_BLUE_GREY), true,
                                                       UI.body));
    lv_indev_t *indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, touch_cb);
    lv_indev_set_display(indev, s_disp);

    s_main = lv_screen_active();
    dashboard_build(s_main, open_setup);
    glance_init(s_main);
    s_setup = lv_obj_create(NULL);
    lv_obj_set_style_pad_all(s_setup, PX(8), 0);
    build_setup(s_setup);
    if (esp_task_wdt_add_user("ui", &s_wdt) != ESP_OK) s_wdt = NULL;
    lv_display_add_event_cb(s_disp, on_frame, LV_EVENT_REFR_READY, NULL);
    lv_timer_create(tick, 1000, NULL);
    if (boot_gpio >= 0) lv_timer_create(boot_button, 50, NULL);
    if (!board_touch_calibrated()) calibrate_begin();
    lvgl_port_unlock();

    board_backlight(true);
    ESP_LOGI(TAG, "touchscreen up, %u KB internal RAM free",
             (unsigned)(heap_caps_get_free_size(RAM8) / 1024));
    return ESP_OK;
}

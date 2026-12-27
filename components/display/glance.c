// The glance screen (glance.h, docs/glance.md): pages of cards the hub lays
// out (rooms or kinds of sensor: readings as rows, lights and switches as
// small chips), shown while nobody is using the display and turned every
// few seconds, or by a swipe. A tap on a reading or a chip opens the page
// with its tile; anywhere else goes back to the tiles.
//
// Only the page showing is built; the next one replaces it. The hub's
// message is parsed again for each page, so nothing but the text is kept.
#include "glance.h"
#include "dashboard.h"
#include "display.h"
#include "hub.h"
#include "netcfg.h"
#include "ui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "cJSON.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "glance";

#define BG        0x111315
#define CARD      0x1f2327
#define TEXT      0xffffff
#define MUTED     0x9aa0a6
#define ACCENT    0xf5a623      // lit chips, the on/off summary
#define WARN      0xf5a623
#define BAD       0xff5a52
#define CHIP_OFF  0x2e3338

static lv_obj_t *s_main;                // the tiles
static lv_obj_t *s_scr, *s_title, *s_turn, *s_turn_txt, *s_where, *s_body;
static uint32_t s_seq = UINT32_MAX;
static char *s_msg;                     // the hub's message, as it came
static bool s_on;
static int s_secs = 10, s_idle = 120, s_npages, s_page;
static int64_t s_turned_us;             // when the page last turned
static bool s_shown_once;               // it opens by itself once after start, whatever the idle time

static lv_obj_t *box(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static lv_obj_t *text(lv_obj_t *parent, const char *s, const lv_font_t *f, uint32_t colour)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, s ? s : "");
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(colour), 0);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    return l;
}

static double num(const cJSON *o, const char *k, double dflt)
{
    const cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsNumber(v) ? v->valuedouble : cJSON_IsBool(v) ? cJSON_IsTrue(v) : dflt;
}

static const char *str(const cJSON *o, const char *k)
{
    const char *s = cJSON_GetStringValue(cJSON_GetObjectItem(o, k));
    return s ? s : "";
}

// A reading or a chip, tapped: over to its tile.
static void on_item(lv_event_t *e)
{
    display_wake();
    dashboard_show_tile((int)(intptr_t)lv_event_get_user_data(e));
    lv_screen_load(s_main);
}

static void links_to_tile(lv_obj_t *o, const cJSON *item, int grow)
{
    const int i = (int)num(item, "i", -1);
    if (i < 0) return;                  // a tap falls through to the screen: just the tiles
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(o, grow);
    lv_obj_add_event_cb(o, on_item, LV_EVENT_CLICKED, (void *)(intptr_t)i);
}

static void row(lv_obj_t *card, const cJSON *r)
{
    lv_obj_t *line = box(card);
    lv_obj_set_width(line, lv_pct(100));
    lv_obj_set_height(line, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(line, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(line, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(line, PX(4), 0);

    lv_obj_t *name = text(line, str(r, "n"), UI.body, 0xd6d9dc);
    lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
    lv_obj_set_flex_grow(name, 1);

    const char *extra = str(r, "x");
    if (*extra) text(line, extra, UI.small, MUTED);
    const int lvl = (int)num(r, "l", 0);
    text(line, str(r, "v"), UI.body, lvl >= 2 ? BAD : lvl == 1 ? WARN : TEXT);
    const char *unit = str(r, "u");
    if (*unit) text(line, unit, UI.small, MUTED);
    links_to_tile(line, r, PX(1));
}

static void chips(lv_obj_t *card, const cJSON *k)
{
    lv_obj_t *wrap = box(card);
    lv_obj_set_width(wrap, lv_pct(100));
    lv_obj_set_height(wrap, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(wrap, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_column(wrap, PX(4), 0);
    lv_obj_set_style_pad_row(wrap, PX(4), 0);
    lv_obj_set_style_pad_top(wrap, PX(2), 0);
    const cJSON *c;
    cJSON_ArrayForEach(c, k) {
        const bool on = num(c, "o", 0) != 0;
        lv_obj_t *l = text(wrap, str(c, "n"), UI.small, on ? 0x1a1a1a : 0xb0b5ba);
        lv_obj_set_style_bg_opa(l, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(l, lv_color_hex(on ? ACCENT : CHIP_OFF), 0);
        lv_obj_set_style_radius(l, PX(9), 0);
        lv_obj_set_style_pad_hor(l, PX(7), 0);
        lv_obj_set_style_pad_ver(l, PX(2), 0);
        links_to_tile(l, c, PX(2));
    }
}

static void card(lv_obj_t *col, const cJSON *c)
{
    lv_obj_t *o = box(col);
    lv_obj_set_width(o, lv_pct(100));
    lv_obj_set_height(o, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(CARD), 0);
    lv_obj_set_style_radius(o, PX(8), 0);
    lv_obj_set_style_pad_all(o, PX(6), 0);
    lv_obj_set_style_pad_row(o, PX(2), 0);
    lv_obj_set_flex_flow(o, LV_FLEX_FLOW_COLUMN);

    lv_obj_t *head = box(o);
    lv_obj_set_width(head, lv_pct(100));
    lv_obj_set_height(head, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(head, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_t *h = text(head, str(c, "h"), UI.small, MUTED);
    lv_label_set_long_mode(h, LV_LABEL_LONG_DOT);
    lv_obj_set_flex_grow(h, 1);
    const char *ks = str(c, "ks");
    bool any_on = false;
    const cJSON *chip;
    cJSON_ArrayForEach(chip, cJSON_GetObjectItem(c, "k")) any_on |= num(chip, "o", 0) != 0;
    if (*ks) text(head, ks, UI.small, any_on ? ACCENT : MUTED);

    const cJSON *r;
    cJSON_ArrayForEach(r, cJSON_GetObjectItem(c, "r")) row(o, r);
    const cJSON *k = cJSON_GetObjectItem(c, "k");
    if (cJSON_GetArraySize(k) > 0) chips(o, k);
}

static void turn_text(void)
{
    if (s_secs) lv_label_set_text_fmt(s_turn_txt, LV_SYMBOL_REFRESH " %ds", s_secs);
    else        lv_label_set_text(s_turn_txt, LV_SYMBOL_PAUSE);
    if (s_npages > 1) lv_obj_remove_flag(s_turn, LV_OBJ_FLAG_HIDDEN);
    else              lv_obj_add_flag(s_turn, LV_OBJ_FLAG_HIDDEN);
}

static void header_text(const char *name)
{
    turn_text();
    lv_label_set_text(s_title, name);
    char where[40] = "", hm[8] = "";
    if (netcfg_time_valid()) {
        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        strftime(hm, sizeof(hm), "%H:%M", &tm);
    }
    if (s_npages > 1) snprintf(where, sizeof(where), "%d/%d  %s", s_page + 1, s_npages, hm);
    else snprintf(where, sizeof(where), "%s", hm);
    lv_label_set_text(s_where, where);
}

// Build page s_page from the message (and count the pages).
static void draw(void)
{
    lv_obj_clean(s_body);
    cJSON *m = s_msg ? cJSON_Parse(s_msg) : NULL;
    const cJSON *pages = cJSON_GetObjectItem(m, "pg");
    s_npages = cJSON_GetArraySize(pages);
    if (s_page >= s_npages) s_page = 0;
    const cJSON *pg = cJSON_GetArrayItem(pages, s_page);
    if (!pg) {
        header_text("Glance");
        text(s_body, "Nothing to show yet: the display's pages have no sensors or switches.", UI.body, MUTED);
        cJSON_Delete(m);
        return;
    }
    const cJSON *col;
    cJSON_ArrayForEach(col, cJSON_GetObjectItem(pg, "col")) {
        lv_obj_t *c = box(s_body);
        lv_obj_set_height(c, lv_pct(100));
        lv_obj_set_flex_grow(c, 1);
        lv_obj_set_width(c, 1);             // the columns share the width evenly
        lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(c, PX(6), 0);
        const cJSON *cd;
        cJSON_ArrayForEach(cd, col) card(c, cd);
    }
    header_text(str(pg, "n"));
    cJSON_Delete(m);
}

static void turn(int by)
{
    s_page = s_npages ? (s_page + s_npages + by) % s_npages : 0;
    s_turned_us = esp_timer_get_time();
    draw();
}

// The turn button: 5, 10, 15, 30, 60 s a page, then paused. The hub keeps it.
static void on_turn(lv_event_t *e)
{
    static const int steps[] = { 5, 10, 15, 30, 60 };
    int next = s_secs ? 0 : steps[0];
    for (int i = 0; s_secs && i < 5 && !next; i++)
        if (steps[i] > s_secs) next = steps[i];
    s_secs = next;
    s_turned_us = esp_timer_get_time();
    turn_text();
    hub_glance_cadence(s_secs);
}

static void on_swipe(lv_event_t *e)
{
    lv_indev_t *in = lv_indev_active();
    const lv_dir_t d = lv_indev_get_gesture_dir(in);
    if (d != LV_DIR_LEFT && d != LV_DIR_RIGHT) return;
    lv_indev_wait_release(in);          // not a tap as well
    if (s_npages > 1) turn(d == LV_DIR_LEFT ? 1 : -1);
}

static void on_tap(lv_event_t *e)
{
    display_wake();
    lv_screen_load(s_main);
}

static void build(void)
{
    s_scr = lv_obj_create(NULL);
    lv_obj_remove_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(BG), 0);
    lv_obj_set_style_pad_all(s_scr, PX(8), 0);
    lv_obj_set_style_pad_row(s_scr, PX(6), 0);
    lv_obj_set_flex_flow(s_scr, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_event_cb(s_scr, on_tap, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(s_scr, on_swipe, LV_EVENT_GESTURE, NULL);

    lv_obj_t *head = box(s_scr);
    lv_obj_set_width(head, lv_pct(100));
    lv_obj_set_height(head, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(head, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    s_title = text(head, "", UI.mid, TEXT);
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_DOT);
    lv_obj_set_flex_grow(s_title, 1);
    lv_obj_set_style_pad_column(head, PX(8), 0);
    s_turn = box(head);
    lv_obj_set_size(s_turn, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(s_turn, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_turn, lv_color_hex(CHIP_OFF), 0);
    lv_obj_set_style_radius(s_turn, PX(6), 0);
    lv_obj_set_style_pad_hor(s_turn, PX(7), 0);
    lv_obj_set_style_pad_ver(s_turn, PX(2), 0);
    lv_obj_add_flag(s_turn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(s_turn, PX(6));
    lv_obj_add_event_cb(s_turn, on_turn, LV_EVENT_CLICKED, NULL);
    s_turn_txt = text(s_turn, "", UI.small, ACCENT);
    s_where = text(head, "", UI.body, MUTED);

    s_body = box(s_scr);
    lv_obj_set_width(s_body, lv_pct(100));
    lv_obj_set_flex_grow(s_body, 1);
    lv_obj_set_flex_flow(s_body, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(s_body, PX(6), 0);
    lv_obj_set_style_clip_corner(s_body, true, 0);
}

void glance_init(lv_obj_t *main_screen)
{
    s_main = main_screen;
}

bool glance_showing(void) { return s_scr && lv_screen_active() == s_scr; }

// Something else is open over the tiles (a tool, the to-do list, a sign).
static bool busy(void)
{
    lv_obj_t *top = lv_layer_top();
    for (uint32_t i = 0; i < lv_obj_get_child_count(top); i++)
        if (!lv_obj_has_flag(lv_obj_get_child(top, i), LV_OBJ_FLAG_HIDDEN)) return true;
    return false;
}

static void open_glance(void)
{
    if (!s_on) return;
    if (!s_scr) build();
    s_shown_once = true;
    s_page = 0;
    s_turned_us = esp_timer_get_time();
    draw();
    ESP_LOGI(TAG, "showing %d page%s", s_npages, s_npages == 1 ? "" : "s");
    lv_screen_load(s_scr);
}

void glance_tick(void)
{
    if (!s_main) return;
    const uint32_t seq = hub_glance_seq();
    bool fresh = false;
    if (seq != s_seq) {
        s_seq = seq;
        free(s_msg);
        s_msg = hub_glance_copy();
        cJSON *m = s_msg ? cJSON_Parse(s_msg) : NULL;
        s_on = num(m, "on", 0) != 0;
        s_secs = (int)num(m, "s", 10);
        if (s_secs && s_secs < 3) s_secs = 10;     // 0: paused
        s_idle = (int)num(m, "idle", 120);
        cJSON_Delete(m);
        fresh = true;
        dashboard_glance_button(s_on ? open_glance : NULL);
        if (!s_on) {
            if (glance_showing()) lv_screen_load(s_main);
            free(s_msg);
            s_msg = NULL;
            return;
        }
    }
    if (!s_on) return;

    const int64_t now = esp_timer_get_time();
    if (glance_showing()) {
        // Not under a finger: what it is pressing would be gone when it lifts.
        static bool stale;
        stale |= fresh;
        lv_indev_t *in = lv_indev_get_next(NULL);
        if (in && lv_indev_get_state(in) == LV_INDEV_STATE_PRESSED) return;
        if (stale) { stale = false; draw(); }               // new readings: the same page again
        else if (s_secs && s_npages > 1 && now - s_turned_us >= (int64_t)s_secs * 1000000) turn(1);
        else if (s_where) header_text(lv_label_get_text(s_title));   // the clock
        return;
    }
    if (lv_screen_active() != s_main || busy()) return;
    const bool idle = s_idle > 0 && now - display_last_touch_us() > (int64_t)s_idle * 1000000;
    if (s_shown_once && !idle) return;
    open_glance();
}

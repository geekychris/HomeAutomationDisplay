// To-do tiles (todo.h): schoolwork, chores, shopping, with due dates.
//
// A one-column tile counts what is late and due today, and shows the next
// items. A wide tile, a whole-page one and the full-screen view list the
// items with a tick box each: tap an item to tick it, tap it again to
// untick. Open items come first by due date (the hub orders them), then
// the ones done lately, faded and struck through.
//
// Drawing reads the hub's copy of the items, which takes the hub lock: so it
// never runs from code that already holds it (see dashboard.c's watch).
#include "todo.h"
#include "esp_heap_caps.h"
#include "sdkconfig.h"
#include "hub.h"
#include "netcfg.h"
#include "ui.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>

#define C_BG     0x15171a
#define C_KEY    0x2a2f35
#define C_MUTED  0xb0b0b0
#define C_ACCENT 0xf5a623
#define C_LATE   0xff6b6b
#define C_DONE   0x3cb371
#define C_WAIT   0x4a90e2

static const uint32_t LIST_COLOUR[4] = { 0xd8d8d8, 0xf5a623, 0x2bb3a3, 0xbf5af2 };

static hub_todo_t *s_it;                        // a copy to draw from (LVGL task only)
static char s_names[4][24];
static char s_lists[4][HUB_ENTITY_LEN];

// The full-screen view.
static lv_obj_t *s_scr, *s_box, *s_sum;
static char s_entity[HUB_ENTITY_LEN];
static uint32_t s_seq;
static int s_open = -1, s_more;                 // the hub's totals for s_it (-1: count s_it)
static int s_key;

// What a row's tap needs: which list and item. Freed with the row.
typedef struct {
    char    list[HUB_ENTITY_LEN];
    char    id[40];
    uint8_t st;
} rowref_t;

static lv_obj_t *text(lv_obj_t *parent, const char *s, const lv_font_t *f, uint32_t colour)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, s);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(colour), 0);
    return l;
}

static lv_obj_t *box(lv_obj_t *parent, lv_flex_flow_t flow)
{
    lv_obj_t *b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_flex_flow(b, flow);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(b, LV_OBJ_FLAG_EVENT_BUBBLE);    // a tap goes to the tile
    return b;
}

// ---------------------------------------------------------------- dates

static time_t midnight(time_t t)
{
    struct tm tm;
    localtime_r(&t, &tm);
    tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
    tm.tm_isdst = -1;
    return mktime(&tm);
}

// Days from today to the item's day: -1 yesterday, 0 today, 1 tomorrow.
static int days_away(uint32_t due, uint32_t now)
{
    const long d = (long)(midnight((time_t)due) - midnight((time_t)now));
    return (int)((d + (d >= 0 ? 43200 : -43200)) / 86400);    // DST days are 23 or 25 hours
}

static bool is_late(const hub_todo_t *it, uint32_t now)
{
    if (it->st || !it->due) return false;
    return it->allday ? days_away(it->due, now) < 0 : it->due < now;
}

static bool is_today(const hub_todo_t *it, uint32_t now)
{
    return !it->st && it->due && !is_late(it, now) && days_away(it->due, now) == 0;
}

// "Late", "Today 17:00", "Tomorrow", "Fri", "14 Dec"; and its colour.
static void due_text(const hub_todo_t *it, uint32_t now, char *b, size_t n, uint32_t *colour)
{
    *colour = C_MUTED;
    b[0] = 0;
    if (it->st == 1) { snprintf(b, n, "Done"); *colour = C_DONE; return; }
    if (it->st == 2) { snprintf(b, n, "Waiting for OK"); *colour = C_WAIT; return; }
    if (!it->due) return;
    char hm[8] = "";
    if (!it->allday) {
        struct tm tm;
        const time_t t = it->due;
        localtime_r(&t, &tm);
        strftime(hm, sizeof(hm), "%H:%M", &tm);
    }
    const int d = days_away(it->due, now);
    if (is_late(it, now)) {
        *colour = C_LATE;
        if (d >= 0) snprintf(b, n, "Late, was %s", hm);
        else if (d == -1) snprintf(b, n, "Late, yesterday");
        else snprintf(b, n, "%d days late", -d);
    } else if (d == 0) {
        *colour = C_ACCENT;
        snprintf(b, n, "Today%s%s", hm[0] ? " " : "", hm);
    } else if (d == 1) {
        snprintf(b, n, "Tomorrow%s%s", hm[0] ? " " : "", hm);
    } else {
        struct tm tm;
        const time_t t = it->due;
        localtime_r(&t, &tm);
        char day[12];
        strftime(day, sizeof(day), d < 7 ? "%a" : "%d %b", &tm);
        snprintf(b, n, "%s%s%s", day[0] == '0' ? day + 1 : day, hm[0] ? " " : "", hm);
    }
}

// ---------------------------------------------------------------- drawing

static void on_row(lv_event_t *e)
{
    const rowref_t *r = lv_event_get_user_data(e);
    // The redraw (from the hub's copy, which this changes) comes on the next
    // watch tick, not here: the row must not be deleted in its own event.
    hub_todo_set(r->list, r->id, r->st == 0);
}

static void on_row_delete(lv_event_t *e) { free(lv_event_get_user_data(e)); }

static void tick_box(lv_obj_t *row, const hub_todo_t *it, int size)
{
    lv_obj_t *cb = lv_obj_create(row);
    lv_obj_remove_style_all(cb);
    lv_obj_set_size(cb, size, size);
    lv_obj_set_style_radius(cb, PX(3), 0);
    lv_obj_set_style_border_width(cb, PX(2), 0);
    lv_obj_remove_flag(cb, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(cb, LV_OBJ_FLAG_EVENT_BUBBLE);
    if (it->st) {
        const uint32_t c = it->st == 1 ? C_DONE : C_WAIT;
        lv_obj_set_style_border_color(cb, lv_color_hex(c), 0);
        lv_obj_set_style_bg_color(cb, lv_color_hex(c), 0);
        lv_obj_set_style_bg_opa(cb, LV_OPA_COVER, 0);
        lv_obj_t *ok = text(cb, LV_SYMBOL_OK, UI.small, 0xffffff);
        lv_obj_center(ok);
    } else {
        lv_obj_set_style_border_color(cb, lv_color_hex(LIST_COLOUR[it->c & 3]), 0);
    }
}

// The items with tick boxes, for wide tiles, whole pages and full screen.
static void draw_list(lv_obj_t *b, int n, uint32_t now, bool big)
{
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(b, PX(3), 0);
    lv_obj_add_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(b, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(b, LV_SCROLLBAR_MODE_OFF);
    const lv_font_t *ft = big ? UI.mid : UI.body, *fs = big ? UI.body : UI.small;
    char due[32];
    for (int i = 0; i < n; i++) {
        const hub_todo_t *it = &s_it[i];
        lv_obj_t *row = lv_obj_create(b);
        lv_obj_remove_style_all(row);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_all(row, big ? PX(5) : PX(3), 0);
        lv_obj_set_style_pad_column(row, PX(6), 0);
        lv_obj_set_style_radius(row, PX(4), 0);
        lv_obj_set_style_bg_color(row, lv_color_hex(C_KEY), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);    // a tap ticks: it does not reach the tile
        lv_obj_add_flag(row, LV_OBJ_FLAG_SCROLL_CHAIN_VER);
        if (it->st == 1) lv_obj_set_style_opa(row, LV_OPA_60, 0);
        rowref_t *r = malloc(sizeof(rowref_t));
        if (r) {
            snprintf(r->list, sizeof(r->list), "%s", s_lists[it->c & 3]);
            snprintf(r->id, sizeof(r->id), "%s", it->id);
            r->st = it->st;
            lv_obj_add_event_cb(row, on_row, LV_EVENT_CLICKED, r);
            lv_obj_add_event_cb(row, on_row_delete, LV_EVENT_DELETE, r);
        }
        tick_box(row, it, lv_font_get_line_height(ft));
        char title[72];
        snprintf(title, sizeof(title), "%s%s", it->prio && !it->st ? "! " : "", it->t);
        lv_obj_t *ti = text(row, title, ft, it->prio && !it->st ? C_ACCENT : 0xffffff);
        lv_obj_set_flex_grow(ti, 1);
        lv_label_set_long_mode(ti, big ? LV_LABEL_LONG_WRAP : LV_LABEL_LONG_DOT);
        if (it->st == 1) lv_obj_set_style_text_decor(ti, LV_TEXT_DECOR_STRIKETHROUGH, 0);
        uint32_t colour;
        due_text(it, now, due, sizeof(due), &colour);
        if (due[0]) text(row, due, fs, colour);
    }
    if (!n) text(b, "Nothing to do", fs, C_MUTED);
    if (s_more > 0) {
        char more[48];
        snprintf(more, sizeof(more), "+ %d more not shown", s_more);
        text(b, more, fs, C_MUTED);
    }
    // More than one list: a key at the bottom (full screen only).
    if (big && s_names[1][0]) {
        lv_obj_t *key = box(b, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_size(key, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_top(key, PX(6), 0);
        lv_obj_set_style_pad_column(key, PX(10), 0);
        char line[40];
        for (int i = 0; i < 4 && s_names[i][0]; i++) {
            snprintf(line, sizeof(line), LV_SYMBOL_STOP " %s", s_names[i]);
            text(key, line, fs, LIST_COLOUR[i]);
        }
    }
}

// "2 late - 3 today", or how many are open; into b.
static void summary(int n, uint32_t now, char *b, size_t len, uint32_t *colour)
{
    int open = 0, late = 0, today = 0;
    for (int i = 0; i < n; i++) {
        if (s_it[i].st) continue;
        open++;
        if (is_late(&s_it[i], now)) late++;
        else if (is_today(&s_it[i], now)) today++;
    }
    if (s_open > open) open = s_open;               // the hub left some out
    *colour = late ? C_LATE : today ? C_ACCENT : open ? C_MUTED : C_DONE;
    if (!open) snprintf(b, len, LV_SYMBOL_OK " All done");
    else if (late && today) snprintf(b, len, "%d late - %d due today", late, today);
    else if (late) snprintf(b, len, "%d late - %d to do", late, open);
    else if (today) snprintf(b, len, "%d due today - %d to do", today, open);
    else snprintf(b, len, "%d to do", open);
}

// The count, and the next few items, for a one-column tile: each title
// alone on its line, red if late, amber if due today.
static void draw_compact(lv_obj_t *b, int n, uint32_t now)
{
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(b, PX(1), 0);
    int open = 0, late = 0, today = 0;
    for (int i = 0; i < n; i++) {
        if (s_it[i].st) continue;
        open++;
        if (is_late(&s_it[i], now)) late++;
        else if (is_today(&s_it[i], now)) today++;
    }
    char line[48];
    if (s_open > open) open = s_open;               // the hub left some out
    if (!open) { text(b, LV_SYMBOL_OK " All done", UI.mid, C_DONE); return; }
    snprintf(line, sizeof(line), "%d to do", open);
    text(b, line, UI.mid, 0xffffff);
    if (late || today) {
        if (late && today) snprintf(line, sizeof(line), "%d late, %d today", late, today);
        else if (late) snprintf(line, sizeof(line), "%d late", late);
        else snprintf(line, sizeof(line), "%d due today", today);
        lv_obj_t *l = text(b, line, UI.small, late ? C_LATE : C_ACCENT);
        lv_obj_set_width(l, LV_PCT(100));
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    }
    int shown = 0;
    for (int i = 0; i < n && shown < 3; i++) {
        const hub_todo_t *it = &s_it[i];
        if (it->st) continue;
        const uint32_t c = is_late(it, now) ? C_LATE : is_today(it, now) ? C_ACCENT : 0xd8d8d8;
        lv_obj_t *ti = text(b, it->t, UI.small, c);
        lv_obj_set_size(ti, LV_PCT(100), lv_font_get_line_height(UI.small));     // one line, then "..."
        lv_label_set_long_mode(ti, LV_LABEL_LONG_DOT);
        shown++;
    }
}

void todo_draw(lv_obj_t *b, const char *entity, int span, bool big)
{
    lv_obj_clean(b);
#if CONFIG_IDF_TARGET_ESP32P4
    if (!s_it) s_it = heap_caps_malloc(sizeof(hub_todo_t) * HUB_TODO_ITEMS, MALLOC_CAP_SPIRAM);
#endif
    if (!s_it && !(s_it = malloc(sizeof(hub_todo_t) * HUB_TODO_ITEMS))) return;
    memset(s_names, 0, sizeof(s_names));
    memset(s_lists, 0, sizeof(s_lists));
    const int n = hub_todo_items(entity, s_it, HUB_TODO_ITEMS, s_names, s_lists);
    if (!hub_todo_totals(entity, &s_open, &s_more)) s_open = -1, s_more = 0;
    if (n < 0) { text(b, "Loading...", UI.small, C_MUTED); return; }
    if (!netcfg_time_valid()) { text(b, "Waiting for the time", UI.small, C_MUTED); return; }
    const uint32_t now = (uint32_t)time(NULL);
    if (span <= 1 && !big) draw_compact(b, n, now);
    else draw_list(b, n, now, big);
}

// ---------------------------------------------------------------- full screen

static void on_close(lv_event_t *e)
{
    lv_obj_delete_async(s_scr);         // not inside the button's own event
    s_scr = NULL;
}

// Redrawn when the items change, and every quarter hour ("late" moves on).
static int now_key(void) { return (int)(time(NULL) / 900); }

static void redraw(void)
{
    s_seq = hub_todo_seq();
    s_key = now_key();
    todo_draw(s_box, s_entity, 4, true);
    char line[48];
    uint32_t colour;
    const int n = hub_todo_items(s_entity, s_it, HUB_TODO_ITEMS, NULL, NULL);
    if (!hub_todo_totals(s_entity, &s_open, &s_more)) s_open = -1, s_more = 0;
    if (n >= 0 && netcfg_time_valid()) {
        summary(n, (uint32_t)time(NULL), line, sizeof(line), &colour);
        lv_label_set_text(s_sum, line);
        lv_obj_set_style_text_color(s_sum, lv_color_hex(colour), 0);
    }
}

void todo_open(const char *entity, const char *title)
{
    if (s_scr) return;
    snprintf(s_entity, sizeof(s_entity), "%s", entity);
    s_scr = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_scr);
    lv_obj_set_size(s_scr, UI.w, UI.h);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_scr, PX(8), 0);
    lv_obj_set_style_pad_row(s_scr, PX(6), 0);
    lv_obj_set_flex_flow(s_scr, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_flag(s_scr, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *top = lv_obj_create(s_scr);
    lv_obj_remove_style_all(top);
    lv_obj_set_size(top, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(top, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(top, PX(10), 0);
    lv_obj_t *x = lv_button_create(top);
    lv_obj_set_style_bg_color(x, lv_color_hex(C_KEY), 0);
    lv_obj_set_style_shadow_width(x, 0, 0);
    lv_obj_set_style_pad_hor(x, PX(12), 0);
    lv_obj_set_style_pad_ver(x, PX(7), 0);
    text(x, LV_SYMBOL_CLOSE, UI.body, 0xffffff);
    lv_obj_add_event_cb(x, on_close, LV_EVENT_CLICKED, NULL);
    text(top, title, UI.mid, 0xffffff);
    s_sum = text(top, "", UI.body, C_MUTED);

    s_box = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_box);
    lv_obj_set_width(s_box, LV_PCT(100));
    lv_obj_set_flex_grow(s_box, 1);
    redraw();
}

void todo_tick(void)
{
    if (s_scr && (hub_todo_seq() != s_seq || now_key() != s_key)) redraw();
}

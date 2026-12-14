// Calendar tiles (calendar.h): today's events, focused on now.
//
// A normal tile shows what is on now (with how far through it is) and what
// is next. A wide tile or a whole-page one lists the day (or days), the
// event on now highlighted with its progress, finished ones faded, and
// scrolled so now is at the top. A tap opens the list full screen.
//
// Drawing reads the hub's copy of the events, which takes the hub lock: so
// it never runs from code that already holds it (see dashboard.c's watch).
#include "calendar.h"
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
#define C_NOW    0x2b3a4a
#define C_ACCENT 0xf5a623

static const uint32_t CAL_COLOUR[4] = { 0x4a90e2, 0xf5a623, 0x2bb3a3, 0xbf5af2 };

static hub_event_t *s_ev;                       // a copy to draw from (LVGL task only), allocated
                                                // when first needed: no static memory (see hub.c)
static char s_names[4][24];

// The full-screen view.
static lv_obj_t *s_scr, *s_box, *s_date;
static char s_entity[HUB_ENTITY_LEN];
static int s_days;
static uint32_t s_seq;
static int s_min;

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

static void hm(uint32_t t, char *b, size_t n)
{
    const time_t tt = t;
    struct tm tm;
    localtime_r(&tt, &tm);
    strftime(b, n, "%H:%M", &tm);
}

static int day_key(uint32_t t)
{
    const time_t tt = t;
    struct tm tm;
    localtime_r(&tt, &tm);
    return (tm.tm_year + 1900) * 400 + tm.tm_yday;
}

static void day_name(uint32_t t, uint32_t now, char *b, size_t n)
{
    const int d = day_key(t), today = day_key(now);
    if (d == today) { snprintf(b, n, "Today"); return; }
    if (d == day_key(now + 86400)) { snprintf(b, n, "Tomorrow"); return; }
    const time_t tt = t;
    struct tm tm;
    localtime_r(&tt, &tm);
    strftime(b, n, "%A %d %b", &tm);
}

static void left_text(uint32_t secs, char *b, size_t n)
{
    const unsigned m = (secs + 59) / 60;
    if (m < 60) snprintf(b, n, "%u min", m);
    else if (m % 60 == 0) snprintf(b, n, "%u h", m / 60);
    else snprintf(b, n, "%u h %02u", m / 60, m % 60);
}

static lv_obj_t *progress(lv_obj_t *parent, int pct, int h)
{
    lv_obj_t *bar = lv_bar_create(parent);
    lv_bar_set_range(bar, 0, 100);
    lv_bar_set_value(bar, pct < 0 ? 0 : pct > 100 ? 100 : pct, LV_ANIM_OFF);
    lv_obj_set_size(bar, LV_PCT(100), h);
    lv_obj_set_style_bg_color(bar, lv_color_hex(0x3a4048), 0);
    lv_obj_set_style_bg_color(bar, lv_color_hex(C_ACCENT), LV_PART_INDICATOR);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(bar, LV_OBJ_FLAG_EVENT_BUBBLE);
    return bar;
}

// Now and next, for a one-column tile.
static void draw_compact(lv_obj_t *b, int n, uint32_t now)
{
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(b, PX(2), 0);
    const hub_event_t *cur = NULL, *next = NULL;
    const int today = day_key(now);
    for (int i = 0; i < n; i++) {
        const hub_event_t *e = &s_ev[i];
        if (e->allday) continue;
        if (e->s <= now && now < e->e && !cur) cur = e;
        else if (e->s > now && !next && day_key(e->s) == today) next = e;
    }
    char t[16], l[24], line[96];
    if (cur) {
        lv_obj_t *nw = text(b, "NOW", UI.small, C_ACCENT);
        (void)nw;
        lv_obj_t *ti = text(b, cur->t, UI.body, 0xffffff);
        lv_obj_set_width(ti, LV_PCT(100));
        lv_label_set_long_mode(ti, LV_LABEL_LONG_DOT);
        progress(b, (int)((now - cur->s) * 100 / (cur->e - cur->s ? cur->e - cur->s : 1)), PX(5));
        hm(cur->e, t, sizeof(t));
        left_text(cur->e - now, l, sizeof(l));
        snprintf(line, sizeof(line), "until %s - %s left", t, l);
        text(b, line, UI.small, C_MUTED);
    }
    if (next) {
        hm(next->s, t, sizeof(t));
        if (cur) {
            snprintf(line, sizeof(line), "Next %s %s", t, next->t);
            lv_obj_t *x = text(b, line, UI.small, 0xd8d8d8);
            lv_obj_set_width(x, LV_PCT(100));
            lv_label_set_long_mode(x, LV_LABEL_LONG_DOT);
        } else {
            text(b, "NEXT", UI.small, C_MUTED);
            lv_obj_t *ti = text(b, next->t, UI.body, 0xffffff);
            lv_obj_set_width(ti, LV_PCT(100));
            lv_label_set_long_mode(ti, LV_LABEL_LONG_DOT);
            left_text(next->s - now, l, sizeof(l));
            snprintf(line, sizeof(line), "at %s - in %s", t, l);
            text(b, line, UI.small, C_MUTED);
        }
    }
    if (!cur && !next) text(b, "Nothing more today", UI.small, C_MUTED);
}

// The agenda: a scrolling list, now at the top.
static void draw_list(lv_obj_t *b, int n, uint32_t now, int days, bool big)
{
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(b, PX(3), 0);
    lv_obj_add_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(b, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(b, LV_SCROLLBAR_MODE_OFF);
    const lv_font_t *ft = big ? UI.mid : UI.body, *fs = big ? UI.body : UI.small;
    lv_obj_t *focus = NULL;
    int last_day = -1;
    char t1[16], t2[16], line[64];
    bool any = false;
    for (int i = 0; i < n; i++) {
        const hub_event_t *e = &s_ev[i];
        const bool past = e->e <= now, on = e->s <= now && now < e->e;
        // A heading for each day (when the tile shows more than today).
        const int dk = day_key(e->s < now && on ? now : e->s);
        if (days > 1 && dk != last_day) {
            day_name(e->s < now && on ? now : e->s, now, line, sizeof(line));
            lv_obj_t *h = text(b, line, fs, C_ACCENT);
            lv_obj_set_style_pad_top(h, last_day < 0 ? 0 : PX(4), 0);
            last_day = dk;
        }
        any = true;
        lv_obj_t *row = box(b, LV_FLEX_FLOW_ROW);
        lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_all(row, PX(4), 0);
        lv_obj_set_style_pad_column(row, PX(6), 0);
        lv_obj_set_style_radius(row, PX(4), 0);
        lv_obj_set_style_border_side(row, LV_BORDER_SIDE_LEFT, 0);
        lv_obj_set_style_border_width(row, PX(3), 0);
        lv_obj_set_style_border_color(row, lv_color_hex(CAL_COLOUR[e->c & 3]), 0);
        if (on && !e->allday) {
            lv_obj_set_style_bg_color(row, lv_color_hex(C_NOW), 0);
            lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        }
        if (past) lv_obj_set_style_opa(row, LV_OPA_50, 0);
        // Time column.
        if (e->allday) snprintf(line, sizeof(line), "All day");
        else { hm(e->s, t1, sizeof(t1)); hm(e->e, t2, sizeof(t2)); snprintf(line, sizeof(line), "%s\n%s", t1, t2); }
        lv_obj_t *tc = text(row, line, fs, on ? 0xffffff : C_MUTED);
        lv_obj_set_width(tc, lv_text_get_width("00:00", 5, fs, 0) + PX(4));
        // Title, place, and for the one on now its progress.
        lv_obj_t *col = box(row, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_grow(col, 1);
        lv_obj_set_height(col, LV_SIZE_CONTENT);
        lv_obj_t *ti = text(col, e->t, ft, 0xffffff);
        lv_obj_set_width(ti, LV_PCT(100));
        lv_label_set_long_mode(ti, LV_LABEL_LONG_DOT);
        if (e->loc[0] || (on && !e->allday)) {
            char l[24];
            if (on && !e->allday) {
                left_text(e->e - now, l, sizeof(l));
                snprintf(line, sizeof(line), "%s%s%s left", e->loc, e->loc[0] ? " - " : "", l);
            } else {
                snprintf(line, sizeof(line), "%s", e->loc);
            }
            lv_obj_t *lo = text(col, line, fs, on ? C_ACCENT : C_MUTED);
            lv_obj_set_width(lo, LV_PCT(100));
            lv_label_set_long_mode(lo, LV_LABEL_LONG_DOT);
        }
        if (on && !e->allday) progress(col, (int)((now - e->s) * 100 / (e->e - e->s ? e->e - e->s : 1)), PX(4));
        // Scroll to the first one not finished (on now, or next).
        if (!focus && !past && !e->allday) focus = row;
    }
    if (!any) text(b, days > 1 ? "Nothing coming up" : "Nothing today", fs, C_MUTED);
    if (focus) {
        lv_obj_update_layout(b);
        const int32_t y = lv_obj_get_y(focus) - PX(4);
        lv_obj_scroll_to_y(b, y > 0 ? y : 0, LV_ANIM_OFF);
    }
    // More than one calendar: a key at the bottom (full screen only).
    if (big && s_names[1][0]) {
        lv_obj_t *key = box(b, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_size(key, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_top(key, PX(6), 0);
        lv_obj_set_style_pad_column(key, PX(10), 0);
        for (int i = 0; i < 4 && s_names[i][0]; i++) {
            snprintf(line, sizeof(line), LV_SYMBOL_STOP " %s", s_names[i]);
            text(key, line, fs, CAL_COLOUR[i]);
        }
    }
}

void calendar_draw(lv_obj_t *b, const char *entity, int span, int days, bool big)
{
    lv_obj_clean(b);
    if (!s_ev && !(s_ev = malloc(sizeof(hub_event_t) * HUB_CAL_EVENTS))) return;
    memset(s_names, 0, sizeof(s_names));
    const int n = hub_cal_events(entity, s_ev, HUB_CAL_EVENTS, s_names);
    if (n < 0) { text(b, "Loading...", UI.small, C_MUTED); return; }
    if (!netcfg_time_valid()) { text(b, "Waiting for the time", UI.small, C_MUTED); return; }
    const uint32_t now = (uint32_t)time(NULL);
    if (span <= 1 && !big) draw_compact(b, n, now);
    else draw_list(b, n, now, days, big);
}

// ---------------------------------------------------------------- full screen

static void on_close(lv_event_t *e)
{
    lv_obj_delete(s_scr);
    s_scr = NULL;
}

static void redraw(void)
{
    s_seq = hub_cal_seq();
    s_min = (int)(time(NULL) / 60);
    char d[32] = "";
    if (netcfg_time_valid()) {
        const time_t t = time(NULL);
        struct tm tm;
        localtime_r(&t, &tm);
        strftime(d, sizeof(d), "%A %d %B  %H:%M", &tm);
    }
    lv_label_set_text(s_date, d);
    calendar_draw(s_box, s_entity, 4, s_days, true);
}

void calendar_open(const char *entity, const char *title, int days)
{
    if (s_scr) return;
    snprintf(s_entity, sizeof(s_entity), "%s", entity);
    s_days = days;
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
    s_date = text(top, "", UI.body, C_MUTED);

    s_box = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_box);
    lv_obj_set_width(s_box, LV_PCT(100));
    lv_obj_set_flex_grow(s_box, 1);
    redraw();
}

void calendar_tick(void)
{
    if (s_scr && (hub_cal_seq() != s_seq || (int)(time(NULL) / 60) != s_min)) redraw();
}

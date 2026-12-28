// The dashboard: the hub's tiles, one page at a time.
//
//   [<]  Page name  [>]   12:34  o  [gear]     30 px header
//   +-----------+ +-----------+
//   | Kitchen   | | CO2       |                tiles 151 x 99, two across;
//   | On  70%   | | 812 ppm   |                a thermostat takes a full row
//   | ===o----- | | Good      |
//   +-----------+ +-----------+
//
// With scenes on the display's strip, a 30 px row of them runs along the
// bottom, and the tiles shrink (to 81 px at 320x240) so two rows still fit.
// Tap a scene to apply it; hold it to save the room into it, after a confirm.
//
// Those are the sizes at 320x240. Bigger screens scale the lot (ui.h), and
// wide ones (the 9") put four tiles across, so a page's 8 fit without scrolling.
//
// Wide tiles (the hub's "w":2) take two columns: thermostats, graphs, weather
// and media by default. On a two-column screen that is a full row.
//
// Graph tiles draw a sensor's history (the hub's "hist") as a line, with the
// live reading as its last point. Gauges are a 252-degree arc with the
// good / warn / bad bands inside it. Weather is now plus a few days of
// forecast (the hub's "fc"), with small drawn icons. Media is title, artist,
// previous / play-pause / next and a volume slider.
//
// Only the current page's tiles exist as LVGL objects; the rest of the
// layout lives in the hub model. An LVGL timer watches the model and
// rebuilds the page when a new layout arrives, or redraws a tile when its
// state changes.
#include "dashboard.h"
#include "hub.h"
#include "calc.h"
#include "speaker.h"
#include "clock.h"
#include "messages.h"
#include "calendar.h"
#include "todo.h"
#include "signs.h"
#include "player.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "esp_log.h"
#include "netcfg.h"
#include "ui.h"

#include "sdkconfig.h"
#if CONFIG_HAD_LARGE_SCREEN
#define PER_PAGE 18                 // the hub's MAX_TILES_PER_PAGE_LARGE (screens 800+ wide)
#else
#define PER_PAGE 8                  // the hub's MAX_TILES_PER_PAGE
#endif
#define DENSE_SCALE 0.65f           // a crowded page on a wide screen: tiles drawn this much smaller
#define SEND_AFTER_MS 800           // thermostat: send the target once the taps stop

#define C_BG     0x15171a
#define C_BAR    0x22262b
#define C_CARD   0x2a2f35
#define C_CARD_ON 0x5a4313
#define C_ACCENT 0xf5a623
#define C_MUTED  0xb0b0b0
#define C_GOOD   0x3fb950
#define C_BAD    0xef5350
#define C_BTN    0x3a4048
#define C_STRIP  0x1c1f23
#define C_NOTE   0x2f5d3a
#define C_ERROR  0x7a2a22
#define C_CLOUD  0xc9ced6
#define C_RAIN   0x5aa9ff

typedef struct {
    int idx;                        // into hub_layout()->tiles
    uint32_t seq;
    hub_kind_t kind;
    char entity[HUB_ENTITY_LEN];
    bool dimmable;
    lv_obj_t *card, *name, *sub, *slider, *sw, *val, *unit, *lvl, *tgt, *mode;
    // Graph, gauge, weather and media.
    int w;                          // the card's width
    lv_obj_t *chart, *arc, *icon, *days, *play;
    lv_chart_series_t *ser;
    // Thermostat: what the last state said, and a target being set here.
    float tgt_v, tmin, tmax, step;
    char modes[HUB_MAX_MODES][10];
    int nmodes, cur_mode;
    lv_timer_t *send_timer;
    lv_timer_t *flash_timer;        // button: the tap's flash
    uint8_t tool;                   // hub_tool_t: a button that opens a tool here
    // Calendar: drawn in watch() outside the hub lock, when its events, the
    // minute or the tile changed.
    bool cal_dirty;
    uint32_t cal_seq;
    int cal_min;
    uint8_t span, ndays;
} ui_tile_t;

static ui_tile_t s_ui[PER_PAGE];
static int s_nui;
static uint32_t s_gen = UINT32_MAX;
static int s_page;
static lv_obj_t *s_grid, *s_title, *s_prev, *s_next, *s_clock, *s_dot, *s_msg;
static lv_obj_t *s_overlay, *s_toast;
static lv_timer_t *s_overlay_timer, *s_toast_timer;
static void (*s_on_settings)(void);
static lv_style_t st_card, st_name, st_small, st_btn;
static char s_title_txt[HUB_NAME_LEN];
static int s_bar_h, s_gap, s_tile_w, s_tile_h;     // set in dashboard_build() for this screen
static int s_grid_h;                // the grid's height, less the scene strip (build_strip)
static int s_inset;                 // room kept under the top bar for a sign's banner
// The sizes tiles are drawn at: the screen's, or on a wide screen a smaller
// set for a page with more than 8 tiles' worth of cells (tile_scale()).
static ui_t s_norm, s_dense;
static bool s_dense_on;             // the page showing now is dense
static int s_strip_h;                               // the scene strip's row, when there is one

// The scene strip. Its chips are rebuilt with each layout; ids are copied so
// the tap handlers never read the hub model unlocked.
static lv_obj_t *s_strip, *s_chips[HUB_MAX_SCENES];
static char s_scene_id[HUB_MAX_SCENES][HUB_SCENE_ID_LEN];
static char s_scene_name[HUB_MAX_SCENES][HUB_PAGE_NAME_LEN];
static bool s_scene_locked[HUB_MAX_SCENES];
static int s_nscenes;
static uint32_t s_scene_seq = UINT32_MAX;
static lv_obj_t *s_confirm, *s_confirm_q;
static int s_confirm_idx = -1;

// ---------------------------------------------------------------- small things

static void toast_colour(const char *text, uint32_t colour)
{
    lv_obj_set_style_bg_color(s_toast, lv_color_hex(colour), 0);
    lv_label_set_text(lv_obj_get_child(s_toast, 0), text);
    lv_obj_remove_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
    lv_timer_reset(s_toast_timer);
    lv_timer_resume(s_toast_timer);
}
static void toast(const char *text) { toast_colour(text, C_ERROR); }
static void toast_hide(lv_timer_t *t) { lv_obj_add_flag(s_toast, LV_OBJ_FLAG_HIDDEN); lv_timer_pause(t); }

static void not_sent(bool ok) { if (!ok) toast("Not connected to the hub"); }

static lv_obj_t *label(lv_obj_t *parent, lv_style_t *st, const lv_font_t *font)
{
    lv_obj_t *l = lv_label_create(parent);
    if (st) lv_obj_add_style(l, st, 0);
    // The styles carry the screen's fonts; set them from UI so a label made
    // while a dense page's smaller scale is in force gets the smaller ones.
    if (!font && st == &st_name) font = UI.body;
    if (!font && st == &st_small) font = UI.small;
    if (font) lv_obj_set_style_text_font(l, font, 0);
    lv_label_set_text(l, "");
    return l;
}

static lv_obj_t *flat_button(lv_obj_t *parent, const char *text, lv_event_cb_t cb, void *arg)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_add_style(b, &st_btn, 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, arg);
    return b;
}

static void set_text(lv_obj_t *l, const char *text)
{
    if (strcmp(lv_label_get_text(l), text)) lv_label_set_text(l, text);
}

// How wide a line of text is in a font, in pixels.
static int text_w(const char *s, const lv_font_t *f)
{
    lv_point_t p;
    lv_text_get_size(&p, s, f, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return p.x;
}

static const char *mode_name(const char *m)
{
    return !strcmp(m, "heat") ? "Heat" : !strcmp(m, "cool") ? "Cool" : !strcmp(m, "off") ? "Off"
         : !strcmp(m, "auto") || !strcmp(m, "heat_cool") ? "Auto" : !strcmp(m, "dry") ? "Dry"
         : !strcmp(m, "fan_only") ? "Fan" : m;
}

// The built-in symbol font has no lock, so locks keep the power symbol.
static const char *icon_symbol(hub_icon_t ic)
{
    switch (ic) {
    case HUB_IC_FAN:   return LV_SYMBOL_REFRESH;
    case HUB_IC_COVER: return LV_SYMBOL_UP LV_SYMBOL_DOWN;
    case HUB_IC_BELL:  return LV_SYMBOL_BELL;
    case HUB_IC_PLAY:  return LV_SYMBOL_PLAY;
    case HUB_IC_CALC:  return LV_SYMBOL_KEYBOARD;
    case HUB_IC_SPEAKER: return LV_SYMBOL_AUDIO;
    case HUB_IC_CLOCK: return LV_SYMBOL_BELL;
    case HUB_IC_MSG:   return LV_SYMBOL_LIST;
    case HUB_IC_SIGN:  return LV_SYMBOL_EYE_OPEN;
    case HUB_IC_VIDEO: return LV_SYMBOL_VIDEO;
    default:           return LV_SYMBOL_POWER;
    }
}

// A card spanning `span` columns.
static int tile_width(int span) { return span * s_tile_w + (span - 1) * s_gap; }

// Switch PX() and the UI fonts to the dense page's scale, or back. Only the
// tile code runs in between (building a page, updating its tiles), so the
// bar, the strip and the other screens keep the screen's sizes.
static void tile_scale(bool dense)
{
    const ui_t *x = dense ? &s_dense : &s_norm;
    UI.s = x->s;
    UI.small = x->small; UI.body = x->body; UI.mid = x->mid; UI.big = x->big;
}

// ---------------------------------------------------------------- weather icons
//
// The built-in fonts have no weather symbols, so they are drawn: a sun is a
// circle, a cloud three, rain some short strokes under a cloud...

static lv_obj_t *blob(lv_obj_t *parent, int x, int y, int w, int h, int radius, uint32_t colour)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(colour), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static void cloud(lv_obj_t *c, int x, int y, int s, uint32_t colour)
{
    blob(c, x, y + s * 30 / 100, s * 45 / 100, s * 45 / 100, LV_RADIUS_CIRCLE, colour);
    blob(c, x + s * 25 / 100, y + s * 10 / 100, s * 55 / 100, s * 55 / 100, LV_RADIUS_CIRCLE, colour);
    blob(c, x + s * 55 / 100, y + s * 30 / 100, s * 45 / 100, s * 45 / 100, LV_RADIUS_CIRCLE, colour);
    blob(c, x + s * 15 / 100, y + s * 45 / 100, s * 75 / 100, s * 30 / 100, s * 15 / 100, colour);
}

static lv_obj_t *wx_icon(lv_obj_t *parent, const char *c, int s)
{
    lv_obj_t *box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, s, s);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    const int q = s / 10 > 1 ? s / 10 : 1;               // a stroke
    if (!strcmp(c, "sunny")) {
        blob(box, s / 5, s / 5, s * 3 / 5, s * 3 / 5, LV_RADIUS_CIRCLE, C_ACCENT);
    } else if (!strcmp(c, "clear-night")) {
        blob(box, s / 5, s / 5, s * 3 / 5, s * 3 / 5, LV_RADIUS_CIRCLE, 0xe8e2c0);
        blob(box, s * 2 / 5, s / 8, s * 3 / 5, s * 3 / 5, LV_RADIUS_CIRCLE, C_CARD);   // bite out a crescent
    } else if (!strcmp(c, "partlycloudy")) {
        blob(box, 0, 0, s * 55 / 100, s * 55 / 100, LV_RADIUS_CIRCLE, C_ACCENT);
        cloud(box, s / 5, s / 4, s * 4 / 5, C_CLOUD);
    } else if (!strcmp(c, "fog")) {
        for (int i = 0; i < 3; i++) blob(box, i % 2 ? s / 5 : 0, s / 4 + i * s / 4, s * 4 / 5, q * 3 / 2, q, C_CLOUD);
    } else if (!strcmp(c, "windy") || !strcmp(c, "windy-variant")) {
        for (int i = 0; i < 3; i++) blob(box, 0, s / 4 + i * s / 4, s * (90 - 25 * (i % 2)) / 100, q * 3 / 2, q, C_CLOUD);
    } else if (!strcmp(c, "exceptional") || !c[0]) {
        lv_obj_t *l = lv_label_create(box);
        lv_label_set_text(l, c[0] ? LV_SYMBOL_WARNING : "");
        lv_obj_center(l);
    } else {
        // Everything else starts with a cloud, and what falls from it.
        cloud(box, 0, 0, s * 9 / 10, C_CLOUD);
        const bool rain = strstr(c, "rain") || !strcmp(c, "pouring");
        const bool snow = strstr(c, "snow") || !strcmp(c, "hail");
        const bool storm = strstr(c, "lightning") != NULL;
        for (int i = 0; i < 3; i++) {
            const int x = s / 5 + i * s / 4, y = s * 78 / 100;
            if (storm && i == 1) blob(box, x, y - q, q * 2, s / 4, 0, C_ACCENT);
            else if (rain) blob(box, x, y, q * 3 / 2 > 1 ? q * 3 / 2 : 2, s / 5, q, C_RAIN);
            else if (snow) blob(box, x, y + q, q * 2, q * 2, LV_RADIUS_CIRCLE, 0xffffff);
        }
    }
    return box;
}

// ---------------------------------------------------------------- taps

static void on_card(lv_event_t *e)
{
    ui_tile_t *u = lv_event_get_user_data(e);
    not_sent(hub_toggle(u->entity));
}

static void on_slider(lv_event_t *e)
{
    ui_tile_t *u = lv_event_get_user_data(e);
    const int v = lv_slider_get_value(u->slider);
    if (lv_event_get_code(e) == LV_EVENT_VALUE_CHANGED) {
        lv_label_set_text_fmt(u->sub, "%d%%", v);   // a level: brightness, fan speed or position
    } else {
        not_sent(hub_brightness(u->entity, v));
    }
}

static void flash_end(lv_timer_t *t)
{
    ui_tile_t *u = lv_timer_get_user_data(t);
    u->flash_timer = NULL;              // one-shot: LVGL deletes it after this
    lv_obj_set_style_bg_color(u->card, lv_color_hex(C_CARD), 0);
    u->seq--;                           // redraw from the model on the next watch
}

static void on_tool(lv_event_t *e)
{
    const ui_tile_t *u = lv_event_get_user_data(e);
    if (u->tool == HUB_TOOL_CALC) calc_open();
    else if (u->tool == HUB_TOOL_SPEAKER) speaker_open();
    else if (u->tool == HUB_TOOL_CLOCK) clock_open();
    else if (u->tool == HUB_TOOL_MSGS) messages_open();
    else if (u->tool == HUB_TOOL_SIGNS) signs_open();
}

static void on_calendar(lv_event_t *e)
{
    const ui_tile_t *u = lv_event_get_user_data(e);
    calendar_open(u->entity, lv_label_get_text(u->name), u->ndays > 3 ? u->ndays : 3);
}

static void on_todo(lv_event_t *e)
{
    const ui_tile_t *u = lv_event_get_user_data(e);
    todo_open(u->entity, lv_label_get_text(u->name));
}

static void on_press(lv_event_t *e)
{
    ui_tile_t *u = lv_event_get_user_data(e);
    const bool ok = hub_press(u->entity);
    not_sent(ok);
    if (!ok || u->flash_timer) return;
    lv_obj_set_style_bg_color(u->card, lv_color_hex(C_CARD_ON), 0);
    u->flash_timer = lv_timer_create(flash_end, 300, u);
    lv_timer_set_repeat_count(u->flash_timer, 1);
}

static void send_target(lv_timer_t *t)
{
    ui_tile_t *u = lv_timer_get_user_data(t);
    u->send_timer = NULL;               // a one-shot timer: LVGL deletes it after this
    not_sent(hub_target(u->entity, u->tgt_v));
}

static void nudge(ui_tile_t *u, int dir)
{
    if (isnan(u->tgt_v)) return;
    float v = roundf((u->tgt_v + dir * u->step) / u->step) * u->step;
    v = v < u->tmin ? u->tmin : v > u->tmax ? u->tmax : v;
    u->tgt_v = v;
    lv_label_set_text_fmt(u->tgt, "%.1f°", (double)v);
    if (u->send_timer) {
        lv_timer_reset(u->send_timer);
    } else {
        u->send_timer = lv_timer_create(send_target, SEND_AFTER_MS, u);
        lv_timer_set_repeat_count(u->send_timer, 1);
    }
}
static void on_minus(lv_event_t *e) { nudge(lv_event_get_user_data(e), -1); }
static void on_plus(lv_event_t *e)  { nudge(lv_event_get_user_data(e), +1); }

static void on_mode(lv_event_t *e)
{
    ui_tile_t *u = lv_event_get_user_data(e);
    if (!u->nmodes) return;
    const int next = (u->cur_mode + 1) % u->nmodes;
    lv_label_set_text(lv_obj_get_child(u->mode, 0), mode_name(u->modes[next]));
    not_sent(hub_mode(u->entity, u->modes[next]));
}

static void on_prev_track(lv_event_t *e) { not_sent(hub_media(((ui_tile_t *)lv_event_get_user_data(e))->entity, "prev")); }
static void on_next_track(lv_event_t *e) { not_sent(hub_media(((ui_tile_t *)lv_event_get_user_data(e))->entity, "next")); }
static void on_play(lv_event_t *e)
{
    ui_tile_t *u = lv_event_get_user_data(e);
    not_sent(hub_media(u->entity, "play"));
}
static void on_volume(lv_event_t *e)
{
    ui_tile_t *u = lv_event_get_user_data(e);
    not_sent(hub_volume(u->entity, lv_slider_get_value(u->slider)));
}

// ---------------------------------------------------------------- drawing a tile's state

static uint32_t level_colour(int lvl, uint32_t none)
{
    return lvl == 1 ? C_GOOD : lvl == 2 ? C_ACCENT : lvl == 3 ? C_BAD : none;
}

static void fmt_num(char *b, size_t n, float v)
{
    if (fabsf(v) >= 100) snprintf(b, n, "%.0f", (double)v);
    else snprintf(b, n, "%.1f", (double)v);
}

// The history, and the live reading as its last point.
static void update_graph(ui_tile_t *u, const hub_tile_t *t, const hub_extra_t *X)
{
    char b[48], lo_s[12], hi_s[12];
    const char *val = t->ok ? t->val : "--", *unit = t->ok ? t->unit : "";
    set_text(u->val, val);
    lv_obj_set_style_text_color(u->val, lv_color_hex(level_colour(t->lvl, 0xffffff)), 0);
    set_text(u->unit, unit);
    // The reading and its unit at the top right, sized from the text so they
    // never run off the card; the name has what is left. On a narrow card the
    // reading drops a font size rather than squeeze the name to nothing.
    const int iw = u->w - 2 * PX(8), gap = PX(3);
    const int uw = unit[0] ? text_w(unit, UI.small) + gap : 0;
    const lv_font_t *vf = UI.mid;
    if (iw - uw - text_w(val, vf) < iw * 2 / 5) vf = UI.body;
    const int vw = text_w(val, vf);
    const int lh_v = lv_font_get_line_height(vf), lh_s = lv_font_get_line_height(UI.small);
    const int base = lv_font_get_line_height(UI.mid) - PX(2);       // where the small text sits
    lv_obj_set_style_text_font(u->val, vf, 0);
    lv_obj_set_pos(u->val, iw - uw - vw, base - lh_v);
    lv_obj_set_pos(u->unit, iw - uw + gap, base - lh_s);
    lv_obj_set_pos(u->name, 0, base - lh_s);
    lv_obj_set_width(u->name, iw - uw - vw - PX(8) > PX(20) ? iw - uw - vw - PX(8) : PX(20));
    const int n = X ? X->graph.n : 0;
    float lo = INFINITY, hi = -INFINITY;
    for (int i = 0; i < n; i++) {
        float v = (i == n - 1 && t->ok && !isnan(t->num)) ? t->num : X->graph.v[i];
        if (isnan(v)) continue;
        if (v < lo) lo = v;
        if (v > hi) hi = v;
    }
    if (!n || lo > hi) {
        set_text(u->lvl, "no history yet");
        lv_chart_set_point_count(u->chart, 2);
        lv_chart_set_all_value(u->chart, u->ser, LV_CHART_POINT_NONE);
        return;
    }
    const int h = X->graph.hours;
    fmt_num(lo_s, sizeof(lo_s), lo);
    fmt_num(hi_s, sizeof(hi_s), hi);
    if (h < 48) snprintf(b, sizeof(b), "%s - %s  %dh", lo_s, hi_s, h);
    else snprintf(b, sizeof(b), "%s - %s  %dd", lo_s, hi_s, h / 24);
    set_text(u->lvl, b);
    // Hundredths, so a temperature's tenths still make a smooth line.
    const float pad = (hi - lo) * 0.1f > 0.05f ? (hi - lo) * 0.1f : 0.5f;
    lv_chart_set_range(u->chart, LV_CHART_AXIS_PRIMARY_Y, (int32_t)floorf((lo - pad) * 100), (int32_t)ceilf((hi + pad) * 100));
    lv_chart_set_point_count(u->chart, n);
    for (int i = 0; i < n; i++) {
        float v = (i == n - 1 && t->ok && !isnan(t->num)) ? t->num : X->graph.v[i];
        lv_chart_set_value_by_id(u->chart, u->ser, i, isnan(v) ? LV_CHART_POINT_NONE : (int32_t)lroundf(v * 100));
    }
    lv_chart_refresh(u->chart);
}

static void update_gauge(ui_tile_t *u, const hub_tile_t *t, const hub_extra_t *X)
{
    const char *val = t->ok ? t->val : "--", *unit = t->ok ? t->unit : "";
    set_text(u->val, val);
    set_text(u->unit, unit);
    // The biggest font whose reading, with the unit under it, fits inside the ring.
    const int r_in = lv_obj_get_style_width(u->arc, 0) / 2 - PX(8);
    const int lh_s = unit[0] ? lv_font_get_line_height(UI.small) : 0;
    const lv_font_t *fonts[] = { UI.mid, UI.body, UI.small }, *vf = UI.small;
    for (int i = 0; i < 3; i++) {
        if (text_w(val, fonts[i]) <= r_in * 17 / 10 && lv_font_get_line_height(fonts[i]) + lh_s <= r_in * 19 / 10) {
            vf = fonts[i];
            break;
        }
    }
    lv_obj_set_style_text_font(u->val, vf, 0);
    lv_obj_align(u->val, LV_ALIGN_CENTER, 0, -lh_s / 2);
    lv_obj_align(u->unit, LV_ALIGN_CENTER, 0, lv_font_get_line_height(vf) / 2);
    const float lo = X ? X->gauge.lo : 0, hi = X ? X->gauge.hi : 100;
    float f = (t->ok && !isnan(t->num)) ? (t->num - lo) / (hi - lo) : 0;
    f = f < 0 ? 0 : f > 1 ? 1 : f;
    lv_arc_set_value(u->arc, (int32_t)(f * 1000));
    lv_obj_set_style_arc_color(u->arc, lv_color_hex(level_colour(t->lvl, C_ACCENT)), LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(u->arc, t->ok && !isnan(t->num) ? LV_OPA_COVER : LV_OPA_TRANSP, LV_PART_INDICATOR);
}

static void update_weather(ui_tile_t *u, const hub_tile_t *t, const hub_extra_t *X)
{
    char b[48];
    if (t->ok) snprintf(b, sizeof(b), "%s%s%s", t->val, t->unit[0] ? " " : "", t->unit);
    set_text(u->val, t->ok ? b : "--");
    if (t->ok && t->hum >= 0) snprintf(b, sizeof(b), "%s  %d%%", t->txt, t->hum);
    else snprintf(b, sizeof(b), "%s", t->ok ? t->txt : "unavailable");
    set_text(u->lvl, b);
    // Icons and days are cheap to rebuild, and change rarely.
    lv_obj_clean(u->icon);
    if (t->ok) lv_obj_center(wx_icon(u->icon, t->cond, lv_obj_get_height(u->icon)));
    if (!u->days) return;
    lv_obj_clean(u->days);
    const int want = UI.cols >= 4 ? 3 : 5;
    for (int i = 0; X && i < X->weather.nd && i < want; i++) {
        const hub_day_t *D = &X->weather.day[i];
        lv_obj_t *col = lv_obj_create(u->days);
        lv_obj_remove_style_all(col);
        lv_obj_set_size(col, LV_SIZE_CONTENT, LV_PCT(100));
        lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(col, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_remove_flag(col, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_label_set_text(label(col, &st_small, NULL), D->d);
        wx_icon(col, D->c, PX(20));
        if (!isnan(D->hi) && !isnan(D->lo)) snprintf(b, sizeof(b), "%.0f° %.0f°", (double)D->hi, (double)D->lo);
        else if (!isnan(D->hi)) snprintf(b, sizeof(b), "%.0f°", (double)D->hi);
        else b[0] = 0;
        lv_obj_t *temps = label(col, &st_small, NULL);
        lv_obj_set_style_text_color(temps, lv_color_hex(0xf0f0f0), 0);
        lv_label_set_text(temps, b);
    }
}

static void update_media(ui_tile_t *u, const hub_tile_t *t, const hub_extra_t *X)
{
    const char *title = X && X->media.ti[0] ? X->media.ti : t->val;
    set_text(u->val, t->ok ? title : "unavailable");
    set_text(u->lvl, t->ok && X ? X->media.ar : "");
    set_text(lv_obj_get_child(u->play, 0), t->ok && t->on ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    if (t->vol >= 0) {
        lv_obj_remove_flag(u->slider, LV_OBJ_FLAG_HIDDEN);
        if (!lv_obj_has_state(u->slider, LV_STATE_PRESSED)) lv_slider_set_value(u->slider, t->vol, LV_ANIM_OFF);
    } else {
        lv_obj_add_flag(u->slider, LV_OBJ_FLAG_HIDDEN);
    }
}

static void update(ui_tile_t *u, const hub_tile_t *t, const hub_extra_t *X)
{
    char b[32];
    lv_obj_set_style_opa(u->card, t->ok ? LV_OPA_COVER : LV_OPA_50, 0);
    switch (u->kind) {
    case HUB_GRAPH:   update_graph(u, t, X); break;
    case HUB_GAUGE:   update_gauge(u, t, X); break;
    case HUB_WEATHER: update_weather(u, t, X); break;
    case HUB_MEDIA:   update_media(u, t, X); break;
    case HUB_CALENDAR: u->cal_dirty = true; break;     // drawn in watch(), outside the hub lock
    case HUB_TODO: u->cal_dirty = true; break;
    case HUB_LIGHT:
    case HUB_SWITCH:
        lv_obj_set_style_bg_color(u->card, lv_color_hex(t->ok && t->on ? C_CARD_ON : C_CARD), 0);
        lv_obj_set_style_text_color(lv_obj_get_child(u->card, 1),
                                    lv_color_hex(t->ok && t->on ? C_ACCENT : 0x808080), 0);
        if (!t->ok)                     snprintf(b, sizeof(b), "unavailable");
        else if (t->txt[0])             snprintf(b, sizeof(b), "%s", t->txt);
        else if (t->on && u->dimmable)  snprintf(b, sizeof(b), "On  %d%%", t->bri);
        else                            snprintf(b, sizeof(b), "%s", t->on ? "On" : "Off");
        // Leave a slider being dragged alone.
        if (u->slider && !lv_obj_has_state(u->slider, LV_STATE_PRESSED)) {
            set_text(u->sub, b);
            lv_slider_set_value(u->slider, t->on ? t->bri : 0, LV_ANIM_OFF);
            if (t->ok) lv_obj_remove_state(u->slider, LV_STATE_DISABLED);
            else lv_obj_add_state(u->slider, LV_STATE_DISABLED);
        } else if (!u->slider) {
            set_text(u->sub, b);
        }
        if (u->sw) {
            if (t->on) lv_obj_add_state(u->sw, LV_STATE_CHECKED);
            else lv_obj_remove_state(u->sw, LV_STATE_CHECKED);
        }
        break;
    case HUB_SENSOR: {
        const uint32_t c = t->lvl == 1 ? C_GOOD : t->lvl == 2 ? C_ACCENT : t->lvl == 3 ? C_BAD : 0xffffff;
        lv_obj_set_style_text_color(u->val, lv_color_hex(c), 0);
        lv_obj_set_style_text_color(u->lvl, lv_color_hex(t->lvl ? c : C_MUTED), 0);
        set_text(u->val, t->ok ? t->val : "--");
        set_text(u->unit, t->ok ? t->unit : "");
        lv_obj_align_to(u->unit, u->val, LV_ALIGN_OUT_RIGHT_BOTTOM, PX(4), -PX(4));
        static const char *const LV[] = { "", "Good", "Fair", "Poor" };
        set_text(u->lvl, !t->ok ? "unavailable" : t->txt[0] ? t->txt : LV[t->lvl & 3]);
        break;
    }
    case HUB_BUTTON:
        if (u->tool) {
            char st[32] = "";
            if (u->tool == HUB_TOOL_SPEAKER) snprintf(st, sizeof(st), "%s", hub_radio_playing());
            else if (u->tool == HUB_TOOL_CLOCK) clock_status(st, sizeof(st));
            else if (u->tool == HUB_TOOL_MSGS || u->tool == HUB_TOOL_SIGNS) {
                uint32_t c;
                if (u->tool == HUB_TOOL_MSGS) messages_status(st, sizeof(st), &c);
                else signs_status(st, sizeof(st), &c);
                if (c) lv_obj_set_style_text_color(u->sub, lv_color_hex(c), 0);
                else lv_obj_remove_local_style_prop(u->sub, LV_STYLE_TEXT_COLOR, 0);
            }
            set_text(u->sub, st[0] ? st : "Open");
            break;
        }
        if (!u->flash_timer)
            lv_obj_set_style_bg_color(u->card, lv_color_hex(t->ok && t->on ? C_CARD_ON : C_CARD), 0);
        lv_obj_set_style_text_color(lv_obj_get_child(u->card, 1),
                                    lv_color_hex(t->ok && t->on ? C_ACCENT : 0x808080), 0);
        set_text(u->sub, !t->ok ? "unavailable" : t->txt[0] ? t->txt : "Press");
        break;
    case HUB_CLIMATE:
        if (!t->ok || isnan(t->cur)) snprintf(b, sizeof(b), "--");
        else snprintf(b, sizeof(b), "%.1f°", (double)t->cur);
        set_text(u->val, b);
        const bool heating = !strcmp(t->act, "heating"), cooling = !strcmp(t->act, "cooling");
        set_text(u->lvl, !t->ok ? "unavailable" : heating ? "Heating" : cooling ? "Cooling"
                         : !strcmp(t->mode, "off") ? "Off" : "Idle");
        lv_obj_set_style_text_color(u->lvl, lv_color_hex(heating || cooling ? C_ACCENT : C_MUTED), 0);
        u->tmin = t->tmin; u->tmax = t->tmax; u->step = t->step > 0 ? t->step : 0.5f;
        u->nmodes = t->nmodes;
        u->cur_mode = 0;
        for (int i = 0; i < t->nmodes; i++) {
            snprintf(u->modes[i], sizeof(u->modes[i]), "%s", t->modes[i]);
            if (!strcmp(t->modes[i], t->mode)) u->cur_mode = i;
        }
        set_text(lv_obj_get_child(u->mode, 0), t->ok ? mode_name(t->mode) : "--");
        lv_obj_set_style_bg_color(u->mode, lv_color_hex(!strcmp(t->mode, "heat") ? 0x8a5a12 : C_BTN), 0);
        if (!u->send_timer) {           // not while a new target is being set here
            u->tgt_v = t->tgt;
            if (!t->ok || isnan(t->tgt)) snprintf(b, sizeof(b), "--");
            else snprintf(b, sizeof(b), "%.1f°", (double)t->tgt);
            set_text(u->tgt, b);
        }
        break;
    }
}

// ---------------------------------------------------------------- building a page

static void build_tile(ui_tile_t *u, const hub_tile_t *t, const hub_extra_t *X)
{
    u->kind = t->kind;
    u->tool = t->tool;
    u->dimmable = t->dimmable;
    snprintf(u->entity, sizeof(u->entity), "%s", t->entity);
    u->span = t->span;
    u->ndays = t->days;
    // A whole-page tile (a calendar) takes the grid's width and height.
    const int tile_h = t->span >= 4 ? s_grid_h - 2 * s_gap : s_tile_h;
    u->w = t->span >= 4 ? UI.w - 2 * s_gap : tile_width(t->span);
    const int inner_w = u->w - 2 * PX(8), inner_h = tile_h - 2 * PX(8);
    u->card = lv_obj_create(s_grid);
    lv_obj_add_style(u->card, &st_card, 0);
    lv_obj_set_style_radius(u->card, PX(8), 0);         // the style's, or smaller on a dense page
    lv_obj_set_style_pad_all(u->card, PX(8), 0);
    lv_obj_set_style_text_font(u->card, UI.body, 0);    // the icons
    lv_obj_set_size(u->card, u->w, tile_h);
    lv_obj_remove_flag(u->card, LV_OBJ_FLAG_SCROLLABLE);
    u->name = label(u->card, t->kind == HUB_LIGHT || t->kind == HUB_SWITCH || t->kind == HUB_BUTTON
                             ? &st_name : &st_small, NULL);
    lv_label_set_text(u->name, t->name);
    lv_label_set_long_mode(u->name, LV_LABEL_LONG_DOT);
    // Light, switch, button and sensor tiles show their whole name: it takes
    // the width beside the icon and wraps onto as many lines as the tile has
    // room for, and what sits under it starts below the lines it takes. Only
    // a name too long even for that ends in "..." (LONG_DOT needs the fixed
    // height set here). The other kinds lay out their own one-line name.
    const bool full_name = t->kind == HUB_LIGHT || t->kind == HUB_SWITCH
                           || t->kind == HUB_BUTTON || t->kind == HUB_SENSOR;
    int name_w = t->kind == HUB_CLIMATE ? u->w / 2 - PX(30) : u->w - PX(40);
    const lv_font_t *nf = lv_obj_get_style_text_font(u->name, LV_PART_MAIN);
    const int name_lh = lv_font_get_line_height(nf);
    const int small_lh = lv_font_get_line_height(UI.small);
    int name_lines = 1;
    if (full_name) {
        if (t->kind != HUB_SENSOR)      // sensors have no icon in the corner
            name_w = inner_w - text_w(icon_symbol(t->icon), lv_obj_get_style_text_font(u->card, LV_PART_MAIN)) - PX(6);
        else
            name_w = inner_w;
        // Height left for the name once what goes under it is placed.
        int room = inner_h - PX(2) - small_lh;                       // the state line
        if (t->kind == HUB_LIGHT && t->dimmable) room -= PX(20);     // the slider
        else if (t->kind == HUB_SWITCH) room -= PX(26);              // the switch
        else if (t->kind == HUB_SENSOR) room -= lv_font_get_line_height(UI.big);
        const int max_lines = room / name_lh < 1 ? 1 : room / name_lh;
        lv_point_t p;
        lv_text_get_size(&p, t->name, nf, 0, 0, name_w, LV_TEXT_FLAG_NONE);
        name_lines = (p.y + name_lh - 1) / name_lh;
        if (name_lines > max_lines) name_lines = max_lines;
        if (name_lines < 1) name_lines = 1;
    }
    lv_obj_set_width(u->name, name_w);
    lv_obj_set_height(u->name, name_lines * name_lh);
    const int below_name = name_lines * name_lh + PX(2) > PX(22) ? name_lines * name_lh + PX(2) : PX(22);

    switch (t->kind) {
    case HUB_LIGHT:
    case HUB_SWITCH: {
        lv_obj_t *pwr = label(u->card, NULL, NULL);       // child 1: coloured when on
        lv_label_set_text(pwr, icon_symbol(t->icon));
        lv_obj_align(pwr, LV_ALIGN_TOP_RIGHT, 0, 0);
        u->sub = label(u->card, &st_small, NULL);
        lv_obj_align(u->sub, LV_ALIGN_TOP_LEFT, 0, below_name);
        lv_obj_add_flag(u->card, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(u->card, on_card, LV_EVENT_CLICKED, u);
        if (t->kind == HUB_LIGHT && t->dimmable) {
            u->slider = lv_slider_create(u->card);
            lv_slider_set_range(u->slider, 0, 100);
            lv_obj_set_size(u->slider, s_tile_w - PX(36), PX(8));
            lv_obj_align(u->slider, LV_ALIGN_BOTTOM_MID, 0, -PX(6));
            lv_obj_set_ext_click_area(u->slider, PX(12));
            lv_obj_set_style_bg_color(u->slider, lv_color_hex(C_ACCENT), LV_PART_INDICATOR);
            lv_obj_set_style_bg_color(u->slider, lv_color_hex(0xffffff), LV_PART_KNOB);
            lv_obj_add_event_cb(u->slider, on_slider, LV_EVENT_VALUE_CHANGED, u);
            lv_obj_add_event_cb(u->slider, on_slider, LV_EVENT_RELEASED, u);
        } else if (t->kind == HUB_SWITCH) {
            u->sw = lv_switch_create(u->card);
            lv_obj_set_size(u->sw, PX(50), PX(26));
            lv_obj_align(u->sw, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
            lv_obj_remove_flag(u->sw, LV_OBJ_FLAG_CLICKABLE);   // the whole card is the button
            lv_obj_set_style_bg_color(u->sw, lv_color_hex(C_ACCENT), LV_PART_INDICATOR | LV_STATE_CHECKED);
        }
        break;
    }
    case HUB_BUTTON: {
        lv_obj_t *ic = label(u->card, NULL, NULL);        // child 1: coloured while running
        lv_label_set_text(ic, icon_symbol(t->icon));
        lv_obj_align(ic, LV_ALIGN_TOP_RIGHT, 0, 0);
        u->sub = label(u->card, &st_small, NULL);
        lv_obj_align(u->sub, LV_ALIGN_BOTTOM_LEFT, 0, 0);
        lv_obj_add_flag(u->card, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(u->card, t->tool ? on_tool : on_press, LV_EVENT_CLICKED, u);
        break;
    }
    case HUB_SENSOR:
        u->val = label(u->card, NULL, UI.big);
        lv_obj_align(u->val, LV_ALIGN_TOP_LEFT, 0, below_name);
        u->unit = label(u->card, &st_small, UI.body);
        u->lvl = label(u->card, &st_small, NULL);
        lv_obj_align(u->lvl, LV_ALIGN_BOTTOM_LEFT, 0, 0);
        break;
    case HUB_CLIMATE: {
        u->val = label(u->card, NULL, UI.big);                       // current temperature
        lv_obj_align(u->val, LV_ALIGN_TOP_LEFT, 0, PX(20));
        u->lvl = label(u->card, &st_small, NULL);                     // heating / idle
        lv_obj_align(u->lvl, LV_ALIGN_BOTTOM_LEFT, 0, 0);
        // The controls keep to the right edge, however wide the row is:
        // [-] 20.5° [+] on top, the mode button under them.
        // Buttons fit the tile's height: shorter tiles (a scene strip) get shorter buttons.
        const int inner = inner_h;
        const int btn_h = PX(38) < inner * 55 / 100 ? PX(38) : inner * 55 / 100;
        const int mode_h = PX(32) < inner - btn_h - PX(3) ? PX(32) : inner - btn_h - PX(3);
        // Narrower in half a row (the 9"): keep room on the left for the reading.
        const bool narrow = u->w < PX(280);
        const int btn_w = narrow ? PX(30) : PX(40), tgt_w = narrow ? PX(50) : PX(62);
        lv_obj_t *plus = flat_button(u->card, LV_SYMBOL_PLUS, on_plus, u);
        lv_obj_set_size(plus, btn_w, btn_h);
        lv_obj_align(plus, LV_ALIGN_TOP_RIGHT, 0, 0);
        u->tgt = label(u->card, NULL, UI.mid);
        lv_obj_set_width(u->tgt, tgt_w);
        lv_obj_set_style_text_align(u->tgt, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(u->tgt, LV_ALIGN_TOP_RIGHT, -btn_w, (btn_h - lv_font_get_line_height(UI.mid)) / 2);
        lv_obj_t *minus = flat_button(u->card, LV_SYMBOL_MINUS, on_minus, u);
        lv_obj_set_size(minus, btn_w, btn_h);
        lv_obj_align(minus, LV_ALIGN_TOP_RIGHT, -btn_w - tgt_w, 0);
        u->mode = flat_button(u->card, "--", on_mode, u);
        lv_obj_set_size(u->mode, 2 * btn_w + tgt_w, mode_h);
        lv_obj_align(u->mode, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
        break;
    }
    case HUB_GRAPH: {
        // Name and reading on top (placed in update_graph, from the text),
        // the line under them, the range at the bottom.
        u->val = label(u->card, NULL, UI.mid);
        u->unit = label(u->card, &st_small, NULL);
        u->lvl = label(u->card, &st_small, NULL);
        lv_obj_set_width(u->lvl, inner_w);
        lv_label_set_long_mode(u->lvl, LV_LABEL_LONG_DOT);
        lv_obj_align(u->lvl, LV_ALIGN_BOTTOM_LEFT, 0, 0);
        const int top = lv_font_get_line_height(UI.mid);
        const int bottom = lv_font_get_line_height(UI.small);
        u->chart = lv_chart_create(u->card);
        lv_obj_set_size(u->chart, inner_w, inner_h - top - bottom - PX(2));
        lv_obj_set_pos(u->chart, 0, top);
        lv_chart_set_type(u->chart, LV_CHART_TYPE_LINE);
        lv_chart_set_div_line_count(u->chart, 0, 0);
        lv_obj_set_style_bg_opa(u->chart, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(u->chart, 0, 0);
        lv_obj_set_style_pad_all(u->chart, PX(2), 0);
        lv_obj_set_style_line_width(u->chart, PX(2) > 2 ? PX(2) : 2, LV_PART_ITEMS);
        lv_obj_set_style_size(u->chart, 0, 0, LV_PART_INDICATOR);      // no dots on the points
        lv_obj_remove_flag(u->chart, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        u->ser = lv_chart_add_series(u->chart, lv_color_hex(C_ACCENT), LV_CHART_AXIS_PRIMARY_Y);
        break;
    }
    case HUB_GAUGE: {
        // 252 degrees, open at the bottom: from lower left, over the top, to
        // lower right. Its ends are 0.59 r below the centre, so what shows is
        // about 0.8 of its width tall: size it to the space under the name
        // and let the empty bottom of its box hang into the card's padding.
        const int name_h = lv_font_get_line_height(UI.small) + PX(2);
        int d = (inner_h - name_h) * 5 / 4;
        if (d > inner_w) d = inner_w;
        u->arc = lv_arc_create(u->card);
        lv_obj_set_size(u->arc, d, d);
        lv_obj_align(u->arc, LV_ALIGN_TOP_MID, 0, name_h);
        lv_arc_set_rotation(u->arc, 144);
        lv_arc_set_bg_angles(u->arc, 0, 252);
        lv_arc_set_range(u->arc, 0, 1000);
        lv_obj_remove_style(u->arc, NULL, LV_PART_KNOB);
        lv_obj_remove_flag(u->arc, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_arc_width(u->arc, PX(8), LV_PART_MAIN);
        lv_obj_set_style_arc_width(u->arc, PX(8), LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(u->arc, lv_color_hex(C_BTN), LV_PART_MAIN);
        lv_obj_set_style_arc_rounded(u->arc, false, LV_PART_INDICATOR);
        lv_obj_set_style_arc_rounded(u->arc, false, LV_PART_MAIN);
        // The bands, a thin line on the ring's outer edge: good / warn / bad
        // (or the other way round when lower is worse, like a battery). On the
        // rim rather than inside it, so they leave the middle to the reading.
        if (X && !isnan(X->gauge.wn) && !isnan(X->gauge.bd)) {
            const float lo = X->gauge.lo, span = X->gauge.hi - X->gauge.lo;
            float a = (X->gauge.wn - lo) / span, b = (X->gauge.bd - lo) / span;
            a = a < 0 ? 0 : a > 1 ? 1 : a;
            b = b < 0 ? 0 : b > 1 ? 1 : b;
            const bool up = X->gauge.wn < X->gauge.bd;
            const float edges[4] = { 0, up ? a : b, up ? b : a, 1 };
            const uint32_t colours[3] = { up ? C_GOOD : C_BAD, C_ACCENT, up ? C_BAD : C_GOOD };
            for (int i = 0; i < 3; i++) {
                if (edges[i + 1] <= edges[i]) continue;
                lv_obj_t *band = lv_arc_create(u->card);
                lv_obj_set_size(band, d, d);
                lv_obj_align_to(band, u->arc, LV_ALIGN_CENTER, 0, 0);
                lv_arc_set_rotation(band, 144);
                lv_arc_set_bg_angles(band, (int)(edges[i] * 252), (int)(edges[i + 1] * 252));
                lv_obj_remove_style(band, NULL, LV_PART_KNOB);
                lv_obj_remove_flag(band, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_set_style_arc_width(band, PX(3), LV_PART_MAIN);
                lv_obj_set_style_arc_rounded(band, false, LV_PART_MAIN);
                lv_obj_set_style_arc_color(band, lv_color_hex(colours[i]), LV_PART_MAIN);
                lv_obj_set_style_arc_opa(band, LV_OPA_60, LV_PART_MAIN);
                lv_obj_set_style_arc_opa(band, LV_OPA_TRANSP, LV_PART_INDICATOR);
            }
        }
        u->val = label(u->arc, NULL, UI.mid);
        lv_obj_center(u->val);
        u->unit = label(u->arc, &st_small, NULL);
        break;
    }
    case HUB_WEATHER: {
        // Now on the left; on a wide tile, the next days on the right.
        const int left = t->span > 1 ? inner_w * 42 / 100 : inner_w;
        lv_obj_set_width(u->name, left);
        const int ic = lv_font_get_line_height(UI.mid) * 5 / 4;
        u->icon = lv_obj_create(u->card);
        lv_obj_remove_style_all(u->icon);
        lv_obj_set_size(u->icon, ic, ic);
        lv_obj_set_pos(u->icon, 0, lv_font_get_line_height(UI.small));
        lv_obj_remove_flag(u->icon, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        u->val = label(u->card, NULL, UI.mid);
        lv_obj_align(u->val, LV_ALIGN_BOTTOM_LEFT, 0, -lv_font_get_line_height(UI.small));
        u->lvl = label(u->card, &st_small, NULL);
        // One line: LONG_DOT only cuts a label of fixed height; without it
        // a long condition wraps and, anchored at the bottom, grows up over
        // the temperature.
        lv_obj_set_size(u->lvl, left, lv_font_get_line_height(UI.small));
        lv_label_set_long_mode(u->lvl, LV_LABEL_LONG_DOT);
        lv_obj_align(u->lvl, LV_ALIGN_BOTTOM_LEFT, 0, 0);
        if (t->span > 1) {
            u->days = lv_obj_create(u->card);
            lv_obj_remove_style_all(u->days);
            lv_obj_set_size(u->days, inner_w - left, inner_h);
            lv_obj_align(u->days, LV_ALIGN_TOP_RIGHT, 0, 0);
            lv_obj_set_flex_flow(u->days, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(u->days, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_remove_flag(u->days, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        }
        break;
    }
    case HUB_CALENDAR: {
        // The name, and under it the events (calendar.c).
        lv_obj_set_width(u->name, inner_w);
        const int top = lv_font_get_line_height(UI.small) + PX(2);
        u->val = lv_obj_create(u->card);
        lv_obj_remove_style_all(u->val);
        lv_obj_set_size(u->val, inner_w, inner_h - top);
        lv_obj_align(u->val, LV_ALIGN_TOP_LEFT, 0, top);
        lv_obj_remove_flag(u->val, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(u->val, LV_OBJ_FLAG_EVENT_BUBBLE);
        lv_obj_add_event_cb(u->card, on_calendar, LV_EVENT_CLICKED, u);
        u->cal_dirty = true;
        break;
    }
    case HUB_TODO: {
        // The name, and under it the items (todo.c). Tapping an item ticks
        // it; tapping the rest of the tile opens the list full screen.
        lv_obj_set_width(u->name, inner_w);
        const int top = lv_font_get_line_height(UI.small) + PX(2);
        u->val = lv_obj_create(u->card);
        lv_obj_remove_style_all(u->val);
        lv_obj_set_size(u->val, inner_w, inner_h - top);
        lv_obj_align(u->val, LV_ALIGN_TOP_LEFT, 0, top);
        lv_obj_remove_flag(u->val, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(u->val, LV_OBJ_FLAG_EVENT_BUBBLE);
        lv_obj_add_event_cb(u->card, on_todo, LV_EVENT_CLICKED, u);
        u->cal_dirty = true;
        break;
    }
    case HUB_MEDIA: {
        // Name, title, artist; then previous / play / next and the volume.
        u->val = label(u->card, &st_name, NULL);
        lv_obj_set_width(u->val, inner_w);
        lv_label_set_long_mode(u->val, LV_LABEL_LONG_DOT);
        lv_obj_align(u->val, LV_ALIGN_TOP_LEFT, 0, lv_font_get_line_height(UI.small));
        u->lvl = label(u->card, &st_small, NULL);
        lv_obj_set_width(u->lvl, inner_w);
        lv_label_set_long_mode(u->lvl, LV_LABEL_LONG_DOT);
        lv_obj_align(u->lvl, LV_ALIGN_TOP_LEFT, 0, lv_font_get_line_height(UI.small) + lv_font_get_line_height(UI.body));
        const int bh = PX(28) < inner_h / 3 ? PX(28) : inner_h / 3, bw = PX(34);
        lv_obj_t *row = lv_obj_create(u->card);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, inner_w, bh);
        lv_obj_align(row, LV_ALIGN_BOTTOM_LEFT, 0, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(row, PX(6), 0);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(flat_button(row, LV_SYMBOL_PREV, on_prev_track, u), bw, bh);
        u->play = flat_button(row, LV_SYMBOL_PLAY, on_play, u);
        lv_obj_set_size(u->play, bw, bh);
        lv_obj_set_style_bg_color(u->play, lv_color_hex(C_ACCENT), 0);
        lv_obj_set_style_text_color(lv_obj_get_child(u->play, 0), lv_color_hex(C_BG), 0);
        lv_obj_set_size(flat_button(row, LV_SYMBOL_NEXT, on_next_track, u), bw, bh);
        u->slider = lv_slider_create(row);
        lv_slider_set_range(u->slider, 0, 100);
        lv_obj_set_height(u->slider, PX(8));
        lv_obj_set_flex_grow(u->slider, 1);
        lv_obj_set_style_margin_hor(u->slider, PX(8), 0);
        lv_obj_set_ext_click_area(u->slider, PX(12));
        lv_obj_set_style_bg_color(u->slider, lv_color_hex(C_ACCENT), LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(u->slider, lv_color_hex(0xffffff), LV_PART_KNOB);
        lv_obj_add_event_cb(u->slider, on_volume, LV_EVENT_RELEASED, u);
        break;
    }
    }
    u->seq = t->seq;
    update(u, t, X);
}

static void clear_page(void)
{
    for (int i = 0; i < s_nui; i++) {
        if (s_ui[i].send_timer) lv_timer_delete(s_ui[i].send_timer);
        if (s_ui[i].flash_timer) lv_timer_delete(s_ui[i].flash_timer);
    }
    memset(s_ui, 0, sizeof(s_ui));
    s_nui = 0;
    s_dense_on = false;
    lv_obj_clean(s_grid);
    s_msg = NULL;
}

// ---------------------------------------------------------------- the scene strip

static void on_chip(lv_event_t *e)
{
    const int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (i >= s_nscenes) return;
    if (lv_event_get_code(e) == LV_EVENT_SHORT_CLICKED) {
        not_sent(hub_scene_apply(s_scene_id[i]));
    } else if (s_scene_locked[i]) {                 // LV_EVENT_LONG_PRESSED
        char b[64];
        snprintf(b, sizeof(b), "%s is locked; change it in the hub", s_scene_name[i]);
        toast(b);
    } else {
        s_confirm_idx = i;
        lv_label_set_text_fmt(s_confirm_q, "Save the room into \"%s\"?", s_scene_name[i]);
        lv_obj_remove_flag(s_confirm, LV_OBJ_FLAG_HIDDEN);
    }
}

static void on_confirm(lv_event_t *e)
{
    const bool save = (bool)(intptr_t)lv_event_get_user_data(e);
    lv_obj_add_flag(s_confirm, LV_OBJ_FLAG_HIDDEN);
    if (save && s_confirm_idx >= 0 && s_confirm_idx < s_nscenes) not_sent(hub_scene_save(s_scene_id[s_confirm_idx]));
    s_confirm_idx = -1;
}

static void paint_chips(int active)
{
    for (int i = 0; i < s_nscenes; i++) {
        const bool on = i == active;
        lv_obj_set_style_bg_color(s_chips[i], lv_color_hex(on ? C_ACCENT : C_BTN), 0);
        lv_obj_set_style_text_color(lv_obj_get_child(s_chips[i], 0), lv_color_hex(on ? C_BG : 0xf0f0f0), 0);
    }
}

// Call with the hub lock held. Sizes the grid and tiles for whether there is a strip.
static void build_strip(const hub_layout_t *L)
{
    lv_obj_clean(s_strip);
    s_nscenes = L->nscenes;
    s_confirm_idx = -1;
    lv_obj_add_flag(s_confirm, LV_OBJ_FLAG_HIDDEN);
    for (int i = 0; i < s_nscenes; i++) {
        snprintf(s_scene_id[i], sizeof(s_scene_id[i]), "%s", L->scenes[i].id);
        snprintf(s_scene_name[i], sizeof(s_scene_name[i]), "%s", L->scenes[i].name);
        s_scene_locked[i] = L->scenes[i].locked;
        lv_obj_t *c = lv_button_create(s_strip);
        lv_obj_add_style(c, &st_btn, 0);
        lv_obj_set_style_radius(c, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_pad_hor(c, PX(12), 0);
        lv_obj_set_height(c, s_strip_h - PX(6));
        lv_obj_set_width(c, LV_SIZE_CONTENT);
        lv_obj_t *l = lv_label_create(c);
        lv_obj_set_style_text_font(l, UI.body, 0);
        lv_label_set_text(l, s_scene_name[i]);
        lv_obj_center(l);
        lv_obj_add_event_cb(c, on_chip, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)i);
        lv_obj_add_event_cb(c, on_chip, LV_EVENT_LONG_PRESSED, (void *)(intptr_t)i);
        s_chips[i] = c;
    }
    paint_chips(L->active);
    s_scene_seq = L->scene_seq;
    const int strip = s_nscenes ? s_strip_h : 0;
    if (s_nscenes) lv_obj_remove_flag(s_strip, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_strip, LV_OBJ_FLAG_HIDDEN);
    const int grid_h = UI.h - s_bar_h - strip - s_inset;
    lv_obj_set_y(s_grid, s_bar_h + s_inset);
    lv_obj_set_height(s_grid, grid_h);
    s_grid_h = grid_h;
    // Two rows that fill the grid, but never taller than the 99 px design.
    const int fit = (grid_h - 3 * s_gap) / 2;
    s_tile_h = UI.cols >= 4 || fit < PX(99) ? fit : PX(99);
    lv_obj_align(s_toast, LV_ALIGN_BOTTOM_MID, 0, -PX(8) - strip);
}

// Call with the hub lock held.
static void build_page(const hub_layout_t *L);

// Room under the top bar for a sign's banner: the tiles move down and are
// laid out again in what is left, so nothing is hidden (the page arrows
// above all). Not with the hub lock held: this takes it.
void dashboard_inset_top(int px)
{
    if (px == s_inset || !s_grid) return;
    s_inset = px;
    hub_lock();
    const hub_layout_t *L = hub_layout();
    build_strip(L);
    if (s_page >= L->npages) s_page = 0;
    build_page(L);
    hub_unlock();
}

// Call with the hub lock held.
static void build_page(const hub_layout_t *L)
{
    clear_page();
    if (L->npages == 0) {
        s_msg = label(s_grid, &st_small, UI.body);
        lv_obj_set_width(s_msg, UI.w - PX(24));
        lv_obj_set_style_text_align(s_msg, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_pad_top(s_msg, PX(60), 0);
    } else {
        // A wide screen shows a page as 4 x 2. A page with more than 8
        // columns' worth of tiles goes to 4 x 3, or 6 x 3 past 12, drawn
        // smaller so it still fits without scrolling. Two across is unchanged.
        int cells = 0;
        for (int i = 0, n = 0; i < L->ntiles && n < PER_PAGE; i++)
            if (L->tiles[i].page == s_page) { cells += L->tiles[i].span; n++; }
        s_dense_on = s_norm.cols >= 4 && cells > 8;
        tile_scale(s_dense_on);
        if (s_norm.cols >= 4) {
            const int cols = !s_dense_on ? 4 : cells > 12 ? 6 : 4, rows = s_dense_on ? 3 : 2;
            s_gap = PX(6);
            s_tile_w = (UI.w - (cols + 1) * s_gap) / cols;
            s_tile_h = (s_grid_h - (rows + 1) * s_gap) / rows;
            lv_obj_set_style_pad_all(s_grid, s_gap, 0);
            lv_obj_set_style_pad_gap(s_grid, s_gap, 0);
        }
        for (int i = 0; i < L->ntiles && s_nui < PER_PAGE; i++) {
            if (L->tiles[i].page != s_page) continue;
            s_ui[s_nui].idx = i;
            build_tile(&s_ui[s_nui++], &L->tiles[i], L->tiles[i].extra >= 0 ? &L->extra[L->tiles[i].extra] : NULL);
        }
        tile_scale(false);
        if (!s_nui) {
            s_msg = label(s_grid, &st_small, NULL);
            lv_label_set_text(s_msg, L->recent[s_page] ? "The tiles you use most on this display\nwill show up here." : "Nothing on this page.");
        }
    }
    snprintf(s_title_txt, sizeof(s_title_txt), "%s",
             L->npages > 1 ? L->page[s_page] : L->title[0] ? L->title : hub_device_id());
    lv_label_set_text(s_title, s_title_txt);
    const bool many = L->npages > 1;
    if (many) { lv_obj_remove_flag(s_prev, LV_OBJ_FLAG_HIDDEN); lv_obj_remove_flag(s_next, LV_OBJ_FLAG_HIDDEN); }
    else      { lv_obj_add_flag(s_prev, LV_OBJ_FLAG_HIDDEN);    lv_obj_add_flag(s_next, LV_OBJ_FLAG_HIDDEN); }
    lv_obj_scroll_to_y(s_grid, 0, LV_ANIM_OFF);
}

static void turn_page(int by)
{
    hub_lock();
    const hub_layout_t *L = hub_layout();
    if (L->npages > 1) {
        s_page = (s_page + L->npages + by) % L->npages;
        build_page(L);
    }
    hub_unlock();
}
static void on_prev(lv_event_t *e) { turn_page(-1); }
static void on_next(lv_event_t *e) { turn_page(+1); }

static lv_obj_t *s_glance;
static void (*s_glance_open)(void);
static void on_glance(lv_event_t *e) { if (s_glance_open) s_glance_open(); }

void dashboard_glance_button(void (*open)(void))
{
    if (!s_glance || open == s_glance_open) return;
    s_glance_open = open;
    if (open) lv_obj_remove_flag(s_glance, LV_OBJ_FLAG_HIDDEN);
    else      lv_obj_add_flag(s_glance, LV_OBJ_FLAG_HIDDEN);
    if (UI.w < PX(350)) {               // no spare room in the bar: the page name gives some up
        lv_obj_set_width(s_title, PX(open ? 112 : 140));
        lv_obj_set_x(s_next, PX(open ? 142 : 170));
    }
}

static int s_mark = -1;                 // the tile outlined, an index into the layout's
static lv_timer_t *s_mark_timer;

static void mark_off(lv_timer_t *t)
{
    for (int i = 0; i < s_nui; i++)
        if (s_ui[i].idx == s_mark) lv_obj_set_style_outline_width(s_ui[i].card, 0, 0);
    s_mark = -1;
    lv_timer_pause(t);
}

void dashboard_show_tile(int idx)
{
    hub_lock();
    const hub_layout_t *L = hub_layout();
    if (idx >= 0 && idx < L->ntiles) {
        s_page = L->tiles[idx].page;
        build_page(L);
        lv_obj_update_layout(s_grid);
        for (int i = 0; i < s_nui; i++) {
            lv_obj_t *c = s_ui[i].card;
            if (s_ui[i].idx != idx || !c) continue;
            lv_obj_set_style_outline_color(c, lv_color_hex(C_ACCENT), 0);
            lv_obj_set_style_outline_opa(c, LV_OPA_COVER, 0);
            lv_obj_set_style_outline_width(c, PX(2), 0);
            lv_obj_scroll_to_view(c, LV_ANIM_OFF);
            s_mark = idx;
            if (!s_mark_timer) s_mark_timer = lv_timer_create(mark_off, 2500, NULL);
            lv_timer_reset(s_mark_timer);
            lv_timer_resume(s_mark_timer);
        }
    }
    hub_unlock();
}

static void on_gear(lv_event_t *e) { if (s_on_settings) s_on_settings(); }

// ---------------------------------------------------------------- identify

static void overlay_hide(lv_timer_t *t) { lv_obj_add_flag(s_overlay, LV_OBJ_FLAG_HIDDEN); lv_timer_pause(t); }
static void on_overlay(lv_event_t *e) { overlay_hide(s_overlay_timer); }

static void identify(int seconds)
{
    lv_label_set_text(lv_obj_get_child(s_overlay, 0), "This is");
    lv_label_set_text_fmt(lv_obj_get_child(s_overlay, 1), "%s", hub_device_id());
    lv_label_set_text_fmt(lv_obj_get_child(s_overlay, 2), "%s\n%s.local", s_title_txt, netcfg_hostname());
    lv_obj_remove_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
    lv_timer_set_period(s_overlay_timer, seconds * 1000);
    lv_timer_reset(s_overlay_timer);
    lv_timer_resume(s_overlay_timer);
}

// ---------------------------------------------------------------- the watch timer

static void watch(lv_timer_t *timer)
{
    hub_lock();
    const hub_layout_t *L = hub_layout();
    if (L->gen != s_gen) {
        s_gen = L->gen;
        if (s_page >= L->npages) s_page = 0;
        build_strip(L);
        build_page(L);
    }
    if (L->scene_seq != s_scene_seq) {
        s_scene_seq = L->scene_seq;
        paint_chips(L->active);
    }
    if (s_dense_on) tile_scale(true);
    for (int i = 0; i < s_nui; i++) {
        const hub_tile_t *t = &L->tiles[s_ui[i].idx];
        if (t->seq != s_ui[i].seq) {
            s_ui[i].seq = t->seq;
            update(&s_ui[i], t, t->extra >= 0 ? &L->extra[t->extra] : NULL);
        }
    }
    tile_scale(false);
    if (s_msg && L->npages == 0) {
        char b[112];
        if (L->msg[0] && hub_status() == HUB_ONLINE) snprintf(b, sizeof(b), "%s", L->msg);
        else if (!netcfg_connected()) snprintf(b, sizeof(b), "No WiFi yet.\nSet it up under " LV_SYMBOL_SETTINGS " .");
        else { hub_status_text(b, sizeof(b)); strncat(b, "...", sizeof(b) - strlen(b) - 1); }
        set_text(s_msg, b);
    }
    hub_unlock();

    // A firmware update: the overlay card shows its progress until the board
    // restarts, or goes away if it fails (the error comes as a toast).
    static int ota_shown = -1;
    const int op = hub_ota_progress();
    if (op != ota_shown) {
        if (op >= 0) {
            lv_label_set_text(lv_obj_get_child(s_overlay, 0), op > 100 ? "Firmware updated" : "Updating firmware");
            if (op > 100) lv_label_set_text(lv_obj_get_child(s_overlay, 1), "Restarting");
            else lv_label_set_text_fmt(lv_obj_get_child(s_overlay, 1), "%d%%", op);
            lv_label_set_text_fmt(lv_obj_get_child(s_overlay, 2), "to %s\nKeep it plugged in", hub_ota_version());
            lv_obj_remove_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
            lv_timer_pause(s_overlay_timer);
        } else {
            lv_obj_add_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
        }
        ota_shown = op;
    }

    // Tool tiles say what is going on (a timer counting down, the station
    // playing), so they are redrawn every time round.
    for (int i = 0; i < s_nui; i++)
        if (s_ui[i].tool) update(&s_ui[i], &hub_layout()->tiles[s_ui[i].idx], NULL);

    // A timer started from the house (an automation's had_timer).
    int tsecs;
    char tname[24];
    if (hub_take_timer(&tsecs, tname, sizeof(tname))) clock_add_timer(tsecs, tname);

    // Messages: popups, and the list if it is open.
    messages_tick();

    // A video starting (from the hub, or a video tile): the player opens.
    player_tick();

    // Calendar tiles: again when their events change, every minute (now
    // moves on), and after the tile was rebuilt. Drawn at the page's scale.
    const uint32_t cs = hub_cal_seq();
    const int minute = (int)(time(NULL) / 60);
    bool scaled = false;
    for (int i = 0; i < s_nui; i++) {
        ui_tile_t *u = &s_ui[i];
        if (u->kind != HUB_CALENDAR || !(u->cal_dirty || u->cal_seq != cs || u->cal_min != minute)) continue;
        if (!scaled && s_dense_on) { tile_scale(true); scaled = true; }
        calendar_draw(u->val, u->entity, u->span, u->ndays, u->span >= 4);
        u->cal_dirty = false;
        u->cal_seq = cs;
        u->cal_min = minute;
    }
    // To-do tiles: when their items change, every quarter hour ("late" and
    // "today" move on), and after the tile was rebuilt.
    const uint32_t ts = hub_todo_seq();
    const int quarter = (int)(time(NULL) / 900);
    for (int i = 0; i < s_nui; i++) {
        ui_tile_t *u = &s_ui[i];
        if (u->kind != HUB_TODO || !(u->cal_dirty || u->cal_seq != ts || u->cal_min != quarter)) continue;
        if (!scaled && s_dense_on) { tile_scale(true); scaled = true; }
        todo_draw(u->val, u->entity, u->span, u->span >= 4);
        u->cal_dirty = false;
        u->cal_seq = ts;
        u->cal_min = quarter;
    }
    if (scaled) tile_scale(false);
    calendar_tick();
    todo_tick();
    signs_tick();

    // An alert: the overlay card, for as long as the hub says (or a tap).
    hub_alert_t al;
    if (hub_take_alert(&al)) {
        char now[8] = "";
        if (netcfg_time_valid()) {
            const time_t t = time(NULL);
            struct tm tm;
            localtime_r(&t, &tm);
            strftime(now, sizeof(now), "%H:%M", &tm);
        }
        lv_label_set_text(lv_obj_get_child(s_overlay, 0), now);
        lv_label_set_text(lv_obj_get_child(s_overlay, 1), al.title[0] ? al.title : "Announcement");
        lv_label_set_text(lv_obj_get_child(s_overlay, 2), al.msg);
        lv_obj_remove_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
        lv_timer_set_period(s_overlay_timer, (al.seconds > 0 ? al.seconds : 15) * 1000);
        lv_timer_reset(s_overlay_timer);
        lv_timer_resume(s_overlay_timer);
    }

    const int id_s = hub_take_identify();
    if (id_s) identify(id_s);
    char err[96];
    if (hub_take_error(err, sizeof(err))) toast(err);
    else if (hub_take_note(err, sizeof(err))) toast_colour(err, C_NOTE);

    lv_obj_set_style_bg_color(s_dot, lv_color_hex(hub_status() == HUB_ONLINE ? C_GOOD : C_BAD), 0);
    if (netcfg_time_valid()) {
        const time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        char b[8];
        strftime(b, sizeof(b), "%H:%M", &tm);
        set_text(s_clock, b);
    }
}

// ---------------------------------------------------------------- start

static void styles(void)
{
    lv_style_init(&st_card);
    lv_style_set_bg_color(&st_card, lv_color_hex(C_CARD));
    lv_style_set_bg_opa(&st_card, LV_OPA_COVER);
    lv_style_set_border_width(&st_card, 0);
    lv_style_set_radius(&st_card, PX(8));
    lv_style_set_pad_all(&st_card, PX(8));
    lv_style_set_text_color(&st_card, lv_color_hex(0xf0f0f0));
    lv_style_init(&st_name);
    lv_style_set_text_font(&st_name, UI.body);
    lv_style_init(&st_small);
    lv_style_set_text_font(&st_small, UI.small);
    lv_style_set_text_color(&st_small, lv_color_hex(C_MUTED));
    lv_style_init(&st_btn);
    lv_style_set_bg_color(&st_btn, lv_color_hex(C_BTN));
    lv_style_set_radius(&st_btn, PX(6));
    lv_style_set_shadow_width(&st_btn, 0);
    lv_style_set_pad_all(&st_btn, 0);
}

static lv_obj_t *bar_button(lv_obj_t *bar, const char *sym, lv_event_cb_t cb, int x)
{
    lv_obj_t *b = lv_button_create(bar);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, PX(30), s_bar_h);
    lv_obj_set_pos(b, x, 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, sym);
    lv_obj_set_style_text_color(l, lv_color_hex(C_ACCENT), 0);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    return b;
}

void dashboard_build(lv_obj_t *scr, void (*on_settings)(void))
{
    s_on_settings = on_settings;
    s_bar_h = PX(30);
    s_gap = PX(6);
    s_tile_w = (UI.w - (UI.cols + 1) * s_gap) / UI.cols;
    s_strip_h = PX(30);
    // Two across: 99 px tiles (scaled), the page scrolls. Four across: two
    // rows that fill the screen, so all 8 show at once. build_strip() sets
    // it again when a layout arrives, shorter if there is a scene strip.
    s_tile_h = UI.cols >= 4 ? (UI.h - s_bar_h - 3 * s_gap) / 2 : PX(99);
    styles();
    s_norm = UI;
    s_dense = UI;
    s_dense.s = UI.s * DENSE_SCALE;
    ui_fonts(s_dense.s, &s_dense.small, &s_dense.body, &s_dense.mid, &s_dense.big);
    s_grid_h = UI.h - s_bar_h;
    lv_obj_set_style_bg_color(scr, lv_color_hex(C_BG), 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *bar = lv_obj_create(scr);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, UI.w, s_bar_h);
    lv_obj_set_style_bg_color(bar, lv_color_hex(C_BAR), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    s_prev = bar_button(bar, LV_SYMBOL_LEFT, on_prev, 0);
    s_title = lv_label_create(bar);
    lv_obj_set_width(s_title, PX(140));
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(s_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_title, LV_ALIGN_LEFT_MID, PX(30), 0);
    lv_label_set_text(s_title, "");
    s_next = bar_button(bar, LV_SYMBOL_RIGHT, on_next, PX(170));
    s_glance = bar_button(bar, LV_SYMBOL_LIST, on_glance, UI.w < PX(350) ? PX(172) : UI.w - PX(136));
    lv_obj_add_flag(s_glance, LV_OBJ_FLAG_HIDDEN);
    s_clock = label(bar, &st_small, UI.body);
    lv_label_set_text(s_clock, "--:--");
    lv_obj_align(s_clock, LV_ALIGN_LEFT_MID, UI.w - PX(98), 0);
    s_dot = lv_obj_create(bar);
    lv_obj_remove_style_all(s_dot);
    lv_obj_set_size(s_dot, PX(8), PX(8));
    lv_obj_set_style_radius(s_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s_dot, LV_OPA_COVER, 0);
    lv_obj_align(s_dot, LV_ALIGN_LEFT_MID, UI.w - PX(48), 0);
    bar_button(bar, LV_SYMBOL_SETTINGS, on_gear, UI.w - PX(34));

    s_grid = lv_obj_create(scr);
    lv_obj_remove_style_all(s_grid);
    lv_obj_set_pos(s_grid, 0, s_bar_h);
    lv_obj_set_size(s_grid, UI.w, UI.h - s_bar_h);
    lv_obj_set_flex_flow(s_grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_all(s_grid, s_gap, 0);
    lv_obj_set_style_pad_gap(s_grid, s_gap, 0);
    lv_obj_set_scroll_dir(s_grid, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_grid, LV_SCROLLBAR_MODE_ACTIVE);

    s_strip = lv_obj_create(scr);
    lv_obj_remove_style_all(s_strip);
    lv_obj_set_size(s_strip, UI.w, s_strip_h);
    lv_obj_align(s_strip, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_set_style_bg_color(s_strip, lv_color_hex(C_STRIP), 0);
    lv_obj_set_style_bg_opa(s_strip, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(s_strip, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_strip, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(s_strip, s_gap, 0);
    lv_obj_set_style_pad_column(s_strip, s_gap, 0);
    lv_obj_set_scroll_dir(s_strip, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(s_strip, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_strip, LV_OBJ_FLAG_HIDDEN);

    // On top of everything: the identify card and the error toast.
    s_overlay = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_overlay);
    lv_obj_set_size(s_overlay, UI.w, UI.h);
    lv_obj_set_style_bg_color(s_overlay, lv_color_hex(0x0a0a0a), 0);
    lv_obj_set_style_bg_opa(s_overlay, LV_OPA_90, 0);
    lv_obj_set_flex_flow(s_overlay, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_overlay, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_overlay, PX(8), 0);
    lv_obj_add_flag(s_overlay, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_overlay, on_overlay, LV_EVENT_CLICKED, NULL);
    lv_label_set_text(label(s_overlay, NULL, NULL), "This is");
    lv_obj_t *big = label(s_overlay, NULL, UI.big);
    lv_obj_set_style_text_color(big, lv_color_hex(C_ACCENT), 0);
    lv_obj_set_style_text_align(label(s_overlay, &st_small, UI.body), LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(lv_obj_get_child(s_overlay, 2), UI.w * 85 / 100);     // an alert's message wraps
    s_overlay_timer = lv_timer_create(overlay_hide, 10000, NULL);
    lv_timer_pause(s_overlay_timer);

    s_toast = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_toast);
    lv_obj_set_size(s_toast, UI.w - PX(20), LV_SIZE_CONTENT);
    lv_obj_align(s_toast, LV_ALIGN_BOTTOM_MID, 0, -PX(8));
    lv_obj_set_style_bg_color(s_toast, lv_color_hex(0x7a2a22), 0);
    lv_obj_set_style_bg_opa(s_toast, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_toast, PX(6), 0);
    lv_obj_set_style_pad_all(s_toast, PX(6), 0);
    lv_obj_t *tl = label(s_toast, NULL, UI.small);
    lv_obj_set_width(tl, lv_pct(100));
    lv_label_set_long_mode(tl, LV_LABEL_LONG_WRAP);
    lv_obj_add_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
    s_toast_timer = lv_timer_create(toast_hide, 3000, NULL);
    lv_timer_pause(s_toast_timer);

    // Saving over a scene from the strip asks first.
    s_confirm = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_confirm);
    lv_obj_set_size(s_confirm, UI.w, UI.h);
    lv_obj_set_style_bg_color(s_confirm, lv_color_hex(0x0a0a0a), 0);
    lv_obj_set_style_bg_opa(s_confirm, LV_OPA_80, 0);
    lv_obj_add_flag(s_confirm, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);   // swallows taps behind it
    lv_obj_t *box = lv_obj_create(s_confirm);
    lv_obj_add_style(box, &st_card, 0);
    lv_obj_set_size(box, PX(270), LV_SIZE_CONTENT);
    lv_obj_center(box);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_gap(box, PX(8), 0);
    s_confirm_q = label(box, &st_name, NULL);
    lv_obj_set_width(s_confirm_q, lv_pct(100));
    lv_label_set_long_mode(s_confirm_q, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(s_confirm_q, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_t *why = label(box, &st_small, NULL);
    lv_obj_set_width(why, lv_pct(100));
    lv_label_set_long_mode(why, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(why, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(why, "Everything in the scene takes the state it is in now.");
    lv_obj_t *cancel = flat_button(box, "Cancel", on_confirm, (void *)(intptr_t)false);
    lv_obj_set_size(cancel, PX(110), PX(32));
    lv_obj_t *save = flat_button(box, "Save", on_confirm, (void *)(intptr_t)true);
    lv_obj_set_size(save, PX(110), PX(32));
    lv_obj_set_style_bg_color(save, lv_color_hex(C_ACCENT), 0);
    lv_obj_set_style_text_color(lv_obj_get_child(save, 0), lv_color_hex(C_BG), 0);

    watch(NULL);
    lv_timer_create(watch, 100, NULL);
    clock_init();                               // timers and alarms run whatever is on screen
}

int dashboard_bar_height(void) { return s_bar_h; }

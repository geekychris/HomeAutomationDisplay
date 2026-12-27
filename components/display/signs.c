// Signs (signs.h): a big formatted notice, "QUIET - ON AIR", on while the
// hub says so, and until its end time even if the hub goes away.
//
// A full sign covers the screen; a tap shrinks it to a banner across the
// top so the panel can be used, and after a minute untouched it grows back.
// A banner sign is only ever a banner. Popups and toasts stay above it.
// Line text may colour parts: "[#ff3b30]red[/] and back".
#include "signs.h"
#include "dashboard.h"
#include "display.h"
#include "hub.h"
#include "netcfg.h"
#include "ui.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include "esp_timer.h"

#define GROW_BACK_US (60 * 1000000LL)

static hub_sign_t *s_list;              // allocated when first needed
static int s_n;
static uint32_t s_seq = UINT32_MAX;
static hub_sign_t s_cur;                // the one showing (id "" when none)
static lv_obj_t *s_obj;
static bool s_small;                    // a full sign, shrunk to a banner by a tap
static char s_last_sound_id[24];

static const lv_font_t *font(int z)
{
    switch (z <= 0 ? 0 : z >= 4 ? 4 : z) {
    case 0:  return UI.small;
    case 1:  return UI.body;
    case 2:  return UI.mid;
    case 3:  return UI.big;
    default: return UI.huge;
    }
}

static void flush(lv_obj_t *sg, char *seg, int *len, const lv_font_t *f, lv_color_t c)
{
    if (!*len) return;
    seg[*len] = 0;
    lv_span_t *sp = lv_spangroup_new_span(sg);
    lv_span_set_text(sp, seg);
    lv_style_set_text_color(lv_span_get_style(sp), c);
    lv_style_set_text_font(lv_span_get_style(sp), f);
    *len = 0;
}

static bool hex6(const char *p, uint32_t *out)
{
    uint32_t v = 0;
    for (int i = 0; i < 6; i++) {
        const char c = p[i];
        const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
                    : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return false;
        v = v << 4 | (uint32_t)d;
    }
    *out = v;
    return true;
}

// A line of the sign: spans, so parts can have their own colour.
static void line(lv_obj_t *parent, const char *s, const lv_font_t *f, lv_color_t base, int align)
{
    lv_obj_t *sg = lv_spangroup_create(parent);
    lv_obj_set_width(sg, LV_PCT(100));
    lv_spangroup_set_mode(sg, LV_SPAN_MODE_BREAK);
    lv_spangroup_set_align(sg, align == 0 ? LV_TEXT_ALIGN_LEFT : align == 2 ? LV_TEXT_ALIGN_RIGHT : LV_TEXT_ALIGN_CENTER);
    lv_obj_remove_flag(sg, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(sg, LV_OBJ_FLAG_EVENT_BUBBLE);
    char seg[72];
    int len = 0;
    lv_color_t c = base;
    uint32_t hx;
    for (const char *p = s; *p; ) {
        if (p[0] == '[' && p[1] == '#' && strlen(p) >= 9 && p[8] == ']' && hex6(p + 2, &hx)) {
            flush(sg, seg, &len, f, c);
            c = lv_color_hex(hx);
            p += 9;
        } else if (!strncmp(p, "[/]", 3)) {
            flush(sg, seg, &len, f, c);
            c = base;
            p += 3;
        } else {
            if (len < (int)sizeof(seg) - 1) seg[len++] = *p;
            p++;
        }
    }
    flush(sg, seg, &len, f, c);
    lv_spangroup_refr_mode(sg);
}

static void pulse_cb(void *obj, int32_t v) { lv_obj_set_style_border_opa(obj, (lv_opa_t)v, 0); }

// Signs hidden here (Hide): the others still show them. By id; forgotten
// once the sign is gone.
static char s_hidden[HUB_MAX_SIGNS][24];
static char s_status[40] = "No sign";
static uint32_t s_status_colour;
static bool s_dirty;                    // shown or hidden changed: pick again, redraw the panel
// The Signs panel (a Signs tile opens it).
static lv_obj_t *s_panel, *s_plist, *s_prow, *s_where;   // s_where: Every / This display
// End asks first: armed by the first tap, for a few seconds.
static int64_t s_end_armed_us;
static char s_end_armed_id[24];

static bool hidden(const char *id)
{
    for (int i = 0; i < HUB_MAX_SIGNS; i++)
        if (s_hidden[i][0] && !strcmp(s_hidden[i], id)) return true;
    return false;
}

static void set_hidden(const char *id, bool hide)
{
    for (int i = 0; i < HUB_MAX_SIGNS; i++)
        if (s_hidden[i][0] && !strcmp(s_hidden[i], id)) s_hidden[i][0] = 0;
    if (hide)
        for (int i = 0; i < HUB_MAX_SIGNS; i++)
            if (!s_hidden[i][0]) { snprintf(s_hidden[i], 24, "%s", id); break; }
    s_dirty = true;
}

static bool ended(const hub_sign_t *S, uint32_t now) { return S->end && now && now >= S->end; }

static void close_sign(void)
{
    if (s_obj) {
        lv_anim_delete(s_obj, pulse_cb);
        lv_obj_delete(s_obj);
    }
    s_obj = NULL;
}

// "End" twice within 4 s takes the sign down on every display.
static bool end_sign(const char *id, lv_obj_t *label)
{
    const int64_t now = esp_timer_get_time();
    if (strcmp(s_end_armed_id, id) || now - s_end_armed_us > 4000000) {
        snprintf(s_end_armed_id, sizeof(s_end_armed_id), "%s", id);
        s_end_armed_us = now;
        if (label) lv_label_set_text(label, "End for all?");
        return false;
    }
    s_end_armed_id[0] = 0;
    hub_msg_remove(id);
    set_hidden(id, true);               // gone here at once; the hub's new list follows
    return true;
}

static void build(void);

static void on_tap(lv_event_t *e)
{
    if (s_cur.banner) return;
    s_small = !s_small;
    build();
}

static void on_hide(lv_event_t *e) { set_hidden(s_cur.id, true); }
static void on_end(lv_event_t *e) { end_sign(s_cur.id, lv_obj_get_child(lv_event_get_target(e), 0)); }

static lv_obj_t *small_button(lv_obj_t *parent, const char *text, uint32_t bg, uint32_t fg, lv_event_cb_t cb, void *arg)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_60, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_hor(b, PX(10), 0);
    lv_obj_set_style_pad_ver(b, PX(5), 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, UI.body, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(fg), 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, arg);
    return b;
}

static void build(void)
{
    close_sign();
    const hub_sign_t *S = &s_cur;
    const bool banner = S->banner || s_small;
    const lv_color_t fg = lv_color_hex(S->fg);
    s_obj = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_obj);
    lv_obj_move_to_index(s_obj, 0);                 // under popups, toasts and the like
    lv_obj_set_style_bg_color(s_obj, lv_color_hex(S->bg), 0);
    lv_obj_set_style_bg_opa(s_obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_obj, lv_color_hex(S->ac), 0);
    lv_obj_set_style_border_width(s_obj, banner ? PX(3) : PX(8), 0);
    lv_obj_set_style_border_side(s_obj, banner ? LV_BORDER_SIDE_BOTTOM : LV_BORDER_SIDE_FULL, 0);
    lv_obj_add_flag(s_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_obj, on_tap, LV_EVENT_CLICKED, NULL);

    if (banner) {
        // One strip under the top bar (which stays usable: page arrows,
        // settings): the title, the first lines a size smaller, and Hide /
        // End on the right.
        lv_obj_set_size(s_obj, UI.w, LV_SIZE_CONTENT);
        lv_obj_set_y(s_obj, dashboard_bar_height());
        lv_obj_set_style_pad_hor(s_obj, PX(12), 0);
        lv_obj_set_style_pad_ver(s_obj, PX(6), 0);
        lv_obj_set_flex_flow(s_obj, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(s_obj, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(s_obj, PX(12), 0);
        if (S->title[0]) {
            lv_obj_t *t = lv_label_create(s_obj);
            lv_label_set_text(t, S->title);
            lv_obj_set_style_text_font(t, UI.big, 0);
            lv_obj_set_style_text_color(t, lv_color_hex(S->ac), 0);
        }
        lv_obj_t *col = lv_obj_create(s_obj);
        lv_obj_remove_style_all(col);
        lv_obj_set_height(col, LV_SIZE_CONTENT);
        lv_obj_set_flex_grow(col, 1);
        lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
        lv_obj_remove_flag(col, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(col, LV_OBJ_FLAG_EVENT_BUBBLE);
        for (int i = 0; i < S->nln && i < 2; i++)
            line(col, S->ln[i].t, font(S->ln[i].z > 2 ? 2 : S->ln[i].z > 0 ? S->ln[i].z - 1 : 0),
                 S->ln[i].c >= 0 ? lv_color_hex((uint32_t)S->ln[i].c) : fg, 0);
        small_button(s_obj, LV_SYMBOL_EYE_CLOSE " Hide", 0x000000, S->fg, on_hide, NULL);
        small_button(s_obj, LV_SYMBOL_CLOSE " End", 0x000000, S->fg, on_end, NULL);
    } else {
        lv_obj_set_size(s_obj, UI.w, UI.h);
        lv_obj_set_style_pad_all(s_obj, PX(16), 0);
        lv_obj_set_style_pad_row(s_obj, PX(10), 0);
        lv_obj_set_flex_flow(s_obj, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(s_obj, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        if (S->title[0]) line(s_obj, S->title, UI.huge, lv_color_hex(S->ac), 1);
        for (int i = 0; i < S->nln; i++)
            line(s_obj, S->ln[i].t, font(S->ln[i].z), S->ln[i].c >= 0 ? lv_color_hex((uint32_t)S->ln[i].c) : fg, S->ln[i].a);
        lv_obj_t *hint = lv_label_create(s_obj);
        lv_label_set_text(hint, "Tap to make it smaller");
        lv_obj_set_style_text_font(hint, UI.small, 0);
        lv_obj_set_style_text_color(hint, fg, 0);
        lv_obj_set_style_text_opa(hint, LV_OPA_50, 0);
        lv_obj_set_style_pad_top(hint, PX(12), 0);
    }
    // A banner: the tiles make room for it. Full: it covers them anyway.
    lv_obj_update_layout(s_obj);
    dashboard_inset_top(banner ? lv_obj_get_height(s_obj) : 0);
    if (S->pulse) {
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, s_obj);
        lv_anim_set_exec_cb(&a, pulse_cb);
        lv_anim_set_values(&a, 40, 255);
        lv_anim_set_duration(&a, 900);
        lv_anim_set_playback_duration(&a, 900);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
        lv_anim_start(&a);
    }
}

// ---------------------------------------------------------------- the Signs panel

static void panel_list(void);

static void free_id_cb(lv_event_t *e) { lv_free(lv_event_get_user_data(e)); }

// From the panel's own buttons: deleted after their event is done.
static void on_panel_close(lv_event_t *e)
{
    if (s_panel) lv_obj_delete_async(s_panel);
    s_panel = s_plist = s_prow = s_where = NULL;
}

static void on_show_id(lv_event_t *e)
{
    set_hidden(lv_event_get_user_data(e), false);
    // Shown again: full size, and the panel closes so it can be seen.
    s_small = false;
    on_panel_close(e);
}
static void on_hide_id(lv_event_t *e) { set_hidden(lv_event_get_user_data(e), true); }
static void on_end_id(lv_event_t *e)
{
    if (end_sign(lv_event_get_user_data(e), lv_obj_get_child(lv_event_get_target(e), 0))) s_dirty = true;
}

// Quick starts: a sign on every display, as if sent from the admin page.
typedef struct { const char *label, *style; int minutes; } preset_t;
static const preset_t PRESETS[] = {
    { "On air - 30 min", "on_air", 30 }, { "On air - 1 h", "on_air", 60 }, { "On air - until ended", "on_air", 0 },
    { "Quiet - 30 min", "quiet", 30 }, { "Quiet - 1 h", "quiet", 60 },
};

// The hub's ready-made signs (protocol 7): pick one, then how long.
static hub_preset_t s_presets[HUB_MAX_PRESETS];
static int s_npresets, s_pick = -1;
static const struct { const char *label; int minutes; } DURATIONS[] = {
    { "15 min", 15 }, { "30 min", 30 }, { "1 h", 60 }, { "2 h", 120 }, { "Until ended", 0 },
};

static void presets_draw(void);

// Where a sign put up from here goes: every display, or this one only (a
// 0.14.0 hub). Kept until the display restarts.
static bool s_here;

static void where_draw(void)
{
    if (!s_where) return;
    for (int i = 0; i < 2; i++) {
        lv_obj_t *b = lv_obj_get_child(s_where, i + 1);
        const bool on = (i == 1) == s_here;
        lv_obj_set_style_bg_color(b, lv_color_hex(on ? 0x2e6bd6 : 0x3a4048), 0);
        lv_obj_set_style_border_width(b, on ? PX(2) : 0, 0);
    }
}

static void on_where(lv_event_t *e)
{
    s_here = (bool)(intptr_t)lv_event_get_user_data(e);
    where_draw();
}

static void on_pick(lv_event_t *e)
{
    const int i = (int)(intptr_t)lv_event_get_user_data(e);
    s_pick = s_pick == i ? -1 : i;
    presets_draw();
}

static void on_duration(lv_event_t *e)
{
    const int d = (int)(intptr_t)lv_event_get_user_data(e);
    if (s_pick < 0 || s_pick >= s_npresets) return;
    if (hub_sign_preset_start(s_presets[s_pick].k, DURATIONS[d].minutes, s_here && hub_sign_here_ok())) {
        s_pick = -1;
        on_panel_close(e);
    }
}

static void presets_draw(void)
{
    if (!s_prow) return;
    lv_obj_clean(s_prow);
    for (int i = 0; i < s_npresets; i++) {
        lv_obj_t *b = small_button(s_prow, s_presets[i].n, s_presets[i].bg, 0xffffff, on_pick, (void *)(intptr_t)i);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(b, lv_color_hex(s_presets[i].ac), 0);
        lv_obj_set_style_border_width(b, i == s_pick ? PX(3) : PX(1), 0);
        lv_obj_set_style_pad_ver(b, PX(9), 0);
    }
    if (s_pick < 0 || s_pick >= s_npresets) return;
    // How long: a row of its own under the signs.
    lv_obj_t *row = lv_obj_create(s_prow);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_gap(row, PX(6), 0);
    lv_obj_set_style_pad_top(row, PX(4), 0);
    lv_obj_t *l = lv_label_create(row);
    lv_label_set_text_fmt(l, "%s for", s_presets[s_pick].n);
    lv_obj_set_style_text_font(l, UI.body, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(s_presets[s_pick].ac), 0);
    for (size_t d = 0; d < sizeof(DURATIONS) / sizeof(DURATIONS[0]); d++) {
        lv_obj_t *b = small_button(row, DURATIONS[d].label, 0x3a4048, 0xffffff, on_duration, (void *)(intptr_t)d);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_pad_ver(b, PX(9), 0);
    }
    // On a small screen the row starts below the bottom: bring it up.
    lv_obj_update_layout(s_panel);
    lv_obj_scroll_to_view_recursive(row, LV_ANIM_ON);
}

static void on_preset(lv_event_t *e)
{
    const preset_t *p = lv_event_get_user_data(e);
    if (hub_sign_start(p->style, p->minutes, s_here && hub_sign_here_ok())) on_panel_close(e);
}

static void panel_list(void)
{
    if (!s_plist) return;
    lv_obj_clean(s_plist);
    const uint32_t now = netcfg_time_valid() ? (uint32_t)time(NULL) : 0;
    int shown = 0;
    for (int i = s_n - 1; i >= 0; i--) {
        const hub_sign_t *S = &s_list[i];
        if (ended(S, now)) continue;
        shown++;
        lv_obj_t *row = lv_obj_create(s_plist);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(row, lv_color_hex(S->bg), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(row, PX(6), 0);
        lv_obj_set_style_border_color(row, lv_color_hex(S->ac), 0);
        lv_obj_set_style_border_width(row, PX(2), 0);
        lv_obj_set_style_pad_all(row, PX(8), 0);
        lv_obj_set_style_pad_column(row, PX(8), 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t *t = lv_label_create(row);
        char until[24] = "until ended";
        if (S->end) {
            const time_t tt = S->end;
            struct tm tm;
            localtime_r(&tt, &tm);
            strftime(until, sizeof(until), "until %H:%M", &tm);
        }
        lv_label_set_text_fmt(t, "%s%s%s\n%s%s", S->title, S->title[0] && S->nln ? "  " : "", S->nln ? S->ln[0].t : "",
                              until, hidden(S->id) ? " - hidden here" : "");
        lv_obj_set_style_text_font(t, UI.body, 0);
        lv_obj_set_style_text_color(t, lv_color_hex(S->fg), 0);
        lv_obj_set_flex_grow(t, 1);
        lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
        // The buttons keep the sign's id (a copy: s_list changes).
        char *id = lv_malloc(24);
        if (!id) continue;
        snprintf(id, 24, "%s", S->id);
        lv_obj_t *b = hidden(S->id) ? small_button(row, LV_SYMBOL_EYE_OPEN " Show", 0x000000, S->fg, on_show_id, id)
                                    : small_button(row, LV_SYMBOL_EYE_CLOSE " Hide", 0x000000, S->fg, on_hide_id, id);
        (void)b;
        small_button(row, LV_SYMBOL_CLOSE " End", 0x000000, S->fg, on_end_id, id);
        lv_obj_add_event_cb(row, free_id_cb, LV_EVENT_DELETE, id);
    }
    if (!shown) {
        lv_obj_t *l = lv_label_create(s_plist);
        lv_label_set_text(l, "No sign is on.");
        lv_obj_set_style_text_font(l, UI.body, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(0xb0b0b0), 0);
    }
}

void signs_open(void)
{
    if (s_panel) return;
    s_panel = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_panel);
    lv_obj_set_size(s_panel, UI.w, UI.h);
    lv_obj_set_style_bg_color(s_panel, lv_color_hex(0x15171a), 0);
    lv_obj_set_style_bg_opa(s_panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_panel, PX(8), 0);
    lv_obj_set_style_pad_row(s_panel, PX(8), 0);
    lv_obj_set_flex_flow(s_panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_flag(s_panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scroll_dir(s_panel, LV_DIR_VER);         // many signs: it scrolls
    lv_obj_set_style_text_color(s_panel, lv_color_white(), 0);

    lv_obj_t *top = lv_obj_create(s_panel);
    lv_obj_remove_style_all(top);
    lv_obj_set_size(top, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(top, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(top, PX(10), 0);
    small_button(top, LV_SYMBOL_CLOSE, 0x2a2f35, 0xffffff, on_panel_close, NULL);
    lv_obj_t *h = lv_label_create(top);
    lv_label_set_text(h, "Signs");
    lv_obj_set_style_text_font(h, UI.mid, 0);

    s_plist = lv_obj_create(s_panel);
    lv_obj_remove_style_all(s_plist);
    lv_obj_set_size(s_plist, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(s_plist, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_plist, PX(6), 0);

    s_where = NULL;
    if (hub_sign_here_ok()) {
        // Put one up on: [Every display] [This display]
        s_where = lv_obj_create(s_panel);
        lv_obj_remove_style_all(s_where);
        lv_obj_set_size(s_where, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(s_where, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_flex_align(s_where, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_gap(s_where, PX(6), 0);
        lv_obj_t *l = lv_label_create(s_where);
        lv_label_set_text(l, "Put one up on");
        lv_obj_set_style_text_font(l, UI.small, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(0xb0b0b0), 0);
        for (int i = 0; i < 2; i++) {
            lv_obj_t *b = small_button(s_where, i ? "This display" : "Every display", 0x3a4048, 0xffffff, on_where,
                                       (void *)(intptr_t)i);
            lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
            lv_obj_set_style_border_color(b, lv_color_white(), 0);
            lv_obj_set_style_pad_ver(b, PX(9), 0);
        }
        where_draw();
    } else {
        lv_obj_t *l = lv_label_create(s_panel);
        lv_label_set_text(l, "Put one up, on every display:");
        lv_obj_set_style_text_font(l, UI.small, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(0xb0b0b0), 0);
    }
    lv_obj_t *pr = lv_obj_create(s_panel);
    lv_obj_remove_style_all(pr);
    lv_obj_set_size(pr, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(pr, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_gap(pr, PX(6), 0);
    s_npresets = hub_sign_presets(s_presets, HUB_MAX_PRESETS);
    s_pick = -1;
    if (s_npresets) {
        s_prow = pr;                    // the hub's ready-made signs
        presets_draw();
    } else {
        s_prow = NULL;                  // an older hub: the built-in quick starts
        for (size_t i = 0; i < sizeof(PRESETS) / sizeof(PRESETS[0]); i++)
            small_button(pr, PRESETS[i].label, !strcmp(PRESETS[i].style, "on_air") ? 0x7a0b0b : 0x1a237e, 0xffffff,
                         on_preset, (void *)&PRESETS[i]);
    }
    panel_list();
}

void signs_status(char *buf, size_t n, uint32_t *colour)
{
    snprintf(buf, n, "%s", s_status);
    *colour = s_status_colour;
}

// ---------------------------------------------------------------- each tick

void signs_tick(void)
{
    const uint32_t seq = hub_signs_seq();
    bool changed = s_dirty;
    s_dirty = false;
    if (seq != s_seq) {
        if (!s_list && !(s_list = malloc(sizeof(hub_sign_t) * HUB_MAX_SIGNS))) return;
        s_seq = seq;
        s_n = hub_signs(s_list, HUB_MAX_SIGNS);
        changed = true;
        // Forget hidden ones that are gone.
        for (int h = 0; h < HUB_MAX_SIGNS; h++) {
            bool there = false;
            for (int i = 0; i < s_n; i++) there |= s_hidden[h][0] && !strcmp(s_hidden[h], s_list[i].id);
            if (!there) s_hidden[h][0] = 0;
        }
    }
    // The newest that has not ended (by the display's own clock too, so a
    // sign ends on time even if the hub is not there to say so) and is not
    // hidden here.
    const uint32_t now = netcfg_time_valid() ? (uint32_t)time(NULL) : 0;
    const hub_sign_t *pick = NULL, *hid = NULL;
    for (int i = s_n - 1; i >= 0; i--) {
        if (ended(&s_list[i], now)) continue;
        if (hidden(s_list[i].id)) { if (!hid) hid = &s_list[i]; }
        else if (!pick) pick = &s_list[i];
    }
    // For a Signs tile.
    const hub_sign_t *st = pick ? pick : hid;
    if (st) {
        snprintf(s_status, sizeof(s_status), "%.28s%s", st->title[0] ? st->title : st->nln ? st->ln[0].t : "Sign",
                 pick ? "" : " - hidden");
        s_status_colour = st->ac;
    } else {
        snprintf(s_status, sizeof(s_status), "No sign");
        s_status_colour = 0;
    }
    if (changed && s_panel) panel_list();

    if (!pick) {
        if (s_obj) {
            close_sign();
            dashboard_inset_top(0);
        }
        s_cur.id[0] = 0;
        return;
    }
    const bool other = strcmp(pick->id, s_cur.id) != 0;
    if (other || (changed && memcmp(pick, &s_cur, sizeof(s_cur)))) {
        const bool fresh = other && strcmp(s_last_sound_id, pick->id);
        s_cur = *pick;
        if (fresh) {                    // new (not one shown again after Hide)
            s_small = false;
            display_wake();
            if (s_cur.snd[0]) hub_speaker_sound(s_cur.snd, s_cur.vol);
            snprintf(s_last_sound_id, sizeof(s_last_sound_id), "%s", s_cur.id);
        }
        build();
        return;
    }
    // Shrunk by a tap: back to full after a while untouched.
    if (s_small && esp_timer_get_time() - display_last_touch_us() > GROW_BACK_US) {
        s_small = false;
        build();
    }
}

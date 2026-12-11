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

static void close_sign(void)
{
    if (s_obj) {
        lv_anim_delete(s_obj, pulse_cb);
        lv_obj_delete(s_obj);
    }
    s_obj = NULL;
}

static void build(void);

static void on_tap(lv_event_t *e)
{
    if (s_cur.banner) return;
    s_small = !s_small;
    build();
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
        // settings): the title, then the first lines a size smaller.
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

void signs_tick(void)
{
    const uint32_t seq = hub_signs_seq();
    bool changed = false;
    if (seq != s_seq) {
        if (!s_list && !(s_list = malloc(sizeof(hub_sign_t) * HUB_MAX_SIGNS))) return;
        s_seq = seq;
        s_n = hub_signs(s_list, HUB_MAX_SIGNS);
        changed = true;
    }
    // The newest that has not ended (by the display's own clock too, so a
    // sign ends on time even if the hub is not there to say so).
    const uint32_t now = netcfg_time_valid() ? (uint32_t)time(NULL) : 0;
    const hub_sign_t *pick = NULL;
    for (int i = s_n - 1; i >= 0 && !pick; i--)
        if (!s_list[i].end || !now || now < s_list[i].end) pick = &s_list[i];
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
        s_cur = *pick;
        if (other) {
            s_small = false;
            display_wake();
            if (s_cur.snd[0] && strcmp(s_last_sound_id, s_cur.id)) hub_speaker_sound(s_cur.snd, s_cur.vol);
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

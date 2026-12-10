// Messages from the hub: the list (a Messages tile opens it, full screen)
// and popups, a card over whatever is showing. docs/messages.md has how the
// house sends them.
//
// A popup stays for its seconds, or until acknowledged or dismissed when it
// has none. Acknowledging tells the hub, which closes it on every display.
// Dismissing only closes it here: it stays in the list to acknowledge, and
// pops up again when the display reconnects. A critical one repeats its
// sound until someone answers it (for up to RING_MAX_S).
#include "messages.h"
#include "display.h"
#include "hub.h"
#include "netcfg.h"
#include "ui.h"
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "esp_timer.h"

#define C_BG     0x15171a
#define C_KEY    0x2a2f35
#define C_MUTED  0xb0b0b0
#define REPEAT_S   10           // a critical popup's sound again this often
#define RING_MAX_S 600

static const uint32_t SV_COLOUR[4] = { 0x4a90e2, 0x2bb3a3, 0xf5a623, 0xe5484d };
static const char *const SV_NAME[4] = { "Info", "Notice", "Warning", "Critical" };

// The list screen.
static lv_obj_t *s_scr, *s_list, *s_head, *s_clear;
static uint32_t s_shown_seq;
static uint32_t s_seen_ts;              // the newest message when the list was last open
// The popup.
static lv_obj_t *s_pop, *s_pop_count;
static hub_popup_t s_cur;
static int64_t s_pop_end_us, s_pop_start_us, s_next_sound_us;
// The tile's text, worked out when the list changes.
static char s_status[32] = "No messages";
static int  s_status_sv = -1;
static uint32_t s_status_seq = UINT32_MAX, s_status_seen = UINT32_MAX;

static hub_msg_t s_buf[HUB_MAX_MSGS];   // a copy of the list (too big for the LVGL task's stack)

static void when(uint32_t ts, char *buf, size_t n)
{
    buf[0] = 0;
    if (!ts || !netcfg_time_valid()) return;
    const time_t t = ts, now = time(NULL);
    struct tm tm, tn;
    localtime_r(&t, &tm);
    localtime_r(&now, &tn);
    if (tm.tm_yday == tn.tm_yday && tm.tm_year == tn.tm_year) strftime(buf, n, "%H:%M", &tm);
    else if (now - t < 6 * 86400) strftime(buf, n, "%a %H:%M", &tm);
    else strftime(buf, n, "%d %b %H:%M", &tm);
}

static lv_obj_t *button(lv_obj_t *parent, const char *text, uint32_t bg, lv_event_cb_t cb, void *arg)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_hor(b, PX(12), 0);
    lv_obj_set_style_pad_ver(b, PX(7), 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, UI.body, 0);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, arg);
    return b;
}

static lv_obj_t *text(lv_obj_t *parent, const char *s, const lv_font_t *font, uint32_t colour, bool wrap)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, s);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(colour), 0);
    if (wrap) {
        lv_obj_set_width(l, LV_PCT(100));
        lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    }
    return l;
}

// ---------------------------------------------------------------- the list

static void on_ack(lv_event_t *e)
{
    const char *id = lv_event_get_user_data(e);
    if (!hub_msg_ack(id)) return;           // offline: the button stays
    lv_obj_t *b = lv_event_get_target(e);
    lv_obj_add_state(b, LV_STATE_DISABLED);
}

static void free_id(lv_event_t *e) { lv_free(lv_event_get_user_data(e)); }

static void on_remove(lv_event_t *e) { hub_msg_remove(lv_event_get_user_data(e)); }
static void on_clear(lv_event_t *e) { hub_msg_remove("acked"); }

// The id must outlive s_buf's next refill: the button keeps a copy.
static void with_id(lv_obj_t *b, lv_event_cb_t cb, const char *msg_id)
{
    char *id = lv_malloc(24);
    if (!id) return;
    snprintf(id, 24, "%s", msg_id);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, id);
    lv_obj_add_event_cb(b, free_id, LV_EVENT_DELETE, id);
}

static void build_list(void)
{
    lv_obj_clean(s_list);
    const int n = hub_msgs(s_buf, HUB_MAX_MSGS);
    int waiting = 0;
    for (int i = 0; i < n; i++) {
        const hub_msg_t *m = &s_buf[i];
        if (m->ack && !m->acked) waiting++;
        lv_obj_t *row = lv_obj_create(s_list);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(row, lv_color_hex(C_KEY), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(row, PX(4), 0);
        lv_obj_set_style_border_side(row, LV_BORDER_SIDE_LEFT, 0);
        lv_obj_set_style_border_width(row, PX(4), 0);
        lv_obj_set_style_border_color(row, lv_color_hex(SV_COLOUR[m->sv]), 0);
        lv_obj_set_style_pad_all(row, PX(6), 0);
        lv_obj_set_style_pad_left(row, PX(10), 0);
        lv_obj_set_style_pad_row(row, PX(2), 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        if (m->acked) lv_obj_set_style_opa(row, LV_OPA_70, 0);

        char t[20], top[48];
        when(m->ts, t, sizeof(t));
        snprintf(top, sizeof(top), "%s%s%s", SV_NAME[m->sv], t[0] ? "  " : "", t);
        lv_obj_t *head = lv_obj_create(row);
        lv_obj_remove_style_all(head);
        lv_obj_set_size(head, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(head, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(head, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_remove_flag(head, LV_OBJ_FLAG_SCROLLABLE);
        text(head, top, UI.small, SV_COLOUR[m->sv], false);
        lv_obj_t *x = button(head, LV_SYMBOL_CLOSE, 0x3a4048, NULL, NULL);    // remove, everywhere
        lv_obj_set_style_pad_hor(x, PX(8), 0);
        lv_obj_set_style_pad_ver(x, PX(3), 0);
        with_id(x, on_remove, m->id);
        if (m->title[0]) text(row, m->title, UI.mid, 0xffffff, true);
        if (m->text[0]) text(row, m->text, UI.body, m->title[0] ? 0xd8d8d8 : 0xffffff, true);
        if (m->ack && !m->acked) {
            with_id(button(row, LV_SYMBOL_OK " Acknowledge", 0x3a4048, NULL, NULL), on_ack, m->id);
        } else if (m->acked) {
            text(row, LV_SYMBOL_OK " Acknowledged", UI.small, C_MUTED, false);
        }
    }
    if (!n) text(s_list, "No messages", UI.body, C_MUTED, false);
    int done = 0;
    for (int i = 0; i < n; i++) done += s_buf[i].acked;
    if (done) lv_obj_remove_flag(s_clear, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_clear, LV_OBJ_FLAG_HIDDEN);
    if (waiting) lv_label_set_text_fmt(s_head, "Messages  (%d to acknowledge)", waiting);
    else lv_label_set_text(s_head, "Messages");
    if (n && s_buf[0].ts > s_seen_ts) s_seen_ts = s_buf[0].ts;
}

static void on_close(lv_event_t *e)
{
    lv_obj_delete(s_scr);
    s_scr = NULL;
}

void messages_open(void)
{
    if (s_scr) return;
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
    lv_obj_set_style_pad_gap(top, PX(8), 0);
    button(top, LV_SYMBOL_CLOSE, C_KEY, on_close, NULL);
    s_head = text(top, "Messages", UI.mid, 0xffffff, false);
    lv_obj_set_flex_grow(s_head, 1);
    s_clear = button(top, "Clear acknowledged", C_KEY, on_clear, NULL);

    s_list = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_list);
    lv_obj_set_width(s_list, LV_PCT(100));
    lv_obj_set_flex_grow(s_list, 1);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_list, PX(6), 0);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);
    lv_obj_add_flag(s_list, LV_OBJ_FLAG_SCROLLABLE);

    s_shown_seq = hub_msgs_seq();
    build_list();
}

// ---------------------------------------------------------------- the popup

static void pop_close(void)
{
    if (s_pop) lv_obj_delete(s_pop);
    s_pop = NULL;
    s_cur.m.id[0] = 0;
}

static void on_pop_ack(lv_event_t *e)
{
    if (hub_msg_ack(s_cur.m.id)) pop_close();
}

static void on_pop_dismiss(lv_event_t *e) { pop_close(); }

static void pop_show(const hub_popup_t *p)
{
    pop_close();
    s_cur = *p;
    display_wake();
    const uint32_t c = SV_COLOUR[p->m.sv];
    s_pop = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_pop);
    lv_obj_set_size(s_pop, UI.w, UI.h);
    lv_obj_set_style_bg_color(s_pop, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_pop, LV_OPA_60, 0);
    lv_obj_add_flag(s_pop, LV_OBJ_FLAG_CLICKABLE);         // nothing underneath takes taps

    lv_obj_t *card = lv_obj_create(s_pop);
    lv_obj_remove_style_all(card);
    lv_obj_set_width(card, UI.w * 85 / 100);
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_style_max_height(card, UI.h * 92 / 100, 0);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, lv_color_hex(0x1d2126), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, PX(8), 0);
    lv_obj_set_style_border_side(card, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(card, PX(6), 0);
    lv_obj_set_style_border_color(card, lv_color_hex(c), 0);
    lv_obj_set_style_pad_all(card, PX(12), 0);
    lv_obj_set_style_pad_row(card, PX(6), 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);

    char t[20], top[48];
    when(p->m.ts, t, sizeof(t));
    snprintf(top, sizeof(top), "%s%s%s", SV_NAME[p->m.sv], t[0] ? "  " : "", t);
    text(card, top, UI.body, c, false);
    if (p->m.title[0]) text(card, p->m.title, UI.big, 0xffffff, true);
    if (p->m.text[0]) text(card, p->m.text, p->m.title[0] ? UI.mid : UI.big, 0xffffff, true);

    lv_obj_t *row = lv_obj_create(card);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_gap(row, PX(8), 0);
    lv_obj_set_style_pad_top(row, PX(6), 0);
    if (p->m.ack) button(row, LV_SYMBOL_OK " Acknowledge", c, on_pop_ack, NULL);
    button(row, p->m.ack ? "Later" : "Close", 0x3a4048, on_pop_dismiss, NULL);
    s_pop_count = text(row, "", UI.small, C_MUTED, false);

    const int64_t now = esp_timer_get_time();
    s_pop_start_us = now;
    s_pop_end_us = p->seconds > 0 ? now + (int64_t)p->seconds * 1000000 : 0;
    s_next_sound_us = now + (int64_t)REPEAT_S * 1000000;
}

// ---------------------------------------------------------------- each tick

static void status_update(void)
{
    const uint32_t seq = hub_msgs_seq();
    if (seq == s_status_seq && s_seen_ts == s_status_seen) return;
    s_status_seq = seq;
    s_status_seen = s_seen_ts;
    const int n = hub_msgs(s_buf, HUB_MAX_MSGS);
    int waiting = 0, fresh = 0, worst = -1;
    for (int i = 0; i < n; i++) {
        if (s_buf[i].ack && !s_buf[i].acked) {
            waiting++;
            if (s_buf[i].sv > worst) worst = s_buf[i].sv;
        }
        if (s_buf[i].ts > s_seen_ts) {
            fresh++;
            if (!waiting && s_buf[i].sv > worst) worst = s_buf[i].sv;
        }
    }
    s_status_sv = waiting || fresh ? worst : -1;
    if (waiting) snprintf(s_status, sizeof(s_status), "%d to acknowledge", waiting);
    else if (fresh) snprintf(s_status, sizeof(s_status), "%d new", fresh);
    else if (n) snprintf(s_status, sizeof(s_status), "%d message%s", n, n == 1 ? "" : "s");
    else snprintf(s_status, sizeof(s_status), "No messages");
}

// Called while the dashboard holds the hub lock: only the cached text here.
// hub_msgs() takes that lock, so status_update() runs in messages_tick().
void messages_status(char *buf, size_t n, uint32_t *colour)
{
    snprintf(buf, n, "%s", s_status);
    *colour = s_status_sv >= 0 ? SV_COLOUR[s_status_sv] : 0;
}

void messages_tick(void)
{
    status_update();

    // Closed elsewhere (acknowledged on another display, or withdrawn).
    char id[24];
    while (hub_take_unpop(id, sizeof(id)))
        if (s_pop && !strcmp(id, s_cur.m.id)) pop_close();

    const int64_t now = esp_timer_get_time();
    if (s_pop) {
        if (s_pop_end_us) {
            const int left = (int)((s_pop_end_us - now + 999999) / 1000000);
            if (left <= 0) pop_close();
            else lv_label_set_text_fmt(s_pop_count, "%ds", left);
        }
        if (s_pop && s_cur.m.sv == 3 && s_cur.m.ack && s_cur.snd[0] && now >= s_next_sound_us
            && now - s_pop_start_us < (int64_t)RING_MAX_S * 1000000) {
            hub_speaker_sound(s_cur.snd, s_cur.vol);
            display_wake();
            s_next_sound_us = now + (int64_t)REPEAT_S * 1000000;
        }
    }
    // The newest replaces the one showing (which stays in the list), except
    // that a critical one stays up until someone answers it.
    hub_popup_t p;
    if (!s_pop || s_cur.m.sv < 3) {
        if (hub_take_popup(&p)) pop_show(&p);
    }

    if (s_scr && hub_msgs_seq() != s_shown_seq) {
        s_shown_seq = hub_msgs_seq();
        build_list();
    }
}

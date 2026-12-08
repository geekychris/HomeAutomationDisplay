// The speaker panel: volume (the display's own, kept across restarts), a
// button for each built-in sound, a speech test (the hub speaks through Home
// Assistant's text-to-speech), and the radio stations the hub offers.
#include "speaker.h"
#include "hub.h"
#include "ui.h"
#include <stdio.h>
#include <string.h>

#define C_BG     0x15171a
#define C_KEY    0x2a2f35
#define C_ON     0x5a4313
#define C_ACCENT 0xf5a623
#define C_MUTED  0xb0b0b0

static lv_obj_t *s_scr, *s_vol_lbl, *s_now, *s_stations;
static lv_timer_t *s_timer;

static lv_obj_t *button(lv_obj_t *parent, const char *text, lv_event_cb_t cb, void *arg)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_style_bg_color(b, lv_color_hex(C_KEY), 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_hor(b, PX(10), 0);
    lv_obj_set_style_pad_ver(b, PX(8), 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, UI.body, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, arg);
    return b;
}

static lv_obj_t *row(lv_obj_t *parent)
{
    lv_obj_t *r = lv_obj_create(parent);
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_gap(r, PX(6), 0);
    lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
    return r;
}

static lv_obj_t *heading(lv_obj_t *parent, const char *text)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, UI.small, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(C_MUTED), 0);
    return l;
}

static void refresh(lv_timer_t *t)
{
    const char *now = hub_radio_playing();
    lv_label_set_text_fmt(s_now, "%s", now[0] ? now : "Not playing");
    // The station playing is shown "on".
    const uint32_t n = lv_obj_get_child_count(s_stations);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *b = lv_obj_get_child(s_stations, i);
        const int idx = (int)(intptr_t)lv_obj_get_user_data(b);
        const bool on = idx >= 0 && now[0] && !strcmp(hub_radio_name(idx), now);
        lv_obj_set_style_bg_color(b, lv_color_hex(on ? C_ON : C_KEY), 0);
    }
}

static void on_volume(lv_event_t *e)
{
    lv_obj_t *sl = lv_event_get_target(e);
    const int v = lv_slider_get_value(sl);
    const bool done = lv_event_get_code(e) == LV_EVENT_RELEASED;
    hub_speaker_set_volume(v, done);
    lv_label_set_text_fmt(s_vol_lbl, "%d%%", v);
    if (done && !hub_radio_playing()[0]) hub_speaker_test("chime");     // hear the new level
}

static void on_sound(lv_event_t *e) { hub_speaker_test(lv_event_get_user_data(e)); }

static void on_say(lv_event_t *e)
{
    char msg[96];
    snprintf(msg, sizeof(msg), "This is %s. The speaker works.", hub_layout()->title);
    hub_speaker_say(msg);
}

static void on_station(lv_event_t *e)
{
    const int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (i < 0) hub_radio_stop();
    else hub_radio_play(i);
    refresh(NULL);
}

static void on_close(lv_event_t *e)
{
    lv_timer_delete(s_timer);
    s_timer = NULL;
    lv_obj_delete(s_scr);
    s_scr = NULL;
}

void speaker_open(void)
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
    lv_obj_set_style_text_color(s_scr, lv_color_white(), 0);

    lv_obj_t *top = row(s_scr);
    button(top, LV_SYMBOL_CLOSE, on_close, NULL);
    lv_obj_t *title = lv_label_create(top);
    lv_label_set_text(title, "Speaker");
    lv_obj_set_style_text_font(title, UI.mid, 0);

    heading(s_scr, "Volume");
    lv_obj_t *vr = row(s_scr);
    lv_obj_set_flex_flow(vr, LV_FLEX_FLOW_ROW);
    lv_obj_t *ic = lv_label_create(vr);
    lv_label_set_text(ic, LV_SYMBOL_VOLUME_MID);
    lv_obj_set_style_text_font(ic, UI.body, 0);
    lv_obj_t *sl = lv_slider_create(vr);
    lv_slider_set_range(sl, 0, 100);
    lv_slider_set_value(sl, hub_speaker_volume(), LV_ANIM_OFF);
    lv_obj_set_flex_grow(sl, 1);
    lv_obj_set_height(sl, PX(10));
    lv_obj_set_style_margin_hor(sl, PX(10), 0);
    lv_obj_set_style_bg_color(sl, lv_color_hex(C_ACCENT), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(sl, lv_color_hex(C_ACCENT), LV_PART_KNOB);
    lv_obj_add_event_cb(sl, on_volume, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(sl, on_volume, LV_EVENT_RELEASED, NULL);
    s_vol_lbl = lv_label_create(vr);
    lv_label_set_text_fmt(s_vol_lbl, "%d%%", hub_speaker_volume());
    lv_obj_set_style_text_font(s_vol_lbl, UI.body, 0);
    lv_obj_set_width(s_vol_lbl, PX(40));

    heading(s_scr, "Try a sound");
    lv_obj_t *sr = row(s_scr);
    button(sr, "Chime", on_sound, "chime");
    button(sr, "Doorbell", on_sound, "doorbell");
    button(sr, "Alarm", on_sound, "alarm");
    button(sr, "Timer", on_sound, "timer");
    button(sr, "Speech", on_say, NULL);

    heading(s_scr, "Radio");
    s_now = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_now, UI.body, 0);
    lv_obj_set_style_text_color(s_now, lv_color_hex(C_ACCENT), 0);
    s_stations = row(s_scr);
    for (int i = 0; i < hub_radio_count(); i++) {
        lv_obj_t *b = button(s_stations, hub_radio_name(i), on_station, (void *)(intptr_t)i);
        lv_obj_set_user_data(b, (void *)(intptr_t)i);
    }
    if (hub_radio_count()) {
        lv_obj_t *b = button(s_stations, LV_SYMBOL_STOP " Stop", on_station, (void *)(intptr_t)-1);
        lv_obj_set_user_data(b, (void *)(intptr_t)-1);
    } else {
        lv_obj_t *l = heading(s_stations, "No stations yet: add some in the hub's radio option.");
        lv_obj_set_user_data(l, (void *)(intptr_t)-1);
    }
    s_timer = lv_timer_create(refresh, 500, NULL);
    refresh(NULL);
}

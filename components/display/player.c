// The video player's screen (docs/video.md): it opens over everything when a
// video starts (hub/video.c) and closes when it ends.
//
// The 9": each new frame from hub_video_frame() becomes the picture of an
// LVGL image, centred on black. A tap shows the controls (title, time,
// pause, stop and volume) for a few seconds. LVGL takes ~140 ms to draw a
// full-screen picture, so while nothing is over the picture (no controls,
// no "Loading...", no popup above the player) LVGL is held off and each
// frame goes straight to the panel (board_video_draw, a DMA copy); with
// something over it, LVGL draws it all, at ~7 frames a second.
//
// The small boards: the frames are drawn straight to the panel by video.c,
// so this clears the screen, then stops LVGL redrawing anything (which would
// paint over the picture) until the video ends. A tap stops it.
#include "player.h"
#include "board.h"
#include "hub.h"
#include "ui.h"
#include "esp_log.h"
#include <stdio.h>
#include <string.h>
#include "sdkconfig.h"

#define C_BAR    0x15171a
#define C_KEY    0x2a2f35
#define C_ACCENT 0xf5a623
#define C_MUTED  0xb0b0b0
#if CONFIG_IDF_TARGET_ESP32P4
#define BIG 1
#define TICK_MS 10                  // frames: up to 20 a second
#else
#define BIG 0
#define TICK_MS 50
#endif
#define CONTROLS_MS 4000

static lv_obj_t *s_scr, *s_img, *s_wait, *s_bar, *s_title, *s_time, *s_pause, *s_vol;
static lv_timer_t *s_timer;
static uint32_t s_shown_at;         // when the controls were last shown (lv_tick)
static int s_ready_ticks;           // the small boards: ticks since opening, until LVGL holds off
#if CONFIG_IDF_TARGET_ESP32P4
static bool s_direct;               // the 9": LVGL held off, frames drawn straight to the panel
static unsigned s_n_direct, s_n_lvgl;
#endif

static void close_player(void);

#if BIG
static lv_image_dsc_t s_dsc[2];
static int s_which;
static bool s_frame_ok;             // the last frame can be copied straight to the panel

static lv_obj_t *button(lv_obj_t *parent, const char *text, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_style_bg_color(b, lv_color_hex(C_KEY), 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_hor(b, PX(10), 0);
    lv_obj_set_style_pad_ver(b, PX(6), 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, UI.body, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    return b;
}

#endif

static void show_controls(bool on)
{
    if (!s_bar) return;
    if (on) {
        lv_obj_remove_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
        s_shown_at = lv_tick_get();
    } else {
        lv_obj_add_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
    }
}

static void on_tap(lv_event_t *e)
{
    if (!BIG) { hub_video_stop(); return; }         // the small boards: a tap stops it
    show_controls(lv_obj_has_flag(s_bar, LV_OBJ_FLAG_HIDDEN));
}

#if BIG
static void on_stop(lv_event_t *e) { hub_video_stop(); }

static void on_pause(lv_event_t *e)
{
    hub_video_t v;
    hub_video_status(&v);
    hub_video_pause(!v.paused);
    show_controls(true);
}

static void on_volume(lv_event_t *e)
{
    const int v = lv_slider_get_value(s_vol);
    hub_speaker_set_volume(v, lv_event_get_code(e) == LV_EVENT_RELEASED);
    show_controls(true);
}
#endif

static void tick(lv_timer_t *t)
{
    hub_video_t v;
    hub_video_status(&v);
    if (v.st == HUB_VIDEO_IDLE) { close_player(); return; }
    lv_display_trigger_activity(NULL);              // no dimming while it plays
#if BIG
    const uint16_t *px;
    int w, h, stride;
    if (hub_video_frame(&px, &w, &h, &stride)) {
        // Two descriptors, used in turn, so LVGL never sees one change under it.
        lv_image_dsc_t *d = &s_dsc[s_which ^= 1];
        memset(d, 0, sizeof(*d));
        d->header.magic = LV_IMAGE_HEADER_MAGIC;
        d->header.cf = LV_COLOR_FORMAT_RGB565;
        d->header.w = w;
        d->header.h = h;
        d->header.stride = stride;
        d->data_size = (uint32_t)stride * h;
        d->data = (const uint8_t *)px;
        lv_image_set_src(s_img, d);                 // kept current for when LVGL draws again
        lv_obj_center(s_img);
        lv_obj_remove_flag(s_img, LV_OBJ_FLAG_HIDDEN);
        if (s_direct) {
            board_video_draw((UI.w - w) / 2, (UI.h - h) / 2, w, h, px);
            s_n_direct++;
        } else {
            s_n_lvgl++;
        }
        s_frame_ok = stride == w * 2;               // a DMA copy needs rows with no padding
    }
    if (v.buffering || v.st == HUB_VIDEO_LOADING) lv_obj_remove_flag(s_wait, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_wait, LV_OBJ_FLAG_HIDDEN);
    if (!lv_obj_has_flag(s_bar, LV_OBJ_FLAG_HIDDEN)) {
        lv_label_set_text_fmt(s_time, "%u:%02u", (unsigned)(v.pos_s / 60), (unsigned)(v.pos_s % 60));
        lv_label_set_text(lv_obj_get_child(s_pause, 0), v.paused ? LV_SYMBOL_PLAY : LV_SYMBOL_PAUSE);
        if (!v.paused && lv_tick_elaps(s_shown_at) > CONTROLS_MS) show_controls(false);
    }
    if (v.paused) show_controls(true);
    // Straight to the panel only while the picture is all there is to see.
    lv_obj_t *top = lv_layer_top();
    const bool clear = s_frame_ok && !lv_obj_has_flag(s_img, LV_OBJ_FLAG_HIDDEN)
        && lv_obj_has_flag(s_bar, LV_OBJ_FLAG_HIDDEN) && lv_obj_has_flag(s_wait, LV_OBJ_FLAG_HIDDEN)
        && lv_obj_get_index(s_scr) == (int32_t)lv_obj_get_child_count(top) - 1;
    if (clear && !s_direct) {
        lv_refr_now(NULL);                          // the screen as it is now (the controls gone), then hold off
        lv_display_enable_invalidation(NULL, false);
        s_direct = true;
    } else if (!clear && s_direct) {
        lv_display_enable_invalidation(NULL, true);
        lv_obj_invalidate(lv_screen_active());
        lv_obj_invalidate(top);
        s_direct = false;
    }
#else
    // Once the black screen has been drawn, stop LVGL drawing over the video.
    if (s_ready_ticks >= 0 && ++s_ready_ticks >= 2) {
        lv_display_enable_invalidation(NULL, false);
        hub_video_ui_ready(true);
        s_ready_ticks = -1;
    }
#endif
}

static void close_player(void)
{
    if (!s_scr) return;
    hub_video_ui_ready(false);
#if BIG
    ESP_LOGI("player", "frames drawn: %u straight to the panel, %u by LVGL", s_n_direct, s_n_lvgl);
    s_direct = s_frame_ok = false;
    s_n_direct = s_n_lvgl = 0;
#endif
    lv_display_enable_invalidation(NULL, true);
    lv_timer_delete(s_timer);
    s_timer = NULL;
    lv_obj_delete(s_scr);
    s_scr = s_img = s_wait = s_bar = s_title = s_time = s_pause = s_vol = NULL;
    hub_video_frame_release();
    // Everything under it, which the frames drawn straight to the panel covered.
    lv_obj_invalidate(lv_screen_active());
    lv_obj_invalidate(lv_layer_top());
}

static void open_player(const hub_video_t *v)
{
    s_scr = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_scr);
    lv_obj_set_size(s_scr, UI.w, UI.h);
    lv_obj_set_style_bg_color(s_scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(s_scr, lv_color_white(), 0);
    lv_obj_add_flag(s_scr, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_scr, on_tap, LV_EVENT_CLICKED, NULL);

    s_img = lv_image_create(s_scr);
    lv_obj_add_flag(s_img, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_img, LV_OBJ_FLAG_CLICKABLE);

    s_wait = lv_label_create(s_scr);
    lv_label_set_text_fmt(s_wait, "%s\n%s", v->name, BIG ? "Loading..." : "Loading... (tap to stop)");
    lv_obj_set_style_text_align(s_wait, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_wait, UI.mid, 0);
    lv_obj_set_style_text_color(s_wait, lv_color_hex(C_MUTED), 0);
    lv_obj_center(s_wait);

#if BIG
    s_bar = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_bar);
    lv_obj_set_size(s_bar, UI.w, LV_SIZE_CONTENT);
    lv_obj_align(s_bar, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(C_BAR), 0);
    lv_obj_set_style_bg_opa(s_bar, LV_OPA_80, 0);
    lv_obj_set_style_pad_all(s_bar, PX(6), 0);
    lv_obj_set_style_pad_column(s_bar, PX(8), 0);
    lv_obj_set_flex_flow(s_bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(s_bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_bar, LV_OBJ_FLAG_CLICKABLE);  // taps on the bar are not taps on the picture
    button(s_bar, LV_SYMBOL_STOP, on_stop);
    s_pause = button(s_bar, LV_SYMBOL_PAUSE, on_pause);
    s_title = lv_label_create(s_bar);
    lv_label_set_text(s_title, v->name);
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_DOT);
    lv_obj_set_flex_grow(s_title, 1);
    lv_obj_set_style_text_font(s_title, UI.body, 0);
    s_time = lv_label_create(s_bar);
    lv_label_set_text(s_time, "0:00");
    lv_obj_set_style_text_font(s_time, UI.body, 0);
    lv_obj_set_style_text_color(s_time, lv_color_hex(C_MUTED), 0);
    lv_obj_t *ic = lv_label_create(s_bar);
    lv_label_set_text(ic, LV_SYMBOL_VOLUME_MID);
    lv_obj_set_style_text_font(ic, UI.body, 0);
    s_vol = lv_slider_create(s_bar);
    lv_slider_set_range(s_vol, 0, 100);
    lv_slider_set_value(s_vol, hub_speaker_volume(), LV_ANIM_OFF);
    lv_obj_set_size(s_vol, PX(80), PX(8));
    lv_obj_set_style_margin_hor(s_vol, PX(8), 0);
    lv_obj_set_style_bg_color(s_vol, lv_color_hex(C_ACCENT), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_vol, lv_color_hex(C_ACCENT), LV_PART_KNOB);
    lv_obj_add_event_cb(s_vol, on_volume, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(s_vol, on_volume, LV_EVENT_RELEASED, NULL);
    show_controls(true);
#endif
    s_ready_ticks = 0;
    s_timer = lv_timer_create(tick, TICK_MS, NULL);
}

void player_tick(void)
{
    if (s_scr) return;
    hub_video_t v;
    hub_video_status(&v);
    if (v.st != HUB_VIDEO_IDLE) open_player(&v);
}

bool player_open(void) { return s_scr != NULL; }

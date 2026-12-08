// The clock tile: timers, alarms and a stopwatch, all kept on the display,
// so they work with the hub or the network down.
//
// Timers count on the monotonic clock. Several can run at once; "Sleep"
// stops the radio quietly when it runs out, "Focus" alternates 25 minutes of
// work with 5 of break until cancelled. Alarms use the wall clock (SNTP, in
// the time zone the hub sends), repeat on chosen days or ring once, and are
// kept in NVS. An alarm can ring a built-in sound or start a radio station,
// gently (the volume rises over a minute).
//
// Ringing shows a card over everything with Stop and Snooze (+1 min for a
// timer), and repeats its sound until stopped, for at most RING_MAX_S.
#include "clock.h"
#include "hub.h"
#include "display.h"
#include "netcfg.h"
#include "ui.h"
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "esp_timer.h"
#include "nvs.h"

#define C_BG     0x15171a
#define C_KEY    0x2a2f35
#define C_ON     0x5a4313
#define C_ACCENT 0xf5a623
#define C_MUTED  0xb0b0b0
#define C_RING   0x7a2a22

#define MAX_TIMERS  4
#define MAX_ALARMS  4
#define MAX_LAPS    8
#define SNOOZE_S    (9 * 60)
#define RING_MAX_S  (10 * 60)
#define REPEAT_S    4           // the sound again every few seconds while ringing
#define RAMP_S      60          // a gentle alarm's volume rises this long

typedef enum { T_PLAIN, T_SLEEP, T_FOCUS, T_BREAK } timer_kind_t;

typedef struct {
    bool     used, paused;
    int64_t  end_us;            // when it rings (monotonic), while running
    int64_t  left_us;           // what was left, while paused
    timer_kind_t kind;
    char     name[24];
} ctimer_t;

// Sounds: <0 a built-in one, >=0 a radio station (index into the hub's list).
enum { S_ALARM = -1, S_CHIME = -2, S_DOORBELL = -3, S_TIMER = -4 };

typedef struct {
    uint8_t h, m;
    uint8_t days;               // bit 0 = Monday ... bit 6 = Sunday; 0 = once
    uint8_t on;
    int8_t  sound;
    uint8_t gentle;
} alarm_t;

static ctimer_t s_timers[MAX_TIMERS];
static alarm_t  s_alarms[MAX_ALARMS];
static int s_nalarms;
static int64_t  s_snooze_us;                // a snoozed alarm rings again then (0: none)
static int8_t   s_snooze_sound;
static uint8_t  s_snooze_gentle;
static int      s_last_min = -1;            // the minute alarms were last checked

// Stopwatch.
static bool    s_sw_run;
static int64_t s_sw_start_us, s_sw_acc_us;
static int64_t s_laps[MAX_LAPS];
static int     s_nlaps;

// Ringing.
static struct {
    bool    on;
    bool    alarm;              // else a timer
    int     timer;              // which, for +1 min
    int8_t  sound;
    bool    gentle;
    int64_t since_us, next_us;
    int     saved_vol;          // a gentle radio alarm's own volume, put back after
    char    title[32], sub[32];
} R;

static lv_obj_t *s_scr, *s_tv, *s_ring;
static lv_obj_t *s_timer_list, *s_alarm_list, *s_sw_lbl, *s_lap_lbl, *s_sw_btn;
static lv_obj_t *s_ed;                      // the alarm being edited, or NULL
static int s_ed_idx;
static lv_obj_t *s_ed_h, *s_ed_m, *s_ed_snd, *s_ed_gentle, *s_ed_days[7];

static int64_t now_us(void) { return esp_timer_get_time(); }

static void fmt_secs(int64_t s, char *b, size_t n)
{
    if (s < 0) s = 0;
    if (s >= 3600) snprintf(b, n, "%d:%02d:%02d", (int)(s / 3600), (int)(s / 60 % 60), (int)(s % 60));
    else snprintf(b, n, "%d:%02d", (int)(s / 60), (int)(s % 60));
}

static const char *sound_name(int8_t s)
{
    switch (s) {
    case S_ALARM:    return "alarm";
    case S_CHIME:    return "chime";
    case S_DOORBELL: return "doorbell";
    case S_TIMER:    return "timer";
    default:         return NULL;           // a radio station
    }
}

static void days_text(uint8_t d, char *b, size_t n)
{
    static const char *D[] = { "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun" };
    if (d == 0) { snprintf(b, n, "Once"); return; }
    if (d == 0x7f) { snprintf(b, n, "Every day"); return; }
    if (d == 0x1f) { snprintf(b, n, "Weekdays"); return; }
    if (d == 0x60) { snprintf(b, n, "Weekends"); return; }
    b[0] = 0;
    for (int i = 0; i < 7; i++)
        if (d & (1 << i)) { strncat(b, b[0] ? " " : "", n - strlen(b) - 1); strncat(b, D[i], n - strlen(b) - 1); }
}

// ---------------------------------------------------------------- storage

static void save_alarms(void)
{
    nvs_handle_t h;
    if (nvs_open("clock", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, "alarms", s_alarms, sizeof(alarm_t) * s_nalarms);
    nvs_commit(h);
    nvs_close(h);
}

static void load_alarms(void)
{
    nvs_handle_t h;
    s_nalarms = 0;
    if (nvs_open("clock", NVS_READONLY, &h) != ESP_OK) return;
    size_t n = sizeof(s_alarms);
    if (nvs_get_blob(h, "alarms", s_alarms, &n) == ESP_OK) s_nalarms = (int)(n / sizeof(alarm_t));
    nvs_close(h);
}

// ---------------------------------------------------------------- ringing

static void ring_sound(void)
{
    const char *snd = sound_name(R.sound);
    if (snd) hub_speaker_sound(snd, R.gentle ? 30 : 100);
}

static void ring_stop(bool snooze)
{
    if (!R.on) return;
    if (R.sound >= 0) {
        hub_radio_stop();
        if (R.saved_vol >= 0) hub_speaker_set_volume(R.saved_vol, false);
    }
    if (snooze && R.alarm) {
        s_snooze_us = now_us() + (int64_t)SNOOZE_S * 1000000;
        s_snooze_sound = R.sound;
        s_snooze_gentle = 0;                // after a snooze, no more being gentle
    }
    R.on = false;
    if (s_ring) { lv_obj_delete(s_ring); s_ring = NULL; }
}

static void on_ring_stop(lv_event_t *e) { ring_stop(false); }

static void on_ring_more(lv_event_t *e)
{
    const bool alarm = R.alarm;
    const int t = R.timer;
    ring_stop(alarm);                       // an alarm snoozes
    if (!alarm) clock_add_timer(60, s_timers[t].name[0] ? s_timers[t].name : "Timer");
}

static lv_obj_t *btn(lv_obj_t *parent, const char *text, lv_event_cb_t cb, void *arg)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_style_bg_color(b, lv_color_hex(C_KEY), 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_hor(b, PX(10), 0);
    lv_obj_set_style_pad_ver(b, PX(7), 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, UI.body, 0);
    lv_obj_center(l);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, arg);
    return b;
}

static void ring(bool alarm, int timer, int8_t sound, bool gentle, const char *title, const char *sub)
{
    ring_stop(false);
    display_wake();
    R.on = true;
    R.alarm = alarm;
    R.timer = timer;
    R.sound = sound;
    R.gentle = gentle;
    R.since_us = now_us();
    R.next_us = 0;
    R.saved_vol = -1;
    snprintf(R.title, sizeof(R.title), "%s", title);
    snprintf(R.sub, sizeof(R.sub), "%s", sub ? sub : "");
    if (sound >= 0) {                       // a radio alarm
        R.saved_vol = hub_speaker_volume();
        if (gentle) hub_speaker_set_volume(R.saved_vol / 10, false);
        if (!hub_radio_play(sound)) {        // no station after all: the alarm sound
            hub_speaker_set_volume(R.saved_vol, false);
            R.sound = S_ALARM;
            R.saved_vol = -1;
        }
    }

    s_ring = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_ring);
    lv_obj_set_size(s_ring, UI.w, UI.h);
    lv_obj_set_style_bg_color(s_ring, lv_color_hex(0x0a0a0a), 0);
    lv_obj_set_style_bg_opa(s_ring, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(s_ring, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_ring, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_ring, PX(10), 0);
    lv_obj_add_flag(s_ring, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *ic = lv_label_create(s_ring);
    lv_label_set_text(ic, LV_SYMBOL_BELL);
    lv_obj_set_style_text_font(ic, UI.big, 0);
    lv_obj_set_style_text_color(ic, lv_color_hex(C_ACCENT), 0);
    lv_obj_t *t = lv_label_create(s_ring);
    lv_label_set_text(t, R.title);
    lv_obj_set_style_text_font(t, UI.h >= 400 ? UI.huge : UI.big, 0);
    lv_obj_set_style_text_color(t, lv_color_white(), 0);
    if (R.sub[0]) {
        lv_obj_t *s = lv_label_create(s_ring);
        lv_label_set_text(s, R.sub);
        lv_obj_set_style_text_font(s, UI.mid, 0);
        lv_obj_set_style_text_color(s, lv_color_hex(C_MUTED), 0);
    }
    lv_obj_t *row = lv_obj_create(s_ring);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, PX(16), 0);
    lv_obj_set_style_pad_top(row, PX(12), 0);
    lv_obj_t *stop = btn(row, "Stop", on_ring_stop, NULL);
    lv_obj_set_style_bg_color(stop, lv_color_hex(C_RING), 0);
    lv_obj_set_style_pad_hor(stop, PX(30), 0);
    lv_obj_set_style_pad_ver(stop, PX(14), 0);
    lv_obj_set_style_text_font(lv_obj_get_child(stop, 0), UI.mid, 0);
    lv_obj_t *more = btn(row, alarm ? "Snooze 9 min" : "+1 min", on_ring_more, NULL);
    lv_obj_set_style_pad_hor(more, PX(30), 0);
    lv_obj_set_style_pad_ver(more, PX(14), 0);
    lv_obj_set_style_text_font(lv_obj_get_child(more, 0), UI.mid, 0);
}

static void ring_tick(void)
{
    if (!R.on) return;
    display_wake();                         // bright for as long as it rings
    const int64_t t = now_us();
    const int64_t secs = (t - R.since_us) / 1000000;
    if (secs > RING_MAX_S) { ring_stop(R.alarm); return; }      // nobody there: an alarm snoozes
    if (R.sound >= 0) {
        if (R.gentle && R.saved_vol >= 0) {
            const int v = R.saved_vol / 10 + (int)((R.saved_vol - R.saved_vol / 10) * (secs > RAMP_S ? RAMP_S : secs) / RAMP_S);
            hub_speaker_set_volume(v, false);
        }
        return;
    }
    if (t >= R.next_us) {
        ring_sound();
        R.next_us = t + (int64_t)REPEAT_S * 1000000;
        if (R.gentle && secs >= RAMP_S / 2) R.gentle = false;     // gentle only at first
    }
}

// ---------------------------------------------------------------- timers

bool clock_add_timer(int secs, const char *name)
{
    if (secs <= 0) return false;
    timer_kind_t kind = T_PLAIN;
    if (name && !strcmp(name, "Sleep")) kind = T_SLEEP;
    else if (name && !strcmp(name, "Focus")) kind = T_FOCUS;
    else if (name && !strcmp(name, "Break")) kind = T_BREAK;
    for (int i = 0; i < MAX_TIMERS; i++) {
        ctimer_t *T = &s_timers[i];
        if (T->used) continue;
        memset(T, 0, sizeof(*T));
        T->used = true;
        T->kind = kind;
        T->end_us = now_us() + (int64_t)secs * 1000000;
        snprintf(T->name, sizeof(T->name), "%s", name && name[0] ? name : "Timer");
        return true;
    }
    return false;
}

static void timer_done(int i)
{
    ctimer_t *T = &s_timers[i];
    T->used = false;
    switch (T->kind) {
    case T_SLEEP:
        hub_radio_stop();                   // quietly: that is the point
        break;
    case T_FOCUS:
        clock_add_timer(5 * 60, "Break");
        ring(false, i, S_CHIME, false, "Break time", "5 minutes");
        break;
    case T_BREAK:
        clock_add_timer(25 * 60, "Focus");
        ring(false, i, S_CHIME, false, "Back to work", "25 minutes");
        break;
    default:
        ring(false, i, S_TIMER, false, "Time's up", T->name);
        break;
    }
}

static void timers_tick(void)
{
    const int64_t t = now_us();
    for (int i = 0; i < MAX_TIMERS; i++)
        if (s_timers[i].used && !s_timers[i].paused && t >= s_timers[i].end_us) timer_done(i);
}

// ---------------------------------------------------------------- alarms

static void alarms_tick(void)
{
    if (s_snooze_us && now_us() >= s_snooze_us) {
        s_snooze_us = 0;
        ring(true, -1, s_snooze_sound, false, "Alarm", "Snoozed");
    }
    if (!netcfg_time_valid()) return;
    const time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    const int min = tm.tm_hour * 60 + tm.tm_min;
    if (min == s_last_min) return;
    s_last_min = min;
    const int dow = (tm.tm_wday + 6) % 7;   // 0 = Monday
    for (int i = 0; i < s_nalarms; i++) {
        alarm_t *A = &s_alarms[i];
        if (!A->on || A->h != tm.tm_hour || A->m != tm.tm_min) continue;
        if (A->days && !(A->days & (1 << dow))) continue;
        char title[16];
        snprintf(title, sizeof(title), "%02d:%02d", A->h, A->m);
        ring(true, -1, A->sound, A->gentle, title, "Alarm");
        if (!A->days) { A->on = 0; save_alarms(); }      // a one-off is done
    }
}

static int next_alarm(char *b, size_t n)
{
    if (!netcfg_time_valid()) return -1;
    const time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    const int now = ((tm.tm_wday + 6) % 7) * 1440 + tm.tm_hour * 60 + tm.tm_min;
    int best = -1, best_d = 1 << 30;
    for (int i = 0; i < s_nalarms; i++) {
        const alarm_t *A = &s_alarms[i];
        if (!A->on) continue;
        for (int d = 0; d < 8; d++) {
            const int day = ((tm.tm_wday + 6) % 7 + d) % 7;
            if (A->days && !(A->days & (1 << day))) continue;
            int when = (((tm.tm_wday + 6) % 7 + d) * 1440 + A->h * 60 + A->m);
            int diff = when - now;
            if (diff <= 0) continue;
            if (diff < best_d) { best_d = diff; best = i; }
            break;
        }
    }
    if (best >= 0) snprintf(b, n, "Alarm %02d:%02d", s_alarms[best].h, s_alarms[best].m);
    return best;
}

// ---------------------------------------------------------------- status (the tile)

void clock_status(char *b, size_t n)
{
    if (R.on) { snprintf(b, n, "%s", R.title); return; }
    int64_t soonest = -1;
    const char *name = NULL;
    for (int i = 0; i < MAX_TIMERS; i++) {
        const ctimer_t *T = &s_timers[i];
        if (!T->used) continue;
        const int64_t left = T->paused ? T->left_us : T->end_us - now_us();
        if (soonest < 0 || left < soonest) { soonest = left; name = T->name; }
    }
    if (soonest >= 0) {
        char t[16];
        fmt_secs((soonest + 999999) / 1000000, t, sizeof(t));
        snprintf(b, n, "%s %s", name, t);
        return;
    }
    if (s_sw_run) { snprintf(b, n, "Stopwatch"); return; }
    if (next_alarm(b, n) >= 0) return;
    snprintf(b, n, "Open");
}

// ---------------------------------------------------------------- the panel: timers

static void timers_draw(void);

static void on_preset(lv_event_t *e)
{
    const int secs = (int)(intptr_t)lv_event_get_user_data(e);
    const char *name = secs == -1 ? "Sleep" : secs == -2 ? "Focus" : "Timer";
    clock_add_timer(secs == -1 ? 30 * 60 : secs == -2 ? 25 * 60 : secs, name);
    timers_draw();
}

static void on_timer_act(lv_event_t *e)
{
    const int v = (int)(intptr_t)lv_event_get_user_data(e);
    const int i = v & 0xff, act = v >> 8;
    ctimer_t *T = &s_timers[i];
    if (!T->used) return;
    if (act == 0) {                         // pause / resume
        if (T->paused) { T->end_us = now_us() + T->left_us; T->paused = false; }
        else { T->left_us = T->end_us - now_us(); T->paused = true; }
    } else if (act == 1) {                  // +1 minute
        if (T->paused) T->left_us += 60000000; else T->end_us += 60000000;
    } else {
        T->used = false;
    }
    timers_draw();
}

static void timers_draw(void)
{
    if (!s_timer_list) return;
    lv_obj_clean(s_timer_list);
    bool any = false;
    for (int i = 0; i < MAX_TIMERS; i++) {
        const ctimer_t *T = &s_timers[i];
        if (!T->used) continue;
        any = true;
        lv_obj_t *row = lv_obj_create(s_timer_list);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(row, PX(6), 0);
        lv_obj_t *n = lv_label_create(row);
        lv_label_set_text(n, T->name);
        lv_obj_set_style_text_font(n, UI.body, 0);
        lv_obj_set_width(n, PX(70));
        lv_obj_t *left = lv_label_create(row);         // filled by the tick
        lv_obj_set_style_text_font(left, UI.big, 0);
        lv_obj_set_style_text_color(left, lv_color_hex(T->paused ? C_MUTED : C_ACCENT), 0);
        lv_obj_set_flex_grow(left, 1);
        lv_obj_set_user_data(row, (void *)(intptr_t)i);
        btn(row, T->paused ? LV_SYMBOL_PLAY : LV_SYMBOL_PAUSE, on_timer_act, (void *)(intptr_t)(i | 0 << 8));
        btn(row, "+1m", on_timer_act, (void *)(intptr_t)(i | 1 << 8));
        btn(row, LV_SYMBOL_CLOSE, on_timer_act, (void *)(intptr_t)(i | 2 << 8));
    }
    if (!any) {
        lv_obj_t *l = lv_label_create(s_timer_list);
        lv_label_set_text(l, "No timers running. Start one above.");
        lv_obj_set_style_text_color(l, lv_color_hex(C_MUTED), 0);
        lv_obj_set_style_text_font(l, UI.body, 0);
    }
}

static void timers_refresh(void)
{
    if (!s_timer_list) return;
    const uint32_t n = lv_obj_get_child_count(s_timer_list);
    int shown = 0;
    for (uint32_t r = 0; r < n; r++) {
        lv_obj_t *row = lv_obj_get_child(s_timer_list, r);
        if (lv_obj_get_child_count(row) < 2) continue;
        const int i = (int)(intptr_t)lv_obj_get_user_data(row);
        const ctimer_t *T = &s_timers[i];
        if (!T->used) { timers_draw(); return; }        // one finished: redraw
        shown++;
        char b[16];
        fmt_secs(((T->paused ? T->left_us : T->end_us - now_us()) + 999999) / 1000000, b, sizeof(b));
        lv_label_set_text(lv_obj_get_child(row, 1), b);
    }
    int used = 0;
    for (int i = 0; i < MAX_TIMERS; i++) used += s_timers[i].used;
    if (used != shown) timers_draw();                   // one was added from elsewhere
}

static void build_timers(lv_obj_t *tab)
{
    lv_obj_set_flex_flow(tab, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(tab, PX(6), 0);
    lv_obj_t *p = lv_obj_create(tab);
    lv_obj_remove_style_all(p);
    lv_obj_set_size(p, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(p, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_gap(p, PX(6), 0);
    static const struct { const char *t; int s; } P[] = {
        { "1 min", 60 }, { "3 min", 180 }, { "5 min", 300 }, { "10 min", 600 }, { "15 min", 900 },
        { "30 min", 1800 }, { "1 hour", 3600 }, { "Sleep 30", -1 }, { "Focus 25/5", -2 },
    };
    for (size_t i = 0; i < sizeof(P) / sizeof(P[0]); i++) btn(p, P[i].t, on_preset, (void *)(intptr_t)P[i].s);
    s_timer_list = lv_obj_create(tab);
    lv_obj_remove_style_all(s_timer_list);
    lv_obj_set_size(s_timer_list, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(s_timer_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_timer_list, PX(4), 0);
    timers_draw();
}

// ---------------------------------------------------------------- the panel: alarms

static void alarms_draw(void);

static void ed_close(void)
{
    if (s_ed) { lv_obj_delete(s_ed); s_ed = NULL; }
    alarms_draw();
}

static void on_ed_save(lv_event_t *e)
{
    alarm_t A = { 0 };
    A.h = (uint8_t)lv_roller_get_selected(s_ed_h);
    A.m = (uint8_t)lv_roller_get_selected(s_ed_m) * 5;
    for (int d = 0; d < 7; d++) if (lv_obj_has_state(s_ed_days[d], LV_STATE_CHECKED)) A.days |= 1 << d;
    const int sel = (int)lv_dropdown_get_selected(s_ed_snd);
    A.sound = sel < 4 ? (int8_t)(-1 - sel) : (int8_t)(sel - 4);
    A.gentle = lv_obj_has_state(s_ed_gentle, LV_STATE_CHECKED);
    A.on = 1;
    if (s_ed_idx >= s_nalarms) s_ed_idx = s_nalarms++;
    s_alarms[s_ed_idx] = A;
    save_alarms();
    ed_close();
}

static void on_ed_delete(lv_event_t *e)
{
    if (s_ed_idx < s_nalarms) {
        memmove(&s_alarms[s_ed_idx], &s_alarms[s_ed_idx + 1], sizeof(alarm_t) * (s_nalarms - s_ed_idx - 1));
        s_nalarms--;
        save_alarms();
    }
    ed_close();
}

static void on_ed_cancel(lv_event_t *e) { ed_close(); }

static void on_ed_day(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_target(e);
    lv_obj_set_style_bg_color(b, lv_color_hex(lv_obj_has_state(b, LV_STATE_CHECKED) ? C_ON : C_KEY), 0);
}

static void edit_alarm(int idx)
{
    s_ed_idx = idx;
    const alarm_t A = idx < s_nalarms ? s_alarms[idx] : (alarm_t){ .h = 7, .m = 0, .days = 0x1f, .sound = S_ALARM };
    s_ed = lv_obj_create(lv_obj_get_parent(s_alarm_list));
    lv_obj_add_flag(s_ed, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_size(s_ed, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_ed, lv_color_hex(C_BG), 0);
    lv_obj_set_style_border_width(s_ed, 0, 0);
    lv_obj_set_style_pad_all(s_ed, 0, 0);
    lv_obj_set_flex_flow(s_ed, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_gap(s_ed, PX(8), 0);

    static char hours[24 * 3], mins[12 * 3];
    if (!hours[0]) {
        for (int i = 0; i < 24; i++) { char b[4]; snprintf(b, sizeof(b), i ? "\n%02d" : "%02d", i); strcat(hours, b); }
        for (int i = 0; i < 12; i++) { char b[4]; snprintf(b, sizeof(b), i ? "\n%02d" : "%02d", i * 5); strcat(mins, b); }
    }
    s_ed_h = lv_roller_create(s_ed);
    lv_roller_set_options(s_ed_h, hours, LV_ROLLER_MODE_INFINITE);
    lv_roller_set_selected(s_ed_h, A.h, LV_ANIM_OFF);
    lv_roller_set_visible_row_count(s_ed_h, 3);
    lv_obj_set_style_text_font(s_ed_h, UI.mid, 0);
    s_ed_m = lv_roller_create(s_ed);
    lv_roller_set_options(s_ed_m, mins, LV_ROLLER_MODE_INFINITE);
    lv_roller_set_selected(s_ed_m, A.m / 5, LV_ANIM_OFF);
    lv_roller_set_visible_row_count(s_ed_m, 3);
    lv_obj_set_style_text_font(s_ed_m, UI.mid, 0);

    lv_obj_t *right = lv_obj_create(s_ed);
    lv_obj_remove_style_all(right);
    lv_obj_set_flex_grow(right, 1);
    lv_obj_set_height(right, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(right, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_gap(right, PX(6), 0);
    static const char *D[] = { "M", "T", "W", "T", "F", "S", "S" };
    for (int d = 0; d < 7; d++) {
        lv_obj_t *b = btn(right, D[d], on_ed_day, NULL);
        lv_obj_add_flag(b, LV_OBJ_FLAG_CHECKABLE);
        lv_obj_add_event_cb(b, on_ed_day, LV_EVENT_VALUE_CHANGED, NULL);
        if (A.days & (1 << d)) lv_obj_add_state(b, LV_STATE_CHECKED);
        lv_obj_set_style_bg_color(b, lv_color_hex(A.days & (1 << d) ? C_ON : C_KEY), 0);
        s_ed_days[d] = b;
    }
    s_ed_snd = lv_dropdown_create(right);
    char opts[400] = "Alarm\nChime\nDoorbell\nBeeps";
    for (int i = 0; i < hub_radio_count(); i++) {
        strncat(opts, "\nRadio: ", sizeof(opts) - strlen(opts) - 1);
        strncat(opts, hub_radio_name(i), sizeof(opts) - strlen(opts) - 1);
    }
    lv_dropdown_set_options(s_ed_snd, opts);
    lv_dropdown_set_selected(s_ed_snd, A.sound < 0 ? (uint32_t)(-1 - A.sound) : (uint32_t)(4 + A.sound));
    lv_obj_set_width(s_ed_snd, PX(150));
    s_ed_gentle = lv_checkbox_create(right);
    lv_checkbox_set_text(s_ed_gentle, "Gentle");
    if (A.gentle) lv_obj_add_state(s_ed_gentle, LV_STATE_CHECKED);
    lv_obj_t *br = lv_obj_create(right);
    lv_obj_remove_style_all(br);
    lv_obj_set_size(br, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(br, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(br, PX(8), 0);
    lv_obj_t *save = btn(br, "Save", on_ed_save, NULL);
    lv_obj_set_style_bg_color(save, lv_color_hex(C_ON), 0);
    btn(br, "Cancel", on_ed_cancel, NULL);
    if (idx < s_nalarms) btn(br, "Delete", on_ed_delete, NULL);
}

static void on_alarm_edit(lv_event_t *e) { edit_alarm((int)(intptr_t)lv_event_get_user_data(e)); }

static void on_alarm_switch(lv_event_t *e)
{
    const int i = (int)(intptr_t)lv_event_get_user_data(e);
    s_alarms[i].on = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
    save_alarms();
}

static void alarms_draw(void)
{
    if (!s_alarm_list) return;
    lv_obj_clean(s_alarm_list);
    for (int i = 0; i < s_nalarms; i++) {
        const alarm_t *A = &s_alarms[i];
        lv_obj_t *row = lv_obj_create(s_alarm_list);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(row, PX(10), 0);
        lv_obj_t *sw = lv_switch_create(row);
        if (A->on) lv_obj_add_state(sw, LV_STATE_CHECKED);
        lv_obj_set_style_bg_color(sw, lv_color_hex(C_ACCENT), LV_PART_INDICATOR | LV_STATE_CHECKED);
        lv_obj_add_event_cb(sw, on_alarm_switch, LV_EVENT_VALUE_CHANGED, (void *)(intptr_t)i);
        lv_obj_t *t = lv_label_create(row);
        lv_label_set_text_fmt(t, "%02d:%02d", A->h, A->m);
        lv_obj_set_style_text_font(t, UI.big, 0);
        char d[40], snd[40];
        days_text(A->days, d, sizeof(d));
        snprintf(snd, sizeof(snd), "%s", A->sound >= 0 ? hub_radio_name(A->sound) : sound_name(A->sound));
        lv_obj_t *info = lv_label_create(row);
        lv_label_set_text_fmt(info, "%s\n%s%s", d, snd, A->gentle ? ", gentle" : "");
        lv_obj_set_style_text_font(info, UI.small, 0);
        lv_obj_set_style_text_color(info, lv_color_hex(C_MUTED), 0);
        lv_obj_set_flex_grow(info, 1);
        btn(row, "Edit", on_alarm_edit, (void *)(intptr_t)i);
    }
    if (s_nalarms < MAX_ALARMS) btn(s_alarm_list, LV_SYMBOL_PLUS " Add an alarm", on_alarm_edit, (void *)(intptr_t)s_nalarms);
    if (!netcfg_time_valid()) {
        lv_obj_t *l = lv_label_create(s_alarm_list);
        lv_label_set_text(l, "The clock is not set yet (it needs the network).");
        lv_obj_set_style_text_color(l, lv_color_hex(C_MUTED), 0);
    }
}

static void build_alarms(lv_obj_t *tab)
{
    s_alarm_list = lv_obj_create(tab);
    lv_obj_remove_style_all(s_alarm_list);
    lv_obj_set_size(s_alarm_list, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(s_alarm_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_alarm_list, PX(8), 0);
    alarms_draw();
}

// ---------------------------------------------------------------- the panel: stopwatch

static int64_t sw_elapsed(void) { return s_sw_acc_us + (s_sw_run ? now_us() - s_sw_start_us : 0); }

static void sw_text(int64_t us, char *b, size_t n)
{
    const int64_t cs = us / 10000;
    if (cs >= 360000) snprintf(b, n, "%d:%02d:%02d", (int)(cs / 360000), (int)(cs / 6000 % 60), (int)(cs / 100 % 60));
    else snprintf(b, n, "%02d:%02d.%02d", (int)(cs / 6000), (int)(cs / 100 % 60), (int)(cs % 100));
}

static void sw_laps_draw(void)
{
    char all[MAX_LAPS * 40] = "";
    for (int i = s_nlaps - 1; i >= 0; i--) {
        char b[40], t[16];
        sw_text(s_laps[i] - (i ? s_laps[i - 1] : 0), t, sizeof(t));
        snprintf(b, sizeof(b), "Lap %d   %s\n", i + 1, t);
        strncat(all, b, sizeof(all) - strlen(all) - 1);
    }
    lv_label_set_text(s_lap_lbl, all);
}

static void on_sw(lv_event_t *e)
{
    const int act = (int)(intptr_t)lv_event_get_user_data(e);
    if (act == 0) {                         // start / stop
        if (s_sw_run) { s_sw_acc_us += now_us() - s_sw_start_us; s_sw_run = false; }
        else { s_sw_start_us = now_us(); s_sw_run = true; }
        lv_label_set_text(lv_obj_get_child(s_sw_btn, 0), s_sw_run ? "Stop" : "Start");
    } else if (act == 1) {                  // lap, or reset when stopped
        if (s_sw_run) { if (s_nlaps < MAX_LAPS) s_laps[s_nlaps++] = sw_elapsed(); }
        else { s_sw_acc_us = 0; s_nlaps = 0; }
        sw_laps_draw();
    }
}

static void build_stopwatch(lv_obj_t *tab)
{
    lv_obj_set_flex_flow(tab, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(tab, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    s_sw_lbl = lv_label_create(tab);
    lv_obj_set_style_text_font(s_sw_lbl, UI.h >= 400 ? UI.huge : UI.big, 0);
    lv_obj_t *row = lv_obj_create(tab);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, PX(12), 0);
    s_sw_btn = btn(row, s_sw_run ? "Stop" : "Start", on_sw, (void *)0);
    lv_obj_set_style_bg_color(s_sw_btn, lv_color_hex(C_ON), 0);
    btn(row, "Lap / Reset", on_sw, (void *)1);
    s_lap_lbl = lv_label_create(tab);
    lv_obj_set_style_text_font(s_lap_lbl, UI.body, 0);
    lv_obj_set_style_text_color(s_lap_lbl, lv_color_hex(C_MUTED), 0);
    sw_laps_draw();
}

// ---------------------------------------------------------------- open / close / tick

static void on_close(lv_event_t *e)
{
    if (s_ed) { lv_obj_delete(s_ed); s_ed = NULL; }
    lv_obj_delete(s_scr);
    s_scr = NULL;
    s_timer_list = s_alarm_list = s_sw_lbl = s_lap_lbl = s_sw_btn = NULL;
}

void clock_open(void)
{
    if (s_scr) return;
    s_scr = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_scr);
    lv_obj_set_size(s_scr, UI.w, UI.h);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(s_scr, lv_color_white(), 0);
    lv_obj_add_flag(s_scr, LV_OBJ_FLAG_CLICKABLE);
    if (R.on && s_ring) lv_obj_move_foreground(s_ring);

    s_tv = lv_tabview_create(s_scr);
    lv_obj_set_size(s_tv, UI.w, UI.h);
    lv_tabview_set_tab_bar_size(s_tv, PX(36));
    lv_obj_set_style_bg_color(s_tv, lv_color_hex(C_BG), 0);
    lv_obj_t *bar = lv_tabview_get_tab_bar(s_tv);
    lv_obj_set_style_bg_color(bar, lv_color_hex(C_KEY), 0);
    lv_obj_set_style_text_font(bar, UI.body, 0);
    build_timers(lv_tabview_add_tab(s_tv, "Timers"));
    build_alarms(lv_tabview_add_tab(s_tv, "Alarms"));
    build_stopwatch(lv_tabview_add_tab(s_tv, "Stopwatch"));
    const uint32_t ntab = lv_obj_get_child_count(lv_tabview_get_content(s_tv));
    for (uint32_t i = 0; i < ntab; i++) {
        lv_obj_t *t = lv_obj_get_child(lv_tabview_get_content(s_tv), i);
        lv_obj_set_style_pad_all(t, PX(8), 0);
        lv_obj_set_style_text_color(t, lv_color_white(), 0);
    }
    // Close, on the tab bar's right.
    lv_obj_t *x = btn(s_scr, LV_SYMBOL_CLOSE, on_close, NULL);
    lv_obj_add_flag(x, LV_OBJ_FLAG_FLOATING);
    lv_obj_align(x, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_set_height(x, PX(36));
}

static void tick(lv_timer_t *t)
{
    timers_tick();
    alarms_tick();
    ring_tick();
    if (!s_scr) return;
    timers_refresh();
    if (s_sw_lbl) {
        char b[16];
        sw_text(sw_elapsed(), b, sizeof(b));
        lv_label_set_text(s_sw_lbl, b);
    }
}

void clock_init(void)
{
    load_alarms();
    lv_timer_create(tick, 100, NULL);
}

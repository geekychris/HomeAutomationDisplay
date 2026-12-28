// The link to the hub: finds it (a saved address, the Kconfig default, or
// mDNS _hadisplay._tcp), holds a WebSocket to it, and keeps the layout and
// the live state of every tile it sends. Taps go back as actions.
//
// The UI reads the model under hub_lock(), from an LVGL timer: compare
// hub_layout_t.gen to notice a new layout, and each tile's seq to notice new
// state. Nothing here calls LVGL, so the two never wait on each other.
//
// Protocol: docs/protocol.md.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
#include "sdkconfig.h"

// Must match the hub (hub/had_hub/entities.py).
#define HUB_MAX_PAGES      7        // 6 of the display's own and its Recent page (protocol 11)
#if CONFIG_HAD_LARGE_SCREEN
#define HUB_MAX_TILES      48       // MAX_TILES_LARGE: the 9" and 7" show 18 a page
#else
#define HUB_MAX_TILES      24
#endif
#define HUB_ENTITY_LEN     64
#define HUB_NAME_LEN       48
#define HUB_PAGE_NAME_LEN  16
#define HUB_MAX_MODES      4
#define HUB_MAX_SCENES     6        // on the scene strip
#define HUB_SCENE_ID_LEN   12
#define HUB_MAX_EXTRA      6        // graph, gauge, weather and media tiles (the hub's MAX_RICH_TILES)
#define HUB_HIST_POINTS    96       // a graph's points (widgets.MAX_HIST_POINTS)
#define HUB_FORECAST_DAYS  5

// What a tile draws. The hub maps every Home Assistant domain onto one of
// these (hub/had_hub/entities.py): LIGHT is on/off with an optional 0-100
// level (lights, fans, covers), SWITCH is on/off (switches, locks, ...),
// BUTTON is tap-to-run (scenes, scripts, buttons). GRAPH and GAUGE draw a
// numeric sensor as a history line or a dial; WEATHER is now plus a forecast;
// MEDIA is a media player.
typedef enum { HUB_LIGHT, HUB_SWITCH, HUB_SENSOR, HUB_CLIMATE, HUB_BUTTON,
               HUB_GRAPH, HUB_GAUGE, HUB_WEATHER, HUB_MEDIA, HUB_CALENDAR, HUB_TODO } hub_kind_t;

// What the newer tiles carry beyond the state every tile has. Each such tile
// gets one of these (hub_layout_t.extra) at layout time.
typedef struct {
    char   d[4];                    // "Mon"
    char   c[16];                   // HA condition: "rainy", "partlycloudy", ...
    float  hi, lo;                  // NAN if not given
} hub_day_t;

typedef union {
    struct {                        // GRAPH: the hub's "hist" message
        uint16_t hours;
        uint8_t  n;                 // points received (0: none yet)
        float    lo, hi;
        float    v[HUB_HIST_POINTS];   // NAN where there is no data
    } graph;
    struct {                        // GAUGE: from the layout
        float lo, hi, wn, bd;       // wn/bd NAN when there are no bands
    } gauge;
    struct {                        // WEATHER: the hub's "fc" message
        uint8_t   nd;
        hub_day_t day[HUB_FORECAST_DAYS];
    } weather;
    struct {                        // MEDIA: from the state
        char ti[48], ar[32];
    } media;
} hub_extra_t;

// The tile's corner symbol, from the layout's "ic".
typedef enum { HUB_IC_POWER, HUB_IC_FAN, HUB_IC_COVER, HUB_IC_BELL, HUB_IC_LOCK, HUB_IC_PLAY, HUB_IC_CALC, HUB_IC_SPEAKER, HUB_IC_CLOCK, HUB_IC_MSG, HUB_IC_SIGN, HUB_IC_VIDEO } hub_icon_t;

// Tiles that open something on the display itself rather than act on an
// entity: drawn as a button.
typedef enum { HUB_TOOL_NONE, HUB_TOOL_CALC, HUB_TOOL_SPEAKER, HUB_TOOL_CLOCK, HUB_TOOL_MSGS, HUB_TOOL_SIGNS } hub_tool_t;

typedef struct {
    char       entity[HUB_ENTITY_LEN];
    char       name[HUB_NAME_LEN];
    hub_kind_t kind;
    hub_icon_t icon;
    uint8_t    page;
    bool       dimmable;            // light: has a level slider
    uint8_t    span;                // columns: 1, or 2 for a wide tile; 4: the whole page (calendar)
    uint8_t    days;                // calendar: days shown (1: today)
    int8_t     extra;               // index into hub_layout_t.extra, or -1
    uint8_t    tool;                // hub_tool_t: a button that opens a tool
    // Live state. seq goes up with every change.
    uint32_t   seq;
    bool       ok;                  // available
    bool       on;                  // light, switch; button: running
    uint8_t    bri;                 // light: level 0-100
    char       txt[16];             // the hub's status words ("Open 40%", "Locked"); "" to use the default
    char       val[12], unit[8];    // sensor
    uint8_t    lvl;                 // sensor: 0 none, 1 good, 2 warn, 3 bad
    float      cur, tgt, tmin, tmax, step;   // climate; cur/tgt NAN if unknown
    char       mode[10], act[10];   // climate: hvac mode, hvac action
    char       modes[HUB_MAX_MODES][10];
    uint8_t    nmodes;
    float      num;                 // graph, gauge: the reading as a number; NAN if none
    char       cond[16];            // weather: HA condition
    int8_t     hum;                 // weather: humidity %, -1 if none
    char       wind[12];            // weather: "14 km/h"
    int8_t     vol;                 // media: volume 0-100, -1 if none
} hub_tile_t;

// A scene on this display's strip. The hub keeps what is in it; the display
// only applies it, or asks the hub to save the room's current state into it.
typedef struct {
    char       id[HUB_SCENE_ID_LEN];
    char       name[HUB_PAGE_NAME_LEN];
    bool       locked;              // the hub will not let a display save over it
} hub_scene_t;

typedef struct {
    uint32_t   gen;                 // goes up with every layout received
    char       title[HUB_NAME_LEN];
    char       msg[112];            // shown when there are no tiles
    uint8_t    npages;
    char       page[HUB_MAX_PAGES][HUB_PAGE_NAME_LEN];
    bool       recent[HUB_MAX_PAGES];   // the Recent page ("rc"): tiles people use most here
    uint8_t    ntiles;
    hub_tile_t tiles[HUB_MAX_TILES];
    uint8_t    nextra;
    hub_extra_t extra[HUB_MAX_EXTRA];
    uint8_t    nscenes;
    hub_scene_t scenes[HUB_MAX_SCENES];
    int8_t     active;              // the scene that is on (index), or -1
    uint32_t   scene_seq;           // goes up when `active` changes
} hub_layout_t;

typedef enum {
    HUB_NO_WIFI,        // waiting for the network
    HUB_SEARCHING,      // asking mDNS for a hub
    HUB_CONNECTING,
    HUB_ONLINE,         // connected and has a layout
} hub_status_t;

esp_err_t hub_start(void);

// An alert from the hub: a banner for `seconds`. Its sound and speech play by
// themselves (alert.c) on boards with a speaker.
typedef struct {
    char title[32];
    char msg[128];
    int  seconds;
} hub_alert_t;
bool hub_take_alert(hub_alert_t *a);

// Messages from the hub (docs/messages.md): a list for the Messages tile,
// newest first, and popups. Severity 0 info, 1 notice, 2 warning, 3 critical.
#define HUB_MAX_MSGS 20
typedef struct {
    char     id[24];
    char     title[32];
    char     text[140];
    uint32_t ts;                    // when it was sent (Unix time)
    uint8_t  sv;
    bool     ack;                   // needs acknowledging
    bool     acked;                 // and has been (on any display)
} hub_msg_t;
typedef struct {
    hub_msg_t m;
    int  seconds;                   // how long it stays up; 0: until acknowledged or dismissed
    char snd[12];                   // its sound ("" none), played already; repeat it for critical
    int  vol;
} hub_popup_t;
// Copies the list (at most `max`); returns how many. hub_msgs_seq() goes up
// when it changes.
int  hub_msgs(hub_msg_t *out, int max);
uint32_t hub_msgs_seq(void);
bool hub_take_popup(hub_popup_t *p);                // a new popup, oldest first
bool hub_take_unpop(char *id, size_t n);            // a popup acknowledged elsewhere: close it
bool hub_msg_ack(const char *id);                   // acknowledge (everywhere); false if offline
bool hub_msg_remove(const char *id);                // remove (everywhere); "acked": the acknowledged ones

// Calendars (protocol 5): each calendar tile's events, today on, by its
// entity. hub_cal_events() copies them (oldest first) and the calendars'
// names; hub_cal_seq() goes up whenever any changes.
#if CONFIG_HAD_LARGE_SCREEN
#define HUB_MAX_CALS   4
#define HUB_CAL_EVENTS 24
#else
#define HUB_MAX_CALS   2
#define HUB_CAL_EVENTS 12
#endif
typedef struct {
    uint32_t s, e;                  // start, end (Unix time)
    char     t[48];                 // title
    char     loc[32];
    uint8_t  c;                     // which of the tile's calendars (its colour)
    bool     allday;
} hub_event_t;
int  hub_cal_events(const char *entity, hub_event_t *out, int max, char names[4][24]);
uint32_t hub_cal_seq(void);

// To-do lists (protocol 8): each to-do tile's items by its entity, open ones
// first by due date, then done ones. hub_todo_items() copies them and the
// lists' names and entities (an item's c says which list); hub_todo_seq()
// goes up whenever any changes. hub_todo_set() ticks (done) or unticks an
// item: the hub is told, and the copy here changes at once.
#if CONFIG_HAD_LARGE_SCREEN
#define HUB_MAX_TODOS  4
#define HUB_TODO_ITEMS 80
#else
#define HUB_MAX_TODOS  2
#define HUB_TODO_ITEMS 12
#endif
typedef struct {
    uint32_t due;                   // Unix time; 0 none. A date: its midnight, with allday
    char     id[40];
    char     t[64];
    uint8_t  st;                    // 0 open, 1 done, 2 done and waiting for a parent's OK
    uint8_t  c;                     // which of the tile's lists (its colour)
    bool     allday, prio;
} hub_todo_t;
int  hub_todo_items(const char *entity, hub_todo_t *out, int max, char names[4][24],
                    char lists[4][HUB_ENTITY_LEN]);
// How many items of a tile's lists are open in all, and how many of those
// the hub left out (the tile holds HUB_TODO_ITEMS): false if none received.
bool hub_todo_totals(const char *entity, int *open, int *more);
uint32_t hub_todo_seq(void);
bool hub_todo_set(const char *list, const char *id, bool done);

// Signs (protocol 5): big formatted notices ("ON AIR") the hub says are on
// now, oldest first; the display shows the last. Lines: text with [#rrggbb]
// ... [/] colour marks, size 0 small .. 4 huge, align 0 left 1 centre 2 right.
#define HUB_MAX_SIGNS 4
typedef struct {
    char     t[64];
    uint8_t  z, a;
    int32_t  c;                     // colour, or -1 for the sign's text colour
} hub_sign_line_t;
typedef struct {
    char     id[24];
    char     title[32];
    hub_sign_line_t ln[4];
    uint8_t  nln;
    bool     banner;                // a strip at the top, not the whole screen
    bool     pulse;
    uint32_t bg, fg, ac;
    uint32_t end;                   // Unix time it ends (0: until cleared)
    char     snd[12];
    int      vol;
} hub_sign_t;
int  hub_signs(hub_sign_t *out, int max);
// Ask the hub to put up a sign on every display (protocol 6): a style it
// knows ("on_air", "quiet", ...), for `minutes` (0: until ended). With
// `here`, on this display only (protocol 10: only if hub_sign_here_ok()).
bool hub_sign_start(const char *style, int minutes, bool here);
bool hub_sign_here_ok(void);
// The hub's ready-made signs (protocol 7, from the layout): key, label and
// colours, for the Signs panel; and putting one up on every display.
#define HUB_MAX_PRESETS 12
typedef struct {
    char     k[16];
    char     n[24];
    uint32_t bg, ac;
} hub_preset_t;
int  hub_sign_presets(hub_preset_t *out, int max);
bool hub_sign_preset_start(const char *key, int minutes, bool here);
uint32_t hub_signs_seq(void);

// The glance screen's message (protocol 10, docs/glance.md) as the hub sent
// it, JSON: a copy the caller frees, or NULL if none came. The seq changes
// with each new one.
char *hub_glance_copy(void);
uint32_t hub_glance_seq(void);
// Seconds a page from now on (0: paused); the hub keeps it.
bool hub_glance_cadence(int secs);

// The speaker, on boards with one (board_has_audio()).
#define HUB_MAX_RADIO 16
int  hub_speaker_volume(void);                      // 0-100, the display's own (NVS)
void hub_speaker_set_volume(int v, bool save);
void hub_speaker_test(const char *snd);             // "chime", "doorbell", "alarm", "timer"
void hub_speaker_sound(const char *snd, int vol);   // the same at vol % of the display's volume
bool hub_speaker_say(const char *text);             // the hub speaks it here (HA text-to-speech)
int  hub_radio_count(void);                         // stations from the hub's options
const char *hub_radio_name(int i);
bool hub_radio_play(int i);
void hub_radio_stop(void);
const char *hub_radio_playing(void);                // the station playing, or ""

// Video (protocol 9, docs/video.md): the hub sends a video converted for
// this display, and video.c plays it. The screen (display/player.c) shows it
// while hub_video_status() says it plays; a video tile is a button that asks
// the hub for its video (hub_press()).
typedef enum { HUB_VIDEO_IDLE, HUB_VIDEO_LOADING, HUB_VIDEO_PLAYING } hub_video_state_t;
typedef struct {
    hub_video_state_t st;
    bool     buffering;             // waiting for the network
    bool     paused;
    bool     audio;                 // with sound
    char     name[48];
    uint32_t pos_s;                 // how far in, in seconds
    int      w, h;                  // the picture
    uint32_t seq;                   // goes up with every change
} hub_video_t;
void hub_video_status(hub_video_t *out);
bool hub_video_play(const char *url, const char *name, int vol);   // vol -1: the display's own
void hub_video_stop(void);          // stopped here, or by the hub; the hub hears "stop"
void hub_video_pause(bool pause);
// The 9": a newly decoded frame (RGB565, `stride` bytes a row), if there is
// one. The screen keeps showing it until it takes the next, or calls
// hub_video_frame_release() when it closes. Always false on the small boards,
// which draw straight to the panel.
bool hub_video_frame(const uint16_t **px, int *w, int *h, int *stride);
void hub_video_frame_release(void);
// The small boards: the screen has cleared and LVGL holds off, so frames can
// be drawn over it.
void hub_video_ui_ready(bool ready);

// The screen's brightness, from the hub: `bright` while in use (the hub may
// follow a light sensor or the sun), `dim` after `idle_s` seconds untouched
// (0: never dims). hub_take_wake(): motion in the room, or the like.
void hub_screen(int *bright, int *dim, int *idle_s);
bool hub_take_wake(void);

// A timer the hub asks for (an automation's had_timer): seconds and a name.
bool hub_take_timer(int *secs, char *name, size_t n);

// Over-the-air update in progress (ota.c): -1 none, 0-100 downloading,
// 101 done and restarting. hub_ota_version() is the version being installed.
int hub_ota_progress(void);
const char *hub_ota_version(void);

// This display's id ("cyd-a1b2c3", from the MAC) as the hub knows it.
const char *hub_device_id(void);

hub_status_t hub_status(void);
// One line for people: "hub 192.168.1.20:8390", "looking for the hub", ...
void hub_status_text(char *buf, size_t n);

// The model. Hold the lock while reading it; do not keep pointers after.
void hub_lock(void);
void hub_unlock(void);
const hub_layout_t *hub_layout(void);

// Actions. They update the model straight away (so the screen answers the
// tap at once); the hub's reply then confirms or corrects it. Safe from the
// LVGL task. Returns false if the hub is not connected.
bool hub_toggle(const char *entity);
bool hub_brightness(const char *entity, int pct);
bool hub_target(const char *entity, float temp);
bool hub_mode(const char *entity, const char *mode);
bool hub_press(const char *entity);                 // button tiles
bool hub_media(const char *entity, const char *action);   // "play" (play/pause), "next", "prev"
bool hub_volume(const char *entity, int pct);
bool hub_scene_apply(const char *scene_id);         // guesses it is now the active one
bool hub_scene_save(const char *scene_id);          // the hub answers with a note or an error

// Set by the hub's "identify" (show this display's id for a few seconds) and
// "error" messages. Each call returns the latest and clears it.
int  hub_take_identify(void);                       // seconds, or 0
bool hub_take_error(char *buf, size_t n);
bool hub_take_note(char *buf, size_t n);            // good news, e.g. "Saved Evening"

// The hub address, saved in NVS: "ws://host:port/ws", or "" to go back to
// the Kconfig default and then mDNS. Reconnects.
esp_err_t hub_set_url(const char *url);
void hub_get_url(char *buf, size_t n);              // the saved one, or ""

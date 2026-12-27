// Video (protocol 9, docs/video.md). The hub converts a video (any URL
// ffmpeg reads) into an AVI of JPEG frames and 16-bit PCM sized for this
// display, and sends {"t":"video","p":"/video/....avi?...","n":"Title"}. This
// plays it as it arrives: avi.c reads the stream, and frames are shown when
// their time comes.
//
// The 9" (ESP32-P4): one task reads the stream into a queue of frames and a
// few seconds of sound in PSRAM; the speaker sets the clock (alert.c lends
// it); the hardware JPEG decoder turns each frame into RGB565, which the
// screen (display/player.c) picks up with hub_video_frame(). Frames that are
// late are dropped, so a slow moment loses pictures and never the sound.
//
// The small boards (classic ESP32, no PSRAM, no speaker): one frame at a
// time in internal RAM, decoded by the JPEG decoder in the chip's ROM and
// drawn straight to the panel in bands (board_video_draw()), timed by the
// clock. The hub sends them 4:4:4 JPEGs, so a band is 8 rows.
#include "hub.h"
#include "board.h"
#include "avi.h"
#include "alert_priv.h"
#include "ota_priv.h"
#include "sdkconfig.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "freertos/stream_buffer.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "cJSON.h"
#if CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
#include "esp_crt_bundle.h"
#endif
#if CONFIG_IDF_TARGET_ESP32P4
#include "driver/jpeg_decode.h"
#define BIG 1
#else
#if CONFIG_IDF_TARGET_ESP32S3
#include "esp32s3/rom/tjpgd.h"
#else
#include "esp32/rom/tjpgd.h"
#endif
#define BIG 0
#endif

static const char *TAG = "video";

#define STALL_S      15             // no data for this long: give up
#define ALIGN16(x)   (((x) + 15) & ~15)
#if BIG
#define FPS_MAX      20             // what the hub is asked for ("vfps")
#define FRAME_KB     512            // the largest frame taken
#define FRAMEQ       64             // frames read ahead (about 3 s at 20 fps)
#define SOUND_S      3              // sound read ahead
#define PREFILL_MS   1000           // read ahead this much before starting, and after running dry
#define REFILL_MS    750
#define LATENCY_US   120000         // the speaker's DMA buffers (audio.c: 8 x 480 samples at 32 kHz)
#else
#define FPS_MAX      10
// One frame in internal RAM: the hub picks a JPEG quality that keeps busy
// pictures under this (hub/had_hub/videos.py).
#define FRAME_KB     (board()->w * board()->h <= 320 * 240 ? 12 : 16)
#define HEADROOM     (12 * 1024)    // left for WiFi and the web server while it plays
#endif

// ---------------------------------------------------------------- state

typedef struct {
    char url[256];
    char name[48];
    int  vol;                       // -1: leave the display's volume alone
} req_t;

static SemaphoreHandle_t s_mx;
static TaskHandle_t s_task;
static req_t s_req;
static volatile bool s_has_req;
static volatile bool s_stop;        // stop what plays now (stopped, or another video asked for)
static volatile bool s_pause;
static volatile bool s_ui_ready;    // the small boards: the screen is clear and LVGL holds off
static hub_video_t s_st;            // under s_mx

static void lock(void)   { xSemaphoreTake(s_mx, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_mx); }

void hub_video_status(hub_video_t *out)
{
    if (!s_mx) { memset(out, 0, sizeof(*out)); return; }
    lock();
    *out = s_st;
    unlock();
}

static void set_state(hub_video_state_t st)
{
    lock();
    s_st.st = st;
    s_st.seq++;
    unlock();
}

void hub_video_pause(bool pause)
{
    s_pause = pause;
    lock();
    s_st.paused = pause;
    s_st.seq++;
    unlock();
}

void hub_video_ui_ready(bool ready) { s_ui_ready = ready; }

// Tell the hub how it went: play, end, stop or fail (with why).
static void report(const char *st, const char *name, const char *msg)
{
    char buf[256];
    cJSON *j = cJSON_CreateObject();
    if (!j) return;
    cJSON_AddStringToObject(j, "t", "vid");
    cJSON_AddStringToObject(j, "st", st);
    cJSON_AddStringToObject(j, "n", name);
    if (msg) cJSON_AddStringToObject(j, "msg", msg);
    if (cJSON_PrintPreallocated(j, buf, sizeof(buf), false)) hub_send_raw(buf, strlen(buf));
    cJSON_Delete(j);
}

// ---------------------------------------------------------------- the network

typedef struct {
    esp_http_client_handle_t h;
    int64_t last;                   // when data last came
} net_t;

static int net_read(void *ctx, uint8_t *buf, int n)
{
    net_t *c = ctx;
    uint8_t junk[128];
    int got = 0;
    while (got < n) {
        if (s_stop) return -1;
        int want = n - got;
        uint8_t *dst = buf ? buf + got : junk;
        if (!buf && want > (int)sizeof(junk)) want = sizeof(junk);
        const int r = esp_http_client_read(c->h, (char *)dst, want);
        if (r == -ESP_ERR_HTTP_EAGAIN) {            // nothing for a while: wait on, up to a point
            if (esp_timer_get_time() - c->last > STALL_S * 1000000LL) return -1;
            continue;
        }
        if (r <= 0) return got ? got : -1;
        got += r;
        c->last = esp_timer_get_time();
    }
    return got;
}

static const char *net_open(net_t *c, const char *url)
{
    const esp_http_client_config_t cfg = {
        .url = url, .timeout_ms = 2000, .buffer_size = BIG ? 16384 : 2048, .buffer_size_tx = 1024,
#if CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
        .crt_bundle_attach = esp_crt_bundle_attach,
#endif
    };
    c->h = esp_http_client_init(&cfg);
    if (!c->h) return "no memory to connect";
    if (esp_http_client_open(c->h, 0) != ESP_OK) return "cannot reach the video";
    // The hub answers once ffmpeg has its first output, which can take a
    // few seconds for a slow source: wait for it, up to a point.
    const int64_t t0 = esp_timer_get_time();
    while (esp_http_client_fetch_headers(c->h) == -ESP_ERR_HTTP_EAGAIN) {
        if (s_stop) return "";
        if (esp_timer_get_time() - t0 > STALL_S * 1000000LL) return "the video took too long to start";
    }
    const int code = esp_http_client_get_status_code(c->h);
    if (code != 200) {
        // The hub says why in a line of text ("the source said 403 Forbidden").
        static char m[80];
        int n = esp_http_client_read(c->h, m, sizeof(m) - 1);
        while (n > 0 && (m[n - 1] == '\n' || m[n - 1] == ' ')) n--;
        if (n > 0 && code >= 500) m[n] = 0;
        else snprintf(m, sizeof(m), "the video: HTTP %d", code);
        return m;
    }
    c->last = esp_timer_get_time();
    return NULL;
}

static void net_close(net_t *c)
{
    if (!c->h) return;
    esp_http_client_close(c->h);
    esp_http_client_cleanup(c->h);
    c->h = NULL;
}

#if BIG
// ================================================================ the 9" (ESP32-P4)

typedef struct {
    int64_t  pts;                   // when it is due, in microseconds from the start
    uint32_t size;
    uint8_t *data;                  // from jpeg_alloc_decoder_mem
} frame_t;

// The shared state of one video's tasks.
static struct {
    QueueHandle_t q;                // frame_t *
    StreamBufferHandle_t sb;        // mono 16-bit samples
    uint8_t *sb_store;
    StaticStreamBuffer_t sb_buf;
    uint32_t us_frame;
    int      rate;                  // sound, or 0 for none
    volatile bool started;          // read ahead enough: play
    volatile bool rx_done;          // the stream has ended (or failed)
    volatile bool audio_done, decode_done;
    volatile bool use_audio;        // the speaker is the clock
    volatile int64_t samples;       // played
    int64_t  acc, since;            // the clock without sound: time run, and since when (0: stopped)
    uint32_t shown, dropped, bad;
} V;

static int64_t now_us(void) { return esp_timer_get_time(); }

static int64_t clock_us(void)
{
    if (V.use_audio) {
        const int64_t us = V.samples * 1000000LL / V.rate - LATENCY_US;
        return us < 0 ? 0 : us;
    }
    return V.since ? V.acc + (now_us() - V.since) : V.acc;
}

static void clock_run(bool run)
{
    if (run && !V.since) V.since = now_us();
    else if (!run && V.since) { V.acc += now_us() - V.since; V.since = 0; }
}

static void set_buffering(bool b)
{
    if (s_st.buffering == b) return;
    lock();
    s_st.buffering = b;
    s_st.seq++;
    unlock();
}

// ---- the picture: three RGB565 buffers, passed between the decoder and the screen

enum { B_FREE, B_DECODING, B_READY, B_FRONT };
static jpeg_decoder_handle_t s_jpeg;
static uint8_t *s_out[3];
static size_t s_out_size;
static uint8_t s_bstate[3];
static uint16_t s_bw[3], s_bh[3], s_bstride[3];

static bool pictures_init(void)
{
    if (s_jpeg) return true;
    const jpeg_decode_engine_cfg_t ec = { .timeout_ms = 200 };
    if (jpeg_new_decoder_engine(&ec, &s_jpeg) != ESP_OK) { s_jpeg = NULL; return false; }
    // Kept for good: 3 x 1.2 MB of the 9"'s PSRAM, so the screen can hold one
    // after a video ends without either side freeing it under the other.
    const jpeg_decode_memory_alloc_cfg_t mc = { .buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER };
    const size_t want = (size_t)ALIGN16(board()->w) * ALIGN16(board()->h) * 2;
    for (int i = 0; i < 3; i++) {
        size_t got = 0;
        s_out[i] = jpeg_alloc_decoder_mem(want, &mc, &got);
        if (!s_out[i]) { ESP_LOGE(TAG, "no memory for the picture"); return false; }
        s_out_size = got;
    }
    return true;
}

bool hub_video_frame(const uint16_t **px, int *w, int *h, int *stride)
{
    if (!s_mx) return false;
    bool got = false;
    lock();
    for (int i = 0; i < 3; i++) {
        if (s_bstate[i] != B_READY) continue;
        for (int j = 0; j < 3; j++) if (s_bstate[j] == B_FRONT) s_bstate[j] = B_FREE;
        s_bstate[i] = B_FRONT;
        *px = (const uint16_t *)s_out[i];
        *w = s_bw[i]; *h = s_bh[i]; *stride = s_bstride[i];
        got = true;
        break;
    }
    unlock();
    return got;
}

void hub_video_frame_release(void)
{
    if (!s_mx) return;
    lock();
    for (int j = 0; j < 3; j++) if (s_bstate[j] == B_FRONT) s_bstate[j] = B_FREE;
    unlock();
}

static bool decode(const frame_t *f)
{
    jpeg_decode_picture_info_t pi;
    if (jpeg_decoder_get_info(f->data, f->size, &pi) != ESP_OK || !pi.width || !pi.height) return false;
    const int aw = ALIGN16(pi.width), ah = ALIGN16(pi.height);
    if ((size_t)aw * ah * 2 > s_out_size) return false;     // bigger than the screen
    int b = -1;
    lock();
    for (int i = 0; i < 3 && b < 0; i++) if (s_bstate[i] == B_FREE) b = i;
    if (b >= 0) s_bstate[b] = B_DECODING;
    unlock();
    if (b < 0) return true;                                  // cannot happen: one front, one ready, one free
    const jpeg_decode_cfg_t dc = {
        .output_format = JPEG_DECODE_OUT_FORMAT_RGB565,
        .rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_BGR,         // little-endian, as LVGL draws
        .conv_std = JPEG_YUV_RGB_CONV_STD_BT601,
    };
    uint32_t out = 0;
    const esp_err_t err = jpeg_decoder_process(s_jpeg, &dc, f->data, f->size, s_out[b], s_out_size, &out);
    lock();
    if (err == ESP_OK) {
        for (int i = 0; i < 3; i++) if (s_bstate[i] == B_READY) s_bstate[i] = B_FREE;   // not shown in time
        s_bstate[b] = B_READY;
        s_bw[b] = pi.width; s_bh[b] = pi.height; s_bstride[b] = aw * 2;
        s_st.w = pi.width; s_st.h = pi.height;
    } else {
        s_bstate[b] = B_FREE;
    }
    unlock();
    return err == ESP_OK;
}

// ---- the tasks

static void sound_task(void *arg)
{
    alert_hold(true);
    bool open = board_audio_begin(V.rate) == ESP_OK;
    static int16_t buf[512];
    const size_t refill = (size_t)V.rate * 2 * REFILL_MS / 1000;
    bool dry = false;
    while (!s_stop) {
        if (alert_speaker_wanted()) {
            // An alert: let go of the speaker, and the clock stops with it.
            if (open) board_audio_end();
            open = false;
            alert_hold(false);
            while (alert_speaker_busy() && !s_stop) vTaskDelay(pdMS_TO_TICKS(20));
            alert_hold(true);
            continue;
        }
        if (!open) { open = board_audio_begin(V.rate) == ESP_OK; if (!open) { vTaskDelay(pdMS_TO_TICKS(100)); continue; } }
        if (!V.started || s_pause) { vTaskDelay(pdMS_TO_TICKS(20)); continue; }
        const size_t avail = xStreamBufferBytesAvailable(V.sb);
        if (dry) {
            if (avail < refill && !V.rx_done) { vTaskDelay(pdMS_TO_TICKS(20)); continue; }
            dry = false;
            set_buffering(false);
        }
        const size_t n = xStreamBufferReceive(V.sb, buf, sizeof(buf), pdMS_TO_TICKS(20));
        if (n < 2) {
            if (V.rx_done) break;                           // all played
            dry = true;                                     // the network fell behind
            set_buffering(true);
            continue;
        }
        board_audio_write(buf, n / 2, alert_volume());
        V.samples += n / 2;
    }
    if (open) board_audio_end();
    alert_hold(false);
    V.audio_done = true;
    vTaskDelete(NULL);
}

static void decode_task(void *arg)
{
    const int refill = (int)(REFILL_MS * 1000LL / V.us_frame) + 1;
    while (!s_stop) {
        if (!V.started) { vTaskDelay(pdMS_TO_TICKS(10)); continue; }
        if (V.use_audio && V.audio_done) {                  // the sound ended first: carry on by the clock
            V.acc = clock_us();
            V.use_audio = false;
            V.since = now_us();
        }
        if (!V.use_audio) clock_run(!s_pause && !s_st.buffering);
        if (!V.use_audio && s_st.buffering) {               // no sound: wait for frames to refill
            if ((int)uxQueueMessagesWaiting(V.q) >= refill || V.rx_done) set_buffering(false);
            else { vTaskDelay(pdMS_TO_TICKS(20)); continue; }
        }
        frame_t *f;
        if (xQueueReceive(V.q, &f, pdMS_TO_TICKS(20)) != pdTRUE) {
            if (V.rx_done && (!V.use_audio || V.audio_done)) break;     // all shown
            if (!V.use_audio && !V.rx_done) set_buffering(true);
            continue;
        }
        // Wait for its time. Paused, the clock stands still and so does this.
        for (;;) {
            if (s_stop) break;
            if (!V.use_audio) clock_run(!s_pause);
            const int64_t ahead = f->pts - clock_us();
            if (ahead <= 2000) break;
            vTaskDelay(pdMS_TO_TICKS(ahead > 20000 ? 20 : ahead / 1000 > 0 ? ahead / 1000 : 1));
            if (V.use_audio && V.audio_done) break;
        }
        const int64_t late = clock_us() - f->pts;
        if (!s_stop) {
            if (V.shown && late > 2 * (int64_t)V.us_frame && uxQueueMessagesWaiting(V.q)) {
                V.dropped++;                                // behind: catch up
            } else if (decode(f)) {
                V.shown++;
            } else if (++V.bad > 20 && !V.shown) {
                hub_post_error("This video's pictures cannot be decoded here");
                s_stop = true;
            }
        }
        free(f->data);
        free(f);
        lock();
        s_st.pos_s = (uint32_t)(clock_us() / 1000000);
        unlock();
    }
    V.decode_done = true;
    vTaskDelete(NULL);
}

static void drain(void)
{
    frame_t *f;
    while (V.q && xQueueReceive(V.q, &f, 0) == pdTRUE) { free(f->data); free(f); }
}

// One video, from the stream. NULL when it played to the end; "" when it was
// stopped; otherwise why it failed.
static const char *play(const req_t *r)
{
    if (!pictures_init()) return "cannot start the JPEG decoder";
    lock();
    for (int i = 0; i < 3; i++) if (s_bstate[i] != B_FRONT) s_bstate[i] = B_FREE;
    unlock();
    net_t net = { 0 };
    const char *err = net_open(&net, r->url);
    if (err) { net_close(&net); return err; }
    avi_t avi;
    avi_info_t info;
    if (!avi_open(&avi, net_read, &net, &info)) { net_close(&net); return s_stop ? "" : "not a video this display can play"; }
    if (info.video < 0 || !info.mjpeg) { net_close(&net); return "not an MJPEG video"; }
    memset(&V, 0, sizeof(V));
    V.decode_done = V.audio_done = true;                    // until their tasks start
    V.us_frame = info.us_per_frame >= 10000 && info.us_per_frame <= 2000000 ? info.us_per_frame : 66667;
    const bool sound = board_has_audio() && info.audio >= 0 && info.a_format == 1 && info.a_bits == 16
                       && info.a_channels >= 1 && info.a_channels <= 2 && info.a_rate >= 8000 && info.a_rate <= 48000;
    V.rate = sound ? info.a_rate : 0;
    V.use_audio = sound;
    const int channels = info.a_channels;
    ESP_LOGI(TAG, "%s: %dx%d, %.1f fps, %s", r->name, info.w, info.h, 1e6 / V.us_frame,
             sound ? "with sound" : info.audio >= 0 ? "sound not playable" : "no sound");
    V.q = xQueueCreate(FRAMEQ, sizeof(frame_t *));
    if (sound) {
        const size_t size = (size_t)V.rate * 2 * SOUND_S;
        V.sb_store = heap_caps_malloc(size + 1, MALLOC_CAP_SPIRAM);
        if (V.sb_store) V.sb = xStreamBufferCreateStatic(size, 2, V.sb_store, &V.sb_buf);
    }
    if (!V.q || (sound && !V.sb)) { err = "no memory for the video"; goto out; }
    lock();
    s_st.audio = sound;
    s_st.w = info.w;
    s_st.h = info.h;
    s_st.buffering = true;
    s_st.st = HUB_VIDEO_PLAYING;
    s_st.seq++;
    unlock();
    V.decode_done = false;
    if (xTaskCreatePinnedToCore(decode_task, "vid_dec", 4096, NULL, 5, NULL, 1) != pdPASS) {
        V.decode_done = true;
        err = "no memory for the video";
        goto out;
    }
    if (sound) {
        V.audio_done = false;
        if (xTaskCreatePinnedToCore(sound_task, "vid_snd", 4096, NULL, 6, NULL, 0) != pdPASS) {
            V.audio_done = true;
            V.use_audio = false;                            // the clock runs by itself
        }
    }

    const int64_t opened = now_us();
    const size_t prefill_bytes = (size_t)V.rate * 2 * PREFILL_MS / 1000;
    const int prefill_frames = (int)(PREFILL_MS * 1000LL / V.us_frame) + 1;
    int64_t n = 0;                                          // frames read
    static int16_t pcm[1024];
    bool reported = false;
    for (;;) {
        if (s_stop) break;
        if (!V.started) {
            const bool enough = sound ? xStreamBufferBytesAvailable(V.sb) >= prefill_bytes
                                      : (int)uxQueueMessagesWaiting(V.q) >= prefill_frames;
            if (enough || now_us() - opened > 5000000) {
                V.started = true;
                set_buffering(false);
                if (!reported) { report("play", r->name, NULL); reported = true; }
            }
        }
        uint32_t size;
        const avi_kind_t k = avi_next(&avi, &size);
        if (k == AVI_END || k == AVI_ERR) break;
        if (k == AVI_VIDEO) {
            const int64_t pts = n++ * (int64_t)V.us_frame;
            if (!size) continue;                            // a repeat of the last frame
            if (size > FRAME_KB * 1024) { if (!avi_skip(&avi, size)) break; continue; }
            frame_t *f = malloc(sizeof(*f));
            const jpeg_decode_memory_alloc_cfg_t mc = { .buffer_direction = JPEG_DEC_ALLOC_INPUT_BUFFER };
            size_t got = 0;
            uint8_t *data = f ? jpeg_alloc_decoder_mem(size, &mc, &got) : NULL;
            if (!data) { free(f); if (!avi_skip(&avi, size)) break; continue; }
            if (!avi_read(&avi, data, size)) { free(data); free(f); break; }
            *f = (frame_t){ .pts = pts, .size = size, .data = data };
            while (!s_stop && xQueueSend(V.q, &f, pdMS_TO_TICKS(50)) != pdTRUE) {
                if (!V.started) { V.started = true; set_buffering(false); }      // the queue is full: go
            }
            if (s_stop) { free(data); free(f); break; }
        } else if (k == AVI_AUDIO && sound) {
            // Mono 16-bit into the buffer, in pieces; stereo is mixed down.
            while (size >= 2) {
                const uint32_t frame = 2 * channels;
                uint32_t take = size > sizeof(pcm) ? sizeof(pcm) : size;
                take -= take % frame;
                if (!take) { if (!avi_skip(&avi, size)) goto done; size = 0; break; }
                if (!avi_read(&avi, (uint8_t *)pcm, take)) goto done;
                size -= take;
                size_t samples = take / frame;
                if (channels == 2)
                    for (size_t i = 0; i < samples; i++) pcm[i] = (int16_t)(((int32_t)pcm[2 * i] + pcm[2 * i + 1]) / 2);
                const uint8_t *p = (const uint8_t *)pcm;
                size_t left = samples * 2;
                while (left && !s_stop) {
                    const size_t sent = xStreamBufferSend(V.sb, p, left, pdMS_TO_TICKS(50));
                    p += sent;
                    left -= sent;
                    if (!sent && !V.started) { V.started = true; set_buffering(false); }   // full: go
                }
                if (s_stop) goto done;
            }
            if (size && !avi_skip(&avi, size)) break;
        } else {
            if (!avi_skip(&avi, size)) break;
        }
    }
done:
    if (!V.started && !s_stop) { V.started = true; set_buffering(false); }
    if (!reported && !s_stop && n) report("play", r->name, NULL);
    V.rx_done = true;
    net_close(&net);                                        // the hub's ffmpeg stops
    // Let what was read play out (or stop).
    while (!(V.decode_done && V.audio_done)) vTaskDelay(pdMS_TO_TICKS(20));
    ESP_LOGI(TAG, "%s: %u frames shown, %u dropped, %u bad", r->name, (unsigned)V.shown, (unsigned)V.dropped, (unsigned)V.bad);
    if (!s_stop && !V.shown) err = n ? "none of its pictures could be shown" : "the video ended before it began";
out:
    s_stop = true;                                          // in case a task is still waiting to start
    while (!(V.decode_done && V.audio_done)) vTaskDelay(pdMS_TO_TICKS(20));
    drain();
    if (V.q) vQueueDelete(V.q);
    if (V.sb) vStreamBufferDelete(V.sb);
    free(V.sb_store);
    memset(&V, 0, sizeof(V));
    net_close(&net);
    return err;
}

#else
// ================================================================ the small boards (classic ESP32)

bool hub_video_frame(const uint16_t **px, int *w, int *h, int *stride) { return false; }
void hub_video_frame_release(void) {}

typedef struct {
    const uint8_t *data;
    uint32_t size, pos;
    uint16_t *band[2];              // RGB565, byte-swapped for SPI panels (swap)
    bool     swap;                  // board_video_byteswap()
    int      which;                 // the band being filled
    int      band_h;                // rows a band holds (the MCU's height)
    int      band_cap;              // rows the bands were allocated for
    int      top;                   // the image row the band starts at, or -1
    int      x0, y0, w, h;          // where the picture goes, and its size
} dec_t;

static UINT jin(JDEC *jd, BYTE *buf, UINT n)
{
    dec_t *d = jd->device;
    const uint32_t left = d->size - d->pos;
    if (n > left) n = left;
    if (buf) memcpy(buf, d->data + d->pos, n);
    d->pos += n;
    return n;
}

static void band_flush(dec_t *d)
{
    if (d->top < 0) return;
    const int rows = d->top + d->band_h > d->h ? d->h - d->top : d->band_h;
    board_video_draw(d->x0, d->y0 + d->top, d->w, rows, d->band[d->which]);
    d->which ^= 1;                  // the panel driver waits for that one before the next draw
    d->top = -1;
}

static UINT jout(JDEC *jd, void *bitmap, JRECT *r)
{
    dec_t *d = jd->device;
    if (s_stop) return 0;
    const int band_top = r->top - r->top % d->band_h;
    if (band_top != d->top) {
        band_flush(d);
        d->top = band_top;
    }
    const BYTE *p = bitmap;
    uint16_t *band = d->band[d->which];
    for (int y = r->top; y <= r->bottom; y++) {
        uint16_t *row = band + (y - band_top) * d->w;
        for (int x = r->left; x <= r->right; x++, p += 3) {
            const uint16_t c = (uint16_t)((p[0] & 0xF8) << 8 | (p[1] & 0xFC) << 3 | p[2] >> 3);
            if (x < d->w) row[x] = d->swap ? (uint16_t)(c >> 8 | c << 8) : c;
        }
    }
    return 1;
}

// Bands of `rows` (8 for the 4:4:4 JPEGs the hub sends; 16 for 4:2:0).
static bool bands(dec_t *d, int W, int rows)
{
    if (rows <= d->band_cap) return true;
    for (int i = 0; i < 2; i++) {
        free(d->band[i]);
        d->band[i] = heap_caps_malloc(W * rows * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    }
    d->band_cap = d->band[0] && d->band[1] ? rows : 0;
    return d->band_cap > 0;
}

static const char *play(const req_t *r)
{
    const int W = board()->w, H = board()->h;
    const size_t frame_cap = FRAME_KB * 1024;
    const size_t need = frame_cap + 4096 + 2 * W * 8 * 2 + HEADROOM;
    const size_t free_ram = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (free_ram < need || largest < frame_cap) {
        ESP_LOGW(TAG, "%u bytes free (largest %u); video needs %u", (unsigned)free_ram, (unsigned)largest, (unsigned)need);
        return "not enough memory free for video";
    }
    net_t net = { 0 };
    const char *err = net_open(&net, r->url);
    if (err) { net_close(&net); return err; }
    avi_t avi;
    avi_info_t info;
    if (!avi_open(&avi, net_read, &net, &info)) { net_close(&net); return s_stop ? "" : "not a video this display can play"; }
    if (info.video < 0 || !info.mjpeg) { net_close(&net); return "not an MJPEG video"; }
    const uint32_t us_frame = info.us_per_frame >= 10000 && info.us_per_frame <= 2000000 ? info.us_per_frame : 100000;
    dec_t d = { .top = -1, .swap = board_video_byteswap() };
    uint8_t *jbuf = malloc(frame_cap);
    void *work = malloc(4096);
    if (!jbuf || !work || !bands(&d, W, 8)) { err = "not enough memory free for video"; goto out; }
    lock();
    s_st.audio = false;
    s_st.w = info.w;
    s_st.h = info.h;
    s_st.st = HUB_VIDEO_PLAYING;
    s_st.seq++;
    unlock();
    // The screen clears and LVGL holds off (display/player.c) before drawing.
    for (int i = 0; i < 100 && !s_ui_ready && !s_stop; i++) vTaskDelay(pdMS_TO_TICKS(20));
    report("play", r->name, NULL);
    int64_t n = 0, start = 0, paused_at = 0;
    uint32_t shown = 0, dropped = 0, bad = 0;
    for (;;) {
        uint32_t size;
        const avi_kind_t k = avi_next(&avi, &size);
        if (k == AVI_END || k == AVI_ERR || s_stop) break;
        if (k != AVI_VIDEO || !size || size > frame_cap) {
            if (k == AVI_VIDEO) n++;
            if (size && !avi_skip(&avi, size)) break;
            continue;
        }
        if (!avi_read(&avi, jbuf, size)) break;
        const int64_t pts = n++ * (int64_t)us_frame;
        if (!start) start = esp_timer_get_time() - pts;
        // Paused: the clock stands still (the hub's ffmpeg waits for us).
        while (s_pause && !s_stop) {
            if (!paused_at) paused_at = esp_timer_get_time();
            vTaskDelay(pdMS_TO_TICKS(50));
        }
        if (paused_at) { start += esp_timer_get_time() - paused_at; paused_at = 0; }
        int64_t ahead = start + pts - esp_timer_get_time();
        if (ahead < -2 * (int64_t)us_frame && shown) { dropped++; continue; }
        if (ahead > 2000) vTaskDelay(pdMS_TO_TICKS(ahead / 1000));
        JDEC jd;
        d.data = jbuf; d.size = size; d.pos = 0;
        if (jd_prepare(&jd, jin, work, 4096, &d) != JDR_OK) { if (++bad > 20 && !shown) break; continue; }
        d.w = jd.width > (UINT)W ? W : (int)jd.width;
        d.h = jd.height > (UINT)H ? H : (int)jd.height;
        d.x0 = (W - d.w) / 2;
        d.y0 = (H - d.h) / 2;
        d.band_h = jd.msy * 8;
        d.top = -1;
        if (d.band_h > 16 || !bands(&d, W, d.band_h)) {
            err = "this video's pictures need more memory than this display has";
            break;
        }
        if (jd_decomp(&jd, jout, 0) != JDR_OK) { bad++; continue; }
        band_flush(&d);
        shown++;
        lock();
        s_st.pos_s = (uint32_t)(pts / 1000000);
        s_st.w = d.w;
        s_st.h = d.h;
        unlock();
    }
    board_video_draw_done();
    ESP_LOGI(TAG, "%s: %u frames shown, %u dropped, %u bad", r->name, (unsigned)shown, (unsigned)dropped, (unsigned)bad);
    if (!err && !s_stop && !shown) err = bad ? "this video's pictures cannot be decoded here" : "the video ended before it began";
out:
    free(jbuf);
    free(work);
    free(d.band[0]);
    free(d.band[1]);
    net_close(&net);
    return err;
}
#endif

// ---------------------------------------------------------------- one video after another

static void video_task(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        while (s_has_req) {
            req_t r;
            lock();
            r = s_req;
            s_has_req = false;
            s_stop = false;
            s_pause = false;
            memset(&s_st, 0, sizeof(s_st));
            snprintf(s_st.name, sizeof(s_st.name), "%s", r.name);
            s_st.st = HUB_VIDEO_LOADING;
            s_st.buffering = true;
            s_st.seq++;
            unlock();
            if (r.vol >= 0) alert_set_volume(r.vol, false);
            ESP_LOGI(TAG, "playing %s", r.name);
            const char *err = play(&r);
            const bool stopped = s_stop;
            if (err && err[0]) {
                ESP_LOGW(TAG, "%s: %s", r.name, err);
                if (!s_has_req) hub_post_error(err);
                report("fail", r.name, err);
            } else {
                report(stopped ? "stop" : "end", r.name, NULL);
            }
            set_state(HUB_VIDEO_IDLE);
            s_ui_ready = false;
        }
    }
}

bool hub_video_supported(void) { return true; }

bool hub_video_play(const char *url, const char *name, int vol)
{
    if (!s_mx) s_mx = xSemaphoreCreateMutex();
    if (!s_mx || strlen(url) >= sizeof(s_req.url)) return false;
    // The small boards decode on the UI's core, below it, so taps still answer.
    if (!s_task && xTaskCreatePinnedToCore(video_task, "video", BIG ? 6144 : 5120, NULL, BIG ? 5 : 2, &s_task,
                                           BIG ? 0 : 1) != pdPASS) {
        s_task = NULL;
        return false;
    }
    lock();
    snprintf(s_req.url, sizeof(s_req.url), "%s", url);
    snprintf(s_req.name, sizeof(s_req.name), "%s", name && name[0] ? name : "Video");
    s_req.vol = vol;
    s_has_req = true;
    s_stop = true;                  // whatever plays now makes way
    unlock();
    xTaskNotifyGive(s_task);
    return true;
}

void hub_video_stop(void) { s_stop = true; s_pause = false; }

void hub_video_hello(char *buf, size_t n)
{
    // What the hub sizes videos for (hub/had_hub/videos.py).
    snprintf(buf, n, ",\"vid\":1,\"vw\":%d,\"vh\":%d,\"vfps\":%d,\"vkb\":%d%s", board()->w, board()->h, FPS_MAX,
             FRAME_KB, BIG ? "" : ",\"v444\":1");
}

// The speaker: alerts, and a stream (the radio). The hub's {"t":"alert"}
// (docs/protocol.md) names a built-in sound and may carry speech: a WAV the
// hub made with Home Assistant's text-to-speech, fetched from the hub over
// HTTP. A stream is the same kind of WAV with no end: the hub converts a
// radio station or any audio URL as it plays (ffmpeg). The banner is the
// dashboard's (hub_take_alert); this plays the audio, on boards with a
// speaker. Alerts play one after another; one arriving during the radio
// stops it, plays, and the radio starts again.
//
// The sounds are made here rather than stored: a few notes each, so they cost
// no flash and play at once, even with the network down.
//
// The display's own volume (kept in NVS) scales everything; an alert's
// volume is relative to it.
//
// A video (video.c) takes the speaker with alert_hold(): the radio waits
// until it is over. An alert still gets through: it waits, the video sees
// alert_speaker_wanted(), pauses and lets go, the alert plays, and the video
// takes the speaker back and carries on.
#include "alert_priv.h"
#include "board.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/stream_buffer.h"
#include "esp_heap_caps.h"
#include "freertos/task.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "alert";

#define RATE     16000
#define QUEUE    4
// The radio's jitter buffer: the network delivers in bursts and pauses, so
// a reader task keeps up to JITTER_S seconds in PSRAM, and playback starts
// (or, after running dry, resumes) once PREFILL_MS is there. Without it any
// WiFi hiccup longer than the I2S buffers (~120 ms) is a gap in the sound.
#define JITTER_S    8
#define PREFILL_MS  1500

typedef struct {
    char snd[12];
    char url[160];
    int  vol;           // relative to the display's volume
} job_t;

static QueueHandle_t s_q;
static volatile int s_master = -1;       // the display's volume, 0-100 (-1: not read yet)
static char s_stream_url[160];           // the radio, or ""
static char s_stream_name[32];
static volatile bool s_stream_on;        // wanted: play it whenever no alert is playing
static volatile uint32_t s_stream_gen;   // changes when the stream is started, changed or stopped
static volatile bool s_hold;             // a video has the speaker
static volatile bool s_using;            // this task has the speaker open (an alert or the radio)
static volatile bool s_waiting;          // an alert is waiting for a video to let go

static int eff(int rel) { return rel * (s_master < 0 ? 70 : s_master) / 100; }

// ---------------------------------------------------------------- sounds

typedef struct {
    float hz;           // 0: a rest
    int   ms;
    float decay;        // per second; 0 holds the note (with short fades)
} note_t;

#define END { 0, 0, 0 }
static const note_t CHIME[]    = { { 1318.5f, 160, 6 }, { 1046.5f, 600, 4 }, END };
static const note_t DOORBELL[] = { { 784.0f, 700, 3 }, { 659.3f, 1200, 2.2f }, END };
static const note_t ALARM[]    = { { 880, 180, 0 }, { 0, 80, 0 }, { 880, 180, 0 }, { 0, 80, 0 }, { 880, 180, 0 }, { 0, 400, 0 },
                                   { 880, 180, 0 }, { 0, 80, 0 }, { 880, 180, 0 }, { 0, 80, 0 }, { 880, 180, 0 }, END };
static const note_t TIMER[]    = { { 1000, 120, 0 }, { 0, 120, 0 }, { 1000, 120, 0 }, { 0, 120, 0 },
                                   { 1000, 120, 0 }, { 0, 120, 0 }, { 1000, 120, 0 }, END };

static const note_t *sound(const char *name)
{
    if (!strcmp(name, "chime"))    return CHIME;
    if (!strcmp(name, "doorbell")) return DOORBELL;
    if (!strcmp(name, "alarm"))    return ALARM;
    if (!strcmp(name, "timer"))    return TIMER;
    return NULL;
}

static void play_notes(const note_t *notes, int rel)
{
    int16_t buf[256];
    for (const note_t *n = notes; n->ms; n++) {
        const int total = RATE * n->ms / 1000;
        const int fade = RATE / 200;                    // 5 ms in and out: no clicks
        const bool bell = n->decay > 0;
        for (int i = 0; i < total; i += 256) {
            const int k = total - i < 256 ? total - i : 256;
            for (int j = 0; j < k; j++) {
                const int s = i + j;
                float v = 0;
                if (n->hz > 0) {
                    const float t = (float)s / RATE;
                    const float w = 2 * (float)M_PI * n->hz * t;
                    v = sinf(w) + (bell ? 0.25f * sinf(2 * w) + 0.1f * sinf(3 * w) : 0);
                    float env = bell ? expf(-n->decay * t) : 1;
                    if (s < fade) env *= (float)s / fade;
                    if (total - s < fade) env *= (float)(total - s) / fade;
                    v *= env * (bell ? 0.55f : 0.45f);
                }
                buf[j] = (int16_t)(v * 32767);
            }
            board_audio_write(buf, k, eff(rel));
        }
    }
}

// ---------------------------------------------------------------- speech

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return p[0] | p[1] << 8; }

static int read_full(esp_http_client_handle_t h, uint8_t *buf, int n)
{
    int got = 0;
    while (got < n) {
        const int r = esp_http_client_read(h, (char *)buf + got, n - got);
        if (r <= 0) break;
        got += r;
    }
    return got;
}

// ---------------------------------------------------------------- the jitter buffer

typedef struct {
    esp_http_client_handle_t h;
    StreamBufferHandle_t sb;
    volatile bool stop, done;
} reader_t;

static void reader_task(void *arg)
{
    reader_t *r = arg;
    uint8_t buf[1024];
    while (!r->stop) {
        const int n = esp_http_client_read(r->h, (char *)buf, sizeof(buf));
        if (n <= 0) break;
        for (int sent = 0; sent < n && !r->stop; )
            sent += xStreamBufferSend(r->sb, buf + sent, n - sent, pdMS_TO_TICKS(100));
    }
    r->done = true;
    vTaskDelete(NULL);
}

// A 16-bit PCM WAV, mono or stereo (stereo is mixed down), at any rate.
// `rel` is the volume relative to the display's. A stream (gen != 0) stops
// when it is stopped or changed, or when an alert is waiting. True if it
// played to its end (or was stopped on purpose).
static bool play_wav(const char *url, int rel, bool started, uint32_t gen)
{
    bool ok = false;
    const esp_http_client_config_t c = { .url = url, .timeout_ms = 10000, .buffer_size = 2048 };
    esp_http_client_handle_t h = esp_http_client_init(&c);
    uint8_t *buf = NULL;
    if (!h) return false;
    if (esp_http_client_open(h, 0) != ESP_OK) { ESP_LOGW(TAG, "cannot reach %s", url); goto out; }
    esp_http_client_fetch_headers(h);
    if (esp_http_client_get_status_code(h) != 200) { ESP_LOGW(TAG, "%s: HTTP %d", url, esp_http_client_get_status_code(h)); goto out; }

    uint8_t hdr[12];
    if (read_full(h, hdr, 12) != 12 || memcmp(hdr, "RIFF", 4) || memcmp(hdr + 8, "WAVE", 4)) {
        ESP_LOGW(TAG, "speech: not a WAV");
        goto out;
    }
    int channels = 1, rate = RATE, bits = 16;
    for (;;) {                          // chunks up to "data"
        uint8_t ch[8];
        if (read_full(h, ch, 8) != 8) goto out;
        uint32_t len = le32(ch + 4);
        if (!memcmp(ch, "data", 4)) break;
        if (!memcmp(ch, "fmt ", 4) && len >= 16 && len <= 64) {
            uint8_t f[64];
            if (read_full(h, f, (int)len) != (int)len) goto out;
            if (le16(f) != 1) { ESP_LOGW(TAG, "speech: not PCM"); goto out; }
            channels = le16(f + 2);
            rate = (int)le32(f + 4);
            bits = le16(f + 14);
            continue;
        }
        uint8_t skip[64];
        while (len) { const int k = len > 64 ? 64 : (int)len; if (read_full(h, skip, k) != k) goto out; len -= k; }
    }
    if (bits != 16 || channels < 1 || channels > 2) { ESP_LOGW(TAG, "speech: %d-bit, %d channels", bits, channels); goto out; }
    if (!started || rate != RATE) {
        if (started) board_audio_end();
        if (board_audio_begin(rate) != ESP_OK) goto out;
    }
    buf = malloc(2048);
    if (!buf) goto out;

    // A stream reads through the jitter buffer; speech is short and comes
    // from the hub's memory, so it reads straight from the connection.
    reader_t rd = { .h = h };
    uint8_t *store = NULL;
    StaticStreamBuffer_t sbs;
    const size_t bytes_per_s = (size_t)rate * 2 * channels;
    const size_t prefill = bytes_per_s * PREFILL_MS / 1000;
    if (gen) {
        const size_t size = bytes_per_s * JITTER_S;
        store = heap_caps_malloc(size + 1, MALLOC_CAP_SPIRAM);
        if (store) rd.sb = xStreamBufferCreateStatic(size, 1, store, &sbs);
        if (!rd.sb || xTaskCreatePinnedToCore(reader_task, "radio_rx", 4096, &rd, 5, NULL, 1) != pdPASS) {
            ESP_LOGW(TAG, "no memory for the radio's buffer");
            free(store);
            goto out;
        }
    }
    bool filling = gen != 0;            // waiting for the buffer before playing
    int dry = 0;
    int carry = 0;                      // a byte left over from an odd read
    for (;;) {
        if (gen && (gen != s_stream_gen || uxQueueMessagesWaiting(s_q) || s_hold)) { ok = true; break; }
        int r;
        if (gen) {
            const size_t avail = xStreamBufferBytesAvailable(rd.sb);
            if (filling && avail < prefill && !rd.done) { vTaskDelay(pdMS_TO_TICKS(20)); continue; }
            filling = false;
            r = (int)xStreamBufferReceive(rd.sb, buf + carry, 2048 - carry, pdMS_TO_TICKS(50));
            if (r == 0) {
                if (rd.done) { ok = false; break; }         // the stream ended or broke
                if (++dry == 1) ESP_LOGW(TAG, "radio ran dry: buffering");
                filling = true;                             // refill rather than stutter
                continue;
            }
        } else {
            r = esp_http_client_read(h, (char *)buf + carry, 2048 - carry);
            if (r <= 0) { ok = r == 0 && esp_http_client_is_complete_data_received(h); break; }
        }
        const int have = carry + r;
        const int frame = 2 * channels;
        const int frames = have / frame;
        int16_t *s = (int16_t *)buf;
        if (channels == 2)
            for (int i = 0; i < frames; i++) s[i] = (int16_t)(((int32_t)s[2 * i] + s[2 * i + 1]) / 2);
        board_audio_write(s, frames, gen ? eff(100) : eff(rel));
        carry = have - frames * frame;
        if (carry) memmove(buf, buf + frames * frame, carry);
    }
    if (gen) {
        rd.stop = true;
        while (!rd.done) vTaskDelay(pdMS_TO_TICKS(10));     // it returns within a read
        vStreamBufferDelete(rd.sb);
        free(store);
        if (dry) ESP_LOGI(TAG, "radio ran dry %d times", dry);
    }
out:
    free(buf);
    esp_http_client_close(h);
    esp_http_client_cleanup(h);
    return ok;
}

// ---------------------------------------------------------------- the player

static void play_alert(job_t *j)
{
    const note_t *notes = sound(j->snd);
    bool started = false;
    if (notes && board_audio_begin(RATE) == ESP_OK) {
        started = true;
        play_notes(notes, j->vol);
    }
    if (j->url[0]) {
        if (started) {                      // a breath between the sound and the words
            static const int16_t zero[256];
            for (int i = 0; i < RATE / 4 / 256; i++) board_audio_write(zero, 256, 0);
        }
        play_wav(j->url, j->vol, started, 0);
        started = true;
    }
    if (started) board_audio_end();
}

static void alert_task(void *arg)
{
    int fails = 0;
    for (;;) {
        job_t *j;
        // The radio plays whenever there is no alert waiting and no video.
        const TickType_t wait = s_hold ? pdMS_TO_TICKS(200) : s_stream_on ? 0 : portMAX_DELAY;
        if (xQueueReceive(s_q, &j, wait) == pdTRUE) {
            if (j->snd[0] || j->url[0]) {
                // A video has the speaker: ask for it, and wait until it lets go.
                s_waiting = true;
                while (s_hold) vTaskDelay(pdMS_TO_TICKS(20));
                s_using = true;
                s_waiting = false;
                play_alert(j);
                s_using = false;
            }
            free(j);
            continue;
        }
        if (!s_stream_on || s_hold) continue;
        const uint32_t gen = s_stream_gen;
        char url[sizeof(s_stream_url)];
        snprintf(url, sizeof(url), "%s", s_stream_url);
        ESP_LOGI(TAG, "playing %s", s_stream_name);
        s_using = true;
        const bool ok = play_wav(url, 100, false, gen);
        board_audio_end();
        s_using = false;
        if (gen != s_stream_gen || uxQueueMessagesWaiting(s_q) || s_hold) { fails = 0; continue; }
        // The stream ended or broke: try again a few times, then give up.
        if (++fails > 3 || ok) {
            ESP_LOGW(TAG, "the stream stopped");
            s_stream_on = false;
            s_stream_gen++;
            fails = 0;
        } else {
            vTaskDelay(pdMS_TO_TICKS(2000 * fails));
        }
    }
}

static bool start_task(void)
{
    if (s_q) return true;
    alert_volume();
    s_q = xQueueCreate(QUEUE, sizeof(job_t *));
    return s_q && xTaskCreatePinnedToCore(alert_task, "alert", 5120, NULL, 5, NULL, 0) == pdPASS;
}

bool alert_play(const char *snd, const char *url, int vol)
{
    if (!board_has_audio() || !start_task()) return false;
    job_t *j = calloc(1, sizeof(*j));
    if (!j) return false;
    snprintf(j->snd, sizeof(j->snd), "%s", snd ? snd : "");
    snprintf(j->url, sizeof(j->url), "%s", url ? url : "");
    j->vol = vol;
    if (xQueueSend(s_q, &j, 0) != pdTRUE) { free(j); return false; }   // too many queued: drop it
    return true;
}

bool alert_stream(const char *url, const char *name)
{
    if (!board_has_audio() || !start_task()) return false;
    snprintf(s_stream_url, sizeof(s_stream_url), "%s", url);
    snprintf(s_stream_name, sizeof(s_stream_name), "%s", name ? name : "");
    s_stream_gen++;
    s_stream_on = true;
    // Wake the task if it waits for an alert: an empty job does nothing.
    job_t *j = calloc(1, sizeof(*j));
    if (j && xQueueSend(s_q, &j, 0) != pdTRUE) free(j);
    return true;
}

void alert_stream_stop(void)
{
    s_stream_on = false;
    s_stream_gen++;
}

const char *alert_streaming(void) { return s_stream_on ? s_stream_name : ""; }

void alert_hold(bool on)
{
    s_hold = on;
    if (!on) return;
    start_task();
    // The radio (or an alert) lets go within a read: wait for it.
    for (int i = 0; s_using && i < 300; i++) vTaskDelay(pdMS_TO_TICKS(10));
}

bool alert_speaker_wanted(void) { return s_waiting; }
bool alert_speaker_busy(void) { return s_waiting || s_using; }

int alert_volume(void)
{
    if (s_master < 0) {
        uint8_t v = 70;
        nvs_handle_t h;
        if (nvs_open("audio", NVS_READONLY, &h) == ESP_OK) { nvs_get_u8(h, "vol", &v); nvs_close(h); }
        s_master = v > 100 ? 100 : v;
    }
    return s_master;
}

void alert_set_volume(int v, bool save)
{
    s_master = v < 0 ? 0 : v > 100 ? 100 : v;
    nvs_handle_t h;
    if (save && nvs_open("audio", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "vol", (uint8_t)s_master);
        nvs_commit(h);
        nvs_close(h);
    }
}

// Reading an AVI front to back. See avi.h.
#include "avi.h"
#include <string.h>

#define MAX_CHUNK (16u * 1024 * 1024)   // nothing a display plays is bigger: a broken stream

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static bool is(const uint8_t *p, const char *cc) { return !memcmp(p, cc, 4); }

bool avi_read(avi_t *a, uint8_t *buf, uint32_t n)
{
    while (n) {
        const int k = n > 0x40000000u ? 0x40000000 : (int)n;
        if (a->read(a->ctx, buf, k) != k) return false;
        if (buf) buf += k;
        n -= (uint32_t)k;
    }
    return true;
}

bool avi_skip(avi_t *a, uint32_t n)
{
    uint8_t junk[64];
    while (n) {
        const uint32_t k = n > sizeof(junk) ? sizeof(junk) : n;
        if (!avi_read(a, junk, k)) return false;
        n -= k;
    }
    return true;
}

// "00dc" -> 0; -1 if the first two characters are not digits.
static int stream_of(const uint8_t *id)
{
    if (id[0] < '0' || id[0] > '9' || id[1] < '0' || id[1] > '9') return -1;
    return (id[0] - '0') * 10 + (id[1] - '0');
}

// A chunk's header (id and size), after the previous chunk's pad byte.
static bool header(avi_t *a, uint8_t id[4], uint32_t *size)
{
    uint8_t h[8];
    if (a->pad) {
        if (!avi_read(a, h, 1)) return false;
        a->pad = false;
    }
    if (!avi_read(a, h, 8)) return false;
    memcpy(id, h, 4);
    *size = le32(h + 4);
    return true;
}

bool avi_open(avi_t *a, avi_read_fn read, void *ctx, avi_info_t *info)
{
    memset(a, 0, sizeof(*a));
    a->read = read;
    a->ctx = ctx;
    avi_info_t *I = &a->info;
    I->video = I->audio = -1;
    uint8_t b[64];
    if (!avi_read(a, b, 12) || !is(b, "RIFF") || !is(b + 8, "AVI ")) return false;
    int stream = -1;                    // the strl being read: its number
    bool cur_audio = false;
    uint32_t vid_rate = 0, vid_scale = 0, avih_us = 0;
    for (;;) {
        uint8_t id[4];
        uint32_t size;
        if (!header(a, id, &size)) return false;
        if (is(id, "LIST")) {
            if (size < 4 || !avi_read(a, b, 4)) return false;
            if (is(b, "movi")) break;
            if (is(b, "hdrl") || is(b, "strl")) continue;      // their children follow
            if (!avi_skip(a, size - 4)) return false;           // INFO and the like
            a->pad = size & 1;
            continue;
        }
        if (size > MAX_CHUNK) return false;
        const uint32_t take = size < sizeof(b) ? size : sizeof(b);
        if (!avi_read(a, b, take) || !avi_skip(a, size - take)) return false;
        a->pad = size & 1;
        if (is(id, "avih") && take >= 40) {
            avih_us = le32(b);
            I->w = (int)le32(b + 32);
            I->h = (int)le32(b + 36);
        } else if (is(id, "strh") && take >= 28) {
            stream++;
            cur_audio = is(b, "auds");
            if (is(b, "vids") && I->video < 0) {
                I->video = stream;
                vid_scale = le32(b + 20);
                vid_rate = le32(b + 24);
            } else if (cur_audio && I->audio < 0) {
                I->audio = stream;
            }
        } else if (is(id, "strf") && stream >= 0) {
            if (stream == I->audio && take >= 16) {
                I->a_format = le16(b);
                I->a_channels = le16(b + 2);
                I->a_rate = (int)le32(b + 4);
                I->a_bits = le16(b + 14);
            } else if (stream == I->video && take >= 20) {
                I->w = (int)le32(b + 4);
                const int32_t h = (int32_t)le32(b + 8);
                I->h = h < 0 ? -h : h;
                I->mjpeg = is(b + 16, "MJPG") || is(b + 16, "mjpg");
            }
        }
    }
    I->us_per_frame = vid_rate && vid_scale ? (uint32_t)((uint64_t)vid_scale * 1000000u / vid_rate) : avih_us;
    if (info) *info = *I;
    return true;
}

avi_kind_t avi_next(avi_t *a, uint32_t *size)
{
    for (;;) {
        uint8_t id[4];
        if (!header(a, id, size)) return AVI_END;
        if (is(id, "LIST") || is(id, "RIFF")) {       // rec lists, and AVIX parts of a long file
            uint8_t t[4];
            if (*size < 4 || !avi_read(a, t, 4)) return AVI_END;
            continue;
        }
        if (*size > MAX_CHUNK) return AVI_ERR;
        a->pad = *size & 1;
        const int s = stream_of(id);
        if (s >= 0 && s == a->info.video && (id[2] == 'd' && (id[3] == 'c' || id[3] == 'b'))) return AVI_VIDEO;
        if (s >= 0 && s == a->info.audio && id[2] == 'w' && id[3] == 'b') return AVI_AUDIO;
        return AVI_OTHER;
    }
}

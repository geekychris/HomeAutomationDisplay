// Reading an AVI as it arrives, front to back, with no seeking: what the hub
// sends for a video (MJPEG frames and 16-bit PCM, hub/had_hub/videos.py), or
// an MJPEG AVI from anywhere. Plain C with no ESP-IDF in it, so it is tested
// on the host (components/hub/test/avi_test.c).
//
//     avi_t a;
//     avi_open(&a, read_fn, ctx, &info);            // the headers, up to the frames
//     while ((k = avi_next(&a, &size)) != AVI_END) {
//         if (k == AVI_ERR) break;
//         read or avi_skip() exactly `size` bytes of the chunk, then go round
//     }
//
// LIST and RIFF headers inside the data are treated as transparent: their
// children follow one after another, so they need no tracking. Index chunks
// and anything else unknown are returned as AVI_OTHER, for skipping.
#pragma once
#include <stdbool.h>
#include <stdint.h>

// Reads exactly n bytes into buf (buf NULL: read and throw away). Returns n,
// or <= 0 at the end of the stream or on an error.
typedef int (*avi_read_fn)(void *ctx, uint8_t *buf, int n);

typedef struct {
    uint32_t us_per_frame;      // from the video stream's rate, else the main header; 0 if neither
    int      w, h;              // the picture, from the headers (frames may differ)
    bool     mjpeg;             // the video stream is MJPEG
    int      video;             // the video stream's number, or -1
    int      audio;             // the audio stream's number, or -1
    int      a_format;          // WAVE format tag: 1 is PCM
    int      a_rate, a_channels, a_bits;
} avi_info_t;

typedef enum { AVI_VIDEO, AVI_AUDIO, AVI_OTHER, AVI_END, AVI_ERR } avi_kind_t;

typedef struct {
    avi_read_fn read;
    void       *ctx;
    avi_info_t  info;
    bool        pad;            // the last chunk had an odd size: a pad byte follows it
} avi_t;

// The headers. False if this is not an AVI, or it ends before any frames.
bool avi_open(avi_t *a, avi_read_fn read, void *ctx, avi_info_t *info);
// The next chunk: what it is, and its size in *size. The caller then reads or
// skips exactly *size bytes before calling again.
avi_kind_t avi_next(avi_t *a, uint32_t *size);
bool avi_skip(avi_t *a, uint32_t n);
// Reads n bytes of the current chunk.
bool avi_read(avi_t *a, uint8_t *buf, uint32_t n);

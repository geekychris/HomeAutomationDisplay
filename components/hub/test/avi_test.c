// avi.c on the host, against AVIs ffmpeg makes the way the hub does
// (run_avi_test.sh). Usage: avi_test <file.avi> <frames> <audio> <w> <h>
// audio: 0 none, 1 the hub's (16-bit mono 32 kHz), 2 any format
#include "../avi.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int rd(void *ctx, uint8_t *buf, int n)
{
    // Short reads, the way a network delivers: at most 1000 bytes at a time.
    FILE *f = ctx;
    int got = 0;
    while (got < n) {
        const int k = n - got > 1000 ? 1000 : n - got;
        uint8_t tmp[1000];
        const size_t r = fread(buf ? buf + got : tmp, 1, k, f);
        if (r == 0) return got ? got : 0;
        got += (int)r;
    }
    return got;
}

int main(int argc, char **argv)
{
    if (argc != 6) { fprintf(stderr, "usage\n"); return 2; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 2; }
    const int want_frames = atoi(argv[2]), want_audio = atoi(argv[3]), want_w = atoi(argv[4]), want_h = atoi(argv[5]);
    avi_t a;
    avi_info_t info;
    if (!avi_open(&a, rd, f, &info)) { fprintf(stderr, "avi_open failed\n"); return 1; }
    printf("%dx%d mjpeg=%d %u us/frame video=%d audio=%d fmt=%d %d Hz %d ch %d bit\n", info.w, info.h, info.mjpeg,
           (unsigned)info.us_per_frame, info.video, info.audio, info.a_format, info.a_rate, info.a_channels, info.a_bits);
    int frames = 0, audio = 0, other = 0, bad = 0;
    long samples = 0;
    static uint8_t buf[1 << 20];
    for (;;) {
        uint32_t size;
        const avi_kind_t k = avi_next(&a, &size);
        if (k == AVI_END) break;
        if (k == AVI_ERR) { fprintf(stderr, "AVI_ERR\n"); return 1; }
        if (size > sizeof(buf)) { fprintf(stderr, "chunk too big\n"); return 1; }
        if (!avi_read(&a, buf, size)) { fprintf(stderr, "short chunk\n"); return 1; }
        if (k == AVI_VIDEO) {
            frames++;
            // A JPEG: starts with SOI, ends with EOI.
            if (size < 4 || buf[0] != 0xFF || buf[1] != 0xD8 || buf[size - 2] != 0xFF || buf[size - 1] != 0xD9) bad++;
        } else if (k == AVI_AUDIO) {
            audio++;
            samples += size / 2;
        } else {
            other++;
        }
    }
    printf("frames %d (bad %d), audio chunks %d (%ld samples), other %d\n", frames, bad, audio, samples, other);
    int fail = 0;
    if (bad) fail = 1;
    if (frames != want_frames) { fprintf(stderr, "expected %d frames\n", want_frames); fail = 1; }
    if ((audio > 0) != (want_audio > 0) || (info.audio >= 0) != (want_audio > 0)) { fprintf(stderr, "audio wrong\n"); fail = 1; }
    if (want_audio == 1 && (info.a_format != 1 || info.a_rate != 32000 || info.a_channels != 1 || info.a_bits != 16)) { fprintf(stderr, "audio format wrong\n"); fail = 1; }
    if (want_audio == 1 && labs(samples - 32000L * want_frames / 10) > 4000) { fprintf(stderr, "audio length wrong\n"); fail = 1; }
    if (info.w != want_w || info.h != want_h || !info.mjpeg || info.us_per_frame != 100000) { fprintf(stderr, "header wrong\n"); fail = 1; }
    puts(fail ? "FAIL" : "ok");
    return fail;
}

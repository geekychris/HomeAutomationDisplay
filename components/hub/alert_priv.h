// Between hub.c and alert.c.
#pragma once
#include <stdbool.h>

// Queue an alert's audio: a built-in sound ("chime", "doorbell", "alarm",
// "timer", or "" for none), then speech from `url` ("" for none), at `vol`
// 0-100. False on boards without a speaker, or with too many queued.
bool alert_play(const char *snd, const char *url, int vol);

// The radio: a WAV stream from `url` that plays until stopped (or until it
// ends and does not come back), paused while alerts play.
bool alert_stream(const char *url, const char *name);
void alert_stream_stop(void);
const char *alert_streaming(void);      // the stream's name, or ""

// A video takes the speaker (video.c): the radio waits until it lets go, and
// so does an alert, after asking (alert_speaker_wanted()). alert_hold(true)
// returns once the radio or an alert playing now has stopped using it.
void alert_hold(bool on);
bool alert_speaker_wanted(void);        // an alert is waiting for the speaker
bool alert_speaker_busy(void);          // an alert is waiting or playing (or the radio is)

// The display's volume, 0-100, kept in NVS when `save`.
int  alert_volume(void);
void alert_set_volume(int v, bool save);

# Sound, speech, radio, timers and the screen

Firmware 0.8.0 and hub 0.8.0. Sound needs a display with a speaker: the 9"
CrowPanel has one; the 2.8" and 3.5" boards show alerts as a banner only.

## Alerts and speech

An alert shows a banner on the display and, with a speaker, plays a sound
and speaks a message (Home Assistant's text-to-speech, converted by Home
Assistant to a WAV the display plays as it arrives).

Fire the `had_alert` event from an automation, a script or Developer tools:

```yaml
action: event
event_type: had_alert
event_data:
  display: kitchen          # an id, a display's name, a list, or leave out for all
  sound: doorbell           # chime, doorbell, alarm, timer, or none
  message: Someone is at the front door
  volume: 80                # of the display's own volume (default 100)
  seconds: 20               # how long the banner stays (default 15)
  speak: true               # false: the banner and sound, no speech
```

The admin page's **Audio** section has the same as a form: type something,
pick displays, **Speak**. The display's **Speaker** tile has a button for
each sound and a speech test. The hub uses the first text-to-speech engine
Home Assistant has (Home Assistant Cloud, Piper, ...); give `engine:
tts.piper` to pick one.

Each display has its own volume (the Speaker tile's slider), and an
alert's `volume` is a share of it. **Quiet hours** (a display's Screen &
sound settings) cap alerts at night.

A video with sound ([video.md](video.md)) has the speaker while it plays:
the radio waits, and an alert pauses the video's sound, speaks, and hands
the speaker back.

## The radio

Radio stations are listed on the admin page (**Audio → Radio stations**:
a name and a stream URL, MP3, AAC or anything ffmpeg plays). Displays with
a speaker show them on their Speaker tile. The hub converts the stream as it
plays (32 kHz mono), and the display keeps about 8 seconds in hand, so WiFi
hiccups do not reach the speaker; starting a station takes a second or two.
An alert stops the radio, plays, and the radio starts again.

From automations:

```yaml
- event: had_play
  event_data: { display: kitchen, station: KEXP, volume: 40 }   # a name or a number
- event: had_play
  event_data: { url: "https://example.com/stream.mp3", name: Mine }
- event: had_stop
  event_data: { display: kitchen }
```

Before 0.8.0 stations came only from the add-on's `radio` option; it still
seeds the list until you edit it on the admin page.

## Timers, alarms and the stopwatch

The **Clock** tile opens timers, alarms and a stopwatch. They run on the
display itself, so they work with the hub or the network down.

- **Timers**: presets from a minute to an hour, several at once, pause,
  +1 minute. **Sleep 30** stops the radio quietly; **Focus 25/5** alternates
  25 minutes of work and 5 of break until cancelled.
- **Alarms**: up to four, each a time, days (or once), and a sound: a
  built-in one or a radio station, optionally **gentle** (the radio fades in
  over a minute). Snooze is 9 minutes. They are kept on the display.
- **Stopwatch**: hundredths, laps.

Ringing shows a card over everything with Stop and Snooze (or +1 min).
Displays take the house's time zone from Home Assistant.

Start a timer from an automation (or a voice assistant):

```yaml
- event: had_timer
  event_data: { display: kitchen, minutes: 12, name: Pasta }
```

## The screen

Each display's **Screen & sound** settings on the admin page:

| Setting | |
|---|---|
| Brightness | While in use |
| Dim to ... after ... | Idle dimming; a touch wakes it (that touch does not also press anything) |
| At night | Brightness after sunset (Home Assistant's `sun.sun`) |
| Follow light sensor | Any illuminance sensor: dark room the night level (or the dim level), bright room full brightness, on a log scale |
| Wake on motion | A motion, occupancy or presence sensor: full brightness when it turns on |
| Quiet hours | From, to, and the loudest an alert may be |

None of the boards has a light sensor of its own, so the hub uses the
house's: motion sensors often report illuminance too.

## HTTP API

The same from scripts, with access to the hub's admin side:
`POST /api/alert`, `/api/play`, `/api/stop`, `/api/timer` (JSON bodies as
the events), `GET`/`PUT /api/radio`, and
`PUT /api/displays/<id>/settings` (`{"screen": {...}, "quiet": {...}, "glance": {...}}`; glance: [glance.md](glance.md)).
`scripts/ha-addon.py api POST /api/alert --data alert.json` reaches them
through Home Assistant's login.

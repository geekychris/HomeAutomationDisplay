# Video

Firmware 0.13.0 and hub 0.13.0. A display can play a video: an intro to
the house for a guest, how to add salt to the water softener, the front door
camera when the doorbell rings. You start one from an automation, a script,
the admin page, MQTT, or a **video tile** that plays it when tapped.

The video can be anything ffmpeg reads, on your network or the internet:
an MP4, WebM or MOV file on a NAS or web server, an HLS (`.m3u8`) or DASH
stream, a camera's RTSP feed. The hub converts it as it plays, sized for
each display, so nothing needs converting first.

| Display | Picture | Sound | Tap |
|---|---|---|---|
| 9" CrowPanel (ESP32-P4) | up to 1024 x 592, 20 frames a second | yes, through its speaker | shows the controls: pause, stop, volume, time |
| 2.8" and 3.5" boards | up to 320 x 240 / 480 x 320, about 10 frames a second | no (no speaker) | stops it |

The picture keeps its shape, centred on black. Older firmware, and the
virtual display, are left out (the virtual display plays the original in
the browser instead).

## A video library, and video tiles

The admin page's **Video** section keeps a library: a name, a URL and,
optionally, a line about what it shows. Each video is an entity of the
hub's own, `video.<id>`, listed with the rest, so it goes on a page like any
other tile. A tap plays it on that display.

```
Name:  Add salt to the softener
URL:   http://nas.local/videos/softener-salt.mp4
About: Lift the lid, pour two bags, check the level
  ->   video.add_salt_to_the_softener
```

The ▶ beside a video plays it on the display picked at the top, and **Play
URL** plays any address without adding it to the library.

## From Home Assistant

Fire `had_video` from an automation, a script or Developer tools:

```yaml
action: event
event_type: had_video
event_data:
  display: kitchen          # an id, a display's name, a list, or leave out for all
  video: add salt to the softener   # a library video: its name, id or number
  volume: 60                # sets the display's volume (optional)
```

Or any URL, without the library:

```yaml
- event: had_video
  event_data:
    display: hall
    url: rtsp://user:password@frontdoor.local/stream1
    name: Front door
```

| Field | |
|---|---|
| `display` | as for alerts: an id, a name, a list, or none for every display that plays video |
| `video` | a library video's name, id (`video.x` or `x`) or number (1 is the first) |
| `url` | instead of `video`: `http://`, `https://`, `rtsp://` or `rtmp://` |
| `name` | what the display shows; defaults to the library name or the file name |
| `volume` | 0-100: the display's volume while it plays, capped by its quiet hours |
| `start` | seconds into the video to start from |
| `loop` | true: play it again and again until stopped |
| `quality` | ffmpeg's JPEG quality, 2 (best, biggest) to 31; the hub picks per display |
| `fps` | fewer frames a second than the display would take |

`had_video_stop` (with `display`, or none for all) stops it.

When a video ends, is stopped on the display, or fails, Home Assistant gets
a `had_video_done` event with `display`, `name`, `state` (`end`, `stop` or
`fail`) and `message` (why it failed). So an automation can, for example,
turn the lights back up when the intro has finished.

When the hub cannot open the video, the display and `message` say why:
"the source said 403 Forbidden", "the hub can't reach the source", "the
source isn't a video ffmpeg can read". The hub's log has ffmpeg's own
words.

A doorbell example: show the camera on the hall display for 30 seconds.

```yaml
triggers:
  - trigger: state
    entity_id: binary_sensor.doorbell
    to: "on"
actions:
  - event: had_video
    event_data: { display: hall, url: "rtsp://frontdoor.local/stream1", name: Front door }
  - delay: 30
  - event: had_video_stop
    event_data: { display: hall }
```

## A video vault

Converting a video as it plays costs the hub a CPU core or two per display,
and a long or large source can stutter. A [video vault](https://github.com/geekychris/video-vault)
converts each video once, ahead of time, into a copy for each kind of
display (the 9" panel at 1024x592 and 20 frames a second with sound, the
3.5" and 2.8" boards at 10 frames a second), with the quality tuned so
every frame fits the display's buffer and the bitrate suits Wi-Fi.

Point the hub at one: the add-on options `video_vault_url` and
`video_vault_token` (outside Home Assistant, `--video-vault` and
`--video-vault-token`, or `HUB_VIDEO_VAULT_URL` and `HUB_VIDEO_VAULT_TOKEN`).
The token is the vault's `VAULT_API_TOKEN`. Then:

- The vault's ready videos join the library as `video.vault_<id>`
  entities, refreshed every minute: put them on a display as tiles, play
  them with `had_video` (`"video": "vault_well_pump_salt"` or the name),
  MQTT or `POST /api/video`. The admin page lists them under **Video vault**.
  Add and remove them in the vault's own web page.
- To play one, the hub asks the vault for the copy that fits the display
  (`/api/v1/videos/<id>/fit?w&h&fps&s&a&kb`) and passes it on. No ffmpeg
  runs on the hub.
- If no copy fits, or the video starts partway (`start`) or loops, the hub
  converts the vault's kept original live, as for any URL.
- The virtual display plays the vault's browser preview (H.264).
- If the vault can't be reached, the display shows "the video vault can't
  be reached".

## From the command line

`scripts/had-send.py` fires the same events through Home Assistant
(`HA_URL`, and a token in `HA_TOKEN` or `HA_TOKEN_FILE`):

```sh
scripts/had-send.py video "Add salt to the softener" --to Kitchen
scripts/had-send.py video vault_add_salt_to_the_well_pump_filter --volume 40
scripts/had-send.py video https://nas.local/intro.mp4 --name Intro --to "Kitchen, Hall"
scripts/had-send.py video-stop --to Kitchen
scripts/had-send.py videos --vault http://192.168.1.219:31970   # VAULT_TOKEN: what the vault has ready
```

`--hub http://host:8390` sends straight to a hub instead (one that lets
this computer in: the add-on's `lan_admin` option, or a hub run by hand).
`examples/ha-scripts.yaml` has the same as Home Assistant scripts
(`display_video`, `display_video_stop`) for dashboards and voice. To add
videos to a vault from the command line, see the vault's `scripts/vault.py`.

## HTTP and MQTT

With access to the hub's admin side:

```sh
curl -X POST http://hub:8390/api/video -H 'content-type: application/json' \
     -d '{"display": "kitchen", "video": "add salt to the softener"}'
curl -X POST http://hub:8390/api/video/stop -d '{"display": "kitchen"}'
curl http://hub:8390/api/videos                       # the library
curl -X PUT http://hub:8390/api/videos -H 'content-type: application/json' \
     -d '{"videos": [{"name": "Intro", "url": "http://nas.local/intro.mp4"}]}'
```

`/api/video` answers with the displays it went to. As an add-on, reach these
through Home Assistant's login: `scripts/ha-addon.py api POST /api/video
--data video.json`.

With MQTT on (docs/messages.md), publish (not retained) to:

| Topic | Payload |
|---|---|
| `had/video` | a library video's name or id, a URL, `stop`, or JSON as for `/api/video` |
| `had/video/<display>` | the same, for one display (its id or name) |

## On the display

The player opens over everything as soon as the video starts, and closes
when it ends. A message popup or an alert on the 9" shows over it. An
alert's sound pauses the video, plays, and the video carries on. The radio
waits until the video is over. The screen does not dim while a video plays.

On the 2.8" and 3.5" boards the video is drawn straight to the panel, so
popups and alerts show once it ends, or when you tap to stop it.

## How it works

```mermaid
flowchart LR
    src["A video anywhere<br/>MP4, HLS, RTSP..."] --> ff["ffmpeg on the hub<br/>scaled, JPEG frames,<br/>32 kHz PCM"]
    ff -- "AVI over HTTP<br/>/video/&lt;id&gt;.avi?w=..&h=.." --> d["Display<br/>avi.c reads it as it comes"]
    d --> p4["9": hardware JPEG decoder,<br/>the speaker sets the clock"]
    d --> spi["small boards: the ROM JPEG decoder,<br/>drawn in bands to the panel"]
```

The displays have no video codec, so the hub sends MJPEG (each frame a
JPEG) and plain PCM sound in an AVI. The ESP32-P4 decodes JPEG in hardware;
the classic ESP32 has a small JPEG decoder in ROM. Each display says in its
hello how big a picture it takes and how many frames a second, and the hub
asks ffmpeg for that (`hub/had_hub/videos.py`).

On the 9" the display reads ahead (a few seconds of frames and sound in
PSRAM) and plays once a second's worth is in, so WiFi hiccups do not reach
the screen. The sound is the clock: each frame is shown when its time comes,
and a frame that would be late is skipped, so a busy moment loses a picture
and never the sound. If the network falls behind, it says "Loading..." and
waits. While nothing covers the picture, each frame is copied straight to
the screen by the P4's DMA; with the controls or a popup showing, the
screen's usual drawing (LVGL) takes over, which manages about 7 frames a
second at full size, until they go.

The small boards hold one frame at a time (12 KB on a 2.8", 16 KB on a
3.5") and need about 45 KB of memory free to start. If there isn't that
much, the display says so and nothing else is affected.

## Limits

- **Bandwidth.** About 4-7 Mbit/s to a 9" at 20 frames a second (measured:
  a test pattern 5, Big Buck Bunny 6.5); a busy picture takes more. Lower `fps` or raise `quality` (a bigger number) for
  a weak WiFi link.
- **No seeking** once playing, other than `start`. Pause holds the stream
  where it is.
- **The hub does the converting.** A Raspberry Pi 4 converts one 1080p video
  for the 9" comfortably; several at once, or 4K sources, may need a faster
  hub. Each display that plays gets its own conversion, sized for it.
- **Sources served without range requests** (a plain web server that can
  only send a whole file) work for files with their index at the start
  (`ffmpeg -movflags +faststart`); an MP4 with its index at the end needs a
  server that can send part of a file, which ordinary web servers do.
- **HTTPS sources** are read by the hub's ffmpeg, so any certificate it
  trusts works.

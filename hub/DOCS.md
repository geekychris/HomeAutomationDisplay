# Display Hub

Puts your Home Assistant entities on ESP32 "Cheap Yellow Display"
touchscreens. Displays find this add-on by themselves. You choose what each
one shows from **Displays** in the sidebar.

## Getting started

1. Start the add-on and turn on **Show in sidebar**.
2. Flash a display with the firmware from
   <https://github.com/geekychris/HomeAutomationDisplay>, and join it to
   your WiFi from its screen (gear → WiFi).
3. The display appears in **Displays**. Press **Identify** to see which
   panel it is, give it a name, add tiles, and press **Save to display**.

## Scenes

Scenes set several lights, switches, covers, locks and thermostats at once.
Make them under **Scenes** in **Displays**: add entities as they are now,
adjust them, or set the room up and press **Capture current state**. Then
add scenes to a display's **Scene strip**. On the display, tap a scene to
apply it, or hold it to save the room into it (unless the scene is locked).
These scenes are kept by this add-on, not in Home Assistant's scene list.
[More about scenes](https://github.com/geekychris/HomeAutomationDisplay/blob/master/docs/scenes.md).

## Graphs, gauges, weather and media

A numeric sensor's tile can be a **Graph** (its history from the recorder,
1 hour to 7 days) or a **Gauge** (a dial with good / warn / bad bands): pick
it on the tile's row. Weather entities show the forecast, and media players
get play / pause, skip and volume. These need display firmware 0.6.0 or
later; older displays show a plain value.
[More about these tiles](https://github.com/geekychris/HomeAutomationDisplay/blob/master/docs/widgets.md).

## Options

- **lan_admin**: also serve the admin page at `http://<this host>:8390/`
  to everyone on your network, without a login. Off by default: the admin
  page is then only reachable through Home Assistant's sidebar.
- **mdns**: advertise the hub (`_hadisplay._tcp`) so displays find it.
  Turn it off only if you give each display the hub's address yourself
  (`http://<display>.local/hub`).
- **advertise_ip**: the address displays should connect to, if this host
  has several.
- **log_level**: how much the add-on logs.
- **auto_update**: install newer firmware on a display as soon as it
  connects. Off by default: the admin page shows an **Update to …** button
  on each display that has newer firmware available.
- **stocks**: ticker symbols to show (`INTU`, `NVDA`, `^GSPC` for the S&P
  500). Each becomes an entity like `stock.intu`.
- **currencies**: exchange rates to show (`USD/MXN`), each an entity like
  `fx.usd_mxn`. Both are about 15 minutes delayed, from Yahoo Finance; see
  docs/widgets.md.
- **radio**: radio stations for displays with a speaker (a name and a
  stream URL each). Once you edit the list on the admin page, the hub keeps
  that one instead.
- **mqtt**: take messages for the displays from MQTT and add a Display
  Hub device to Home Assistant (notify entities, an unacknowledged-messages
  sensor), using the Mosquitto broker add-on. On by default; without
  Mosquitto it just waits for one.
- **mqtt_url**: only for a broker other than the Mosquitto add-on:
  `mqtt://user:password@host:1883`.
- **video_vault_url**, **video_vault_token**: a video vault
  (github.com/geekychris/video-vault) and its API token. Its videos join
  the library as `video.vault_*` entities, converted ahead of time for
  each kind of display, so they play smoother and spare the hub's CPU.
- **firmware_download**: at start, download the display firmware released
  with this version of the add-on from GitHub. Turn it off to offer only
  the images you upload.

## Sound, timers and the screen

Alerts with speech (the `had_alert` event), the radio (`had_play`,
`had_stop`), timers (`had_timer`) and each display's brightness and quiet
hours: see docs/alerts.md in the repository. The admin page has an
**Audio** section (an Announce box and the radio stations) and **Screen &
sound** settings per display.

## Video

Play a video from a URL on a display, full screen, with sound where the
display has a speaker. Keep a library of videos in the admin page's
**Video** section; each becomes a `video.*` entity you can put on a
display as a tile that plays when tapped. Start one from an automation
with the `had_video` event (`had_video_stop` stops it, `had_video_done`
fires when it ends), MQTT (`had/video`) or `POST /api/video`. The hub
converts it with ffmpeg for each display. See docs/video.md in the
repository.

## Messages

A list on **Messages** tiles and popups with severities (info, notice,
warning, critical), acknowledged from any display. Send them from the admin
page's **Messages** section, Home Assistant's `notify.send_message` with
the Display Hub notify entities, the `had_message` event, or MQTT
(`had/message`). Someone acknowledging fires `had_message_ack`. See
docs/messages.md in the repository.

## Calendars and signs

Put any `calendar.*` entity on a display: now and next, the day's list, or
a whole page. Calendars from outside Home Assistant can be pushed to the
hub over MQTT (`had/calendar/<name>`). Signs ("QUIET · ON AIR") are
messages with `"type": "sign"`, full screen or a banner, with a time frame;
calendar rules can show one while a matching event is on. See
docs/calendars.md and docs/messages.md in the repository.

## Firmware updates

Displays on firmware 0.7.0 or later update over WiFi from the hub; earlier
firmware needs one last flash by USB. The hub keeps the newest image for
each board in `/data/firmware`. An image comes from the GitHub release that
matches this add-on's version, or you can upload one of your own on the
admin page (the `…-app.bin` file the build makes). Each image records which
board it is for, so it is only offered to displays of that board running an
older version.

The display downloads the image from the hub, checks it, and restarts into
it. If the new firmware crashes, hangs, or cannot reach the network within
5 minutes, the display goes back to its old firmware by itself, and the hub
does not offer that version to it again.

The admin page also shows why each display last started. "Hang
(watchdog)" or "crash" means the firmware stopped and restarted itself;
it saved a crash report, which can be read over USB
(`idf.py coredump-info`, see docs/ota.md).

## Network

The add-on uses the host's network and listens on port **8390**. Displays
connect there (`ws://<this host>:8390/ws`). The display connection needs no
login, but a display can only control the entities you have put on it, and
the scenes on its strip.

## Data

Layouts and scenes are kept in the add-on's `/data/displays.json`, and
firmware images in `/data/firmware`. Both are included in Home Assistant
backups.

## Supported entities

Lights, fans, covers, switches, input booleans, automations, sirens,
humidifiers, locks, sensors, binary sensors, numbers, counters, selects,
texts, people, device trackers, weather (with a forecast), sun, updates,
thermostats, media players, scenes, scripts and buttons. See the
[entity reference](https://github.com/geekychris/HomeAutomationDisplay/blob/master/docs/entities.md).

## License

© 2026 Chris Collins. MIT License: see
[LICENSE](https://github.com/geekychris/HomeAutomationDisplay/blob/master/LICENSE).

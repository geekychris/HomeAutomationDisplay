# Changelog

## 0.15.0

- **Recent page** ([docs/recent.md](../docs/recent.md)): a page of the
  tiles people use most on a display, recent use counting more. Each
  display learns from its own taps and shows only tiles it has. It changes
  only while nobody is using the display, and keeps its order for at least
  an hour once full. Turn it on per display in Screen & sound, with its
  name, where it goes among the pages and how many tiles; Start over
  forgets what it learned.
- Firmware 0.15.0 (protocol 11): a seventh page for it, and a note on an
  empty Recent page.

## 0.14.0

- **Glance screen** ([docs/glance.md](../docs/glance.md)): a display can
  show a dashboard while nobody uses it: pages of cards with its sensors'
  readings and its lights and switches as compact on/off chips ("3 of 7
  on"), grouped by room (Home Assistant areas) or by type of sensor, and
  turning every few seconds. A tap goes back to the tiles; a tap on a
  reading or a chip opens its tile. A button in the top bar opens it
  again, and one on it sets the seconds a page or pauses it. Turn it on
  per display in Screen & sound.
- A display's Signs panel asks where a sign goes: every display, or this
  display only. The admin page's sign form already had this choice.
- The 7" CrowPanel ESP32-S3 (`crowpanel_s3_7`) is a release board.
- Firmware 0.14.0 (protocol 10). Older firmware gets no glance screen.

## 0.13.0

- **Video** ([docs/video.md](../docs/video.md)): play a video from a URL
  (http, https, rtsp, rtmp; anything ffmpeg reads) on a display, full
  screen, with sound on displays that have a speaker.
  - A library of videos in the admin page; each is a `video.<id>` entity
    you can put on a display as a tile ("How to add salt to the well
    pump"). Tap it to play.
  - Start one from Home Assistant (`had_video` / `had_video_stop` events;
    `had_video_done` when it ends), MQTT (`had/video[/display]`) or HTTP
    (`POST /api/video`).
  - The hub converts the video with ffmpeg to suit each display: up to
    1024x576 at 20 frames a second with sound on the 9", up to 10 frames
    a second without sound on the small boards. The add-on image already
    has ffmpeg.
  - The virtual display plays the original URL in the browser.
- **Video vault**: with `video_vault_url` and `video_vault_token` set,
  the ready videos of a [video vault](https://github.com/geekychris/video-vault)
  join the library (`video.vault_*`, refreshed every minute). To play one,
  the hub passes on the vault's copy made for that kind of display; if
  none fits, or it starts partway or loops, it converts the vault's
  original live. The virtual display plays the vault's browser preview.
- Firmware 0.13.0 (protocol 9). Older firmware gets no video tiles.

## 0.12.11

- **Long to-do lists:** the 9" (firmware 0.12.11) gets up to 80 items a
  tile, not 30. A list longer than a display holds ends with "+ N more not
  shown", and the tile's counts include every open item. The hub trims a
  list to the message size the display takes.

## 0.12.10

- **To-do lists** ([docs/todos.md](../docs/todos.md)): Home Assistant
  `todo.*` entities, and lists pushed over MQTT on `had/todo/<name>`
  (`todo.had_<name>`, see [docs/todo-service.md](../docs/todo-service.md)).
  - Normal, wide and whole-page tiles; tap an item to tick it.
  - Up to three more lists on one tile.
- **Speaking a message pops it up** unless `popup` is false, so `--speak`
  works on info messages.
- Firmware 0.12.10 (9" panel):
  - fixes a crash when adding an alarm (the screen task's stack was too
    small);
  - the touch controller recovers when it stops answering;
  - no more runtime screen re-initialisation (it could leave the screen
    frozen until unplugged); `/api/screen` reports touch counters.
- `scripts/had.py`, and `had-send.py calendar`.

## 0.11.1

- Up to 16 radio stations (was 8). Displays with older firmware show
  the first 8.

## 0.11.0

- **Ready-made signs:** on air, on a call, trying to focus, grumpy (do not
  enter), do not disturb, in a meeting, quiet please, back soon, welcome.
  - New styles for a call, focus and grumpy.
  - A Signs tile's panel lists them: pick one, then 15 min, 30 min, 1 h,
    2 h or until ended.
  - From Home Assistant: `{"preset": "call", "minutes": 45}`.
  - The admin page fills its form from them, and edits the list (add,
    change, remove, reset).
- A sign with no end time leaves out lines that mention `{until}`.

## 0.10.1

- **Signs can be hidden and ended on a display.**
  - The banner has **Hide** (this display only) and **End** (every
    display; tap twice to confirm).
  - A new **Signs** tile (`tool.signs`) shows what's on, including "·
    hidden". Its panel shows a hidden sign again, hides or ends any sign,
    and has quick starts (on air for 30 min / 1 h / until ended, quiet for
    30 min / 1 h).

## 0.10.0

- **Calendar tiles.**
  - Any Home Assistant calendar (Google, CalDAV/iCloud, Office 365, Local
    Calendar), or one pushed from outside: MQTT `had/calendar/<name>` or
    `PUT /api/calendars/push/<name>`, which becomes `calendar.had_<name>`.
  - **Sizes:** a normal tile shows now (with progress) and next; a wide tile
    lists the day; a whole-page tile shows the list in bigger type. A tap
    opens the list full screen.
  - The event on now is highlighted and scrolled to.
  - Several days, and up to 4 calendars on one tile in their own colours.
- **Signs.** A big formatted notice ("QUIET · ON AIR"), full screen or as a
  banner.
  - They are a message `type: "sign"`, so the same routes reach them.
  - **Styles:** on air (pulsing), quiet, info, warning, success, dark, or
    your own colours.
  - Up to 4 lines in five sizes, with `[red]coloured[/]` words.
  - `from` / `until` / `minutes` show and hide a sign by itself.
  - Tapping a full sign shrinks it to a banner; it grows back after a
    minute.
  - The admin page has a Signs section with a preview.
- **Calendar rules:** a sign while a matching event is on (for example
  "Recording" puts up ON AIR until it ends).
- `{"id": …, "clear": true}` takes a message or sign down.

## 0.9.0

- **Messages.** Each one has a severity: info, notice, warning or critical.
  - A **Messages** tile (`tool.messages`) holds a scrollable list, and the
    tile shows how many messages are waiting.
  - **Popups** cover whatever is on screen, wake a dimmed screen, and stay
    for a set time or until answered. A critical one repeats its sound until
    someone acknowledges it.
  - Acknowledging on one display clears the message everywhere, and fires
    `had_message_ack`.
  - Each severity has defaults (popup, how long, acknowledgement, list,
    sound) on the admin page. A message can override them.
  - Messages can be removed (✕, or Clear acknowledged) on a display, on
    the admin page or over MQTT.
  - Sending a message with the same `id` replaces the old one.
  - `expires` removes a message by itself.
- **MQTT.** The hub uses the Mosquitto add-on by itself (`services:
  mqtt:want`).
  - Topics: `had/message[/<display>]`, `had/ack`, `had/clear`, and
    `had/message/<id>/ack` out.
  - MQTT discovery adds a **Display Hub** device: a notify entity for all
    displays and one for each display, an "Unacknowledged messages" sensor,
    and an "Acknowledge all" button. So `notify.send_message` in Home
    Assistant's UI and automations reaches the displays.
  - New options `mqtt` and `mqtt_url`.
- **Other ways to send:** the `had_message` event, the admin page's new
  Messages section (send, history, defaults) and `/api/messages`.
- Firmware 0.8 displays get message popups as their alert banner.
- `POST /api/displays/<id>/update?force=1` reinstalls the hub's firmware
  for a display even when it isn't newer (a rebuilt image).

## 0.8.0

- **Sound on the 9".** Alerts with a built-in sound (chime, doorbell,
  alarm, timer) and spoken messages from Home Assistant's text-to-speech,
  from the `had_alert` event or the admin page's Announce box. Each display
  has its own volume; quiet hours cap alerts at night.
- **Radio.** Internet radio and any audio stream: the hub converts it with
  ffmpeg (now in the add-on image) and the display buffers ~8 s, so WiFi
  hiccups are not heard. Stations are edited on the admin page (the `radio`
  option seeds them); `had_play` / `had_stop` from automations. Alerts pause
  the radio.
- **Tools**: a calculator, a speaker tile (volume, test sounds, radio) and a
  clock tile (timers with Sleep and Focus modes, alarms with radio and
  gentle wake, a stopwatch), all on the display. `had_timer` starts a timer.
- **The screen dims**: brightness, idle dimming (a touch wakes it without
  pressing anything), a night level by the sun, and optionally following a
  light sensor or waking on a motion sensor, per display. The 2.8"/3.5"
  backlights are now PWM too.
- Displays take the house's time zone from Home Assistant.
- Touch recovery also resets the I2C bus and finds the GT911 again if it
  comes back at its other address (seen during flash writes).
- Fixed: firmware images kept under their release names were offered but
  not served. The admin page now shows the hub's error messages.

## 0.7.1

- **Stock prices and exchange rates.** List symbols in the new `stocks`
  and `currencies` options (`INTU`, `USD/MXN`) and the hub makes entities
  for them (`stock.intu`, `fx.usd_mxn`). Show one as a plain tile (price
  and the day's change, green or red), a graph (a day, 5 days or longer)
  or a gauge. From Yahoo Finance every 5 minutes, about 15 minutes delayed.
  No firmware update needed.
- `scripts/ha-addon.py`: update, restart and read the logs of the add-on,
  and call its admin API through Home Assistant's login, from your own
  machine with a long-lived token.

## 0.7.0

- **Firmware updates over WiFi.** The admin page shows an **Update to …**
  button on each display the hub has newer firmware for, with progress
  while it installs (or set `auto_update` to do it as displays connect).
  The hub fetches the firmware released with its own version from GitHub
  (`firmware_download`), and you can upload builds of your own. Images
  carry their board, so one is never offered to another board.
- **Rollback.** New firmware is on trial until it reaches the hub. If it
  crashes, hangs or loses the network first, the display goes back to the
  old one, and the hub does not offer that version to it again.
- **Hangs restart the display.** A UI that stops for 10 s, or a starved
  CPU, now panics and restarts rather than leaving a frozen screen, and
  saves a crash report to flash (docs/ota.md says how to read it).
  Displays tell the hub why they last started; the hub logs crashes and
  hangs, and the admin page shows them.
- Firmware 0.7.0 has a new flash layout (two app slots and a crash report
  area), so it must be flashed by USB once. Settings are kept.
- `scripts/build-firmware.sh` also writes `…-app.bin` images (for updates),
  and builds the 9"'s merged image again (PlatformIO's esptool does not
  know the ESP32-P4).

## 0.6.1

- **Whole entity names.** Names can be up to 47 bytes (was 23). On light,
  switch, button and sensor tiles a long name wraps onto as many lines as
  the tile has room for, and the state line moves down below it instead of
  being drawn over. Firmware 0.6.1; older firmware still cuts names at 23.
- **Crowded pages on the 9".** A display 800 px or wider takes up to 18
  tiles a page (was 8) and 48 in all (was 24). The 9" shows a page with more
  than 8 tiles' worth as 4 x 3, or 6 x 3 past 12, drawn smaller so it still
  fits without scrolling; up to 8 looks as before. The small boards keep 8
  a page. The virtual display draws it the same way.
- Firmware 0.6.1 on the 9": ESP-Hosted's task stacks and SDIO buffers are
  now in PSRAM. They had used nearly all the internal RAM there is before
  the scheduler starts, so a small change elsewhere could make the board
  reset in a loop at boot. 120 KB more internal RAM is free.
- Firmware 0.6.1, touch: a GT911 that stops answering (it can wedge until
  reset) is now reset and set up again, every 3 s until it answers. Its
  driver's per-read error logs are off: they flooded the serial port and
  stalled the UI task, so the screen looked frozen.

## 0.6.0

- **Graph and gauge tiles.** A numeric sensor's tile can show its history as
  a line (1 hour to 7 days, from HA's recorder) or an arc dial with the
  good / warn / bad bands. Pick **Value / Graph / Gauge** on the tile's row.
- **Weather tiles** with a drawn icon, humidity and a daily forecast (from
  `weather.get_forecasts`, refreshed every half hour).
- **Media player tiles**: title, artist, previous / play-pause / next and
  volume. `media_player` entities can now go on a display.
- **Wide tiles** take two columns; graphs, weather, media and thermostats
  are wide by default. A **Wide** tick box on every tile.
- The **9" Elecrow CrowPanel Advanced ESP32-P4** (1024×600) is supported:
  four tiles across. The virtual display can show the 9" too (**Screen**).
- Protocol 2: the new kinds, `w` (columns), and `hist` and `fc` messages.
  Displays with older firmware get plain sensor tiles instead.
- A display holds at most 6 graph, gauge, weather and media tiles.
- Firmware 0.6.0: the new tiles; the 9" board (built with ESP-IDF:
  `BOARD=crowpanel_p4_9 scripts/flash.sh`).

## 0.5.0

- **Scenes**, kept by the hub. Make them in the admin page under
  **Scenes**: add lights, fans, covers, switches, locks and thermostats as
  they are now, adjust on/off, level, mode and target, or **Capture current
  state**. **Apply now** runs one; **Locked** stops displays saving over it.
- Each display gets a **scene strip** (up to 6 scenes) in its layout. The
  display shows it along the bottom of every page: tap to apply, hold to
  save the room into the scene. The scene that is on is highlighted, and
  goes out when something in it is changed by hand.
- Protocol: `scenes` in the layout, `active` and `note` from the hub,
  `scene` and `scene_save` from displays. Older firmware ignores them.
- Firmware 0.5.0: the scene strip, with tiles a little shorter when it is
  there; a confirm before saving over a scene; green notes.

## 0.4.1

- Admin page: a **Room, then device** grouping: each room (HA area) holds
  its devices as groups of their own, and its loose entities (helpers,
  scenes) directly. **Expand all** opens the devices inside rooms too.
- Copyright and MIT License notices on the admin page, the virtual display,
  the add-on documentation, and the display's Setup screen and web pages.

## 0.4.0

- Admin page: the House panel is now where tiles are added. Entities are
  grouped by device (or area, or type) in collapsible groups; **+ Add** puts
  one on the highlighted page and the list stays where it was.
- Search with several words, matched against name, device, area, entity id
  and type, ranked, highlighted, and with `-word` to exclude.
- Type filters (lights, switches, climate, scenes, sensors), and diagnostic
  and settings entities hidden by default.
- Home Assistant backend reads each entity's device and entity category
  from HA's registries. The mock house has devices too.

## 0.3.0

- Home Assistant backend: one WebSocket to HA (through the Supervisor as an
  add-on, or with a long-lived token anywhere else), reconnecting when HA
  restarts.
- Runs as a Home Assistant add-on, with the admin page in HA's sidebar.
- New entity types: fans, covers, locks, automations, sirens, humidifiers,
  scenes, scripts, buttons, numbers, selects, counters, people, device
  trackers, weather, sun and updates, plus more sensor and binary sensor
  classes (battery, CO, PM10, AQI, smoke, gas, problem...).
- Admin page: areas from HA, a filter for big houses, a connection banner.

## 0.2.0

- First hub: displays, layouts, the mock house and the virtual display.

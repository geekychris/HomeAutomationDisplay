# Display protocol (version 10)

How a display and the hub talk. The firmware (`components/hub/hub.c`), the
virtual display (`hub/had_hub/static/virtual.html`) and the hub
(`hub/had_hub/server.py`) all follow this page.

## Connecting

The display holds a WebSocket to the hub, at the first of:

1. an address saved on the display (`http://<name>.local/hub`),
2. `CONFIG_HAD_HUB_URL` from menuconfig,
3. whatever answers an mDNS query for `_hadisplay._tcp` (TXT `path` gives
   the WebSocket path, normally `/ws`).

Every message is one JSON object in a text frame, with its type in `t`.
Keys are short because the display parses them on a chip with ~50 KB free.

## Display → hub

**hello**: the first message, always.

```json
{"t":"hello","id":"cyd-a1b2c3","name":"home-display-a1b2c3","fw":"0.7.0","proto":2,"w":320,"h":240,"board":"cyd28",
 "ota":1,"rst":"power","up":9}
```

Since firmware 0.12.0 (protocol 8): the display takes `todo` tiles (`w` 4
is a whole page; `e` may be the entity and `#` and a hash, for a tile that
adds other lists) and the `todo` message, and sends `todo` when someone
ticks an item.

Since firmware 0.13.0 (protocol 9): `vid` is 1 on a display that plays
video, and the display takes `video` tiles and the `video` and `vstop`
messages, and sends `vid`. `vw`/`vh` are the largest picture it shows,
`vfps` the most frames a second, `vkb` the largest JPEG frame in KB it
takes, and `v444` 1 if it wants 4:4:4 JPEGs (the small boards). The hub
picks the stream's size and quality from these ([video.md](video.md)).

Since firmware 0.12.11: `tdi` is how many to-do items a tile holds (80 on
the 9", 12 on the small boards) and `mm` the largest message the display
takes in bytes (32768 on the 9", 8192 on the others). Without them the hub
sends at most 30 items in 8 KB.

Since firmware 0.10.0 (protocol 5): the display takes `calendar` tiles (`w`
4 is a whole page, `d` the days shown) and the `cal` and `signs` messages.

Since firmware 0.9.0 (protocol 4): the display takes `messages` tiles and
the `msgs`, `pop` and `unpop` messages below, and sends `ack`.

Since firmware 0.8.0 (protocol 3): `aud` is 1 on a display with a speaker,
and the display takes `calc`, `speaker` and `clock` tiles and the alert,
radio, timer and screen messages below.

Since firmware 0.7.0: `ota` says the display takes over-the-air updates
(the `ota` message below). `rst` is why it last started: `power`, `pin` (the
reset button), `restart`, `panic` (a crash), `task_wdt` / `int_wdt` / `wdt`
(a hang, caught by the watchdog), `brownout` (a power dip), `deepsleep` or
`other`. `up` is seconds since it started. `rb`, when present, is a firmware
version that was installed but did not work and was rolled back; the hub
does not offer that version to it again.

`proto` is the protocol version the firmware speaks. Version 2 (firmware
0.6.0) adds graph, gauge, weather and media tiles, wide tiles, and the
`hist` and `fc` messages. The hub sends a version 1 display only what it
knows: graph, gauge, weather and media tiles become plain sensor tiles, and
no `hist` or `fc` messages are sent. `w` and `h` are the screen size; the
hub sends wider screens (800 pixels and up) more points per graph.

`id` is fixed per device (from its MAC) and is how the hub knows which
layout it gets. A display the hub has not seen before is added with no
pages. If a display with the same id is already connected, the older
connection is closed.

**ota**: progress of a firmware update. `st` is `dl` (downloading, `pct`
done, about every 5 %), `ok` (written and checked; restarting into it) or
`fail` (with `msg`; the display keeps running the firmware it has).

```json
{"t":"ota","st":"dl","pct":40}
{"t":"ota","st":"fail","pct":12,"msg":"checksum mismatch"}
```

**ack**: someone acknowledged a message (protocol 4). The hub marks it
done everywhere. `{"t":"ack","id":"garage"}`

**del**: someone removed a message from the list (protocol 4), or `acked`:
the acknowledged ones. It goes from every display. `{"t":"del","id":"garage"}`

**say**: the speaker tile's speech test: the hub speaks `msg` back on this
display (an `alert` with speech). `{"t":"say","msg":"This is Kitchen."}`

**glance** (protocol 10): the glance screen's turn button: `s` seconds a
page from now on, 0 for paused. The hub saves it and sends the `glance`
message back. `{"t":"glance","s":30}`

**sign**: the Signs panel puts up a sign, a ready-made one (`preset`,
protocol 7) or a style (`style`, protocol 6), for `minutes` (0: until
ended), on every display. With `here` (protocol 10, only when the layout
has `"sh":1`) it goes on this display only, as the sign `here-<display id>`,
which the next one from here replaces.
`{"t":"sign","preset":"call","minutes":30,"here":1}`

**todo** (protocol 8): someone ticked (`done`) or unticked (`open`) an item
on a to-do tile. `e` is the item's list (one of the tile's `ce`), `i` the
item's id as the hub sent it. The hub only accepts lists on that display.
`{"t":"todo","e":"todo.had_sam_school","i":"b2f1","a":"done"}`

**vid** (protocol 9): how a video went. `st` is `play` (it started),
`end` (it reached the end), `stop` (someone stopped it, or a `vstop`) or
`fail` (with `msg`). `n` is the video's name. The hub fires
`had_video_done` in Home Assistant for `end`, `stop` and `fail`.
`{"t":"vid","st":"fail","n":"Well pump salt","msg":"no picture"}`

**act**: someone tapped something.

```json
{"t":"act","e":"light.kitchen","a":"toggle"}
{"t":"act","e":"light.kitchen","a":"bri","v":40}
{"t":"act","e":"climate.house_heater","a":"target","v":21.5}
{"t":"act","e":"climate.house_heater","a":"mode","v":"off"}
```

| `a` | For | `v` |
|---|---|---|
| `toggle`, `on`, `off` | light, switch | none |
| `bri` | light | the level, 0-100: brightness, fan speed or cover position (0 turns a light or fan off) |
| `target` | climate | temperature, clamped to min/max |
| `mode` | climate | one of the tile's `modes` |
| `press` | button, video | none; on a video tile, plays the video |
| `play` | media | none: play or pause |
| `next`, `prev` | media | none: skip a track |
| `vol` | media | the volume, 0-100 |

The hub turns each action into the Home Assistant service call that fits
the entity's domain; [entities.md](entities.md) lists them all.

The hub only accepts actions on entities that are on that display. The
display shows its guess straight away; the hub's next `state` confirms or
corrects it.

**scene**: apply a scene from the display's strip. `{"t":"scene","s":"s1ea214"}`

**scene_save**: save the room's current state into a scene on the strip
(after the person confirmed). `{"t":"scene_save","s":"s1ea214"}`. The hub
answers with a `note` ("Saved Evening") or, for a locked scene, an `error`.

A display can only use the scenes on its own strip; anything else gets an
`error`. See [scenes.md](scenes.md).

**ping**: optional; the hub answers `pong`. WebSocket pings also work.

## Hub → display

**layout**: what to show. Sent after hello and whenever the layout is
changed in the admin page.

```json
{"t":"layout","rev":7,"title":"Kitchen","pages":[
  {"n":"Lights","tiles":[
    {"e":"light.kitchen","k":"light","n":"Kitchen","dim":true},
    {"e":"switch.coffee_maker","k":"switch","n":"Coffee maker"}]},
  {"n":"Climate","tiles":[
    {"e":"climate.house_heater","k":"climate","n":"Heating"},
    {"e":"sensor.living_room_co2","k":"sensor","n":"CO2"}]}]}
```

With no tiles, `pages` is empty and `msg` says what to do
("Not set up yet..."). A page with `"rc":1` is the display's Recent page
(protocol 11, [recent.md](recent.md)): copies of tiles from its other
pages, and it says what it is for when it has none. Limits, enforced by
the hub: 6 pages (7 with the Recent page, protocol 11), 8 tiles a page,
24 tiles in all (18 a page and 48 in all for a display whose hello says it is
at least 800 px wide), names 47 bytes (firmware before 0.6.1 keeps 23), page
names 15, entity ids 63.

Tile kinds (`k`), and what each Home Assistant domain becomes, are in
[entities.md](entities.md):

| `k` | Draws | Tile fields |
|---|---|---|
| `light` | power symbol, on/off words, and a 0-100 slider if `dim` | `dim` |
| `switch` | power symbol, on/off words and a switch | |
| `sensor` | big value and unit, a line under it | |
| `climate` | a thermostat, two columns wide | |
| `button` | a symbol and a line of text; tap runs it | |
| `graph` | a numeric sensor's history as a line, the reading on top (proto 2) | `h`: hours shown |
| `gauge` | a numeric sensor as an arc dial with good/warn/bad bands (proto 2) | `lo`, `hi`: the range; `wn`, `bd`: the band edges, if any |
| `weather` | now, and a forecast on a wide tile (proto 2) | |
| `media` | title, artist, previous/play/next and volume (proto 2) | |
| `video` | a play symbol and the video's name; tap plays it (proto 9) | |

`ic` (optional, any kind) is a hint for the corner symbol: `fan`, `cover`,
`bell`, `lock`, `play`. Anything else, or none, is a power symbol.

`w` (optional, any kind, proto 2) is how many columns the tile spans: `2`
for a wide tile. Thermostats, graphs, weather and media are wide unless the
tile says otherwise. On a two-column screen a wide tile is a full row.

A display keeps the extra data of at most 6 graph, gauge, weather and media
tiles; the hub refuses layouts with more.

A display skips kinds it does not know, and ignores fields it does not
know, so new kinds and fields can be added without breaking older firmware.

**state**: one entity's live state. Sent for every tile after a layout, and
then whenever the entity changes. `ok` false means unavailable, and nothing
else is sent.

```json
{"t":"state","e":"light.kitchen","ok":true,"on":true,"bri":40}
{"t":"state","e":"cover.living_room_blind","ok":true,"on":true,"bri":60,"txt":"Open 60%"}
{"t":"state","e":"switch.coffee_maker","ok":true,"on":false}
{"t":"state","e":"lock.front_door","ok":true,"on":true,"txt":"Locked"}
{"t":"state","e":"sensor.living_room_co2","ok":true,"val":"812","unit":"ppm","lvl":1}
{"t":"state","e":"weather.home","ok":true,"val":"8.2","unit":"°C","lvl":0,"txt":"Partly cloudy"}
{"t":"state","e":"climate.house_heater","ok":true,"mode":"heat","modes":["off","heat"],
 "act":"heating","cur":19.4,"tgt":20.5,"min":7,"max":30,"step":0.5,"unit":"°C"}
{"t":"state","e":"script.good_night","ok":true,"on":false,"txt":"Run"}
```

| Field | Kinds | Meaning |
|---|---|---|
| `ok` | all | false: unavailable; nothing else is sent |
| `on` | light, switch, button | on / open / locked; for a button, running |
| `bri` | light | the level, 0-100 |
| `txt` | light, switch, sensor, button | words to show instead of the display's own ("Locked", "Open 60%", "Partly cloudy"); max 15 bytes |
| `val`, `unit` | sensor | already formatted text; max 11 and 7 bytes |
| `lvl` | sensor | the hub's judgement: 0 none, 1 good, 2 warn, 3 bad |
| `mode`, `modes`, `act`, `cur`, `tgt`, `min`, `max`, `step`, `unit` | climate | hvac mode, up to 4 modes, hvac action, temperatures |
| `num` | sensor (numeric), graph, gauge | the reading as a number, for drawing |
| `cond`, `hum`, `wind` | weather | HA's condition (`rainy`...), humidity %, wind as text ("14 km/h"); `val`, `unit`, `txt` as for a sensor |
| `st`, `ti`, `ar`, `vol`, `mute` | media | player state, title (47 bytes), artist (31), volume 0-100, muted; `on` is true while playing, and `val`/`txt` carry the state and title for older firmware |

The hub works `lvl` out from the sensor's device class (CO2 warns at 1000
ppm and is bad at 1500, battery warns at 20% and is bad at 10%...) or from
per-tile thresholds set in the admin page.

**Scenes in the layout.** When the display has scenes on its strip, the
layout also carries them, in order (up to 6; names up to 15 bytes; `lk` true
when the scene is locked against saving from a display):

```json
"scenes":[{"id":"s1ea214","n":"Evening","lk":false},{"id":"se32550","n":"Away","lk":true}]
```

Older firmware ignores the field, so it simply shows no strip.

**active**: which scene on the strip is on now (everything in it as the
scene says), or `""` for none. Sent after a layout that has scenes, and
whenever it changes. `{"t":"active","s":"s1ea214"}`. After a `scene`, the
display may guess the tapped scene is on; the hub corrects it if applying
failed.

**hist**: a graph tile's history. Sent after the layout, and again each
time a new point is due (every `h` hours divided by the number of points).
`v` holds evenly spaced points from `h` hours ago to now, oldest first:
each is the time-weighted mean of its slice, `null` where nothing is known.
48 points, or 96 on screens 800 pixels wide and up. The display draws the
latest `state`'s `num` as the last point, so the line moves between `hist`
messages.

```json
{"t":"hist","e":"sensor.living_room_temperature","h":24,"v":[19.2,19.4,null,19.9],"lo":19.2,"hi":19.9}
```

**fc**: a weather tile's forecast: up to five days of day name, Home
Assistant's condition, and the high and low. Sent after the layout and
every half hour.

```json
{"t":"fc","e":"weather.home","d":[{"d":"Mon","c":"rainy","hi":10,"lo":3},{"d":"Tue","c":"sunny","hi":12,"lo":4}]}
```

**note**: good news for a short message on screen, like `error` but not an
error. `{"t":"note","msg":"Saved Evening"}`

**identify**: show your id on screen for `s` seconds, so you can tell which
physical display is which. `{"t":"identify","s":10}`

**ota**: install this firmware. The display downloads `path` with HTTP GET
from the hub it is connected to (`http://<hub>:8390/fw/...`), writes it to
its spare app slot while hashing it, and checks the size, the SHA-256
(`sha`), that the image is for its chip, and that it carries its board's tag
(`HADBOARD:<board>`, from boards.c). Then it restarts into it. The new
firmware is on trial: it keeps itself once it gets a layout from the hub
(or after 5 minutes with the network up), and the bootloader goes back to
the old one after any reset before that.

```json
{"t":"ota","path":"/fw/crowpanel_p4_9-0.7.1.bin","ver":"0.7.1","size":1782512,"sha":"9f2c…"}
```

Protocol 3 adds to `layout`: `scr` (the screen, as in the `scr` message),
`tz` (the house's time zone as a POSIX TZ string, e.g.
`PST8PDT,M3.2.0,M11.1.0`) and, for a display with a speaker, `radio`: the
stations, each a name and the path of its stream on the hub
(`[{"n":"KEXP","p":"/stream/0.wav"}]`). Tiles of kind `calc`, `speaker` and
`clock` (and `messages`, protocol 4) open a tool on the display; older
firmware is not sent them.

**alert**: a banner (`ttl`, `msg`, for `s` seconds) and, on a display with
a speaker, a built-in sound `snd` (chime, doorbell, alarm, timer, or "")
and speech: a WAV at `path` on the hub, at `vol` % of the display's volume.

```json
{"t":"alert","snd":"doorbell","ttl":"Doorbell","msg":"Someone is at the front door","s":20,"vol":80,"path":"/audio/3fa1c2d4e5b6a798.wav"}
```

**msgs** (protocol 4): the display's message list, newest first, sent when
it connects and whenever the list changes. `sv` is the severity (0 info,
1 notice, 2 warning, 3 critical), `ts` when it was sent (Unix time), `ack`
1 if it needs acknowledging, `ad` 1 once it has been. At most 20, and the
message stays under 7 KB.

```json
{"t":"msgs","l":[{"id":"garage","sv":2,"ttl":"Garage","msg":"The door is open","ts":1796944793,"ack":1,"ad":0}]}
```

**pop** (protocol 4): show a message as a popup: the same fields, plus `s`
(seconds it stays up; 0: until answered), `snd` and `vol` (as for `alert`),
and `path` (speech, when asked for). When the display reconnects, the hub
sends the newest popups still waiting to be acknowledged again.

```json
{"t":"pop","id":"smoke","sv":3,"ttl":"Smoke alarm","msg":"Smoke in the hallway","ts":1796944800,"s":0,"ack":1,"snd":"alarm","vol":100}
```

**cal** (protocol 5): a calendar tile's events from today's midnight,
oldest first: `s`/`e` start and end (Unix time), `t` title, `l` place, `c`
which of the tile's calendars (`cn`, its names) for the colour, `a` 1 for
all day. Sent when the display connects, every 5 minutes and when the
calendar changes. At most 24.

```json
{"t":"cal","e":"calendar.family","cn":["Family","Work"],"l":[{"s":1796922000,"e":1796925600,"t":"Stand-up","l":"Kitchen","c":0,"a":0}]}
```

**todo** (protocol 8): a to-do tile's items: open ones by due date, then
done ones. `i` the item's id, `t` title, `d` due (Unix time; for `a` 1, the
date's midnight), `s` 0 open, 1 done, 2 done and waiting for a parent's OK,
`p` 1 important, `c` which of the tile's lists (`cn` names, `ce` entities)
for the colour and for ticks. Sent when the display connects, every 5
minutes and when a list changes. At most the display's `tdi` (30 if it
didn't say), and fewer if the message would be bigger than its `mm`: done
items go first, then the last open ones. `o` is how many items are open in
all, and `m` (when some were left out) how many open ones weren't sent, so
the tile counts them all and says "+ N more".

```json
{"t":"todo","e":"todo.had_sam_school","cn":["Schoolwork"],"ce":["todo.had_sam_school"],"l":[{"i":"b2f1","t":"Maths worksheet","d":1797235200,"a":1,"s":0,"c":0,"p":1}],"o":1}
```

**signs** (protocol 5): the signs on now for this display, oldest first;
it shows the last. Sent whenever that set changes (a sign starts, ends, is
added or taken down). `lay` 1 is a banner; `bg`/`fg`/`ac` colours as
numbers; `pl` 1 pulses; `end` (0: until cleared) lets the display take it
down by its own clock; each line `t` (with `[#rrggbb]…[/]` colour marks),
`z` size 0-4, `a` align 0-2, `c` colour (optional).

```json
{"t":"signs","l":[{"id":"onair","lay":0,"bg":8000267,"fg":16777215,"ac":16726832,"pl":1,"ttl":"ON AIR","end":1796950800,"snd":"","vol":100,"ln":[{"t":"Recording","z":3,"a":1}]}]}
```

**glance** (protocol 10, [glance.md](glance.md)): the glance screen, a
dashboard the display shows while nobody uses it. Sent after `layout`,
when its settings change, and (at most every 2 s) when something on it
changes. `on` 0 turns it off; `s` seconds per page (0: paused); `idle` seconds
untouched before it opens (0: only once, at start). `pg` are the pages,
laid out by the hub for this screen: each has a title `n` and columns
`col` of cards. A card has a title `h`, an on/off summary `ks`, rows `r`
(`n` name, `v` value, `u` unit, `l` level 1 warn / 2 bad, `x` a note such
as a thermostat's mode) and chips `k` (`n` name, `o` 1 when on). `i` on a row or chip is
its tile, counted from 0 through all the layout's pages: a tap opens it.

```json
{"t":"glance","on":1,"s":10,"idle":120,"pg":[{"n":"Living room, Garage","col":[[{"h":"Living room","ks":"1 of 2 on","r":[{"n":"Temperature","v":"68.5","u":"°F"}],"k":[{"n":"Lamp","o":1},{"n":"Ceiling","o":0}]}],[{"h":"Garage","r":[{"n":"Door","v":"Open","l":1}]}]]}]}
```

**unpop** (protocol 4): close that popup if it is showing; it was
acknowledged elsewhere, removed or expired. `{"t":"unpop","id":"smoke"}`

**play** / **stop**: the radio. `p` is a stream on the hub (a 16-bit PCM
WAV with no end), `n` its name, `vol` (optional) sets the display's volume.
`{"t":"play","p":"/stream/0.wav","n":"KEXP"}`, `{"t":"stop"}`

**video** / **vstop** (protocol 9): play a video full screen, or stop
it. `p` is the stream: a path on the hub (`/video/<id>.avi?...`, an AVI of
MJPEG frames and, for a display with `aud`, 32 kHz mono 16-bit PCM) or a
full http(s) URL. `n` its name, `w`/`h` the picture size, `vol`
(optional) the volume. The virtual display also gets `src`, the original
URL, and plays that in the browser. A new `video` replaces the one
playing.
`{"t":"video","p":"/video/3f2a9c.avi?w=1024&h=592&fps=20&q=6&s=420&a=1","n":"Intro","w":1024,"h":592,"vol":70}`,
`{"t":"vstop"}`

**timer**: start a timer of `s` seconds called `n`. `{"t":"timer","s":720,"n":"Pasta"}`

**scr**: the screen: `b` brightness while in use, `dim` after `idle`
seconds untouched (0: never). Any of them. `{"t":"scr","b":60}`

**wake**: full brightness now (motion in the room). `{"t":"wake"}`

**error**: something went wrong, for a short message on screen.
`{"t":"error","msg":"climate.house_heater has no mode 'cool'"}`

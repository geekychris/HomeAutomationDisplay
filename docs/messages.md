# Messages

Messages are notes for the people in the house: "The garage door is open",
"Water under the sink", "The washing is done". A display can show them in
two ways:

- **The list.** Put a **Messages** tile (`tool.messages`) on a page. It
  shows how many messages need acknowledging, or how many are new. Its text
  is coloured by the most severe one. Tap it for the list, newest first,
  with a coloured stripe for severity. Scroll it, and acknowledge messages
  from there.
- **A popup.** A card over whatever is on the screen, coloured by severity,
  with **Acknowledge** (if the message needs it) and **Later** / **Close**.
  It wakes a dimmed screen. It stays for its `seconds`; 0 keeps it up until
  someone answers.

Messages need firmware 0.9.0. Older firmware shows popups as its alert
banner and has no list.

## Severity and the defaults

Each message has a severity: **info**, **notice**, **warning** or
**critical**. A severity has defaults, which you change on the admin page
(**Messages → Defaults by severity**):

| | Pops up | For | Needs acknowledging | In the list | Sound |
|---|---|---|---|---|---|
| info | no | 10 s | no | yes | none |
| notice | yes | 15 s | no | yes | chime |
| warning | yes | 60 s | yes | yes | chime |
| critical | yes | until answered | yes | yes | alarm |

A message can override any of them. For example, `"list": false` makes a
popup that doesn't stay in the list, and `"popup": false` adds a message to
the list quietly. A critical popup that needs acknowledging repeats its
sound every 10 seconds until someone answers, for up to 10 minutes.

## Acknowledging

Acknowledging on any display acknowledges the message everywhere: the hub
closes its popup on the other displays and marks it done in every list.
Then:

- Home Assistant gets a `had_message_ack` event with `id`, `title`, `text`,
  `severity` and `by` (the display's name, "admin page" or "mqtt").
- MQTT gets `had/message/<id>/ack`.

So an automation can, for example, stop a siren once someone has seen the
message.

## Removing

On a display, open the Messages tile:

- **✕** on a message removes it.
- **Clear acknowledged** at the top removes the ones that are done.

Like acknowledging, removal is shared: the message goes from every
display. You can also remove messages from:

- the admin page (✕ on a message, **Clear acknowledged**, **Clear all**);
- MQTT (`had/clear` with an id, `acked` or `all`);
- the API (`DELETE /api/messages/<id>`).

A message with `expires` removes itself.

**Later** (or **Close**) only closes the popup on that display. The message
stays in the list, still waiting. A display that was off or restarting gets
the newest waiting popups again (up to 3) when it reconnects.

## Sending a message

[sending.md](sending.md) has every way to send, with examples, how to
address one, several or all displays, the `scripts/had-send.py` command
line and ready-to-paste Home Assistant scripts.

All of these take the same fields:

| Field | |
|---|---|
| `text` | the message (up to 139 characters) |
| `title` | optional, shown larger (up to 31) |
| `severity` | info, notice, warning, critical (default info) |
| `displays` | a display's id or name, a list of them, or leave it out for all |
| `popup`, `seconds`, `ack`, `list`, `sound` | override the severity's defaults; `sound` is chime, doorbell, alarm, timer or none |
| `volume` | 0-100, of the display's own volume (default 100) |
| `speak` | true: say it too, with Home Assistant's text-to-speech (displays with a speaker) |
| `id` | optional. Sending a message with the id of one already there replaces it and asks for acknowledgement again, so "garage still open" stays one entry |
| `expires` | optional: seconds until it goes away by itself |

### From Home Assistant's own UI and automations

With MQTT working (see below), the hub adds a **Display Hub** device to
Home Assistant. It has:

- a notify entity, **Message to all displays**, and one for each display
  (**Message to Kitchen**, …);
- a sensor, **Unacknowledged messages** (its attributes also hold the
  count and the latest message);
- a button, **Acknowledge all messages**.

Use them like any other notify entity: in Developer tools → Actions, in an
automation or script, or from a dashboard button.

```yaml
action: notify.send_message
target:
  entity_id: notify.display_hub_message_to_all_displays
data:
  message: "warning: The garage door is open"
```

A notify entity can only send text. Put the severity in front (`info:`,
`notice:`, `warning:`, `critical:`, or `[warning]`), or send a whole JSON
message as the text to set everything else.

Or fire the `had_message` event. It doesn't need MQTT and takes every field:

```yaml
# an action in an automation or script
- event: had_message
  event_data:
    id: garage
    title: Garage
    text: The garage door has been open for 10 minutes
    severity: warning
    displays: [Kitchen, Hall]
    expires: 3600
```

In Developer tools → Events, fire `had_message` with the same data to try it.

### From MQTT

```sh
mosquitto_pub -t had/message -m 'warning: Garage door open'
mosquitto_pub -t had/message/kitchen -m '{"title":"Dinner","text":"Ready in 5","severity":"notice"}'
mosquitto_pub -t had/ack -m garage          # or: all
mosquitto_pub -t had/clear -m acked         # an id, acked or all
```

| Topic | |
|---|---|
| `had/message` | a message for every display (JSON, or text with an optional severity in front) |
| `had/message/<display>` | for one display, by id or name |
| `had/ack` | acknowledge a message id, or `all` |
| `had/clear` | remove a message id, `acked` or `all` |
| `had/message/<id>/ack` | published by the hub when someone acknowledges |
| `had/messages/state` | published, retained: `{"unacked", "count", "latest"}` |
| `had/status` | `online` / `offline` (retained; the hub's last will) |

Don't publish messages with *retain*. The hub ignores retained ones, or
they would come back every time it starts.

### From the admin page and the hub's API

The admin page's **Messages** section sends messages (the options start
from the severity's defaults), shows the history with who acknowledged
what, and edits the defaults.

```
GET    /api/messages                  the messages, newest first, and the defaults
POST   /api/messages                  send one (the fields above)
POST   /api/messages/<id>/ack         acknowledge (<id> may be "all")
DELETE /api/messages/<id>             remove one
DELETE /api/messages?which=acked      remove the acknowledged ones (or which=all)
PUT    /api/messages/defaults         {"warning": {"seconds": 120}, ...}
```

## Signs

A sign is a big formatted notice, for example **QUIET · ON AIR · Recording
until 15:30**. It stays on the displays while it's on. Signs need firmware
0.10.0.

- **Full screen** (`"layout": "full"`) covers the screen. A tap shrinks it to
  a banner across the top, so the panel can still be used. After a minute
  untouched it grows back.
- **A banner** (`"layout": "banner"`) is only ever the strip.
- **Popups and messages stay on top.** With several signs on, the newest
  shows.
- **The time frame:**
  - `from` and `until` show and hide a sign by themselves. They take a time
    of day (`"15:30"`: today, or tomorrow if already past), an ISO
    date-time, or a Unix time.
  - `minutes` is an alternative to `until`.
  - With neither, the sign stays until it's cleared.
  - The display also takes a sign down at its end time by its own clock, so
    it goes on time even if the hub doesn't.

A sign is a message with `"type": "sign"`. It goes through the same routes
(the `had_message` event, MQTT `had/message`, a notify entity given JSON,
`POST /api/messages`, and the admin page's **Signs** section, which has a
preview):

```json
{"type": "sign", "id": "onair", "style": "on_air",
 "text": "Recording in progress\nPlease keep it [yellow]quiet[/] until {until}",
 "until": "15:30", "displays": ["Studio door"]}
```

| Field | |
|---|---|
| `preset` | a [ready-made sign](#ready-made-signs)'s key; it fills in what isn't given |
| `style` | `on_air` (dark red, pulsing border, "ON AIR"), `quiet` ("QUIET PLEASE"), `call`, `focus`, `grumpy`, `info`, `warning`, `success`, `dark` |
| `title` | the big top line; each style has one (empty for none) |
| `text` | up to 4 lines, separated by `\n` |
| `lines` | instead of `text`: `[{"text", "size", "colour", "align"}]`. `size` is small, body, medium, large or huge; `align` is left, center or right |
| `layout` | `full` (default) or `banner` |
| `from`, `until`, `minutes` | the time frame, as above |
| `bg`, `fg`, `accent`, `pulse` | override the style's colours (a name or `#rrggbb`) and pulsing border |
| `sound` | play once when it appears (default none) |
| `id` | to replace it, or take it down |

In the text:

- `[red]words[/]` colours part of a line. Use a colour name (red, orange,
  yellow, green, teal, blue, purple, pink, white, grey) or `[#rrggbb]`.
- `{until}` and `{from}` become times like 15:30.

### Ready-made signs

The hub keeps a list of ready-made signs:

| Key | Sign |
|---|---|
| `onair` | ON AIR: recording in progress (red, pulsing) |
| `call` | ON A CALL (purple) |
| `focus` | TRYING TO FOCUS (teal) |
| `grumpy` | GRUMPY: do not enter (brown and orange) |
| `dnd` | DO NOT DISTURB |
| `meeting` | IN A MEETING: back at … |
| `quiet` | QUIET PLEASE: someone is sleeping |
| `away` | BACK SOON: back at … |
| `welcome` | WELCOME: come on in |

To use them:

- **On a display:** a Signs tile's panel lists them. **Put one up on**
  chooses **Every display** or **This display** (firmware 0.14.0). Tap a
  sign, then how long: 15 minutes, 30 minutes, 1 hour, 2 hours or until
  ended.

  ![A display's Signs screen](images/panel-signs.png)

- **From Home Assistant:** give the key instead of the details, for example
  `{"preset": "call", "minutes": 45}`, with the `had_message` event, a
  notify entity or MQTT. Anything else you add overrides the preset, such
  as `"displays"` or `"text"`.
- **On the admin page:** **Signs** has a button for each one, which fills
  in the form. The form's display list sends it to every display or one.

  ![The Signs section of the admin page](images/admin-signs.png)


You can change the list on the admin page (**Signs → Ready-made signs**):
add your own (up to 12), change the wording or style, remove some, or go
back to the built-in ones. Displays get the new list straight away.

Each ready-made sign has the id `sign-<key>`, so putting the same one up
again replaces it rather than adding a second.

When a sign has no end time, lines containing `{until}` are left out, so
"until ended" never reads "until" followed by nothing.

### Hiding and ending a sign

**On a display:**

- **Hide** on the banner hides the sign on that display only. It stays on
  the others, and ends at its own time.
- **End** takes it down on every display. Tap it twice: the first tap asks
  "End for all?".
- **A Signs tile** (`tool.signs`, firmware 0.10.1) shows the sign that's
  on, or "· hidden". Tap it for:
  - every sign on now, each with **Show** (brings a hidden one back),
    **Hide** and **End**;
  - quick starts: **On air** for 30 minutes, 1 hour or until ended, and
    **Quiet** for 30 minutes or 1 hour. These go to every display.

**Elsewhere:** send `{"id": "onair", "clear": true}`, publish its id to
`had/clear`, or use ✕ on the admin page.

A sign doesn't go in the message list and needs no acknowledging, unless
you give it `"list": true` or `"ack": true`.

[Calendar rules](calendars.md#signs-from-a-calendar) can show a sign while
a matching event is on.

## MQTT setup

As a Home Assistant add-on, the hub uses the **Mosquitto broker** add-on by
itself: Home Assistant gives it the broker's address and a login, so there
is nothing to set. Without Mosquitto, the hub works as before; the add-on's
log says it is waiting for a broker, and the admin page shows the MQTT
status under Messages.

Options:

- `mqtt` (default on) turns it off.
- `mqtt_url` points at another broker: `mqtt://user:password@host:1883`.

On its own, run the hub with `--mqtt mqtt://…` (or `HUB_MQTT`).

Home Assistant's MQTT integration must be set up for the Display Hub device
to appear. With the Mosquitto add-on it usually is already.

## Limits

- **How many are kept.** The hub keeps the last 100 messages (in
  `messages.json` beside the layouts). A display's list shows the newest
  20.
- **Removed displays.** A display that's removed keeps its notify entity in
  Home Assistant until you delete it there (Settings → Devices → Display
  Hub).

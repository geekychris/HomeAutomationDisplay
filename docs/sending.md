# Sending to the displays

How to send messages and signs to every display, one, or several, from the
command line, Home Assistant, MQTT or the admin page. What messages and
signs are, their severities, styles and options, is in
[messages.md](messages.md).

## Which displays

Every message and sign has a `displays` field:

| `displays` | Goes to |
|---|---|
| left out, `"all"` | every display |
| `"Kitchen"` | one display: its name (any capitalisation) or its id (`p4-e1a46f`) |
| `["Kitchen", "Hall"]` | several |
| `"Kitchen, Hall"` | several, as one string |

A display's **name** is the one set on the admin page (Displays → the
display → Name). A display with no name there answers to its own name, such
as `home-display-4e7640`, and always to its **id**, which is printed on the
screen by the admin page's **Identify** button.

To see every display and its name:

```sh
scripts/had-send.py displays
```

Each display has its own notify entity in Home Assistant
(`notify.display_hub_message_to_<name>`), and
`notify.display_hub_message_to_all_displays` reaches every display.

A message for a display that is off waits for it. The display gets its list
and any popups still waiting to be acknowledged when it reconnects, and the
signs that are on.

**Name the displays short.** Something like "Kitchen" or "Office" is easier
to send to than "Big 9 inch living room display". The name is also the
display's title on screen.

## From a menu: scripts/had.py

```sh
export HA_TOKEN_FILE=~/.homeassistant/homeassistant_belmont.txt
scripts/had.py          # -n: show what it would send, and send nothing
```

It asks what you want to do: send a message, put up a sign, take one down,
update a calendar, or list the displays. Then it asks the questions that
action needs, with defaults in brackets, and lets you pick displays by
number. It runs `scripts/had-send.py` and prints the command it ran, so
you can copy it into your own scripts.

## From the command line: scripts/had-send.py

The script needs Python 3.8+ and nothing else. It needs a Home Assistant
long-lived access token (your profile → Security), and sends through Home
Assistant, so it works wherever Home Assistant is reachable.

```sh
export HA_TOKEN_FILE=~/.homeassistant/homeassistant_belmont.txt   # or HA_TOKEN=...
export HA_URL=http://homeassistant.local:8123                     # the default

# Messages
scripts/had-send.py message "Dinner is ready"                          # every display
scripts/had-send.py message "Dinner is ready" -s notice --to Kitchen
scripts/had-send.py message "Water under the sink" -t Leak -s critical --to Kitchen --to Hall
scripts/had-send.py message "Washing done" --to "Kitchen, Office" --no-popup
scripts/had-send.py message "Garage still open" -s warning --id garage   # sending again replaces it

# Signs
scripts/had-send.py sign --preset call --minutes 45                    # ready-made, every display
scripts/had-send.py sign --preset onair --until 15:30 --to Office
scripts/had-send.py sign --preset grumpy                               # until taken down
scripts/had-send.py sign "Recording|until {until}" --style on_air --minutes 30 --banner
scripts/had-send.py presets                                            # the ready-made signs

# Taking down
scripts/had-send.py clear sign-call                                    # a ready-made sign: sign-<key>
scripts/had-send.py clear garage                                       # a message, by its --id

# Calendars (shown by calendar tiles as calendar.had_<name>)
scripts/had-send.py calendar studio --add "Recording" --start 15:00 --minutes 90 --location "Booth 1"
scripts/had-send.py calendar studio --add "Holiday" --start 2026-12-24   # all day
scripts/had-send.py calendar studio --file ~/Downloads/studio.ics      # replace every event
scripts/had-send.py calendar studio --drop Recording                   # remove by title
scripts/had-send.py calendar studio --show                             # list, send nothing
scripts/had-send.py calendar studio --delete

scripts/had-send.py -n message "test" --to Kitchen                     # print, don't send
scripts/had-send.py message --help                                     # every option
```

The script checks severities, styles and sizes before sending, because
Home Assistant accepts any event and can't report the hub's errors back.
It also accepts common names for severities: `error` and `alert` mean
critical, `warn` means warning, and `ok` means info.

`calendar` keeps each calendar on your computer, in
`~/.config/had/calendars/<name>.json` (or `$HAD_CALENDARS`), and sends the
whole calendar each time. It publishes the calendar, retained, to MQTT
topic `had/calendar/<name>` through Home Assistant's `mqtt.publish`
service, so the same token works. Events that ended over a day ago are
dropped. In an `.ics` file, times with a time zone (`TZID`) are read in the
house's time zone, and repeating events appear only once.

## From Home Assistant

### Scripts with a form

[examples/ha-scripts.yaml](../examples/ha-scripts.yaml) has three scripts.
Add them to Home Assistant by pasting the file into `scripts.yaml` (with the
File editor or Studio Code Server add-on) and reloading scripts. Each one
then has a form under Settings → Scripts, and can be put on a dashboard as
a button or used in automations.

| Script | Fields |
|---|---|
| **Send display message** (`script.display_message`) | message, title, severity, displays |
| **Show display sign** (`script.display_sign`) | sign (ready-made or custom), minutes (0: until taken down), custom text/title/style, banner, displays |
| **Take down display sign** (`script.display_sign_clear`) | which sign |

In an automation:

```yaml
- action: script.display_message
  data:
    text: The garage door has been open for 10 minutes
    severity: warning
    displays: [Kitchen, Hall]
- action: script.display_sign
  data:
    preset: call
    minutes: 45
    displays: [Office]
```

A custom sign with no title shows no title, rather than its style's.

### The event

The scripts fire `had_message`, which takes every field (see
[messages.md](messages.md#sending-a-message)):

```yaml
- event: had_message
  event_data:
    text: Dinner is ready
    severity: notice
    displays: [Kitchen, Office]
- event: had_message
  event_data:
    preset: onair
    until: "15:30"
    displays: Office
- event: had_message          # take a sign or message down
  event_data:
    id: sign-onair
    clear: true
```

The same event works through Home Assistant's REST API, which is what the
command-line script uses:

```sh
curl -s -X POST http://homeassistant.local:8123/api/events/had_message \
  -H "Authorization: Bearer $(cat ~/.homeassistant/homeassistant_belmont.txt)" \
  -H "Content-Type: application/json" \
  -d '{"text": "Dinner is ready", "severity": "notice", "displays": ["Kitchen", "Office"]}'
```

### Notify entities

For quick messages, Home Assistant's own notify action:

```yaml
- action: notify.send_message
  target:
    entity_id:
      - notify.display_hub_message_to_kitchen
      - notify.display_hub_message_to_office
  data:
    message: "warning: The garage door is open"
```

A notify entity sends only text. Put the severity in front (`warning:`),
or send a whole JSON message as the text.

## From MQTT

```sh
mosquitto_pub -h homeassistant.local -u USER -P PASS -t had/message -m 'notice: Dinner is ready'
mosquitto_pub -h homeassistant.local -u USER -P PASS -t had/message/kitchen -m '{"preset": "call", "minutes": 30}'
mosquitto_pub -h homeassistant.local -u USER -P PASS -t had/message -m '{"text": "Hi", "displays": ["Kitchen", "Office"]}'
mosquitto_pub -h homeassistant.local -u USER -P PASS -t had/clear -m sign-call
```

`had/message/<display>` reaches one display. For several, use `had/message`
with `"displays"` in the JSON. The login is one the Mosquitto add-on knows:
a Home Assistant user, or one in the add-on's `logins` option. More topics
are listed in [messages.md](messages.md#from-mqtt).

## From the admin page

Under **Messages** and **Signs**, the forms send to every display or to the
one you pick. The ready-made sign buttons fill in the sign form.

## When nothing appears

1. **Check what the hub said.** Home Assistant answers "Event had_message
   fired" for any event, even one the hub then refuses. The hub logs the
   reason:

   ```sh
   scripts/ha-addon.py logs --grep had_message
   ```

   Common reasons:
   - a severity other than info, notice, warning or critical;
   - a style or ready-made sign it doesn't know;
   - a sign with no text and no title.
2. **Check the name.** A name that matches no display sends to nobody, and
   doesn't fail. Check it with `scripts/had-send.py displays`.
3. **Check the severity.** An `info` message doesn't pop up: it only goes
   in the Messages list. Use `notice` or higher for a popup.
4. **Check the display is connected and recent enough.** Use
   `scripts/ha-addon.py api GET /api/displays`. Signs need firmware 0.10.0,
   and ready-made signs on the Signs tile need 0.11.0.

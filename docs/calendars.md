# Calendars

A calendar tile shows a day's events, focused on what is on now. It needs
firmware 0.10.0.

- **A normal tile** shows the event on now, with a bar showing how far
  through it is and "until 15:30 · 25 min left", and the next event. With
  nothing on, it shows the next event and how soon it starts.
- **A wide tile** lists the day:
  - Times, titles and places, each with a stripe in its calendar's colour.
  - The event on now is highlighted with its progress, and finished ones
    fade.
  - It scrolls so the event on now is at the top.
- **A whole-page tile** (tick **Whole page** on the admin page) is that
  list, filling the page, in bigger type.
- **Tapping any calendar tile** opens the list full screen, for at least
  three days.

On the admin page, a calendar tile's options are:

- **Days:** today, or 2, 3, 5 or 7 days, each with its own heading.
- **Whole page.**
- **+ another calendar:** up to three more calendars on the same tile, each
  in its own colour, for example a family calendar and a work calendar.

The hub keeps each calendar for 5 minutes and sends the tile again when an
event starts or ends. The display redraws every minute so "now" moves on.

## Where the events come from

### Home Assistant calendars

Any `calendar.*` entity works:

- Google Calendar
- CalDAV (iCloud, Nextcloud, Fastmail and others)
- Office 365 / Outlook
- Home Assistant's own **Local Calendar**
- and other calendar integrations

Add the integration in Home Assistant (Settings → Devices & services → Add
integration). Its calendars then appear in the hub's entity list like
anything else; put one on a display.

### From outside Home Assistant

Anything can push a calendar to the hub. It becomes an entity
`calendar.had_<name>` that tiles and rules use like any other.

```sh
# MQTT (retained is fine: it is the calendar as it is now). An empty payload removes it.
mosquitto_pub -r -t had/calendar/studio -m '{"name": "Studio", "events": [
  {"start": "2026-12-10T15:00:00-08:00", "end": "2026-12-10T16:30:00-08:00",
   "summary": "Recording: episode 12", "location": "Booth 1"}]}'

# or HTTP (the hub's API, through Home Assistant's ingress or with lan_admin on)
curl -X PUT http://<hub>:8390/api/calendars/push/studio -H 'Content-Type: application/json' -d @events.json
curl -X DELETE http://<hub>:8390/api/calendars/push/studio
```

Each push replaces the whole calendar, with up to 200 events.

From a laptop, `scripts/had-send.py calendar` (or the menu,
`scripts/had.py`) adds and removes events one at a time, or loads an
`.ics` file, and pushes the result through Home Assistant. See
[sending](sending.md#from-the-command-line-scriptshad-sendpy).

An event's `start` and `end` can be any of:

- an ISO date-time; without an offset, the house's time zone is used;
- a date (`"2026-12-10"`), for an all-day event;
- Google's `{"dateTime": …}` / `{"date": …}`;
- a Unix time.

Without an `end`, an event lasts an hour (all-day events, a day). The title
comes from `summary` or `title`.

## Signs from a calendar

Rules on the admin page (**Calendars**) put up a [sign](messages.md#signs)
while a matching event is on. Each rule has:

- **Calendar:** which calendar to watch.
- **Title contains:** the text to match, ignoring case. Empty matches any
  event.
- **Style:** on air, quiet, info, warning, success or dark.
- **Text:** the sign's lines, separated by `|`. `{title}` is the event's
  title and `{until}` its end time.
- **Layout:** full or banner.

For example, a rule for the "Studio" calendar matching `recording`, in the
on-air style, with the text `{title} | until {until}`, shows ON AIR during
every recording. The sign goes away when the event ends, or when the event
is moved or cancelled (the hub checks every 30 seconds). All-day events
never trigger a rule.

## Limits

- **How many events a tile gets:** 24 on the 9", 12 on the small boards.
  With more than that, finished events are left out first.
- **Calendar tiles per display:** 4 on the 9", 2 on the small boards.
  Tiles that show the same calendar share its events.
- **Older firmware** (before 0.10.0) doesn't get calendar tiles.

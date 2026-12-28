# The Recent page

A display can have a page of the tiles people use most on it: the Kitchen
light, the garage door, the coffee maker, whatever that display is used
for. Each display learns on its own, from its own taps, and only ever shows
tiles it already has.

![The Recent page on a 9" display](images/panel-recent.png)

## Turning it on

In the admin page (**Displays** in Home Assistant's sidebar), open the
display, then **Screen & sound**:

![The Recent page settings in Screen & sound](images/admin-screen-and-sound.png)


- **Recent page**: on or off.
- **called**: its name on the display (up to 15 characters).
- **where**: first page, after any of the display's pages, or last.
- **tiles**: a screenful (8 on the 7" and 9", 4 on the small boards), or
  4, 6, 8 or 12.
- **Start over**: forget what the display has learned.

The line under it says what is on the page now.

The same settings over HTTP: `PUT /api/displays/<id>/settings` with
`{"recent": {"on": true, "at": 0, "n": 0, "name": "Recent"}}` (`at`: 0
first, 1 after the first page, a large number last; `n`: 0 for a
screenful). `POST /api/displays/<id>/recent/forget` starts it over.

## What it learns from

Every action sent from that display: switching a light or switch, setting
a brightness, a target temperature or a cover, pressing a button, playing
media or a video. Opening a tool (clock, calculator) or looking at a
sensor's graph does not count. Changes made elsewhere (the Home Assistant
app, voice, automations) do not count either.

Each tap adds one to a tile's score, and scores halve every week, so what
is used now soon outranks what was used a lot last month.

## It does not move under your finger

The page changes only when the display has had no taps for 2 minutes. A
new tile joins at the next such moment while there is room; once the page
is full, its order changes at most once an hour. A tile taken off the
display leaves the page at the next quiet moment. The order is saved, so a restart of the
add-on does not reshuffle it.

So a tile you have just used is not on the page straight away: it appears
about 2 minutes after the last tap on that display.

Until something has been used the page says so ("The tiles you use most on
this display will show up here").

## Limits

- The Recent page is a seventh page with firmware 0.15.0. Older firmware
  holds six pages, so on a display that already has six it does not
  appear until the firmware is updated.
- It counts toward the display's tile limit (24, or 48 on the 7" and 9"),
  and toward the 6 graph, gauge, weather and media tiles: past either, it
  shows fewer tiles.
- The glance screen's taps still open a tile on its own page, not its copy
  on the Recent page.
- Scores are kept in `recent.json` next to the layouts.

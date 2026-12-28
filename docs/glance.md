# The glance screen

A display can show a dashboard while nobody is using it: pages of cards
with the readings of its sensors and a compact view of what is switched
on, turning every few seconds. A tap goes to the usual tiles; after a while
left alone, or with the list button in the tiles' top bar, it comes back.

![The glance screen on a 9" display](images/panel-glance.png)

```
 Living room, Garage                               1 / 2   18:42
 ┌───────────────────────────────┐ ┌───────────────────────────────┐
 │ Living room        1 of 4 on  │ │ Garage      0 of 1 on, locked │
 │ Temperature           68.5 °F │ │ Door                     Open │
 │ Humidity                 41 % │ │ Freezer             -0.4 °F   │
 │ [Lamp] [Ceiling] [Fan] [TV]   │ │ [Heater] [Side door]          │
 └───────────────────────────────┘ └───────────────────────────────┘
```

Readings are rows: name on the left, value on the right, amber or red when
a sensor's warn/bad levels say so. Lights, switches, fans, covers, locks
and the like are chips: lit amber when on (open, unlocked), grey when off,
and the card says how many are on.

## Using it

- **Tap a reading or a chip** to open the page with its tile, outlined for
  a moment. A chip never switches anything by itself: use the tile.
- **Tap anywhere else** to go to the tiles as you left them.
- **The list button** in the tiles' top bar (there whenever the glance
  screen is turned on for the display) opens it again.
- **The turn button** (`10s`) at the top steps through 5, 10, 15, 30 and
  60 seconds a page, then paused. The hub keeps the choice.
- **Swipe** left or right to turn the page yourself, paused or not.

## Turning it on

In the admin page, open a display, then **Screen & sound**, and tick
**Glance screen**:

![The Glance screen settings in Screen & sound](images/admin-screen-and-sound.png)


- **group by**: *room* (one card per Home Assistant area; entities with no
  area go on "Other"; a room's name is dropped from the front of its
  entities' names, so "Living room lamp" is "Lamp") or *type of sensor*
  (Climate, Temperature, Humidity, Air quality, Doors & windows, Motion,
  Weather, Lights, Switches, Fans, Covers, Locks, Sensors).
- **next page every**: seconds per page (3 to 600; 0 is paused).
- **back to it after**: minutes untouched before it opens again. *Never*
  opens it only when the display starts, and with its button.

Or with the API: `PUT /api/displays/<id>/settings` with
`{"glance": {"on": true, "by": "room", "s": 10, "idle_min": 2}}`.

## What is on it

The entities on the display's own pages, each once, with the names given
there. Tools (calculator, clock, speaker...), calendars, to-do lists,
media players, videos, scenes, scripts and buttons are left out, as are
entities Home Assistant says are unavailable. To leave something off the
glance, take it off the display's pages.

The hub lays the pages out for the display's screen: two columns on the
larger screens (480x320 and up), one on the 2.8". A card too tall for a
column carries on in a second one ("Living room (more)"). Up to 8 pages.

## Notes

- Needs firmware 0.14.0 (protocol 10). Older firmware is sent nothing.
- The glance updates within about 2 seconds of a change.
- Alerts, messages, signs and the video player still appear over it.
- It does not open while something is open over the tiles (a tool, a
  list, a sign) or while Setup is showing.
- When the screen is dimmed, the first tap only wakes it; the next one
  goes to the tiles.
- Message format: [protocol.md](protocol.md), `glance`.

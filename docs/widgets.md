# Graphs, gauges, weather and media

Firmware 0.6.0 and hub 0.6.0 add four richer tiles. They work on every
board, and are at their best on the 9" CrowPanel, where four tiles fit
across.

```
 ┌──────────────────────────────────────────────────────────────┐
 │ <  Hall                                         18:45  o     │
 │ ┌───────────────────────────┐ ┌────────────┐ ┌────────────┐  │
 │ │ Living room temp    20.4°C│ │ CO2        │ │ Humidity   │  │
 │ │   /\/\__     __/\_/^      │ │   ╭───╮    │ │   ╭───╮    │  │
 │ │         \___/             │ │  ( 824 )   │ │  ( 49  )   │  │
 │ │ 18.2 - 20.6  24h          │ │    ppm     │ │     %      │  │
 │ └───────────────────────────┘ └────────────┘ └────────────┘  │
 │ ┌───────────────────────────┐ ┌───────────────────────────┐  │
 │ │ Weather     Sat  Sun  Mon │ │ Living room speaker       │  │
 │ │  ☁ 8.2 °C    ☀    ☀    ⛅  │ │ Blue in Green             │  │
 │ │ Partly cloudy 12°  10° 13°│ │ Miles Davis               │  │
 │ └───────────────────────────┘ │ ⏮  ⏯  ⏭  ───────o──       │  │
 │                               └───────────────────────────┘  │
 │ (Evening) ( Bright ) ( Away )                                │
 └──────────────────────────────────────────────────────────────┘
```

## Setting them up

In the hub's admin page, open the display and add tiles as usual. Then, on
each tile's row:

- **Numeric sensors** (and `input_number`, `number`, `counter`) have a
  **Value / Graph / Gauge** choice.
  - **Graph**: pick how far back it goes: 1, 3, 6 or 12 hours, or 1, 2, 3 or
    7 days.
  - **Gauge**: set **Min** and **Max**, or leave them blank for a range that
    suits the sensor (CO2 400-2000 ppm, humidity 0-100%, temperature
    10-30°...). The coloured bands come from the same warn / bad levels as a
    sensor tile, so set **Warn ≥** and **Bad ≥** to change them.
- **Weather** entities (`weather.*`) become a weather tile by themselves.
- **Media players** (`media_player.*`) become a media tile by themselves.
- **Wide**: a tile can take two columns. Graphs, weather, media and
  thermostats are wide unless you untick it; anything else can be made wide.
  On the 2.8" and 3.5" screens a wide tile is a whole row.

A display holds at most 6 of these tiles (across all its pages); the hub
says so if you add more.

To see what a layout looks like before it reaches a real display, open the
virtual display (`/virtual?id=<display id>`) and pick the screen size: 2.8"
or 9".

## What each one shows

**Graph.** The sensor's history from Home Assistant's recorder, as a line:
48 points across the tile, or 96 on the 9". The reading is at the top, and
the range (low - high and the span) at the bottom. The last point follows
the live reading, and the hub sends a fresh history each time a new point is
due (every 30 minutes for a day on the 2.8", say). A sensor HA does not
record (excluded from the recorder) shows "no history yet".

**Gauge.** An arc from min to max, filled to the reading and coloured by
level: green, amber or red. Inside it, a thin arc shows where the bands are.
Batteries and other "lower is worse" sensors (warn above bad) have the bands
the other way round.

**Weather.** A drawn icon for the condition, the temperature, the condition
in words and the humidity. A wide tile adds the daily forecast: five days on
a full row, three in half a row of the 9". The forecast comes from HA's
`weather.get_forecasts` service and is refreshed every half hour, so any
weather integration that offers a daily forecast works.

**Media.** Title and artist, and buttons for previous, play / pause and
next, and the volume. The play button shows pause while it plays. A player
that cannot skip or set the volume answers with an error on screen.

## Calendars

A `calendar.*` entity is a calendar tile (firmware 0.10.0). It can be
normal (now and next), wide (the day's list) or a whole page, and can show
several days and several calendars. See [calendars.md](calendars.md).

## Tools: calculator, speaker, clock, messages

Three tiles that open something on the display itself (firmware 0.8.0):
put `tool.calculator`, `tool.speaker` or `tool.clock` on a page like any
entity. The calculator works like a phone's. The speaker tile (displays
with a speaker only) has the volume, test sounds and the radio; the clock
tile has timers, alarms and a stopwatch, and shows what is running. See
[alerts.md](alerts.md).

`tool.signs` (firmware 0.10.1) shows the sign that is on, and opens a
panel to show a hidden one again, hide or end it, or start an ON AIR or
QUIET sign. See [messages.md](messages.md#signs).

`tool.messages` (firmware 0.9.0) is the list of messages sent to the
display, by severity, to scroll through and acknowledge; the tile shows how
many are waiting. See [messages.md](messages.md).

## Stocks and exchange rates

The hub can make entities of its own for stock prices and exchange rates.
List them in the add-on's options (or `--stocks` / `--currencies` when you
run the hub yourself):

```yaml
stocks: [INTU, NVDA]
currencies: [USD/MXN]
```

Each becomes an entity the admin page lists with the rest: `stock.intu`,
`stock.nvda`, `fx.usd_mxn`. Put one on a page like any sensor:

- as a **plain tile**: the price, its currency, and the day's change in
  green or red (`-1.04% today`);
- as a **graph**: the price over the last day (5-minute steps), up to 5
  days (15 minutes) or longer (hourly), with the value coloured by the
  day's change;
- as a **gauge**, with a min and max you choose.

An exchange rate is how much of the second currency one of the first buys:
`fx.usd_mxn` at 19.79 means a dollar buys 19.79 pesos.

Prices come from Yahoo Finance's chart API every 5 minutes. It needs no
key, but it is unofficial, and stock prices are about 15 minutes delayed:
good for a wall panel, not for trading. The day's change is against the
previous trading day's official close.

## With older firmware

A display running firmware before 0.6.0 tells the hub so (protocol 1), and
the hub sends it plain sensor tiles instead: the reading for a graph or
gauge, the temperature and condition for weather, and the state for a media
player. Nothing breaks; flash the display to get the new tiles.

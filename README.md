# Home Automation Display

Wall panels for Home Assistant, built on the ESP32 "Cheap Yellow Display",
a 2.8" 320×240 touchscreen that costs about the price of a light bulb.
Each display shows the lights, switches, sensors, thermostat, scenes and
so on that you assign to it, and taps control them. Any number of displays
share one **hub**, which runs as a Home Assistant add-on and is where you
decide what goes on which display.

```mermaid
flowchart LR
    HA["Home Assistant"] <-->|"one WebSocket<br/>(token from the Supervisor)"| HUB["Display Hub add-on<br/>which tiles on which display"]
    HUB <-->|"small JSON over WebSocket<br/>found by mDNS"| D1["Kitchen display"]
    HUB <--> D2["Hall display"]
    HUB <--> D3["Bedroom display"]
    YOU["You, in HA's sidebar"] -->|"admin page"| HUB
```

- **Displays introduce themselves.** A new display joins WiFi, finds the
  hub over mDNS, and appears in the hub's admin page. **Identify** makes it
  show its id, so you can tell which panel is which.
- **Pick tiles in the admin page.** Choose from your Home Assistant
  entities, grouped by device, room, or room then device, with search and type filters, in up
  to 6 pages. Saving updates the
  display at once, with no reflashing.
- **Many entity types.** Lights (dimming), fans (speed), covers (position),
  switches, locks, automations, sirens, scenes, scripts, buttons, sensors
  coloured by level (CO2, VOC, PM2.5, battery...), binary sensors, people,
  weather with a forecast, media players, and thermostats.
  [The full list](docs/entities.md).
- **Graphs and gauges.** Show a sensor's history as a line (an hour to a
  week, from HA's recorder), or as a dial with good / warn / bad bands.
  [Widgets](docs/widgets.md).
- **Scenes.** Make scenes in the admin page (or capture the room as it is),
  and give each display a strip of them along the bottom of the screen: tap
  to apply, hold to save the room into one. The scene that is on lights up.
  [Scenes](docs/scenes.md).
- **Sound, speech and radio** on the 9": alerts with a chime or doorbell
  and spoken messages from Home Assistant, internet radio, a volume control.
  **Timers, alarms and a stopwatch** on every display, and a **calculator**.
  The screen dims when idle and can follow a light sensor or the sun.
  [Sound, speech, radio, timers and the screen](docs/alerts.md).
- **Glance screen and Recent page.** A dashboard of readings and what is
  on while nobody is using the display, and a page of the tiles used most
  on each display. [Glance](docs/glance.md), [Recent](docs/recent.md).
- **Messages** with severities: a scrollable list tile, and popups that
  stay for a set time or until someone acknowledges them, on any display.
  Send them from Home Assistant (`notify.send_message`, an event), MQTT or
  the admin page. [Messages](docs/messages.md).
- **Calendars and signs.** A calendar tile (now and next, the day, or a
  whole page) from any Home Assistant calendar, or one pushed over MQTT.
  Signs like "QUIET · ON AIR", full screen or a banner, for a set time or
  while a calendar event is on. [Calendars](docs/calendars.md),
  [signs](docs/messages.md#signs).
- **To-do lists.** Schoolwork, chores and shopping with due dates, from any
  Home Assistant to-do list or a service of your own. Tick items off on
  the display. A whole-page list suits a display in a child's room.
  [To-do lists](docs/todos.md), and the [service spec](docs/todo-service.md).
- **Updates over WiFi.** The hub installs new firmware on displays from
  its admin page, and a display goes back to its old firmware by itself if
  the new one does not work. A crash or a hang restarts the display and
  leaves a crash report. [Firmware updates](docs/ota.md).
- **No secrets on the displays.** Only the hub talks to Home Assistant.
- **Try it without hardware or Home Assistant.** The hub has a mock house
  and a virtual display in the browser.

| Glance screen | Recent page | Signs |
|---|---|---|
| ![Glance screen](docs/images/panel-glance.png) | ![Recent page](docs/images/panel-recent.png) | ![Signs](docs/images/panel-signs.png) |

All of it is set up in Home Assistant: [Setting up a display](docs/setup.md).

## Quick start

**1. Install the hub** in Home Assistant (HA OS or Supervised):

[![Add the repository to my Home Assistant](https://my.home-assistant.io/badges/supervisor_add_addon_repository.svg)](https://my.home-assistant.io/redirect/supervisor_add_addon_repository/?repository_url=https%3A%2F%2Fgithub.com%2Fgeekychris%2FHomeAutomationDisplay)

Then install and start **Display Hub**, and open **Displays** in the
sidebar. For HA Container or Core, use Docker or a virtualenv instead; see
[install.md](docs/install.md#1-the-hub).

**2. Flash a display:**

```sh
scripts/flash.sh                  # the 2.8" board; needs PlatformIO, or esptool with a release .bin
BOARD=st7796r scripts/flash.sh    # 3.5"/4.0" resistive; sunton35c for the capacitive 3.5"
```

**3. On the display:** calibrate the touch, then gear → **WiFi**. It finds
the hub by itself.

**4. In Displays:** pick the new display, **Identify**, add tiles, then
**Save to display**.

**Just trying it?**

```sh
make hub        # mock house: http://localhost:8390/, virtual display: http://localhost:8390/virtual
```

## Documentation

| | |
|---|---|
| [docs/setup.md](docs/setup.md) | Setting up a display from Home Assistant, with screenshots: tiles, the glance screen, the Recent page, signs |
| [docs/glance.md](docs/glance.md) | The glance screen: a dashboard of readings and what is on |
| [docs/recent.md](docs/recent.md) | The Recent page: the tiles used most on each display |
| [docs/install.md](docs/install.md) | Installing the hub (add-on, Docker, venv) and the firmware; first-time setup; troubleshooting |
| [docs/entities.md](docs/entities.md) | Every supported entity type: what it shows, what a tap does, which service it calls |
| [docs/scenes.md](docs/scenes.md) | Scenes: making them, each display's scene strip, saving from a display |
| [docs/widgets.md](docs/widgets.md) | Graphs, gauges, weather and media tiles, and wide tiles |
| [docs/architecture.md](docs/architecture.md) | How the pieces fit, with diagrams: startup, taps, layouts, reconnects, firmware internals, security |
| [docs/extending.md](docs/extending.md) | Adding entity types, tile kinds and backends; porting to other boards; releasing |
| [docs/alerts.md](docs/alerts.md) | Alerts and speech, the radio, timers and alarms, screen brightness, and the events automations use |
| [docs/sending.md](docs/sending.md) | Sending messages and signs to every display, one or several: `scripts/had-send.py`, Home Assistant scripts and events, notify, MQTT |
| [docs/calendars.md](docs/calendars.md) | Calendar tiles, calendars pushed from outside Home Assistant, and signs that follow a calendar |
| [docs/todos.md](docs/todos.md) | To-do tiles, from Home Assistant's to-do lists or pushed by a service |
| [docs/todo-service.md](docs/todo-service.md) | The specification for a service that manages to-do lists and feeds them to the hub |
| [docs/messages.md](docs/messages.md) | Messages: the list tile, popups, severities, acknowledging; sending from Home Assistant (notify, events), MQTT and the admin page |
| [docs/video.md](docs/video.md) | Video: a library of videos as tiles, playing a URL from Home Assistant events, MQTT or HTTP, and how the hub converts it |
| [docs/ota.md](docs/ota.md) | Firmware updates over WiFi, rollback, the watchdog and reading crash reports |
| [docs/protocol.md](docs/protocol.md) | The display ↔ hub messages |
| [docs/enclosure.md](docs/enclosure.md) | A 3D-printed wall case for the 9" CrowPanel: parts, screws, printing, assembly and mounting; desk stands for the 9" and 7", and a wall mount for the 7" |
| [hub/README.md](hub/README.md) | The hub on its own: running, options, tests |

## Supported entity types at a glance

| Tile | Home Assistant domains | Tap / slider |
|---|---|---|
| **Light** (on/off + level) | `light` (brightness), `fan` (speed), `cover` (position) | toggle; set level |
| **Switch** | `switch`, `input_boolean`, `automation`, `siren`, `humidifier`, `lock` | toggle (lock / unlock) |
| **Sensor** | `sensor`, `binary_sensor`, `input_number`, `number`, `counter`, `input_select`, `select`, `input_text`, `text`, `input_datetime`, `person`, `device_tracker`, `sun`, `update` | none: values and status, coloured by level |
| **Graph**, **Gauge** | numeric `sensor`, `input_number`, `number`, `counter` (a tile's view) | none: history line, or dial |
| **Weather** | `weather` | none: now, and a daily forecast |
| **Media** | `media_player` | previous, play / pause, next, volume |
| **Climate** | `climate` | target −/+, mode |
| **Button** | `scene`, `script`, `button`, `input_button` | run / press |

Details for every domain, device class and threshold:
[docs/entities.md](docs/entities.md).

## The hardware

ESP32 touchscreen boards: the small ones have an ESP32-WROOM-32, 4 MB flash
and no PSRAM; the 9" has an ESP32-P4 with 32 MB of PSRAM and an ESP32-C6 for
Wi-Fi. All have a CH340 USB-serial chip and are powered over USB. Each board
family is its own build:

| Build (`BOARD`) | Boards | Screen | Touch |
|---|---|---|---|
| `cyd` | ESP32-2432S028R "Cheap Yellow Display", ELEGOO E32R28T (2.8") | ILI9341 320×240 | XPT2046 resistive |
| `st7796r` | Sunton ESP32-3248S035R (3.5"), ELEGOO / LCDwiki E32R35T (3.5") and E32R40T (4.0") | ST7796 480×320 | XPT2046 resistive |
| `sunton35c` | Sunton ESP32-3248S035C (3.5") | ST7796 480×320 | GT911 capacitive |
| `crowpanel_p4_9` | Elecrow CrowPanel Advanced 9" ESP32-P4 HMI (V1.0-V1.2) | EK79007 1024×600, MIPI DSI | GT911 capacitive |

Bigger screens show the same 8 tiles a page, drawn bigger; the 9" puts four
across, so a page of 8 fits without scrolling. The 9" also takes up to 18 a
page, drawn smaller (4 x 3, or 6 x 3) so a crowded page still fits. The 9" builds with ESP-IDF
rather than PlatformIO ([install](docs/install.md#2-the-firmware)). ELEGOO's
E32N35T and E32N40T are the same boards without touch, which the firmware
needs. Pins and quirks for each board are in
[components/board/boards.c](components/board/boards.c). The 9" has a
printable wall case ([docs/enclosure.md](docs/enclosure.md)).

On the 2.8" board:

- **Pins:** LCD on SPI2 (SCLK 14, MOSI 13, CS 15, DC 2, backlight 21).
  Touch is bit-banged on its own pins (SCLK 25, MOSI 32, MISO 39, CS 33,
  IRQ 36).
- **Free for your own use:** IO27 on the 4-pin connector (IO18/19/23 there
  are shared with the microSD slot), and IO22 and IO35 on the other one.
  IO35 is input-only. The board's RGB LED is on IO4/16/17 and the light
  sensor on IO34.
- **RAM is the tight resource.** About 50 KB is free once WiFi and the
  screen are up. Bluetooth is off because it does not fit as well.

## Repository layout

| Path | What |
|---|---|
| `main/`, `components/` | The firmware (ESP-IDF 5.4, LVGL 9.2) |
| `components/netcfg` | WiFi (5 networks), setup access point and page, mDNS, SNTP, link watchdog |
| `components/hub` | The hub link: discovery, WebSocket, tile model, `http://<display>.local/hub` |
| `components/board` | Each board's panel, touch controller and pins |
| `components/display` | LVGL, touch calibration, the dashboard, Setup and WiFi screens, scaled to the screen |
| `hub/` | The hub (Python, aiohttp), and the Home Assistant add-on (`config.yaml`, `Dockerfile`) |
| `hub/had_hub/backends` | Home Assistant and mock backends |
| `hub/had_hub/static` | The admin page and the virtual display |
| `repository.yaml` | Makes this repository a Home Assistant add-on repository |
| `scripts/` | Build, flash, test and install scripts |
| `docs/` | The documentation above |
| `enclosure/` | Printable cases (STL, STEP and the SolidCraft source) |
| `.github/workflows` | CI (tests, firmware, add-on image) and releases |

## Building

```sh
make help       # all the targets
make firmware   # build every board; also dist/home-automation-display-<ver>-<board>.bin
make flash      # build and flash (BOARD=st7796r, PORT=/dev/cu.usbserial-110)
make monitor    # serial log (BOARD=...)
make test       # hub tests + firmware build
make addon      # the add-on image, built the way the Supervisor builds it
```

Firmware: [PlatformIO](https://platformio.org/) (`pio run -e cyd`, after
`scripts/prepare-idf.sh` once), or ESP-IDF 5.4 directly (`idf.py build`). Hub: Python 3.11 or newer.

## License

© 2026 Chris Collins. MIT License: see [LICENSE](LICENSE).

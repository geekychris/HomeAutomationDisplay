# Installing

Two things to install: the **hub**, once, next to Home Assistant, and the
**firmware**, on each display. Then you join each display to WiFi and pick
its tiles.

```mermaid
flowchart LR
    A["1. Install the hub<br/>(add-on, Docker or venv)"] --> B["2. Flash a display"]
    B --> C["3. On the display:<br/>calibrate touch, join WiFi"]
    C --> D["4. In the hub's admin page:<br/>Identify, name it, add tiles"]
```

## 1. The hub

### As a Home Assistant add-on (HA OS or Supervised)

This is the simplest option. The add-on gets its access to Home Assistant from the Supervisor, so
there is no token to make, and its admin page appears in HA's sidebar.

[![Add the repository to my Home Assistant](https://my.home-assistant.io/badges/supervisor_add_addon_repository.svg)](https://my.home-assistant.io/redirect/supervisor_add_addon_repository/?repository_url=https%3A%2F%2Fgithub.com%2Fgeekychris%2FHomeAutomationDisplay)

Or by hand:

1. In Home Assistant, go to **Settings → Add-ons → Add-on store**, open the
   ⋮ menu, choose **Repositories**, and add
   `https://github.com/geekychris/HomeAutomationDisplay`.
2. Find **Display Hub** in the store (reload the page if it does not show)
   and press **Install**. Home Assistant builds it on your machine; it
   takes a minute or two.
3. Press **Start**. Turn on **Show in sidebar**.
4. Open **Displays** in the sidebar. The banner should be gone, and **House**
   should list your entities.

Options (the add-on's **Configuration** tab):

| Option | Default | |
|---|---|---|
| `lan_admin` | off | Also serve the admin page at `http://<HA>:8390/` to the whole LAN, without a login |
| `mdns` | on | Advertise the hub so displays find it by themselves |
| `advertise_ip` | blank | The address displays should use, if the host has several |
| `log_level` | info | |

The add-on uses the host's network, because displays connect to port 8390
directly and find the hub with mDNS. Port 8390 must be free on the host.
Supported on 64-bit hosts: aarch64 (Raspberry Pi 4/5 with a 64-bit OS) and
amd64.

### With Docker (HA Container or Core, or another machine)

You need a long-lived access token. In Home Assistant, click your name
(bottom left), open **Security**, and under **Long-lived access tokens**
choose **Create token**.

```sh
git clone https://github.com/geekychris/HomeAutomationDisplay
cd HomeAutomationDisplay/hub
cp .env.example .env        # set HA_URL and HA_TOKEN
docker compose up -d
```

The admin page is at `http://<this machine>:8390/`. To keep it for your
own machines, set `HUB_ADMIN_FROM=192.168.1.0/24` (or single addresses) in
`.env`.

### In a Python virtualenv (Linux or macOS)

```sh
echo 'paste-the-token' > ~/ha-token && chmod 600 ~/ha-token
scripts/install-hub.sh --ha-url http://homeassistant.local:8123 --token-file ~/ha-token
```

This installs into `~/.local/share/had-hub`. On Linux with systemd it adds
the user service `had-hub`, which starts at boot; follow it with
`journalctl --user -u had-hub -f`. On a Mac it prints the command to start
it.

### Just trying it (no Home Assistant)

```sh
make hub            # or: cd hub && python3 -m venv .venv && .venv/bin/pip install -r requirements.txt && .venv/bin/python -m had_hub
```

This gives you a mock house at `http://localhost:8390/`, and a virtual display at
`http://localhost:8390/virtual`.

## 2. The firmware

You need one of these boards. Each is its own build:

| Build (`BOARD`) | Boards | Screen | Touch |
|---|---|---|---|
| `cyd` | ESP32-2432S028R "Cheap Yellow Display", ELEGOO E32R28T (2.8") | ILI9341 320×240 | XPT2046 resistive |
| `st7796r` | Sunton ESP32-3248S035R (3.5"), ELEGOO / LCDwiki E32R35T (3.5") and E32R40T (4.0") | ST7796 480×320 | XPT2046 resistive |
| `sunton35c` | Sunton ESP32-3248S035C (3.5") | ST7796 480×320 | GT911 capacitive |
| `crowpanel_p4_9` | Elecrow CrowPanel Advanced 9" ESP32-P4 HMI (V1.0-V1.2) | EK79007 1024×600, MIPI DSI | GT911 capacitive |
| `crowpanel_s3_7` | Elecrow CrowPanel 7.0" ESP32-S3 HMI (800×480) | 800×480, 16-bit RGB | GT911 capacitive |

Connect it by USB. It has a CH340 serial chip; macOS and Linux have
drivers built in, and Windows may need the CH340 driver. The 9" CrowPanel
has two USB-C ports: use the one wired to its CH340 (UART0), not the
ESP32-P4's own USB port. Give it a good supply: it draws 8-10 W, and a
weak USB port can black the screen out.

**From a release** (no tools to install beyond esptool):

```sh
pip install esptool
esptool.py --chip esp32 --port /dev/cu.usbserial-110 --baud 460800 \
    write_flash 0x0 home-automation-display-0.6.0-cyd.bin
# the 9" CrowPanel:
esptool.py --chip esp32p4 --port /dev/cu.usbserial-110 --baud 460800 \
    write_flash 0x0 home-automation-display-0.6.0-crowpanel_p4_9.bin
# the 7" CrowPanel (its CH340 is flaky above 230400 baud):
esptool.py --chip esp32s3 --port /dev/cu.wchusbserial10 --baud 230400 \
    write_flash 0x0 home-automation-display-<version>-crowpanel_s3_7.bin
```

Download `home-automation-display-<version>-<board>.bin` for your board from the
[releases](https://github.com/geekychris/HomeAutomationDisplay/releases)
page. On Windows the port is `COM3` or similar; on Linux it is
`/dev/ttyUSB0`.

**From source** (needs [PlatformIO](https://platformio.org/install/cli)):

```sh
scripts/flash.sh                          # build and flash; PlatformIO finds the port
scripts/flash.sh /dev/cu.usbserial-110    # or name it
scripts/flash.sh --monitor                # then watch the log
BOARD=st7796r scripts/flash.sh            # another board: st7796r, sunton35c (default cyd)
```

`scripts/build-firmware.sh` builds every board without flashing, and also
writes `dist/home-automation-display-<version>-<board>.bin` for flashing at
0x0. Name boards to build just those: `scripts/build-firmware.sh st7796r`.

**The 9" CrowPanel (ESP32-P4)** builds with ESP-IDF 5.4 itself, because
PlatformIO's platform has no ESP32-P4. Install ESP-IDF 5.4 for the
`esp32p4` target ([Espressif's guide](https://docs.espressif.com/projects/esp-idf/en/v5.4/esp32p4/get-started/);
the scripts look in `~/esp/esp-idf`, or set `IDF_PATH`), then:

```sh
BOARD=crowpanel_p4_9 scripts/flash.sh /dev/cu.usbserial-110
make flash BOARD=crowpanel_p4_9 PORT=/dev/cu.usbserial-110      # the same
scripts/idf.sh build                                            # just build
```

Its Wi-Fi is an ESP32-C6 beside the P4, running Espressif's esp-hosted
firmware, which Elecrow installs at the factory; this firmware talks to it
over SDIO and needs nothing flashed on the C6. The build is set up for the
V1.1 and V1.2 boards. A V1.0 board wires the C6 with a 1-bit bus on other
pins: set **Component config → ESP-Hosted** (`scripts/idf.sh` then
`idf.py -B build-crowpanel_p4_9 menuconfig`) to a 1-bit bus with D0 on GPIO
14 and D1 on 15. Boards with a revision 3 ESP32-P4 (Elecrow's V2.0) need
ESP-IDF 5.5 and are not supported yet.

**The 7" CrowPanel (ESP32-S3)** builds with ESP-IDF 5.4 the same way
(install it for the `esp32s3` target too):

```sh
BOARD=crowpanel_s3_7 scripts/flash.sh /dev/cu.wchusbserial10
```

It has 4 MB of flash, so the app slot is small (1.875 MB) and the image
nearly fills it. It has no speaker, so the speaker and radio tiles do not
apply. Elecrow's older boards (V1.0-V2.x) reset the touch controller
through a PCA9557 IO expander, the V3.0 boards through GPIO 38; the
firmware handles both. The board must keep running its program from PSRAM
(`SPIRAM_XIP_FROM_PSRAM`) so the picture survives flash writes.

If you build with `pio run` directly, run `scripts/prepare-idf.sh` once
first. PlatformIO's ESP-IDF 5.4 comes with a component manager too old to
read LVGL's manifest; the build then stops with a `pyparsing` traceback.
The scripts and `make` do this for you.

Settings that are compiled in (`pio run -e cyd -t menuconfig`, under **Home
Automation Display**): the network name, a fixed hub address, the setup
network's name, the time zone, and the board. Capacitive boards need no
touch calibration. If your
panel's colours come out inverted, or the picture is mirrored, turn on
`HAD_LCD_INVERT` or `HAD_LCD_MIRROR_X`.

## 3. On the display

1. **Touch calibration** runs on first boot. Tap and hold each cross until
   it turns green. You can repeat it later from Setup, or by holding the
   BOOT button.
2. **WiFi.** Tap the gear in the top bar, then **WiFi**. Pick your network
   and type its password. The display tries up to five saved networks in
   turn.

   If you prefer a phone, join the open network `home-display-setup` and
   open `http://192.168.4.1/`. It appears whenever no saved network can be
   joined.
3. The display then finds the hub by itself. The dot in the top bar turns
   green, and the screen says *Not set up yet* with the display's id.

If the hub is not found (mDNS can be blocked between WiFi and wired
networks, or across VLANs), open `http://home-display-xxxxxx.local/hub` from
a computer and enter the hub's address, for example
`ws://192.168.1.20:8390/ws`. Use your display's own name, which is shown
under Setup.

## 4. In the hub's admin page

1. The display appears on the left as soon as it connects. Press
   **Identify**, and that display shows its id for 10 seconds, so you know
   which panel you are editing.
2. Give it a name ("Kitchen").
3. Add tiles from the **House** panel on the right: **+ Add** puts an
   entity on the highlighted page (click a page, or pick one in the panel,
   to change which). The list stays where it is, so you can add a device's
   entities one after another. Give tiles shorter labels if you like, and
   set your own warn/bad levels on sensors.

   Finding entities in the House panel:
   - **Search** with any words, in any order: `kitchen light`, `plug power`,
     `battery`. Every word must match the name, device, area, entity id or
     type. A word starting with `-` leaves matches out (`power -energy`).
     Press `/` to jump to the search, and Esc to clear it.
   - **Type chips** narrow the list: pick **Switches** alone, say, to see
     only the on/off part of each smart plug and not its power readings.
   - **Group by** device (as in HA's device pages), room then device (each
     of HA's areas, with its devices inside), room, or type.
   - **Hide diagnostic & settings** leaves out what HA files under a
     device's Diagnostic and Configuration sections (signal strength,
     firmware, settings).
4. Press **Save to display**. The display changes straight away.

**Copy layout from…** starts a display from another one's layout.
**Forget** removes a display and its layout.

## Troubleshooting

| Symptom | Look at |
|---|---|
| Red banner "Not connected to Home Assistant" | The add-on's **Log** tab. Standalone: check `HA_URL` and the token. "token refused" means a wrong or deleted token |
| Display says "looking for the hub" | Is the hub running? Is mDNS reaching the display's network? If not, set the address at `http://<display>.local/hub` |
| Display shows tiles as "unavailable" | The entity is unavailable in HA, or was renamed. Re-add it in the admin page |
| A tap shows a red toast | HA refused the service call. The toast gives HA's reason |
| Touch is off or upside down | Recalibrate: gear → Calibrate touch, or hold BOOT |
| Colours inverted or mirrored | `HAD_LCD_INVERT` / `HAD_LCD_MIRROR_X` in menuconfig |
| Display log | `make monitor` (USB, 115200 baud) |

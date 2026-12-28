---
name: display-ops
description: How to build, flash, debug and set up the Home Automation Display panels and their Display Hub add-on in Home Assistant. Covers building firmware (PlatformIO and ESP-IDF boards), flashing a panel over USB, reading its serial log and core dumps, driving a panel over its HTTP API (screenshot, tap, screen stats), putting a panel's pages and entities on a hub, updating the add-on, releasing, and bringing up a new board. Use when the user says "flash this display", "I plugged in a new panel", "set it up in Home Assistant", "add widgets/pages", "the screen is black/frozen/shifted", "touch doesn't work", "build all firmware", "release", or "support this new board".
---

# Display operations

The repo has two halves:
- **Firmware** for the panels (`main/`, `components/`, `boards/`);
- **The hub** (`hub/`), which runs as the Display Hub add-on in Home Assistant and pushes layouts and states to the panels over a websocket.

Each panel has an id: a chip prefix plus the last 3 bytes of its MAC, for example `cyd-1fba80`, `p4-e9c242` or `s3-e75544`. Its web name is `home-display-<mac6>.local`.

The user's memories hold their homes, hosts and standing permissions. Read them first. This file is public: keep IPs, house names and tokens out of it.

## Boards

| `BOARD` | Chip | Built with | Flash | Notes |
|---|---|---|---|---|
| `cyd`, `st7796r`, `sunton35c` | ESP32 | PlatformIO | 4 MB | small SPI screens |
| `crowpanel_p4_9` | ESP32-P4 | ESP-IDF 5.4 (`scripts/idf.sh`) | 16 MB | 9", MIPI DSI, speaker, video |
| `crowpanel_s3_7` | ESP32-S3 | ESP-IDF 5.4 | 4 MB | 7", 16-bit RGB, no speaker; the app slot is ~95% full |

## Building

- **Every board:** `scripts/build-firmware.sh` (or `make firmware`). Name boards to build only those.
  - It writes `dist/home-automation-display-<ver>-<board>.bin`, to flash at 0x0, and `...-app.bin`, for over-the-air updates.
  - The ESP-IDF boards are built only if `~/esp/esp-idf` exists.
- **One ESP-IDF board:** `BOARD=crowpanel_s3_7 scripts/idf.sh build`. Output goes to `build-<board>/`.
- **The hub's virtualenv on PATH breaks idf.py** ("No module named click"). Strip it first:
  ```sh
  NP="$(printf '%s' "$PATH" | tr ':' '\n' | grep -v '/hub/.venv/' | paste -sd: -)"
  env -u VIRTUAL_ENV PATH="$NP" BOARD=crowpanel_s3_7 scripts/idf.sh build
  ```
- **Build in a git worktree** when the main checkout has unrelated changes:
  `git worktree add ../HomeAutomationDisplay-<topic> -b feat/<topic> origin/master`.
- **A board's sdkconfig is generated** as `sdkconfig.<board>` from `sdkconfig.defaults` plus `boards/<board>/sdkconfig.defaults`. After changing the defaults, delete `sdkconfig.<board>` so it is regenerated.
- **PlatformIO builds rewrite `sdkconfig.cyd` and the others** with component churn (for example `CONFIG_MDNS_TX_QUEUE_MAX`). Don't commit that unless it's intended.
- **Before a PR,** build at least the board you changed plus one board of each other kind. Also run `hub/.venv/bin/python -m pytest -q` in `hub/`.

## Flashing over USB

- **Ports:** the CH340 shows up as `/dev/cu.wchusbserial*` or `/dev/cu.usbserial-*`. The 9" has two USB-C ports; use the CH340 one, not the P4's own.
- **Identify an unknown device first:**
  - `$IDFPY -m esptool -p PORT flash_id` gives the chip, flash size and MAC;
  - PSRAM shows in the boot log.
  - `IDFPY=$HOME/.espressif/python_env/idf5.4_py3.11_env/bin/python`.
  - PlatformIO's esptool is too old for the P4.
- **Back up a factory or unknown device before the first flash:** `$IDFPY -m esptool -p PORT -b 460800 read_flash 0 ALL backup.bin`. Keep the backup in the session scratchpad.
- **Full flash:** `BOARD=<board> scripts/flash.sh PORT`, or write the merged `dist/...bin` at 0x0.
- **App only (faster):** `$IDFPY -m esptool --chip esp32s3 -p PORT -b 230400 write_flash 0x20000 build-<board>/home_automation_display.bin`.
- **Baud rate:** CH340 adapters are flaky.
  - Writes: use 230400. 460800 failed mid-write on the 7".
  - Reads: 460800 at most. 921600 failed.
  - "Packet content transfer stopped": retry at a lower rate.
- **Once a panel is on the network,** prefer over-the-air updates through the hub. See `docs/ota.md`.

## Seeing what a panel is doing

- **Serial log:** `$IDFPY scripts/serial-log.py PORT -s 25 [--reset] [--grep 'touch|screen|E \(']`.
  - It doesn't restart the board unless you pass `--reset`.
  - Every 10 s the firmware logs `screen: frames N in 10 s, backlight X%; touch reads R failed F presses P`:
    - frames 0 means the display pipeline is stuck;
    - presses 0 while someone taps means touch is broken;
    - a high failed count means the I2C bus is marginal.
- **Core dump after a crash or watchdog reset:**
  ```sh
  . ~/esp/esp-idf/export.sh
  esp-coredump --chip <chip> --port PORT --baud 230400 info_corefile build-<board>/home_automation_display.elf
  ```
  - The flags go before `info_corefile`.
  - Look at the blocked task's stack. That is how the 7"'s "ui" watchdog turned out to be a touch I2C read waiting forever, not the display.
- **HTTP API on the panel** (`http://<ip>/`):
  - `GET /api/screenshot` gives a BMP of the frame buffer. Convert it with `sips -s format png in.bmp --out out.png` and look at it. It shows what was drawn, not what is on the glass; if they differ, the problem is in scan-out or timing.
  - `POST /api/tap {"x":..,"y":..}` taps; add `"x2","y2"` to swipe. **Take a screenshot before every tap:** taps act on whatever screen is open. A tap meant for the page arrow once hit "Trying to focus" on the Signs page and put a sign up on every display in the house.
  - **Screenshots for the docs** (`docs/images/`, the repo is public): run a hub with `--backend mock` on another port, point a 9" at it with `POST /api/hub {"url":"ws://<mac>:<port>/ws"}`, give it a layout through the hub API, then `{"url":""}` to send it home. Admin page shots: headless Chrome with `--remote-debugging-port`, `deviceScaleFactor` 2, clipped to the section; replace any real LAN address in the page text first. Seeded usage for the Recent page goes in `recent.json` as `{"displays": {...}}`.
  - `GET /api/screen` gives touch counters, backlight and uptime. `POST /api/screen {"do":"dump"}` takes a core dump.
  - `GET /api/coredump` downloads the last core dump over the network, with no USB needed; `DELETE /api/coredump` clears it.
- **Finding a panel's IP:** the hub's `/api/displays` lists `info.ip`, or `dns-sd -B _http._tcp local`.

## Setting a panel up in Home Assistant

- **Hub admin API:** use `scripts/ha-addon.py --token-file ~/.homeassistant/homeassistant_<home>.txt api METHOD PATH [--data file.json]`. It goes through Home Assistant's login, so it works with the hub's LAN admin off.
  - Never print or delete token files.
  - Note: `H="python3 scripts/ha-addon.py ..."` followed by `$H api ...` fails in zsh. Write the command out in full.
- **The usual steps:**
  1. **Check the panel has joined the hub:** `api GET /api/displays`. If it hasn't, the user joins the panel to Wi-Fi first: phone on "home-display-setup", then http://192.168.4.1/, 2.4 GHz only. Confirm with the serial log (`netcfg: joined ...`, `hub: connected`) rather than trusting "it's on Wi-Fi".
  2. **Choose entities:** `api GET /api/entities`. Copying the pages of another display in the same home is a good start: fetch its layout from `/api/displays`.
  3. **Write the layout:** `{"name": ..., "pages": [{"name": ..., "tiles": [{"entity": ..., "name": ...}]}], "scenes": []}`. Then `api PUT /api/displays/<id> --data layout.json`.
     - Leave out `tool.speaker` and radio tiles on boards with no audio (`info.aud` 0).
     - Use short tile names on screens of 800 px and below.
     - Tile options: `wide`, `view: graph|gauge`, `hours`, `min`/`max`.
     - Tools: `tool.clock`, `tool.calculator`, `tool.messages`, `tool.signs`, `tool.speaker`. Market tiles: `stock.<ticker>`, `fx.<from>_<to>`.
  4. **Screenshot every page to check it,** then report what's on each page.
- **Other admin calls:**
  - signs: `GET /api/signs`; remove one with `DELETE /api/messages/<id>`;
  - messages: `POST /api/messages`;
  - radio: `/api/radio`; video: `/api/video`;
  - screen settings: `PUT /api/displays/<id>/settings`.
  - The routes are in `hub/had_hub/server.py` (search for `web.get(`).
- **Add-on:** `scripts/ha-addon.py --token-file ... status|update|restart|logs -n 40 --grep X`. Exit status 2 means Home Assistant was unreachable.

## Releasing

1. Merge the PR to master.
2. Tag `vX.Y.Z` and push the tag. The workflow builds the PlatformIO boards.
3. Build the ESP-IDF boards locally (`scripts/build-firmware.sh crowpanel_p4_9 crowpanel_s3_7`) and `gh release upload vX.Y.Z dist/*crowpanel*`.
4. Update the add-on.

The hub downloads `...-<board>-app.bin` from the release that matches its own version. A board missing from a release gets a 404, which is skipped. New boards go in `RELEASE_ENVS` in `hub/had_hub/firmware.py`.

**Commit, push, merge and release only with the user's go-ahead for that step.**

## Rules learned the hard way

- **On the 9" P4,** never re-run `esp_lcd_panel_init` or reset DSI at runtime. A frozen DSI output survives software restarts; only unplugging the board clears it.
- **Before using any GPIO in shared code,** check it against every board's pins. `display.c` once claimed GPIO 0 for the BOOT button, and on the 7" that pin is the pixel clock. Ask the board (`board_boot_button()`) instead.
- **Every I2C or other bus wait needs a timeout.** IDF's I2C panel IO waits forever, so touch uses its own timed IO in `touch.c`.
- **Unset fields in a board entry in `boards.c` are 0, and 0 is a real GPIO.** Set unused pins to -1.

For bringing up a new board (pins, RGB timing, touch, sdkconfig, wiring it into scripts and docs), read [reference/new-board.md](reference/new-board.md).

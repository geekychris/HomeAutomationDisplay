# Bringing up a new board

This is the checklist used for the 7" CrowPanel ESP32-S3 (`crowpanel_s3_7`). Work through it in order, and build, flash and read the serial log after each step.

## 1. Know the hardware

- **Read the chip from the device:** `esptool flash_id` gives the chip, revision, flash size and MAC. Back up the factory flash before writing anything.
- **Factory firmware strings** name the product and board version: `strings backup.bin | grep -i -E 'elecrow|display|lvgl'`.
- **Pins and timings come from the vendor's own ESP-IDF example,** not a forum post.
  - Elecrow publishes theirs on GitHub per board version, for example `example/V1.0_and_V2.0` and `example/V3.0`.
  - Fetch the files with `gh api repos/<owner>/<repo>/contents/<path> -H "Accept: application/vnd.github.raw"`, and check which board version the user has.
- **Board versions differ quietly.** The 7"'s older boards reset the GT911 through a PCA9557 IO expander at 0x18; V3.0 boards use GPIO 38. Probe for the expander and handle both.

## 2. Add the board

- **Board table:** `components/board/boards.c`, an entry under `CONFIG_HAD_BOARD_<NAME>` with id, name, size, panel type, pins, backlight and touch. Set every unused pin to -1, because 0 is GPIO 0. Fields live in `board_def.h`.
- **Driver:** one per panel bus (`board_spi.c`, `board_dsi.c`, `board_rgb.c`), chosen by target in `components/board/CMakeLists.txt`. A driver implements:
  - `board()`, `board_display_start()`;
  - backlight;
  - `board_screen_copy()`, used for `/api/screenshot`;
  - `board_video_draw()` and `board_video_byteswap()`;
  - `board_boot_button()`, returning -1 if GPIO 0 is busy;
  - the wake/reinit stubs.
- **Kconfig:** `main/Kconfig.projbuild`, the board choice (`depends on IDF_TARGET_...`). Larger screens also select `HAD_LARGE_SCREEN`.
- **sdkconfig:** `boards/<board>/sdkconfig.defaults` sets `CONFIG_IDF_TARGET` (which `scripts/idf.sh` reads), flash size, PSRAM mode, cache and Wi-Fi buffers.
- **Display id prefix:** in `components/hub/hub.c`.

## 3. Picture

- **RGB panels on the S3:**
  - two frame buffers in PSRAM plus bounce buffers in internal RAM;
  - LVGL in direct mode with `avoid_tearing`;
  - `SPIRAM_XIP_FROM_PSRAM=y`, so flash writes don't stop the scan-out;
  - not `LCD_RGB_ISR_IRAM_SAFE` (esp_lvgl_port's callback isn't in IRAM, and the board aborts at start).
- **Picture shifted, with the left edge wrapping to the right:** turn off `CONFIG_LCD_RGB_RESTART_IN_VSYNC`. Its late per-frame restart re-sends the first pixels. Porch and clock changes did nothing, because the panel aligns lines on DE.
- **To check that frames complete,** temporarily register a counter on `on_vsync` / `on_bounce_frame_finish` before LVGL attaches and log it. The 7" did 16 frames in 500 ms.
- **The screenshot is the frame buffer.** If it is right and the glass is wrong, the fault is timing or scan-out, not drawing. Ask the user what the glass shows, with specific questions (which edge, what colour, does it wrap).

## 4. Touch

- **GT911 / FT5x06** go over I2C through `touch.c`'s timed panel IO (50 ms timeout).
- **If reads "succeed" but presses stay 0,** read the registers directly:
  - product id at 0x8140 should be "911";
  - config at 0x8047 should show the screen resolution.
  - Every register reading 0xF0 means the bus is too fast. The 7" needs `t_i2c_khz = 100`.
- **A watchdog on the "ui" task** is usually something blocking in LVGL's task (touch read, flush). Read the core dump before guessing.

## 5. Wire it in

- **Scripts:** `scripts/flash.sh`, `scripts/build-firmware.sh` (ESP-IDF boards: chip, bootloader offset, flash size for `merge_bin`), and the `Makefile` help text and monitor target.
- **Hub:** `RELEASE_ENVS` in `hub/had_hub/firmware.py`.
- **Docs:** `docs/install.md`, the board table, release flashing, and a building section with the board's quirks.
- **`.gitignore`:** `build-<board>/` and `sdkconfig.<board>`.

## 6. Prove it

- **Boot log:** 30 s with no watchdog and no `E (` lines that matter. The screen line shows frames, and touch with failed near 0.
- **Glass and touch:** the user confirms the picture and touch.
- **Network:** the panel joins Wi-Fi and the hub, and the layout shows (screenshot each page).
- **Builds and tests:** the other boards still build, and the hub tests pass.
- **PR:** the self-review lists anything that changes behaviour on existing boards, and what wasn't run on real hardware.

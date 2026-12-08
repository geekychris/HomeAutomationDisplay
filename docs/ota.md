# Firmware updates and crash reports

From firmware 0.7.0, displays update over WiFi from the hub, go back to
their old firmware by themselves if a new one does not work, and restart
themselves (saving a crash report) if they crash or hang.

## Getting there: one last USB flash

0.7.0 changes the flash layout from one app slot to two, so the first
install is by USB, as in [install.md](install.md#2-the-firmware). NVS keeps
its place, so WiFi networks, the hub address and the touch calibration
survive it. After that, every update can go over WiFi.

| Board | Flash | Each app slot | Image |
|---|---|---|---|
| 2.8" / 3.5" (ESP32) | 4 MB | 1.875 MB | about 1.6 MB |
| 9" CrowPanel (ESP32-P4) | 16 MB | 7 MB | about 1.8 MB |

The partition tables are [partitions.csv](../partitions.csv) and
[boards/crowpanel_p4_9/partitions.csv](../boards/crowpanel_p4_9/partitions.csv):
NVS, `otadata` (which slot to boot), two app slots, and `coredump`.

## How an update goes

1. The hub has an image for the display's board that is newer than what the
   display runs (it compares the `fw` and `board` in the display's hello).
   Images come from the GitHub release matching the hub's version, fetched
   when the hub starts, or from an upload on the admin page.
2. You press **Update to …** on the admin page (or the hub does it by
   itself, with `auto_update` on). The hub sends `{"t":"ota"}` with the
   image's path, size and SHA-256 ([protocol.md](protocol.md)).
3. The display downloads it over HTTP from the hub, writing it to the spare
   slot as it arrives. Its screen shows the progress, and the admin page
   does too. It checks the size, the SHA-256, that the image is for its
   chip, and that it carries the board tag `HADBOARD:<board>` (each board's
   build has its own, in [boards.c](../components/board/boards.c)), so an
   image for another board is refused. Then it restarts.
4. The new firmware is **on trial**. It keeps itself once it gets a layout
   from the hub. If the hub is down but the network works, it keeps itself
   after 5 minutes. A crash, a hang or any other reset before then, or 5
   minutes without the network, and the bootloader starts the old firmware
   again (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`).
5. A rolled-back display tells the hub which version failed (`rb` in its
   hello). The admin page shows it, and the hub does not offer that version
   to that display again.

The code is [components/hub/ota.c](../components/hub/ota.c) on the display
and [hub/had_hub/firmware.py](../hub/had_hub/firmware.py) on the hub.

### Installing a build of your own

`scripts/build-firmware.sh` writes, for each board, the merged image for USB
(`dist/home-automation-display-<version>-<board>.bin`) and the app on its own
(`…-app.bin`). Upload the `-app.bin` on the admin page; the hub reads the
board and version from inside the image. Give it a higher `PROJECT_VER` than
the displays run, or the hub will not offer it.

## Hangs and crashes

The task watchdog panics after 10 s, both when a CPU is starved and when
the UI task stops feeding it (it does from a 1 s LVGL timer in
[display.c](../components/display/display.c)). So a UI stuck on a lock, or
waiting for a display frame that never finishes, restarts the board instead
of leaving a frozen screen. A panic writes a core dump (every task's stack)
to the `coredump` partition before the restart.

The display reports why it last started in its hello (`rst`), the hub logs
it as a warning when it was a crash or a hang, and the admin page shows it
in red.

To read the core dump, plug the display in by USB and run, for the 9":

```sh
source ~/esp/esp-idf/export.sh
idf.py -B build-crowpanel_p4_9 -D SDKCONFIG=sdkconfig.crowpanel_p4_9 \
  -p /dev/cu.wchusbserial210 coredump-info
```

It needs the ELF of the exact firmware that crashed (the build directory of
that version). For the PlatformIO boards, use
`esp-coredump info_corefile -t raw -c <dump> .pio/build/<board>/firmware.elf`
after reading the partition with `esptool.py read_flash 0x3E0000 0x10000 <dump>`.

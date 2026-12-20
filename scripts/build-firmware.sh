#!/usr/bin/env bash
# Build the display firmware, and for each board:
#   dist/home-automation-display-<version>-<board>.bin       one image to flash at 0x0
#                                                            (esptool or a web flasher)
#   dist/home-automation-display-<version>-<board>-app.bin   the app alone, for
#                                                            over-the-air updates: the hub
#                                                            serves it, or upload it there
#   scripts/build-firmware.sh              every board
#   scripts/build-firmware.sh st7796r      one (cyd, st7796r, sunton35c, crowpanel_p4_9, crowpanel_s3_7)
# crowpanel_p4_9 (the 9" ESP32-P4) and crowpanel_s3_7 (the 7" ESP32-S3) build
# with ESP-IDF rather than PlatformIO (scripts/idf.sh), and only when ESP-IDF
# is installed.
set -euo pipefail
cd "$(dirname "$0")/.."

BOARDS=("$@")
if [ ${#BOARDS[@]} -eq 0 ]; then
    BOARDS=(cyd st7796r sunton35c)
    [ -f "${IDF_PATH:-$HOME/esp/esp-idf}/export.sh" ] && BOARDS+=(crowpanel_p4_9 crowpanel_s3_7)
fi
PIO=${PIO:-$(command -v pio || echo "$HOME/.platformio/penv/bin/pio")}
scripts/prepare-idf.sh

version=$(sed -n 's/^set(PROJECT_VER "\(.*\)")/\1/p' CMakeLists.txt)
mkdir -p dist
# esptool from PlatformIO if there is one, else whatever is on the PATH.
ESPTOOL=(python3 -m esptool)
pio_esptool="$HOME/.platformio/packages/tool-esptoolpy/esptool.py"
pio_python="$HOME/.platformio/penv/bin/python"
if [ -f "$pio_esptool" ] && [ -x "$pio_python" ]; then ESPTOOL=("$pio_python" "$pio_esptool"); fi

for board in "${BOARDS[@]}"; do
    if [ "$board" = crowpanel_p4_9 ] || [ "$board" = crowpanel_s3_7 ]; then
        BOARD=$board scripts/idf.sh build
        b=build-$board
        out=dist/home-automation-display-${version}-${board}.bin
        # The P4's bootloader sits at 0x2000, the S3's at 0x0 (not the
        # ESP32's 0x1000). ESP-IDF's own esptool: PlatformIO's is too old to
        # know the P4.
        if [ "$board" = crowpanel_p4_9 ]; then chip=esp32p4 boot=0x2000 size=16MB
        else chip=esp32s3 boot=0x0 size=4MB; fi
        (
            # shellcheck disable=SC1091
            source "${IDF_PATH:-$HOME/esp/esp-idf}/export.sh" >/dev/null
            esptool.py --chip "$chip" merge_bin -o "$out" --flash_mode dio --flash_size "$size" \
                "$boot" "$b/bootloader/bootloader.bin" 0x8000 "$b/partition_table/partition-table.bin" \
                0x20000 "$b/home_automation_display.bin"
        )
        cp "$b/home_automation_display.bin" "${out%.bin}-app.bin"
        echo "built $out and ${out%.bin}-app.bin"
        continue
    fi
    "$PIO" run -e "$board"
    b=.pio/build/$board
    out=dist/home-automation-display-${version}-${board}.bin
    "${ESPTOOL[@]}" --chip esp32 merge_bin -o "$out" --flash_mode dio --flash_size 4MB \
        0x1000 "$b/bootloader.bin" 0x8000 "$b/partitions.bin" 0x20000 "$b/firmware.bin"
    cp "$b/firmware.bin" "${out%.bin}-app.bin"
    echo "built $out and ${out%.bin}-app.bin"
done

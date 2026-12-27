#!/usr/bin/env bash
# Build or flash a board built with ESP-IDF rather than PlatformIO: the 9"
# ESP32-P4 (crowpanel_p4_9) and the 7" ESP32-S3 (crowpanel_s3_7). Uses
# ESP-IDF 5.4 from IDF_PATH, or ~/esp/esp-idf.
#   scripts/idf.sh build
#   scripts/idf.sh flash /dev/cu.usbserial-110
#   scripts/idf.sh monitor /dev/cu.usbserial-110
# Its own build directory, sdkconfig and dependency lock, so it never
# disturbs the PlatformIO builds of the other boards.
set -euo pipefail
cd "$(dirname "$0")/.."
BOARD=${BOARD:-crowpanel_p4_9}
IDF_PATH=${IDF_PATH:-$HOME/esp/esp-idf}
if [ ! -f "$IDF_PATH/export.sh" ]; then
    echo "ESP-IDF 5.4 not found at $IDF_PATH (set IDF_PATH). See docs/install.md." >&2
    exit 1
fi
# shellcheck disable=SC1091
source "$IDF_PATH/export.sh" >/dev/null
args=(-B "build-$BOARD" -D "SDKCONFIG=sdkconfig.$BOARD"
      -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;boards/$BOARD/sdkconfig.defaults")
cmd=${1:-build}
port=${2:-}
# The chip comes from the board's own defaults (CONFIG_IDF_TARGET).
target=$(sed -n 's/^CONFIG_IDF_TARGET="\(.*\)"/\1/p' "boards/$BOARD/sdkconfig.defaults")
[ -n "$target" ] || { echo "no CONFIG_IDF_TARGET in boards/$BOARD/sdkconfig.defaults" >&2; exit 1; }
[ -f "build-$BOARD/CMakeCache.txt" ] || idf.py "${args[@]}" set-target "$target"
case $cmd in
    build)   idf.py "${args[@]}" build ;;
    flash)   idf.py "${args[@]}" ${port:+-p "$port"} flash ;;
    monitor) idf.py "${args[@]}" ${port:+-p "$port"} monitor ;;
    *) echo "usage: scripts/idf.sh build | flash [port] | monitor [port]" >&2; exit 2 ;;
esac

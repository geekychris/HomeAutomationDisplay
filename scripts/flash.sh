#!/usr/bin/env bash
# Flash the display over USB. With no port, PlatformIO picks the board.
#   scripts/flash.sh                         build and flash
#   scripts/flash.sh /dev/cu.usbserial-110   on that port
#   scripts/flash.sh --monitor               then show the logs
# BOARD picks the build (default cyd): cyd, st7796r, sunton35c, crowpanel_p4_9, crowpanel_s3_7.
#   BOARD=st7796r scripts/flash.sh
set -euo pipefail
cd "$(dirname "$0")/.."
BOARD=${BOARD:-cyd}
PIO=${PIO:-$(command -v pio || echo "$HOME/.platformio/penv/bin/pio")}
port=() monitor=0
for a in "$@"; do
    case $a in
        --monitor) monitor=1 ;;
        *) port=(--upload-port "$a") ;;
    esac
done
if [ "$BOARD" = crowpanel_p4_9 ] || [ "$BOARD" = crowpanel_s3_7 ]; then   # ESP-IDF, not PlatformIO
    BOARD=$BOARD scripts/idf.sh flash "${port[1]:-}"
    [ $monitor = 1 ] && BOARD=$BOARD scripts/idf.sh monitor "${port[1]:-}"
    exit 0
fi
scripts/prepare-idf.sh
"$PIO" run -e "$BOARD" -t upload ${port[@]+"${port[@]}"}
if [ $monitor = 1 ]; then
    "$PIO" device monitor -e "$BOARD" ${port[1]:+--port "${port[1]}"}
fi

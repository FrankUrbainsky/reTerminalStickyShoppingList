#!/usr/bin/env bash
# Build, flash, and capture boot logs for the reTerminal Sticky firmware.
# Usage: scripts/flash-run.sh [capture_seconds]
set -euo pipefail

CAPTURE="${1:-20}"
PROJ="$(cd "$(dirname "$0")/.." && pwd)"
export PATH="$HOME/esp/python/bin:$PATH"

cd "$PROJ"
# shellcheck disable=SC1091
. "$HOME/esp/esp-idf/export.sh" >/dev/null 2>&1

idf.py build >/tmp/opencode/build.log 2>&1 || {
    echo "BUILD FAILED — see /tmp/opencode/build.log"
    grep -nE "error:|FAILED" /tmp/opencode/build.log | head -20
    exit 1
}
echo "BUILD OK"

sg dialout -c "export PATH=\$HOME/esp/python/bin:\$PATH && cd $PROJ && . \$HOME/esp/esp-idf/export.sh >/dev/null 2>&1 && idf.py -p /dev/ttyACM0 flash" \
    >/tmp/opencode/flash.log 2>&1 || {
    echo "FLASH FAILED — see /tmp/opencode/flash.log"
    tail -20 /tmp/opencode/flash.log
    exit 1
}
echo "FLASH OK"

if [ "$CAPTURE" != "0" ]; then
    sleep 1
    sg dialout -c "stty -F /dev/ttyACM0 115200 raw -echo; timeout $CAPTURE cat /dev/ttyACM0" \
        2>/dev/null >/tmp/opencode/monitor.log || true
    echo "CAPTURED $(wc -l </tmp/opencode/monitor.log) lines -> /tmp/opencode/monitor.log"
else
    echo "CAPTURE SKIPPED"
fi
#!/bin/sh
# Builds the firmware: embeds the web page, runs the host unit tests, compiles with arduino-cli.
#   ./build.sh                 build into build/
#   ./build.sh --upload PORT   build, then flash over USB serial (e.g. /dev/cu.usbserial-10)
set -e
cd "$(dirname "$0")"
FQBN="esp8266:esp8266:d1_mini_clone:xtal=160"
BAUD=230400  # faster speeds corrupt through the D1 Mini's CH340 on macOS

python3 tools/embed_web.py
./test/run.sh
arduino-cli compile -b "$FQBN" --warnings all --output-dir build . 2>&1 | tee build/compile.log 2>/dev/null || true
[ -f build/xpa125b-lite.ino.bin ] || { echo "build failed" >&2; exit 1; }
# Our own code builds without warnings (the async web server library's headers have a few of their own).
if grep -E 'warning:' build/compile.log | grep -v '/libraries/' | grep -q .; then
  echo "warnings in xpa125b-lite's own code (see above)" >&2
  exit 1
fi
ls -l build/xpa125b-lite.ino.bin

if [ "$1" = "--upload" ]; then
  [ -n "$2" ] || { echo "usage: $0 --upload PORT" >&2; exit 2; }
  arduino-cli upload -b "$FQBN:baud=$BAUD" -p "$2" --input-dir build .
fi

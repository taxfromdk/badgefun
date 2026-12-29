#!/bin/bash
# Flash the badge over USB.
#
#   ./flash.sh [firmware.bin]
#
# A badge that already runs this firmware is asked to start its bootloader by
# itself, and nobody has to touch it. Otherwise hold the boot button (KEY2)
# for two seconds: the script waits for the bootloader either way. Needs wchisp, on the PATH or next to this script.
cd "$(dirname "$0")" || exit 1
W=$(command -v wchisp || echo ./wchisp)
FW=${1:-build/badgemagic-ch582.bin}
[ -f "$FW" ] || { echo "no firmware at $FW: run ./build.sh first"; exit 1; }
if ! lsusb -d 4348:55e0 >/dev/null 2>&1; then
  T=$(ls /dev/ttyACM* 2>/dev/null | head -1)
  if [ -n "$T" ] && lsusb -d 0416:5020 >/dev/null 2>&1; then
    stty -F "$T" raw -echo 2>/dev/null
    printf 'wch-ispT' > "$T"
    echo "asked the badge for its bootloader"
  else
    echo "badge not found on USB as the app: hold the boot button"
  fi
fi
for i in $(seq 1 ${WAIT:-300}); do
  lsusb -d 4348:55e0 >/dev/null 2>&1 && break
  [ "$i" = 60 ] && echo "no bootloader yet: hold the boot button"
  sleep 0.1
done
lsusb -d 4348:55e0 >/dev/null 2>&1 || { echo "FAILED: no bootloader"; exit 1; }
sleep 0.4
"$W" config reset 2>&1 | grep -i error
sleep 0.3
"$W" flash "$FW" 2>&1 | grep -i -E "verify ok|error" | sed 's/.*INFO. //'
rc=${PIPESTATUS[0]}
if [ "$rc" != 0 ]; then
  echo "FAILED: flash exit code $rc; restarting the badge"
  "$W" reset 2>&1 | tail -1
  exit 1
fi
for i in $(seq 1 100); do lsusb -d 0416:5020 >/dev/null 2>&1 && break; sleep 0.1; done
if lsusb -d 0416:5020 >/dev/null 2>&1; then
  echo "flashed $(grep -o 'V [0-9]*' src/build_stamp.h 2>/dev/null), badge is back on USB"
else
  echo "flashed, but the badge did not come back on USB"; exit 1
fi

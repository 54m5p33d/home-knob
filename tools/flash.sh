#!/bin/bash
# Build the firmware in a folder without spaces (ESP-IDF requires that) and flash it.
# If the knob is in computer-control mode, it is first asked to restart in programming mode.
set -e; here="$(cd "$(dirname "$0")/.." && pwd)"; b="${KNOB_BUILD:?set KNOB_BUILD to a build folder without spaces}"; py="${KNOB_PY:-python3}"
rsync -a "$here/firmware/" "$b/"; . ~/esp/esp-idf/export.sh >/dev/null 2>&1; cd "$b"
touch main/CMakeLists.txt; idf.py build > build.log 2>&1 || { grep -E 'error:|undefined reference' build.log | cut -c1-240; exit 1; }
port=$("$py" "$here/tools/port.py" jtag | cut -d' ' -f1)
if [ -z "$port" ]; then
  cdc=$("$py" "$here/tools/port.py" cdc | cut -d' ' -f1); [ -n "$cdc" ] || { echo "knob not found: hold the knob while plugging it in, or use BOOT and RESET"; exit 1; }
  echo "asking the knob on $cdc to restart in programming mode"; "$py" -c "import serial,time; s=serial.Serial('$cdc'); s.write(b'prog\n'); s.flush(); time.sleep(.3)" || true
  for i in $(seq 40); do port=$("$py" "$here/tools/port.py" jtag | cut -d' ' -f1); [ -n "$port" ] && break; sleep .5; done
  [ -n "$port" ] || { echo "programming port did not appear"; exit 1; }
fi
echo "flashing on $port"; idf.py -p "$port" -b 921600 flash 2>&1 | tr '\r' '\n' | grep -E 'verified|rror|Hard'

#!/bin/bash
# Build the firmware. Each build gets the time of day as its version ("V HHMM"),
# which the badge shows for a second when it starts.
#
#   ./build.sh                    the board this was developed on (see BOARD)
#   BOARD="KEY_COUNT=2" ./build.sh
#   PREFIX=/path/to/bin/riscv-none-embed- ./build.sh
#
# BOARD holds the make options for your board; the README lists them.
cd "$(dirname "$0")" || exit 1
BOARD=${BOARD:-LED_T_PB6=1 KEY_COUNT=2}
STAMP=$(date +%H%M)
echo "#define BUILD_STAMP \"V $STAMP\"" > src/build_stamp.h
[ -n "$PREFIX" ] && export PREFIX
make -j"$(nproc)" $BOARD > build.log 2>&1
rc=$?
grep -E "error:|undefined reference" build.log | head
# The heap may grow from the end of the variables to 2048 bytes below the top
# of RAM (src/util.c), and the USB descriptors alone take 300 bytes of it at
# the start: with less, the badge comes up without its serial port.
if [ $rc = 0 ]; then
	ebss=$(${PREFIX}nm build/*.elf | awk '$3 == "_ebss" { print $1 }')
	top=$(${PREFIX}nm build/*.elf | awk '$3 == "_eusrstack" { print $1 }')
	room=$((0x$top - 2048 - 0x$ebss))
	if [ "$room" -lt 400 ]; then
		echo "error: only $room bytes of heap left (400 needed): too many variables" | tee -a build.log
		rc=3
	fi
fi
echo "build exit $rc, version V $STAMP (log: build.log)"
exit $rc

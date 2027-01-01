#!/bin/sh
# Builds and runs the VCU simulation, see vcuSimTest.c. Arguments are passed on to it.
# FW=<path of another checkout> runs the same scenarios on the VCU code there
set -e
test=$(cd "$(dirname "$0")" && pwd)
fw=$(cd "${FW:-$test/../..}" && pwd)
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT

if [ ! -f "$fw/Gen/vcu_F7/Src/vcu_F7_can.c" ]; then
    echo "Run \"make vcu\" first, this needs the CAN code it generates"
    exit 1
fi

flags="-g -O1 -Wall -Wno-format -funsigned-char -U_FORTIFY_SOURCE
    -DBOARD_NAME=vcu_F7 -DBOARD_NAME_UPPER=VCU_F7 -DBOARD_ID=ID_VCU_F7 -DBOARD_TYPE=F7 -DBOARD_TYPE_F7=1
    -DCUR_DATE=\"\" -DCUR_TOP_BRANCH=\"\" -DCUR_HASH=\"\" -DRELEASE_NOTES=\"\"
    -I$test/stubs -I$fw/vcu/Inc -I$fw/common/Inc -I$fw/common/f7/Inc -I$fw/Gen/vcu_F7/Inc
    -I$fw/vcu/Cube-F7-Src-respin/Inc $CFLAGS"

cd "$out"
gcc $flags -DSIM_FIRMWARE -include "$test/simStubs.h" -c \
    "$fw"/vcu/Src/*.c "$fw/vcu/Cube-F7-Src-respin/Src/freertos.c" "$fw/Gen/vcu_F7/Src/vcu_F7_can.c" \
    "$fw/common/Src/userCan.c" "$fw/common/Src/debug.c" "$fw/common/Src/state_machine.c" "$fw/common/Src/watchdog.c" \
    "$fw/common/Src/canHeartbeat.c" "$fw/common/Src/generalErrorHandler.c" "$fw/common/Src/canReceiveCommon.c" \
    "$fw/common/Src/mathUtils.c" "$fw/common/Src/FreeRTOS_CLI.c"
if grep -q "^ *handleWatchdogReset();" "$fw/vcu/Cube-F7-Src-respin/Src/main.c"; then
    flags="$flags -DMAIN_HANDLES_WATCHDOG_RESET"
fi
gcc $flags *.o "$test/simRtos.c" "$test/vcuSimTest.c" -o vcuSimTest -lm -z muldefs
cd "$fw"
"$out/vcuSimTest" "$@"

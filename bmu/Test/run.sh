#!/bin/bash
# Runs the real BMU firmware on a PC, against a simulated car: the shutdown loop with its latches, contactors, HV bus, AMS
# boards, IVT, IMD and the CAN messages of the other boards. See bmuSimTest.c for the scenarios
#
#   make bmu                               generates the CAN code that this needs
#   bash bmu/Test/run.sh                   every scenario, with 2 seeds each
#   bash bmu/Test/run.sh -n 40 random brb  these scenarios, with 40 seeds each
#   bash bmu/Test/run.sh -v imd_trip       one run, showing what happens and what the debug UART prints. -s 5 for seed 5
#
# FW=<path of another checkout> runs the same scenarios on the BMU code there.
# Needs Linux (or WSL) on an x86 PC and a gcc that can build 32 bit programs: sudo apt install gcc gcc-multilib
set -e
test=$(cd "$(dirname "$0")" && pwd)
fw=$(cd "${FW:-$test/../..}" && pwd)

seeds=2
first=0
verbose=0
while getopts "n:s:v" option; do
    case $option in
        n) seeds=$OPTARG ;;
        s) first=$OPTARG ;;
        v) verbose=1 ;;
        *) exit 2 ;;
    esac
done
shift $((OPTIND - 1))

if [ ! -f "$fw/Gen/bmu/Src/bmu_can.c" ]; then
    echo "Run \"make bmu\" first, this needs the CAN code it generates"
    exit 1
fi
if ! echo "#include <stdio.h>" | gcc -m32 -fsyntax-only -xc - 2>/dev/null; then
    echo "gcc can't build 32 bit programs: sudo apt install gcc gcc-multilib"
    exit 1
fi

out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT

cube="$fw/bmu/Cube-F7-Src-respin"
rtos="$cube/Middlewares/Third_Party/FreeRTOS/Source"
hal="$cube/Drivers/STM32F7xx_HAL_Driver/Inc"
flags=(
    -m32 -std=gnu11 -g -O1 -fno-strict-aliasing -U_FORTIFY_SOURCE
    -funsigned-char -fshort-enums # Like on the ARM
    -DSTM32F767xx -DUSE_HAL_DRIVER -DBOARD_NAME=bmu -DBOARD_NAME_UPPER=BMU -DBOARD_ID=ID_BMU
    -DBOARD_TYPE=F7 -DBOARD_TYPE_F7=1 '-DCUR_DATE=""' '-DCUR_TOP_BRANCH=""' '-DCUR_HASH=""' '-DRELEASE_NOTES=""'
    -I"$test" # First, as it has its own FreeRTOSConfig.h and portmacro.h
    -I"$fw/common/Inc" -I"$fw/common/f7/Inc" -I"$fw/bmu/Inc" -I"$fw/bmu/Inc/F7_Inc" -I"$fw/Gen/bmu/Inc" -I"$cube/Inc"
    -I"$hal" -I"$hal/Legacy" -I"$rtos/include" -I"$rtos/CMSIS_RTOS"
    -I"$cube/Drivers/CMSIS/Device/ST/STM32F7xx/Include" -I"$cube/Drivers/CMSIS/Include"
    $CFLAGS
)

compile() { # compile <source file> [extra flags]
    source=$1
    shift
    gcc "${flags[@]}" "$@" -c "$source" -o "$out/$(basename "$source" .c).o" || touch "$out/failed"
}

# Every firmware function reports when it starts, so a run can let the next RTOS tick happen right there (simHal.c)
for file in "$fw"/bmu/Src/*.c "$fw"/bmu/Src/F7_Src/*.c "$fw"/Gen/bmu/Src/*.c "$fw/common/f7/Src/userCanF7.c" \
    "$fw"/common/Src/{userCan,debug,state_machine,FreeRTOS_CLI,watchdog,canHeartbeat,generalErrorHandler,canReceiveCommon,mathUtils}.c
do
    compile "$file" -w -include "$test/simPre.h" -finstrument-functions -D_write=firmware_write &
done
compile "$cube/Src/main.c" -w -include "$test/simPre.h" -Dmain=firmware_main &
compile "$cube/Src/freertos.c" -w -DSIM_CUBE_FREERTOS &
for file in "$cube"/Src/{gpio,can}.c "$rtos"/{tasks,queue,list,timers,event_groups}.c \
    "$rtos/portable/MemMang/heap_4.c" "$rtos/CMSIS_RTOS/cmsis_os.c"
do
    compile "$file" -w -include "$test/simPre.h" &
done
for file in "$test"/*.c; do
    compile "$file" -Wall -Wno-format &
done
wait
[ ! -f "$out/failed" ]
gcc -m32 $CFLAGS "$out"/*.o -o "$out/bmuSimTest" -lm -Wl,-z,muldefs 2> "$out/link.txt" || { cat "$out/link.txt"; exit 1; }

if [ $verbose = 1 ]; then
    "$out/bmuSimTest" "${1:?which scenario}" "$first" -v -u
    exit
fi

scenarios="${*:-$("$out/bmuSimTest")}"
for scenario in $scenarios; do
    for seed in $(seq "$first" $((first + seeds - 1))); do
        echo "$scenario $seed"
    done
done > "$out/runs.txt"
# A tick at a random moment every few ms (-p300) finds the places where two tasks get in each other's way
xargs -P "$(nproc)" -L 1 sh -c 'timeout -s KILL 300 "$0" "$1" "$2" -p300 > "$0.$1.$2.txt" 2>&1 ||
    echo "FAILED $1 seed $2, exit code $?" >> "$0.$1.$2.txt"' "$out/bmuSimTest" < "$out/runs.txt"

failed=$(grep -L "^passed" "$out"/bmuSimTest.*.txt || true)
if [ -n "$failed" ]; then
    grep -h "FAIL" $failed
fi
echo "$(grep -l "^passed" "$out"/bmuSimTest.*.txt | wc -l) of $(wc -l < "$out/runs.txt") runs passed"
[ -z "$failed" ]

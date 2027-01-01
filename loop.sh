#!/bin/bash
# Runs native/loop.c, send.c or both.c once on the goggles over USB (docs/trials.md):
#   loop.sh BUILD_FOLDER LOG_FOLDER WAVE:RATE:GAIN...     the amplifiers stay off
#   loop.sh send BUILD_FOLDER LOG_FOLDER ROUNDS WAVE...   this TRANSMITS, unless ROUNDS is 0
#   loop.sh both BUILD_FOLDER LOG_FOLDER SECONDS[:GAIN,...] [WAVE...] receives the drone; with WAVEs it also TRANSMITS
# Copies the program, the radio's firmware and the WAVE files to /tmp/loop, which is in memory, runs it there,
# fetches what the radio recorded, and removes its own files again.
set -u
program=loop
case ${1-} in send|both) program=$1; shift;; esac
[ $# -ge 3 ] || { echo "loop.sh [send|both] BUILD_FOLDER LOG_FOLDER [ROUNDS|SECONDS] WAVE..."; exit 2; }
build=$1 logs=$2 first=out; shift 2
[ $program = loop ] || { first=$1; shift; }
folder=/tmp/loop
files=("$build/$program" "$build/fpvos_ap.bin" "$build/fpvos_l1c_standalone.bin") plays=() names="$program fpvos_ap.bin fpvos_l1c_standalone.bin out.0" n=0
for play; do
    wave=${play%%:*} n=$((n + 1))
    files+=("$wave") plays+=("$(basename "$wave")${play#"$wave"}") names="$names $(basename "$wave") out.$n"
done
for f in "${files[@]}"; do [ -f "$f" ] || { echo "missing: $f"; exit 1; }; done
[ "$(adb get-state 2>/dev/null)" = device ] || { echo "the goggles are not connected"; exit 1; }
# DJI's firmware in the radio is 2ca3:1020. If another is there, some receiver is in use
stock='grep -l 2ca3 /sys/bus/usb/devices/*/idVendor 2>/dev/null | while read f; do grep -q 1020 "${f%idVendor}idProduct" && echo stock; done'
adb shell "$stock" | grep -q stock || { echo "DJI's radio is not there: close OpenIPC or any other receiver first"; exit 1; }
mkdir -p "$logs"
adb shell "mkdir $folder && echo made" | grep -q made || { echo "$folder is there already: look what it is"; exit 1; }
clean() {
    adb shell "n=0; while pidof $program > /dev/null && [ \$n -lt 90 ]; do sleep 1; n=\$((n+1)); done
        if pidof $program > /dev/null; then echo 'NOT CLEANED UP: the program still runs'; else cd $folder && rm -f $names && cd / && rmdir $folder && echo 'cleaned up'; fi" ||
        echo "NOT CLEANED UP: switch the goggles off and on"
}
trap clean EXIT
adb push "${files[@]}" $folder/ > /dev/null || exit 1
adb shell "cd $folder && chmod 700 $program && ./$program $first ${plays[*]-} 2>&1; echo \"result \$?\"" | tee "$logs/output.txt"
for i in $(seq 0 $n); do adb pull $folder/out.$i "$logs/" > /dev/null 2>&1; done
adb shell "$stock" | grep -q stock && echo "DJI's radio is there" || echo "DJI'S RADIO IS NOT THERE: restart the goggles"
tail -1 "$logs/output.txt" | grep -q '^result 0'

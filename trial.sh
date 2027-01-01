#!/bin/bash
# Runs one trial on the goggles over USB (docs/trials.md): trial.sh BUILD_FOLDER LOG_FOLDER "COMMAND" [FILE...]
# Copies the programs and FILEs to /tmp/livevideo, which is in memory, runs COMMAND there, fetches the logs, and removes its
# own files again, once none of its programs runs any more. If BUILD_FOLDER has link_own, it is for `livevideo own`, which TRANSMITS.
set -u
build=$1 logs=$2 command=$3; shift 3
folder=/tmp/livevideo
receiver=(radio)
[ ! -f "$build/link_own" ] || receiver=(link_own fpvos_ap.bin fpvos_l1c_standalone.bin)
files=("$build/livevideo" "${receiver[@]/#/$build/}" "$build/maburgs.toml" "$@")
for f in "$build"/*.dpf "$build"/stats.gfont; do [ ! -f "$f" ] || files+=("$f"); done # the OSD's font
for f in "${files[@]}"; do [ -f "$f" ] || { echo "missing: $f"; exit 1; }; done
[ "$(adb get-state 2>/dev/null)" = device ] || { echo "the goggles are not connected"; exit 1; }
mkdir -p "$logs"
adb shell "mkdir $folder && echo made" | grep -q made || { echo "$folder is there already: look what it is"; exit 1; }
names=$(for f in "${files[@]}"; do basename "$f"; done | tr '\n' ' ')
clean() {
    adb shell "n=0; while ls -l /proc/[0-9]*/exe 2>/dev/null | grep -q $folder/ && [ \$n -lt 120 ]; do sleep 1; n=\$((n+1)); done
        [ \$n -lt 120 ] || { echo 'NOT CLEANED UP: a program still runs'; exit 1; }
        cd $folder && rm -f $names open_ofdm.log view.lock status ready && cd / && rmdir $folder && echo 'cleaned up'" ||
        echo "NOT CLEANED UP: switch the goggles off and on"
}
trap clean EXIT
adb push "${files[@]}" $folder/ > /dev/null || exit 1
adb shell "cd $folder && chmod 700 livevideo $receiver && { $command; } 2>&1; echo \"result \$?\"" | tee "$logs/output.txt"
adb pull $folder/open_ofdm.log "$logs/" > /dev/null 2>&1
tail -1 "$logs/output.txt" | grep -q '^result 0'

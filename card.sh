#!/bin/bash
# A trial with the USB Wi-Fi card, which needs the goggles' only socket (docs/trials.md):
#   card.sh start BUILD_FOLDER "OPTIONS of card"    copies the program to /tmp/card, which is in memory, and starts it. Then swap the cable for the card
#   card.sh both BUILD_FOLDER "OPTIONS of livevideo card"    the same with livevideo and link: the video on the screen, and the card SENDS
#   card.sh fetch LOG_FOLDER                        with the computer connected again: waits for its end, fetches the logs, removes its own files
set -u
folder=/tmp/card
[ "$(adb get-state 2>/dev/null)" = device ] || { echo "the goggles are not connected"; exit 1; }
case ${1-} in
start)
    [ -f "$2/card" ] || { echo "missing: $2/card"; exit 1; }
    adb shell "mkdir $folder && echo made" | grep -q made || { echo "$folder is there already: look what it is"; exit 1; }
    adb push "$2/card" $folder/card > /dev/null || exit 1
    adb shell "cd $folder && chmod 700 card && { setsid $folder/card $3 -o packets < /dev/null > log 2>&1 & } ; sleep 1; cat $folder/log; echo started";;
both)
    files=("$2/livevideo" "$2/link" "$2/maburgs.toml")
    for f in "$2"/*.dpf; do [ ! -f "$f" ] || files+=("$f"); done # the OSD's font
    for f in "${files[@]}"; do [ -f "$f" ] || { echo "missing: $f"; exit 1; }; done
    adb shell "mkdir $folder && echo made" | grep -q made || { echo "$folder is there already: look what it is"; exit 1; }
    for f in "${files[@]}"; do adb push "$f" "$folder/$(basename "$f")" > /dev/null || exit 1; done
    adb shell "cd $folder && chmod 700 livevideo link && { setsid $folder/livevideo card $3 < /dev/null > log 2>&1 & } ; sleep 1; cat $folder/log; echo started";;
fetch)
    mkdir -p "$2"
    adb shell "n=0; while pidof card livevideo link > /dev/null && [ \$n -lt 60 ]; do sleep 1; n=\$((n+1)); done"
    adb pull $folder/log "$2/log" > /dev/null; adb pull $folder/packets "$2/packets" > /dev/null 2>&1
    [ -s "$2/log" ] || { echo "NOT CLEANED UP: no log fetched"; exit 1; }
    adb shell "if pidof card livevideo link > /dev/null; then echo 'NOT CLEANED UP: the program still runs'; else
        cd $folder && rm -f card log packets livevideo link maburgs.toml osd-*.dpf devourer-usb-*.lock /tmp/devourer-usb-*.lock && cd / && rmdir $folder && echo 'cleaned up'; fi" | tee "$2/cleaned"
    grep -q '^cleaned up' "$2/cleaned" || { echo "NOT CLEANED UP: look into $folder"; exit 1; };;
*) echo 'card.sh start|both BUILD_FOLDER "OPTIONS" | fetch LOG_FOLDER'; exit 2;;
esac

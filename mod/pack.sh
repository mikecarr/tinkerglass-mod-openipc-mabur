#!/bin/bash
# Packs the goggles' menu entry as a tinkerglass mod: mod/pack.sh BUILD_FOLDER OUTPUT.zip
#   BUILD_FOLDER: from native/build-goggles.sh BUILD_FOLDER livevideo link link_own
#     Without link in it the mod is small enough for a temporary installation, and cannot use the Wi-Fi card.
# Needs tinkerglass's sources with its node_modules in $TINKERGLASS, and Node 24 or newer for Linux on x86-64 in $NODE_LINUX. It uses copies of them, in the
# container of build-goggles.sh, which has no network.
# The result has mabur's code in it, which has no licence: do not pass it on.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${TINKERGLASS:?is not set: the folder of the tinkerglass sources}" "${NODE_LINUX:?is not set: the program node for Linux}"
[ $# = 2 ] || { echo 'mod/pack.sh BUILD_FOLDER OUTPUT.zip'; exit 2; }
work=$(mktemp -d)
trap 'rm -r "$work"' EXIT
mkdir -p "$work/mod/assets"
cp "$here/mod.json" "$here/start.c" "$here/awake.c" "$here/awake.h" "$here/record.c" "$here/clean.c" "$here/clip.c" "$here/bgsupp.h" "$work/mod/"
[ ! -f "$1/link" ] || cp "$1/link" "$work/mod/assets/"
for f in livevideo link_own fpvos_ap.bin fpvos_l1c_standalone.bin maburgs.toml osd-icons.dpf osd-text.dpf stats.gfont; do cp "$1/$f" "$work/mod/assets/"; done
cp "$here/../native/LICENSE-AGPL-3.0" "$here/../native/fonts/LICENSE-GPL3.txt" "$work/mod/assets/"
cp "$NODE_LINUX" "$work/node"
COPYFILE_DISABLE=1 tar --no-xattrs --exclude ./.git --exclude ./out --exclude ./mods-external -cf - -C "$work" mod node -C "$TINKERGLASS" . |
    docker run --rm -i --platform linux/amd64 --network none --cap-drop ALL --entrypoint sh opendji-mods-builder -c '
        mkdir /tmp/w && cd /tmp/w && tar -xof - && export ANDROID_NDK_HOME=$(echo /opt/android-ndk-*) HOME=/tmp &&
        ./node host/cli/src/main.ts dev pack --dir=/tmp/w/mod >&2 && cat out/tinkerglass-mod.zip' > "$work/zip"
mv "$work/zip" "$2"
unzip -l "$2"

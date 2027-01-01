#!/bin/sh
# Builds the programs for the goggles in a container without network: build-goggles.sh FOLDER PROGRAM...
# PROGRAM: radio, or one of build.sh's. Needs $OPENOFDM, $TINKERGLASS (its checkout) and $TG_STREAM (folder of tg_stream.h)
# for radio, $MABUR and $MABUR_GROUND for livevideo, videotest and link,
# $DEVOURER and $LIBUSB for card and link, $FPVOS and $TINKERGLASS for loop, send, both and link_own (this one also mabur's), which come with the radio's firmware.
set -e
here=$(cd "$(dirname "$0")/.." && pwd)
out=$1; shift
mkdir -p "$out"
work=$(mktemp -d)
trap 'rm -r "$work"' EXIT
mkdir "$work/src"
cp -R "$here/native" "$here/replay" "$work/src/"
[ -z "$MABUR" ] || { mkdir -p "$work/mabur"; cp -R "$MABUR/common" "$MABUR/third_party" "$work/mabur/"; }
[ -z "$MABUR_GROUND" ] || { mkdir -p "$work/ground/gs"; cp -R "$MABUR_GROUND/gs/src" "$MABUR_GROUND/gs/core_sources.cmake" "$work/ground/gs/"; cp -R "$MABUR_GROUND/third_party" "$work/ground/"; }
case " $* " in *" card "*|*" link "*)
    mkdir "$work/devourer" "$work/libusb"
    cp -R "$DEVOURER/src" "$DEVOURER/hal" "$work/devourer/"
    cp -R "$LIBUSB/libusb" "$LIBUSB/android" "$work/libusb/";;
esac
case " $* " in *" radio "*)
    cp -R "$OPENOFDM/view" "$OPENOFDM/gen" "$OPENOFDM/src" "$OPENOFDM/contract.json" "$work/"
    [ ! -d "$OPENOFDM/fw" ] || cp -R "$OPENOFDM/fw" "$work/"
    mkdir "$work/sdk"
    cp "$TG_STREAM/tg_stream.h" "$TINKERGLASS"/device/sdk/*.h "$work/sdk/"
    (cd "$work" && patch -s -p1 --fuzz=0 -i src/native/radio.patch)
    cp "$here/native/ring.h" "$work/view/";;
esac
case " $* " in *" loop "*|*" send "*|*" both "*|*" link_own "*)
    mkdir "$work/fpvos" "$work/tgsdk"
    for f in dsp include gen service; do cp -R "$FPVOS/$f" "$work/fpvos/"; done
    cp "$TINKERGLASS"/device/sdk/*.h "$work/tgsdk/"
    (cd "$work/fpvos" && patch -s -p1 --fuzz=0 -i ../src/native/fpvos.patch);;
esac
cat > "$work/make.sh" <<'M'
set -e
bin=$(echo /opt/android-ndk-*/toolchains/llvm/prebuilt/linux-x86_64/bin)
export CC="$bin/clang --target=aarch64-linux-android28" CXX="$bin/clang++ --target=aarch64-linux-android28 -static-libstdc++ -Wno-unused-command-line-argument" AR=$bin/llvm-ar
[ -d /w/mabur ] && export MABUR=/w/mabur MABUR_GROUND=/w/ground
[ -d /w/devourer ] && export DEVOURER=/w/devourer LIBUSB=/w/libusb
[ -d /w/fpvos ] && export FPVOS=/w/fpvos TG_SDK=/w/tgsdk
mkdir -p /tmp/o; cd /tmp/w
for p; do
    if [ "$p" = radio ]; then
        mkdir -p /tmp/radio
        ls view/*.c | xargs -P 6 -I{} sh -c '$CC -std=gnu11 -O3 -ffast-math -mcpu=cortex-a55+fp16+dotprod -DTG_FILE_STREAM_SOCKET='\''"stream.sock"'\'' -Isdk -Igen -Iview -w -c "$1" -o "/tmp/radio/$(basename "$1").o"' sh {}
        $CC -o /tmp/o/radio /tmp/radio/*.o -ldl -lm
    else
        sh src/native/build.sh /tmp/o/$p $p -mtune=cortex-a55 >&2
        if [ "$p" = loop ] || [ "$p" = send ] || [ "$p" = both ] || [ "$p" = link_own ]; then # as tinkerglass builds them
            for i in ap_fpvos:fpvos_ap l1c_fpvos:fpvos_l1c_standalone; do
                s=$FPVOS/dsp/m7/${i%:*} o=${i#*:}
                $bin/clang --target=armv7em-none-eabi -mcpu=cortex-m7 -mthumb -mfloat-abi=soft -O2 -ffreestanding -fno-builtin -std=gnu11 \
                    -Wall -Wextra -Werror -I$FPVOS/gen -c -o /tmp/$o.o $s.c
                $bin/ld.lld -T $s.ld -o /tmp/$o.elf /tmp/$o.o
                $bin/llvm-objcopy -O binary /tmp/$o.elf /tmp/o/$o.bin
            done
        fi
    fi
    $bin/llvm-strip /tmp/o/$p
    echo "$p needs:" $($bin/llvm-readelf -d /tmp/o/$p | sed -n 's/.*NEEDED.*\[\(.*\)\]/\1/p') >&2
done
tar -cf - -C /tmp/o .
M
COPYFILE_DISABLE=1 tar --no-xattrs -cf - -C "$work" . |
    docker run --rm -i --platform linux/amd64 --network none --cap-drop ALL --entrypoint sh opendji-mods-builder -c \
    'mkdir /tmp/w && tar -xof - -C /tmp/w && ln -s /tmp/w /w 2>/dev/null; [ -d /w ] || sed -i s,/w/,/tmp/w/,g /tmp/w/make.sh; sh /tmp/w/make.sh "$@"' sh "$@" | tar -xof - -C "$out"
case " $* " in *" livevideo "*) cp "$MABUR_GROUND/gs/bundle/maburgs.default.toml" "$out/maburgs.toml"; cp "$here"/native/fonts/*.dpf "$out/"
    python3 "$here/native/stats_font.py" "$MABUR_GROUND/gs/player/bundle/gs_osd.gfont" "$out/stats.gfont";; esac
for p; do [ -s "$out/$p" ] || { echo "$p was not built" >&2; exit 1; }; done

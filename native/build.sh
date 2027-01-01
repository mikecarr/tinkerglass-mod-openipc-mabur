#!/bin/sh
# Build a program: build.sh OUTPUT [rxtest|rxlive|txtest|loop|looptest|send|sendtest|both|bothtest|videotest|livevideo|gatetest|screentest|supervisetest|osdtest|card|link|linktest|link_own|link_owntest] [extra compiler options]
# card and link need the sources of devourer and libusb in $DEVOURER and $LIBUSB (linktest, with tests/fake_link.cpp for the card: devourer).
# loop, send and both need the sources of fpvOS in $FPVOS, and tinkerglass's device/sdk in $TG_SDK (looptest, sendtest and bothtest, with
# tests/fake_s2.c and fake_turns.c for the radio: only fpvOS).
# link_own, which has the goggles' own radio, needs those of fpvOS instead (link_owntest: with tests/fake_s2.c and fake_air.cpp for the radio).
# videotest, livevideo and link need the sources of mabur and mabur-ground, whose folders are in $MABUR and $MABUR_GROUND.
set -e
here=$(cd "$(dirname "$0")" && pwd)
out=$1; shift
name=rxtest
case ${1-} in rx*|txtest|loop|looptest|send|sendtest|both|bothtest|videotest|livevideo|gatetest|screentest|supervisetest|osdtest|card|link|linktest|link_own|link_owntest) name=$1; shift;; esac
flags="-O3 -march=armv8.2-a+crc+dotprod -Wall -Wextra -pthread"
c="${CC:-cc} -std=gnu11 -ffast-math $flags"
# The USB Wi-Fi card's driver, and the files which use it: $1. $2: more options for these
driver() {
    d=$DEVOURER u=$LIBUSB/libusb
    includes="-I$u -I$d/src -I$d/hal ${2-}"
    for f in 8814a 8822c 8822e 8822b 8821c; do includes="$includes -I$d/hal/phydm/rtl$f"; done
    cc="${CC:-cc} -std=gnu11 $flags -w -I$LIBUSB/android -I$u/os $includes" cxx="${CXX:-c++} -std=c++20 $flags -w -DNDEBUG -DDEVOURER_HAVE_JAGUAR1=1 $includes"
    case ${CXX-} in *android*) cxx="$cxx -fexperimental-library" more="-fexperimental-library -llog";; esac # its C++ library has std::jthread only so
    export objects cc cxx options
    # As in devourer's CMakeLists.txt, for the RTL8812AU only
    usb="core descriptor hotplug io sync strerror os/linux_usbfs os/events_posix os/threads_posix os/linux_netlink"
    case $(uname)${CXX-} in *android*) ;; Darwin) usb= more=$(pkg-config --libs libusb-1.0);; esac # a Mac has its own libusb
    { for f in $usb; do echo "$u/$f.c"; done
      for f in Radiotap.c HalmacCfgParam.cpp ParsedRadioPacket.cpp RadiotapBuilder.cpp RtlAdapter.cpp UsbTransport.cpp UsbDeviceLock.cpp \
          UsbOpen.cpp TxMode.cpp TxPower.cpp LinkHealth.cpp chanmig/ChannelScore.cpp chanmig/MigGate.cpp sensing/SenseWindow.cpp SignalStop.cpp \
          DeviceProbe.cpp WiFiDriver.cpp LaCapture.cpp CrossPathCapture.cpp PhyTableLoader.cpp; do echo "$d/src/$f"; done
      for f in hal8812a_fw.c hal8821a_fw.c Hal8812PwrSeq.c Hal8821APwrSeq.c Hal8812a_TxPwrTrack.cpp; do echo "$d/hal/$f"; done
      for f in RtlJaguarDevice HalModule RadioManagementModule EepromManager FirmwareManager Iqk8812a PhydmWatchdog PowerTracking8812a \
          FrameParser BbDbgportReader; do echo "$d/src/jaguar1/$f.cpp"; done
      printf '%s\n' $1; } |
        xargs -P 8 -I{} sh -c 'case $1 in *.c) c=$cc;; *) c=$cxx;; esac; $c $options -c "$1" -o "$objects/$(basename "$1").o"' sh {}
}
case $name in
rx*) [ $name = rxtest ] || set -- "$@" "$here/stream.c"
    exec $c "$@" -o "$out" "$here/$name.c" "$here/pool.c" "$here/frames.c" "$here/rx.c" "$here/ldpc.c" -lm;;
txtest) exec $c "$@" -o "$out" "$here/txtest.c" "$here/wave.c" "$here/tx.c" "$here/ldpc.c" -lm;;
loop*|send*|both*)
    : "${FPVOS:?is not set: the folder of the fpvOS sources}"
    more=
    case $name in
    both) more="$here/air.c $here/turns.c $here/pool.c $here/frames.c $here/rx.c $here/ldpc.c";;
    bothtest) more="-I$here $here/../tests/fake_turns.c $here/air.c $here/pool.c $here/frames.c $here/rx.c $here/ldpc.c";;
    esac
    [ -z "$more" ] || flags="$flags -ffast-math"
    if [ $name = ${name%test} ]; then set -- "$@" "-I${TG_SDK:?is not set: the folder device/sdk of tinkerglass}" "$FPVOS/service/s2_loader.c"; else set -- "$@" "$here/../tests/fake_s2.c"; fi
    exec ${CC:-cc} -std=gnu11 $flags -I"$FPVOS/include" -I"$FPVOS/gen" "$@" -o "$out" "$here/${name%test}.c" "$here/own.c" $([ ${name%test} = loop ] || echo "$here/power.c") $more \
        $(for f in ar8030_tx ar8030_dsp_rx ar8030_ldpc ar8030_osd open8030_mac open8030_dev; do echo "$FPVOS/service/$f.c"; done) -lm;;
gatetest) exec $c "$@" -o "$out" "$here/gatetest.c" "$here/gate.c";;
screentest) exec $c "$@" -o "$out" "$here/screentest.c" "$here/screen.c" "$here/falcon_h265_sps.c" -ldl;;
supervisetest) exec $c "$@" -o "$out" "$here/supervisetest.c" "$here/supervise.c";;
osdtest) exec $c "$@" -o "$out" "$here/osdtest.c" "$here/osd.c";;
card)
    : "${DEVOURER:?is not set: the folder of the devourer sources}" "${LIBUSB:?is not set: the folder of the libusb sources}"
    objects=$(mktemp -d)
    trap 'rm -r "$objects"' EXIT
    options=$* more=
    driver "$here/card_usb.cpp"
    $c "$@" -c "$here/card.c" -o "$objects/card.o"
    ${CXX:-c++} -pthread "$@" -o "$out" "$objects"/*.o $more
    exit;;
esac

: "${MABUR:?is not set: the folder of the mabur sources}" "${MABUR_GROUND:?is not set: the folder of the mabur-ground sources}"
gs=$MABUR_GROUND/gs/src
objects=$(mktemp -d)
trap 'rm -r "$objects"' EXIT
case $name in link*)
    case $name in
    link_own*) : "${FPVOS:?is not set: the folder of the fpvOS sources}"; set -- "$@" -DOWN_RADIO
        scout=$here/no_scout;; # nothing of devourer, whose licence does not go with that of fpvOS
    *) : "${DEVOURER:?is not set: the folder of the devourer sources}"; scout=$DEVOURER/src;;
    esac
    includes="-I$gs -I$MABUR/common/include -I$MABUR_GROUND/third_party -I$MABUR/third_party -idirafter $MABUR/third_party/mavlink"
    cxx="${CXX:-c++} -std=c++20 -O2 -pthread $includes -I$scout"
    options=$* more=
    case ${CXX-} in *android*) cxx="$cxx -fexperimental-library";; esac # as in driver()
    export cxx objects options
    { sed -n 's,.*CURRENT_LIST_DIR}/src/\(.*cpp\),\1,p' "$MABUR_GROUND/gs/core_sources.cmake" | grep -v -e gs_engine -e spotter | sed "s,^,$gs/,"
      printf '%s\n' "$MABUR"/common/src/*.cpp | grep -v /threaded_sink.cpp; } |
        xargs -P 8 -I{} sh -c '$cxx -w $options -c "$1" -o "$objects/$(basename "$1" .cpp)-$(printf %s "$1" | cksum | cut -d" " -f1).o"' sh {}
    ${AR:-ar} rc "$objects/mabur.a" "$objects"/*.o
    rm "$objects"/*.o
    $cxx -Wall -Wextra -Wno-missing-field-initializers "$@" -c "$here/link.cpp" -o "$objects/link.o"
    case $name in link_own*)
        radio="${CC:-cc} -std=gnu11 $flags -ffast-math -I$FPVOS/include -I$FPVOS/gen $*"
        files="$here/radio.c $here/air.c $here/wave.c $here/tx.c $here/own.c $here/power.c $here/pool.c $here/frames.c $here/rx.c $here/ldpc.c"
        if [ $name = link_own ]; then
            radio="$radio -I${TG_SDK:?is not set: the folder device/sdk of tinkerglass}"
            files="$files $here/turns.c $FPVOS/service/s2_loader.c"
        else
            radio="$radio -DTX_LIMIT=1600"
            files="$files $here/../tests/fake_s2.c"
            $cxx -O3 -ffast-math -w -I"$MABUR_GROUND/tests" -DTX_LIMIT=1600 "$@" -c "$here/../tests/fake_air.cpp" -o "$objects/fake.o"
        fi
        for f in ar8030_tx ar8030_dsp_rx ar8030_ldpc ar8030_osd open8030_mac open8030_dev; do files="$files $FPVOS/service/$f.c"; done
        for f in $files; do $radio -c "$f" -o "$objects/c-$(basename "$f").o"; done
        $cxx -Wall -Wextra -Wno-missing-field-initializers "$@" -c "$here/link_own.cpp" -o "$objects/link_own.o"
        more="$more -lm"
        ${CXX:-c++} -pthread "$@" -o "$out" "$objects"/*.o "$objects/mabur.a" $more
        exit;;
    esac
    if [ $name = linktest ]; then
        $cxx -w -I"$MABUR_GROUND/tests" "$@" -c "$here/../tests/fake_link.cpp" -o "$objects/fake.o"
    else
        : "${LIBUSB:?is not set: the folder of the libusb sources}"
        driver "$here/link_usb.cpp $gs/radio_frontend.cpp $gs/card_scan_usb.cpp $gs/dot11.cpp" "$includes -I$DEVOURER/src/jaguar1"
    fi
    ${CXX:-c++} -pthread "$@" -o "$out" "$objects"/*.o "$objects/mabur.a" $more
    exit;;
esac
sources=
for f in rx_path aggregator frame_stream slice_assembler config ladder_controller rung_store msp_sink; do sources="$sources $gs/$f.cpp"; done
cxx="${CXX:-c++} -std=c++20 -O2 -pthread -I$gs -I$MABUR/common/include -I$MABUR_GROUND/third_party -I$MABUR/third_party -I$here/../replay"
export cxx objects
options=$*
export options
# The recorder's thread is of no use here, and does not compile on a Mac.
printf '%s\n' $sources "$MABUR"/common/src/*.cpp | grep -v /threaded_sink.cpp |
    xargs -P 8 -I{} sh -c '$cxx -w $options -c "$1" -o "$objects/$(basename "$1" .cpp)-$(printf %s "$1" | cksum | cut -d" " -f1).o"' sh {}
${AR:-ar} rc "$objects/mabur.a" "$objects"/*.o
rm "$objects"/*.o
$cxx -Wall -Wextra -Wno-missing-field-initializers "$@" -c "$here/video.cpp" -o "$objects/video.o"
[ $name != livevideo ] || $cxx -Wall -Wextra "$@" -c "$here/record.cpp" -o "$objects/record.o"
more=
[ $name != livevideo ] || more="stream screen falcon_h265_sps supervise pool frames rx ldpc osd"
for f in "$name" gate $more; do $c "$@" -c "$here/$f.c" -o "$objects/$f.o"; done
$cxx "$@" -o "$out" "$objects"/*.o "$objects/mabur.a" -lm -ldl

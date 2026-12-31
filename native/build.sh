#!/bin/sh
# Build a program: build.sh OUTPUT [rxtest|rxlive|videotest|livevideo|gatetest|screentest|supervisetest|osdtest] [extra compiler options]
# videotest and livevideo need the sources of mabur and mabur-ground, whose folders are in $MABUR and $MABUR_GROUND.
set -e
here=$(cd "$(dirname "$0")" && pwd)
out=$1; shift
name=rxtest
case ${1-} in rx*|videotest|livevideo|gatetest|screentest|supervisetest|osdtest) name=$1; shift;; esac
flags="-O3 -march=armv8.2-a+crc+dotprod -Wall -Wextra -pthread"
c="${CC:-cc} -std=gnu11 -ffast-math $flags"
case $name in
rx*) [ $name = rxtest ] || set -- "$@" "$here/stream.c"
    exec $c "$@" -o "$out" "$here/$name.c" "$here/pool.c" "$here/frames.c" "$here/rx.c" "$here/ldpc.c" -lm;;
gatetest) exec $c "$@" -o "$out" "$here/gatetest.c" "$here/gate.c";;
screentest) exec $c "$@" -o "$out" "$here/screentest.c" "$here/screen.c" "$here/falcon_h265_sps.c" -ldl;;
supervisetest) exec $c "$@" -o "$out" "$here/supervisetest.c" "$here/supervise.c";;
osdtest) exec $c "$@" -o "$out" "$here/osdtest.c" "$here/osd.c";;
esac

: "${MABUR:?is not set: the folder of the mabur sources}" "${MABUR_GROUND:?is not set: the folder of the mabur-ground sources}"
gs=$MABUR_GROUND/gs/src
objects=$(mktemp -d)
trap 'rm -r "$objects"' EXIT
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
more=
[ $name != livevideo ] || more="stream screen falcon_h265_sps supervise pool frames rx ldpc osd"
for f in "$name" gate $more; do $c "$@" -c "$here/$f.c" -o "$objects/$f.o"; done
$cxx "$@" -o "$out" "$objects"/*.o "$objects/mabur.a" -lm -ldl

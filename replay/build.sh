set -e
G=/src/gs/src; C=/mabur/common/src; O=/tmp/o; mkdir -p $O
F="-std=c++20 -O2 -I$G -I/mabur/common/include -I/src/third_party -I/mabur/third_party -I/w"
L="/w/main.cpp"
for f in rx_path aggregator frame_stream slice_assembler config ladder_controller rung_store; do L="$L $G/$f.cpp"; done
for f in $C/*.cpp; do L="$L $f"; done
echo $L | tr ' ' '\n' | xargs -P 6 -I{} sh -c 'g++ '"$F"' -c {} -o '$O'/$(echo {} | tr / _).o'
g++ $O/*.o -o $O/replay -pthread
cd /out && $O/replay /src/gs/bundle/maburgs.default.toml /w/packets.bin video.h265 > log.txt 2> err.txt || echo "exit $?"

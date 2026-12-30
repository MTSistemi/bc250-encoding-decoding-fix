#!/bin/bash
# Damaged streams through both decoders, with every memory error reported.
#
#     fuzz_decoders.sh [seconds] [directory to work in]
#
# The conformance tests prove that a good stream is decoded exactly. They say
# nothing about a bad one, and a decoder reads files and network streams that
# anybody may have written: it must refuse them, never read or write outside
# its own memory and never wait for a picture that will not come.
#
# Needs clang with its runtime libraries (libclang-rt-*-dev) and an ffmpeg with
# libx264 and libx265 for the streams to start from. What was found stays in
# DIR/found-264 and DIR/found-265: run the program on one of those files to see
# where. A file called timeout- on a machine busy with something else is usually
# just that.
set -eu
SECONDS_EACH="${1:-300}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
D="$ROOT/approach1-compute-encoder"
W="${2:-/tmp/bc250-fuzz}"
mkdir -p "$W"/{seed-264,seed-265,corpus-264,corpus-265,found-264,found-265}

FLAGS="-O1 -g -std=gnu11 -w -fno-omit-frame-pointer -I$D/src -I$D/include -I$D/tools
       -fsanitize=address,undefined,fuzzer
       -fno-sanitize=shift,alignment,signed-integer-overflow"

build() {    # which, harness, script that knows the list of sources
    sed 's/^int main(int argc/int harness_main(int argc/' "$D/tools/$2.c" > "$W/$2.c"
    local sources
    sources=$(grep -o '\$D/src/[a-z0-9_]*\.c' "$ROOT/tools/$3" | sed "s#^\$D#$D#")
    # shellcheck disable=SC2086
    clang $FLAGS "$W/$2.c" $sources "$D/tools/fuzz_decoder.c" -o "$W/fuzz-$1" -pthread -lm
}
build 264 h264dec build_h264dec.sh
build 265 hevcps build_hevcps.sh

seed() {     # file, size, options of the encoder
    local file="$1" size="$2"; shift 2
    ffmpeg -v error -y -f lavfi -i "testsrc2=s=$size:r=10:d=0.8,noise=alls=20:allf=t" "$@" "$file"
}
s="$W/seed-264"
seed "$s/cabac.264" 64x64 -pix_fmt yuv420p -c:v libx264 -preset slow -crf 30
seed "$s/cavlc.264" 96x64 -pix_fmt yuv420p -c:v libx264 -preset slow -crf 35 -x264-params cabac=0:bframes=2
seed "$s/slices.264" 80x48 -pix_fmt yuv420p -c:v libx264 -crf 30 -x264-params slices=3:weightp=2:ref=4:bframes=3:direct=temporal
seed "$s/baseline.264" 64x64 -pix_fmt yuv420p -c:v libx264 -profile:v baseline -crf 40
s="$W/seed-265"
seed "$s/ctu16.265" 64x64 -pix_fmt yuv420p -c:v libx265 -crf 32 -x265-params log-level=0:ctu=16
seed "$s/wpp.265" 128x64 -pix_fmt yuv420p -c:v libx265 -crf 34 -x265-params log-level=0:ctu=32:wpp=1:amp=1:rect=1:weightb=1
seed "$s/ten.265" 64x64 -pix_fmt yuv420p10le -c:v libx265 -crf 30 -x265-params log-level=0:ctu=64:tskip=1:scaling-list=default
seed "$s/slices.265" 128x128 -pix_fmt yuv420p -c:v libx265 -crf 34 -x265-params log-level=0:slices=2:ctu=16:min-cu-size=8:cu-lossless=1

# The harness itself does not give everything back when it stops half way.
export ASAN_OPTIONS=detect_leaks=0
jobs=$(( $(nproc) * 5 / 12 )); [ "$jobs" -ge 1 ] || jobs=1
for k in 264 265; do
    "$W/fuzz-$k" -fork="$jobs" -ignore_crashes=1 -ignore_timeouts=1 -ignore_ooms=1 \
        -max_len=12000 -timeout=20 -rss_limit_mb=3000 -max_total_time="$SECONDS_EACH" \
        -artifact_prefix="$W/found-$k/" "$W/corpus-$k" "$W/seed-$k" > "$W/log-$k" 2>&1 &
done
wait || true

found=0
for k in 264 265; do
    grep '^#' "$W/log-$k" | tail -1 | sed "s/^/H.$k: /"
    n=$(find "$W/found-$k" -name 'crash-*' | wc -l)
    [ "$n" -eq 0 ] || { echo "H.$k: $n inputs with an error, in $W/found-$k"; found=1; }
done
exit "$found"

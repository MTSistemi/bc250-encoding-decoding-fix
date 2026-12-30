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
# Five programs share the time:
#   264, 265    a whole stream, through the parsers of the test harness
#   va          the structures of VA-API, which reach the decoders without
#               passing through a parser of ours
#   va-memory   the same, looking for memory that is read before it is written
#   va-threads  the same, looking for two threads on the same data
#
# Needs clang with its runtime libraries (libclang-rt-*-dev), the headers of
# libva, and an ffmpeg with libx264 and libx265 for the streams to start from.
# What was found stays in DIR/found-*: run DIR/fuzz-* on one of those files to
# see where. A file called timeout- on a machine busy with something else is
# usually just that.
#
# ⚠️ Not with -fork, which would be the easy way to use every processor: with
# clang 23 it goes down by itself after a minute or so, and it takes the rest of
# the run with it without a word.
set -eu
SECONDS_EACH="${1:-300}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
D="$ROOT/approach1-compute-encoder"
W="${2:-/tmp/bc250-fuzz}"
mkdir -p "$W"/{seed-264,seed-265,seed-va} "$W"/{corpus,found}-{264,265,va,va-memory,va-threads}

FLAGS="-O1 -g -std=gnu11 -w -fno-omit-frame-pointer -I$D/src -I$D/include -I$D/tools
       $(pkg-config --cflags libva libdrm) -fno-sanitize=shift,alignment,signed-integer-overflow"

CHECKS=-fsanitize=address,undefined,fuzzer

build() {    # which, harness, script that knows the list of sources
    sed 's/^int main(int argc/int harness_main(int argc/' "$D/tools/$2.c" > "$W/$2.c"
    local sources
    sources=$(grep -o '\$D/src/[a-z0-9_]*\.c' "$ROOT/tools/$3" | sed "s#^\$D#$D#")
    # shellcheck disable=SC2086
    clang $FLAGS $CHECKS "$W/$2.c" $sources "$D/tools/fuzz_decoder.c" -o "$W/fuzz-$1" -pthread -lm
}
build 264 h264dec build_h264dec.sh
build 265 hevcps build_hevcps.sh

build_va() { # which, checks
    local sources
    sources=$(grep -ho '\$D/src/[a-z0-9_]*\.c' "$ROOT/tools/build_h264dec.sh" \
                   "$ROOT/tools/build_hevcps.sh" | sort -u | sed "s#^\$D#$D#")
    # shellcheck disable=SC2086
    clang $FLAGS $2 "$D/tools/fuzz_va.c" "$D/src/va_decode.c" \
          "$D/src/va_decode_hevc.c" $sources -o "$W/fuzz-$1" -pthread -lm
}
build_va va "$CHECKS"
build_va va-memory "-fsanitize=memory,fuzzer -fsanitize-memory-track-origins"
build_va va-threads "-fsanitize=thread,fuzzer"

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

end=$(( $(date +%s) + SECONDS_EACH ))
work() {     # which: again and again until the time is over
    local k="$1" left leaks=1 log="$W/log-$1.$2"
    : > "$log"
    # The harness itself does not give everything back when it stops half way.
    case "$k" in 264|265) leaks=0;; esac
    while left=$(( end - $(date +%s) )); [ "$left" -gt 1 ]; do
        ASAN_OPTIONS=detect_leaks=$leaks "$W/fuzz-$k" -max_total_time="$left" \
            -reload=1 -max_len=12000 -timeout=20 -rss_limit_mb=3000 \
            -artifact_prefix="$W/found-$k/" "$W/corpus-$k" "$W/seed-${k%-*}" \
            >> "$log" 2>&1 || true
    done
}
each=$(( $(nproc) / 5 )); [ "$each" -ge 1 ] || each=1
for k in 264 265 va va-memory va-threads; do
    for i in $(seq "$each"); do work "$k" "$i" & done
done
wait

found=0
for k in 264 265 va va-memory va-threads; do
    { grep -ah '^#.*cov:' "$W/log-$k".* || true; } | tail -1 | sed "s/^/$k: /"
    n=$(find "$W/found-$k" -name 'crash-*' | wc -l)
    [ "$n" -eq 0 ] || { echo "$k: $n inputs with an error, in $W/found-$k"; found=1; }
done
exit "$found"

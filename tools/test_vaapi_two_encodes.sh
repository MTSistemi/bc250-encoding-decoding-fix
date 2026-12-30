#!/bin/bash
# Two encodes at once in the same program, on the same VA display: a recording
# next to a stream, or one ffmpeg that writes two files. Every one has to be as
# good as when it runs alone.
#
#     test_vaapi_two_encodes.sh [directory of bc250_drv_video.so]
#
# There is one GPU context for the whole display. When the encoders shared its
# reference picture too, each predicted from the pictures of the other and the
# video came out at 4 dB, with no error from anybody; with two sizes the
# program never ended.
set -u
export LC_ALL=C
D="${1:-/usr/lib/x86_64-linux-gnu/dri}"
DEV="${DEV:-/dev/dri/renderD128}"
N="${N:-30}"
ASYNC="${ASYNC:-2}"    # pictures ffmpeg leaves in the queue; 8 with BC250_PIPELINE=1
export LIBVA_DRIVER_NAME=bc250 LIBVA_DRIVERS_PATH="$D"
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
passed=0 failed=0

for s in "a testsrc2 640x360" "b mandelbrot 640x360" "c testsrc2 1280x720"; do
    set -- $s
    ffmpeg -v error -f lavfi -i "$2=s=$3:r=30" -frames:v "$N" \
           -c:v ffv1 -pix_fmt yuv420p "$T/$1.mkv" || exit 2
done

# The worst picture of a file against its source; 0 when one is missing.
worst() {
    ffmpeg -v error -i "$1" -i "$2" -lavfi \
        "[0]setpts=N/30/TB[a];[1]setpts=N/30/TB[b];[a][b]psnr=stats_file=-" \
        -f null - 2>/dev/null | sed -n 's/.*psnr_y:\([0-9.inf]*\).*/\1/p' \
        | awk -v n="$N" '{ v = $1 == "inf" ? 100 : $1; if (NR == 1 || v < m) m = v }
                         END { printf "%.2f\n", NR >= n ? m : 0 }'
}

declare -A alone
for s in a b c; do for e in h264 hevc; do
    ffmpeg -v error -y -vaapi_device "$DEV" -i "$T/$s.mkv" -vf format=nv12,hwupload \
           -c:v ${e}_vaapi -async_depth "$ASYNC" -qp 26 -bf 0 "$T/out.mkv" 2>/dev/null || { echo "no $e encoder"; exit 2; }
    alone[$e$s]=$(worst "$T/out.mkv" "$T/$s.mkv")
done; done

pair() {
    rm -f "$T"/[12].mkv
    timeout -k 5 120 ffmpeg -v error -y -vaapi_device "$DEV" -i "$T/$2.mkv" -i "$T/$4.mkv" \
        -map 0:v -vf format=nv12,hwupload -c:v $1_vaapi -async_depth "$ASYNC" -qp 26 -bf 0 "$T/1.mkv" \
        -map 1:v -vf format=nv12,hwupload -c:v $3_vaapi -async_depth "$ASYNC" -qp 26 -bf 0 "$T/2.mkv" 2>/dev/null
    local rc=$? p1 p2
    p1=$(worst "$T/1.mkv" "$T/$2.mkv"); p2=$(worst "$T/2.mkv" "$T/$4.mkv")
    # A decibel for the motion search, which depends on how busy the GPU is.
    if [ $rc = 0 ] && awk -v a="$p1" -v b="$p2" -v x="${alone[$1$2]}" -v y="${alone[$3$4]}" \
                          'BEGIN { exit !(a > x - 1 && b > y - 1) }'; then
        passed=$((passed + 1)); r=ok
    else
        failed=$((failed + 1)); r=FAILED
    fi
    printf '%-6s %s %s %5.2f (alone %5.2f)   %s %s %5.2f (alone %5.2f)   %s\n' \
        "$r" $1 $2 "$p1" "${alone[$1$2]}" $3 $4 "$p2" "${alone[$3$4]}" "exit $rc"
}
pair h264 a h264 b
pair h264 a h264 c
pair h264 a hevc b
pair hevc a hevc b
pair hevc a h264 c
echo "passed $passed, failed $failed"
[ $failed = 0 ]

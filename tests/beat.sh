#!/bin/bash
# Show what the X driver's even timing does: sends pictures at chosen moments relative to the
# screen refresh, with the even timing off and on, and counts the refreshes between the pictures.
# About a minute. Log in on the desktop first; the screen has to run at 60 Hz. Needs
# libx11-dev, libxext-dev and libdrm-dev.
#
#   tests/beat.sh [pictures per second] [jitter in microseconds] [width height]
#
# PH="74 78 82" chooses other moments (hundredths of a refresh after the refresh).
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
export DISPLAY=${DISPLAY:-:0}
d=${DISPLAY#*:}; LOG=/var/log/Xorg.${d%%.*}.log
RATE=${1:-30}; JIT=${2:-1000}; W=${3:-1280}; H=${4:-720}
T=$(mktemp -d)
gcc -O2 -Wall -I/usr/include/libdrm "$HERE/xvbeat.c" -lX11 -lXext -l:libXv.so.1 -o "$T/xvbeat" &&
  gcc -O2 -Wall "$HERE/xvset.c" -l:libXv.so.1 -l:libX11.so.6 -o "$T/xvset" || exit 1
"$T/xvset" XV_EVEN_TIMING | grep -q '^JH7110 video overlay' || { echo "The X server doesn't offer the video plane."; exit 1; }
trap '"$T/xvset" XV_EVEN_TIMING 1 > /dev/null; rm -rf "$T"' EXIT
declare -A SUM=([0]=0 [1]=0) TOT=([0]=0 [1]=0)
echo "$RATE pictures per second, ${W}x$H, up to $JIT us early or late; refreshes between pictures:"
for ph in ${PH:-0 10 20 30 40 50 60 70 80 90}; do
  for e in 0 1; do
    "$T/xvset" XV_EVEN_TIMING $e > /dev/null
    n0=$(wc -l < "$LOG")
    o=$("$T/xvbeat" "$RATE" "$ph" $((RATE * 2)) "$JIT" "$W" "$H" 2>&1) || { echo "$o"; exit 1; }
    c=$(tail -n "+$((n0 + 1))" "$LOG" | sed -n 's/.*between pictures: //p' | tail -n 1)
    # odd steps: all but the most frequent length, or the two most frequent when 60 Hz isn't a multiple
    read -r odd all <<< "$(echo "$c" | awk -v r="$RATE" -F'[:,]' '{
      for (i = 2; i <= NF; i += 2) { v[++n] = $i + 0; t += $i }
      for (i = 1; i < n; i++) for (j = i + 1; j <= n; j++) if (v[j] > v[i]) { q = v[i]; v[i] = v[j]; v[j] = q }
      k = 60 / r; print t - v[1] - (k == int(k) ? 0 : v[2]), t }')"
    printf 'moment %2d%%, even timing %s: %3d of %3d steps odd | %s\n' "$ph" "$([ $e = 1 ] && echo "on " || echo off)" "$odd" "$all" "$c"
    SUM[$e]=$((SUM[$e] + odd)); TOT[$e]=$((TOT[$e] + all))
  done
done
echo "Together: ${SUM[0]} of ${TOT[0]} steps odd with the even timing off, ${SUM[1]} of ${TOT[1]} with it on"

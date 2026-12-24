#!/bin/bash
# Check smooth video playback: makes two short 1080p videos (30 and 60 pictures per second), plays
# each one on the desktop and reads in the X server's log how evenly the pictures were shown. Takes
# about a minute and a half. No sudo; log in on the board's desktop first. Works over SSH too.
#
#   ./test.sh [folder for the test videos]     (default: a temporary one, deleted at the end)
set -euo pipefail
. "$(cd "$(dirname "$0")" && pwd)/sources.sh"
SECONDS_SHOWN=10
export DISPLAY=${DISPLAY:-:0}
no() { echo "$1"; echo "TEST FAILED"; exit 1; }

if [ ! -e "/sys/bus/platform/drivers/jh7110-display/$DEV" ]; then
  systemctl status "$UNIT" --no-pager -n 5 2>&1 | tail -n 6 || true
  no "The display driver with the video plane isn't running. Was install.sh run, and the board restarted?"
fi
echo "display driver: jh7110-display"
for t in mpv ffmpeg xvinfo xrandr jh7110-play; do command -v "$t" >/dev/null || no "$t is missing"; done
first=$(xvinfo 2>/dev/null | sed -n 's/.*Adaptor #0: "\(.*\)"/\1/p' | head -n 1) || true
[ -n "$first" ] || no "No access to the desktop on display $DISPLAY. Are you logged in there, as $USER?"
[ "$first" = "JH7110 video overlay" ] || no "The X server doesn't offer the video plane, only: $first"
echo "X driver: $first"
hz=$(xrandr --current | grep -oE '[0-9.]+\*' | head -n 1 | tr -d '*')
d=${DISPLAY#*:}; LOG=/var/log/Xorg.${d%%.*}.log
[ -r "$LOG" ] || no "Can't read $LOG"
if [ $# -gt 0 ]; then
  DIR=$1; mkdir -p "$DIR"
else
  DIR=$(mktemp -d); trap 'rm -rf "$DIR"' EXIT
fi

bad=0
for fps in 30 60; do
  f=$DIR/h264-1080p$fps.mp4
  [ -s "$f" ] || ffmpeg -nostdin -v error -y -f lavfi -i "testsrc2=size=1920x1080:rate=$fps" \
    -t $((SECONDS_SHOWN + 1)) -pix_fmt yuv420p -c:v libx264 -preset ultrafast -b:v 6M "$f"
  before=$(wc -l < "$LOG")
  out=$(timeout -k 2 $((SECONDS_SHOWN + 15)) jh7110-play --no-config --no-audio --length=$SECONDS_SHOWN "$f" < /dev/null 2>&1) ||
    { echo "$out" | tail -n 5; no "The player failed"; }
  line=$(tail -n "+$((before + 1))" "$LOG" | grep 'Video overlay: 1920x1080: ' | tail -n 1) || true
  [ -n "$line" ] || no "The video wasn't shown on the video plane"
  case "$out" in *'Using hardware decoding (v4l2m2m-copy)'*) dec="hardware decoder" ;; *) dec="decoded by the processor" ;; esac
  # Steps are even when they are the whole numbers next to refreshes / pictures (30 at 60 Hz: 2)
  read -r shown even steps <<< "$(echo "$line" | awk -v r="$hz" -v f=$fps '{
    match($0, /[0-9]+ pictures shown/); s = substr($0, RSTART) + 0
    sub(/.*between pictures: /, ""); n = split($0, a, ", ")
    q = r / f; lo = int(q + 0.02); hi = (q - lo > 0.02) ? lo + 1 : lo
    for (i = 1; i <= n; i++) { split(a[i], b, ": "); t += b[2]; if (b[1] == lo || b[1] == hi) e += b[2] }
    print s, e, t }')"
  want=$((fps * SECONDS_SHOWN))
  # The start of a video is a little rough, so not every picture can be right in so short a video
  if [ $((shown * 100)) -ge $((want * 85)) ] && [ $((even * 100)) -ge $((steps * 85)) ]; then v=OK; else v=UNEVEN; bad=1; fi
  echo "1080p, $fps per second on a $hz Hz screen: $v, $shown of $want pictures shown, $even of $steps steps even ($dec)"
done
if [ "$bad" = 0 ]; then echo "TEST PASSED"; else echo "TEST FAILED (is something else keeping the board busy?)"; exit 1; fi

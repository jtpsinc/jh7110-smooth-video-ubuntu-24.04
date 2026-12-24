#!/bin/bash
# Install smooth video playback for the GPU kernel of jh7110-gpu-ubuntu-24.04:
#
#   sudo ./install.sh [build directory]        (default: ~/jh7110-smooth-video-build of the sudo user)
#
# - display driver: /lib/modules/<GPU kernel>/updates/jh7110-overlay/jh7110-display.ko
# - service:        jh7110-overlay.service gives the screen to that driver before the desktop starts
# - X driver:       /usr/local/lib/xorg/modules/drivers/jh7110_drv.so, and its settings in
#                   /etc/X11/jh7110-gpu.conf.d
# - player:         jh7110-play ("Smooth video player" in the menu), which is mpv with the right settings
# The kernel, its device tree and the boot settings stay as they are. Undo with: sudo ./uninstall.sh
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
. "$HERE/sources.sh"
[ "$(id -u)" = 0 ] || { echo "Run this with sudo."; exit 1; }
USERHOME=$(getent passwd "${SUDO_USER:-root}" | cut -d: -f6)
WORK=${1:-$USERHOME/jh7110-smooth-video-build}
KVER=$(cat "$BOOT/version" 2>/dev/null || true)
if [ -z "$KVER" ] || [ ! -d "/lib/modules/$KVER" ]; then
  echo "No GPU kernel in $BOOT. Install jh7110-gpu-ubuntu-24.04 first."; exit 1
fi
if [ ! -d "$XCONF" ]; then
  echo "No $XCONF: the desktop doesn't use the GPU project's settings."
  echo "Install jh7110-desktop-ubuntu-24.04, then run install.sh of jh7110-gpu-ubuntu-24.04 again."; exit 1
fi
if [ ! -f "$WORK/$KO" ] || [ ! -f "$WORK/jh7110_drv.so" ]; then
  echo "Nothing built in $WORK: run ./build.sh first (without sudo)."; exit 1
fi
BUILT=$(modinfo -F vermagic "$WORK/$KO" | cut -d' ' -f1)
[ "$BUILT" = "$KVER" ] || { echo "The driver is for $BUILT, but the GPU kernel is $KVER: run ./build.sh again."; exit 1; }

echo "== display driver for $KVER"
install -D -m644 "$WORK/$KO" "/lib/modules/$KVER/$MODDIR/$KO"
depmod -a "$KVER"
install -D -m755 "$HERE/files/take-screen" "$LIBDIR/take-screen"
install -D -m644 "$HERE/files/$UNIT" "/etc/systemd/system/$UNIT"

echo "== X driver"
# Under a new name first: a running X server may still use the old file
install -D -m644 "$WORK/jh7110_drv.so" "$XDRV.new"
mv "$XDRV.new" "$XDRV"
install -D -m644 "$HERE/files/05-jh7110-overlay.conf" "$XCONF/05-jh7110-overlay.conf"

echo "== player"
install -D -m644 "$HERE/files/buffers.lua" "$LIBDIR/buffers.lua"
install -D -m755 "$HERE/files/jh7110-play" /usr/local/bin/jh7110-play
install -D -m644 "$HERE/files/jh7110-play.desktop" /usr/local/share/applications/jh7110-play.desktop
command -v mpv >/dev/null || echo "mpv is missing, jh7110-play needs it: sudo apt-get install mpv"
[ -f "/lib/modules/$KVER/updates/jh7110-video/wave5.ko" ] ||
  echo "The hardware decoder is missing: install jh7110-video-ubuntu-24.04 too, or the processor has to decode."

systemctl daemon-reload
systemctl enable "$UNIT"
sync
echo
echo "Installed for $KVER. It is used after the next start: sudo poweroff, then unplug and"
echo "replug the power (a warm reboot may not find the SD card)."
echo "INSTALL DONE"

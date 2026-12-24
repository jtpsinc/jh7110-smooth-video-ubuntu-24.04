#!/bin/bash
# Remove what install.sh added: the display driver, its service, the X driver and the player
# command. The kernels, the GPU project and the video decoder stay as they are.
#
#   sudo ./uninstall.sh
set -euo pipefail
. "$(cd "$(dirname "$0")" && pwd)/sources.sh"
[ "$(id -u)" = 0 ] || { echo "Run this with sudo."; exit 1; }

echo "== removing the X driver and its settings"
rm -f "$XCONF/05-jh7110-overlay.conf" "$XDRV"
for d in /usr/local/lib/xorg/modules/drivers /usr/local/lib/xorg/modules /usr/local/lib/xorg; do
  rmdir "$d" 2>/dev/null || true      # only when empty
done

echo "== removing the display driver and its service"
# Not stopped here: the running desktop keeps its driver until the next start
if [ -f "/etc/systemd/system/$UNIT" ]; then systemctl disable "$UNIT"; fi
rm -f "/etc/systemd/system/$UNIT"
systemctl daemon-reload
for d in /lib/modules/*/"$MODDIR"; do
  [ -d "$d" ] || continue
  rm -rf "$d"
  k=${d#/lib/modules/}; k=${k%%/*}
  rmdir "/lib/modules/$k/updates" 2>/dev/null || true
  depmod -a "$k"
done

echo "== removing the player command"
rm -f /usr/local/bin/jh7110-play /usr/local/share/applications/jh7110-play.desktop
rm -rf "$LIBDIR"
rmdir /usr/local/share/applications 2>/dev/null || true
sync
echo "The kernel's own display driver has the screen again after the next start (sudo poweroff,"
echo "then unplug and replug the power)."
echo "UNINSTALL DONE"

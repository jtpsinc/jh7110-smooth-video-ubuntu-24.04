#!/bin/bash
# Build the display driver with a video plane, and the X driver that shows videos on it, for the
# GPU kernel of jh7110-gpu-ubuntu-24.04. Runs on the board, as a normal user (no sudo), in about
# a minute. Neither the kernel nor the X server is rebuilt.
#
# Settings (environment variables):
#   KVER   kernel version to build for (default: the one installed in /boot/gpu)
#   KDIR   its build files (default: /lib/modules/$KVER/build, or else the linux-headers package
#          that build-kernel.sh of the GPU project made, unpacked into $WORK)
#   DEBS   where that package is (default ~/jh7110-gpu-build)
#   XSRC   the X server's source (default: the one of Ubuntu's package xorg-server-source)
#   WORK   build directory (default ~/jh7110-smooth-video-build)
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
. "$HERE/sources.sh"
WORK=${WORK:-$HOME/jh7110-smooth-video-build}
DEBS=${DEBS:-$HOME/jh7110-gpu-build}
XSRC=${XSRC:-/usr/src/xorg-server.tar.xz}
KVER=${KVER:-$(cat "$BOOT/version" 2>/dev/null || true)}
[ -n "$KVER" ] || { echo "No GPU kernel in $BOOT. Install jh7110-gpu-ubuntu-24.04 first."; exit 1; }
missing=""
for t in make gcc python3 pkg-config; do command -v "$t" >/dev/null || missing="$missing $t"; done
for p in xorg-server libdrm gbm libudev pixman-1; do pkg-config --exists "$p" 2>/dev/null || missing="$missing $p.pc"; done
[ -f "$XSRC" ] || missing="$missing $XSRC"
if [ -n "$missing" ]; then
  echo "Missing:$missing"
  echo "Run: sudo apt-get install build-essential python3 pkg-config xserver-xorg-dev xorg-server-source libudev-dev libgbm-dev"
  exit 1
fi
have=$(dpkg-query -W -f '${Version}' xserver-xorg-core 2>/dev/null || true)
src=$(dpkg-query -W -f '${Version}' xorg-server-source 2>/dev/null || true)
[ "$have" = "$src" ] || echo "Note: the X server is $have, its source package $src. Usually fine; 'sudo apt-get upgrade' makes them the same."
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)

KDIR=${KDIR:-/lib/modules/$KVER/build}
if [ ! -f "$KDIR/Module.symvers" ]; then
  DEB=$( (ls -v "$DEBS/linux-headers-${KVER}"_*_riscv64.deb 2>/dev/null || true) | tail -n 1)
  [ -n "$DEB" ] || { echo "No build files for $KVER: neither $KDIR nor linux-headers-${KVER}_*.deb in $DEBS."; exit 1; }
  echo "== unpacking $(basename "$DEB")"
  rm -rf "$WORK/headers"
  dpkg-deb -x "$DEB" "$WORK/headers"
  KDIR=$WORK/headers/usr/src/linux-headers-$KVER
fi

echo "== building the display driver for $KVER"
D=$WORK/driver
rm -rf "$D"
cp -r "$HERE/driver" "$D"
# Another name than the driver that is built into the kernel, so that both can exist, and no
# automatic loading: jh7110-overlay.service decides when it takes the screen
sed -i 's/\.name = "verisilicon-dc",/.name = "jh7110-display",/; /^MODULE_DEVICE_TABLE(of,/d' "$D/vs_dc.c"
grep -q '"jh7110-display"' "$D/vs_dc.c"
OBJS=$(sed -n '/^verisilicon-dc-objs/,/[^\\]$/p' "$D/Makefile" | tr -d '\\\n' | sed 's/.*:=//')
printf 'obj-m := jh7110-display.o\njh7110-display-y := %s\n' "$OBJS" > "$D/Makefile"
make -j"$(nproc)" -C "$KDIR" M="$D" modules
cp "$D/$KO" "$WORK/$KO"
strip --strip-debug "$WORK/$KO"
[ "$(modinfo -F vermagic "$WORK/$KO" | cut -d' ' -f1)" = "$KVER" ] || { echo "The driver was built for another kernel version."; exit 1; }

echo "== building the X driver"
X=$WORK/xdriver
rm -rf "$X"
mkdir -p "$X"
tar xJf "$XSRC" -C "$X" --strip-components=5 xorg-server/hw/xfree86/drivers/modesetting
cp "$HERE"/xdriver/*.[ch] "$X/"
python3 "$HERE/xdriver/xdrv-apply.py" "$X"
# What the X server's own build puts in its configuration headers, as far as this driver needs it
cat > "$X/dix-config.h" <<'END'
#ifndef _DIX_CONFIG_H_
#define _DIX_CONFIG_H_
#define _GNU_SOURCE 1
#include <xorg-server.h>
#define HAVE_POLL 1
#define HAVE_VASPRINTF 1
#define HAVE_REALLOCARRAY 1
#define HAVE_STRNDUP 1
#define HAVE_STRLCPY 1
#define MONOTONIC_CLOCK 1
#define GLAMOR_HAS_GBM 1
#define GLAMOR_HAS_GBM_LINEAR 1
#define GBM_BO_WITH_MODIFIERS 1
#define CONFIG_UDEV_KMS 1
#endif
END
: > "$X/xorg-config.h"
read -r -a CF <<< "-O2 -g -fPIC -Wall -DHAVE_DIX_CONFIG_H -I. $(pkg-config --cflags xorg-server libdrm gbm libudev pixman-1)"
(
  cd "$X"
  printf '%s\0' *.c | xargs -0 -P "$(nproc)" -I{} gcc "${CF[@]}" -c {}
  gcc -shared -o "$WORK/jh7110_drv.so" ./*.o -ludev
)
# Every function it needs has to come from the X server, its modules or its libraries
LIBS=(/usr/lib/xorg/Xorg /usr/lib/xorg/modules/libshadow.so /usr/lib/xorg/modules/libglamoregl.so)
mapfile -t MORE < <(ldd "${LIBS[@]}" "$WORK/jh7110_drv.so" | awk '/=> \// {print $3}' | sort -u)
MISSING=$(comm -23 \
  <(nm -D --undefined-only --format=just-symbols "$WORK/jh7110_drv.so" | sed 's/@.*//' | grep -v '^_' | sort -u) \
  <(nm -D --defined-only --format=just-symbols "${LIBS[@]}" "${MORE[@]}" 2>/dev/null | sed 's/@.*//' | sort -u))
[ -z "$MISSING" ] || { echo "The X driver needs functions that this X server doesn't have:" $MISSING; exit 1; }
strip --strip-debug "$WORK/jh7110_drv.so"

echo "== testing the timing and the copying"
gcc -O2 -Wall -I "$HERE/xdriver" "$HERE/tests/pace-test.c" "$HERE/xdriver/jh7110_pace.c" -lm -o "$WORK/pace-test"
gcc -O2 -Wall -I "$HERE/xdriver" "$HERE/tests/copy-test.c" "$HERE/xdriver/jh7110_copy.c" -lpthread -o "$WORK/copy-test"
"$WORK/pace-test" > "$WORK/pace-test.log" || { cat "$WORK/pace-test.log"; exit 1; }
"$WORK/copy-test" > "$WORK/copy-test.log" || { cat "$WORK/copy-test.log"; exit 1; }
tail -qn 1 "$WORK/pace-test.log" "$WORK/copy-test.log"
ls -l "$WORK/$KO" "$WORK/jh7110_drv.so"
echo "BUILD DONE: now run  sudo ./install.sh"

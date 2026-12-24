# Settings shared by the other scripts of this project.

# Where the GPU kernel of jh7110-gpu-ubuntu-24.04 lives
BOOT=/boot/gpu
# The display controller, and the X server settings that the GPU project's desktop uses
DEV=29400000.display
XCONF=/etc/X11/jh7110-gpu.conf.d
# What install.sh puts where
KO=jh7110-display.ko
MODDIR=updates/jh7110-overlay                      # below /lib/modules/<GPU kernel>
XDRV=/usr/local/lib/xorg/modules/drivers/jh7110_drv.so
LIBDIR=/usr/local/lib/jh7110-overlay
UNIT=jh7110-overlay.service

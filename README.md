# Smooth video playback for the VisionFive 2 with Ubuntu 24.04

Shows videos smoothly on the desktop of the StarFive VisionFive 2 (JH7110): 1080p at 30 and 60
pictures per second and 4K at 30, with mpv, GStreamer and programs built on them.

The JH7110 decodes such videos easily with
[jh7110-video-ubuntu-24.04](https://github.com/jtpsinc/jh7110-video-ubuntu-24.04), but until now only
about 9 pictures per second of a 1080p video reached a desktop window: the display driver only took
RGB pictures, so the processor or the GPU had to convert every single one. The display controller, a
Verisilicon DC8200, can do that by itself. It has a separate **video plane** that reads the decoder's
YUV pictures, converts them to RGB and scales them while it sends them to the monitor. This project
makes that plane usable:

- a **display driver** with the video plane: the mainline `verisilicon` driver plus one patch. It
  takes the screen over from the kernel's built-in driver before the desktop starts; the kernel
  itself isn't rebuilt.
- an **X driver** that offers the plane to programs as X video (Xv). It is the X server's own
  `modesetting` driver plus the video part, which also shows the pictures at even distances.
- a **player command**, `jh7110-play`: mpv with the right settings.

> **Experimental.** The driver changes are not in mainline Linux and were tested on one board with one
> monitor, at 1920x1080 and 60 Hz.

## Status

Tested on a VisionFive 2 **v1.3B** (8 GB) with Ubuntu 24.04.5, the XFCE desktop and the GPU kernel
7.4.0-rc7-jh7110gpu, with the hardware decoder.

| Video | In a window or full screen |
|---|---|
| 1080p, 30 per second (H.264, H.265) | ✅ smooth. In 40 minutes 1 of 71547 pictures was left out, and 99.9% were shown for exactly two refreshes of the screen |
| 1080p, 60 per second (H.264) | ✅ smooth after the first 2 seconds |
| 4K, 30 per second (H.265), made smaller to fit the screen | ✅ no picture left out after the first 5 seconds. About one in seven is shown one refresh too long or too short |
| 24 per second | ✅ shown for 2 and 3 refreshes in turn, as it has to be on a 60 Hz screen |
| 720p VP9, decoded by the processor | ✅ also uses the video plane |
| Sound over HDMI | ✅ in step with the picture: a flash and a beep once a second come together |
| Windows and menus in front of the video, moving the window, full screen, pause | ✅ |
| **The first 2 to 5 seconds of a video** | ⚠️ a bit rough, see [Known problems](#known-problems) |
| Videos in a web browser | ❌ browsers don't use X video |

1080p in a window, before and after:

| | Before | With this project |
|---|---|---|
| GStreamer (`xvimagesink`), pictures per second | 9 | 30, the video's full speed |
| mpv (`--vo=xv`), pictures left out in 8 seconds | 84 of 240 | 0 to 4, all in the first seconds |

Processor use while playing with mpv (100% is one of the four cores):

| Video | mpv | X server |
|---|---|---|
| 1080p, 30 per second | 41% | 29% |
| 1080p, 60 per second | 64% | 47% |
| 4K, 30 per second | 88% | 83% |

## Requirements

- VisionFive 2 **v1.3B** with Ubuntu 24.04, and these projects installed:
  [the desktop](https://github.com/jtpsinc/jh7110-desktop-ubuntu-24.04),
  [the GPU kernel](https://github.com/jtpsinc/jh7110-gpu-ubuntu-24.04) and
  [the video decoder](https://github.com/jtpsinc/jh7110-video-ubuntu-24.04)
- the GPU kernel's `linux-headers-7.4.0-rc7-jh7110gpu_*.deb`, which the GPU project's
  `build-kernel.sh` leaves in `~/jh7110-gpu-build`
- packages to build it, and the players:

```sh
sudo apt install build-essential python3 pkg-config xserver-xorg-dev xorg-server-source \
    libudev-dev libgbm-dev mpv ffmpeg x11-utils x11-xserver-utils
```

## Build and install

```sh
git clone https://github.com/jtpsinc/jh7110-smooth-video-ubuntu-24.04.git
cd jh7110-smooth-video-ubuntu-24.04
./build.sh             # about a minute, without sudo
sudo ./install.sh
sudo poweroff          # then unplug and replug the power
```

Then log in on the desktop and check it:

```sh
./test.sh
```

It plays two short videos and should end with `TEST PASSED` after about a minute and a half.

- **After installing the GPU kernel again**, run `build.sh` and `sudo ./install.sh` again: the GPU
  project replaces the kernel's whole modules folder.
- **Remove it:** `sudo ./uninstall.sh`, then power-cycle.
- **If the desktop doesn't come up:** log in over SSH, run `sudo ./uninstall.sh` and
  `sudo systemctl restart lightdm`.

[`install.sh`](install.sh) doesn't change the kernel, its device tree or the boot settings. At every
start of the GPU kernel, [`take-screen`](files/take-screen) hands the screen from the kernel's own
display driver to the one with the video plane. If that fails, the kernel's own driver gets the screen
back and the desktop starts as before, without the video plane. `systemctl status jh7110-overlay`
tells which one it is.

## Playing videos

```sh
jh7110-play video.mp4
```

or **Smooth video player** in the menu and in the file manager's *Open With*. It is mpv, with your own
mpv settings and keys, and adds:

- `--vo=xv --hwdec=v4l2m2m-copy`: X video and the hardware decoder. Other formats are decoded by the
  processor, which is fast enough for 720p.
- the right number of picture buffers for the decoder. With ffmpeg's usual number, 4K videos fail for
  lack of video memory, and videos with 16 reference pictures stand still.

GStreamer uses the video plane through `xvimagesink`:

```sh
gst-launch-1.0 playbin uri=file:///path/to/video.mp4 video-sink=xvimagesink
```

## How it works

**The display driver.** [`driver/`](driver) is the complete `verisilicon` driver of the GPU kernel with
the overlay plane added; [`patches/`](patches) has the change as a kernel patch. The plane takes NV12,
NV21, I420, YV12, NV16, NV61, YUYV, YVYU, UYVY, VYUY, P010 and three RGB formats, converts BT.601,
BT.709 and BT.2020 colours, enlarges up to 4 times and shrinks up to 15 times. How the hardware works
was read from StarFive's own driver.

**The X driver.** [`xdriver/`](xdriver) has the video part; `build.sh` adds it to the `modesetting`
driver from Ubuntu's `xorg-server-source` package. Each picture is copied once, into a buffer that the
display controller reads. The desktop stays on top of the video, transparent only where the player's
window has a key colour, so other windows cover the video as usual.

- *Even timing:* a video with 30 pictures per second is smooth when every picture stays for exactly two
  refreshes of a 60 Hz screen. If pictures arrive just when the screen is refreshed, tiny delays make
  that 1, 3, 1, 3 …. So the driver follows the rhythm in which the pictures arrive and holds one that
  comes too early back until its own refresh. [`tests/beat.sh`](tests/beat.sh) shows the difference: at
  the difficult moments, 94 of 232 steps were uneven without it and 10 of 232 with it.
- *Shared copying:* one core needs 25 ms to copy a 4K picture, and there are only 33 ms per picture. The
  driver shares the work with one or two other cores: 12 ms for 4K, 4 ms for 1080p.
- When a video stops, the driver writes to `/var/log/Xorg.0.log` how many pictures it showed and for how
  many refreshes each.

## Known problems

- **The first 2 to 5 seconds of a video are a bit rough.** Every new window, even a small message box,
  keeps the GPU-drawn desktop busy for about 3 seconds, and mpv leaves out some pictures then.
- **One video at a time** uses the video plane. A second player at the same time gets the slow way.
- **4K on repeat stops after the first round** (`--loop-playlist`): there isn't enough video memory to
  start the decoder again while the first one's pictures are still in use.
- **`--loop-file` stands still after one round** with the hardware decoder, because ffmpeg can't restart
  it after the end of a file. `--loop-playlist` works, except for 4K.
- **Screenshots** show the key colour, nearly black, where the video is.
- `module verification failed … tainting kernel` in the kernel log is normal for a driver that was built
  separately from the kernel.
- The known problems of the
  [video decoder](https://github.com/jtpsinc/jh7110-video-ubuntu-24.04#known-problems) apply here too.

## Notes

- Use a **power cycle** rather than `reboot` on the VisionFive 2: a warm reset after Linux has used the
  SD card often fails in the boot ROM.
- [jh7110-hdmi-ubuntu-24.04](https://github.com/jtpsinc/jh7110-hdmi-ubuntu-24.04) has the HDMI kernel
  with sound that all of this started with.
- Separate experiments for this board run small programs on the chip's other two cores, next to Linux:
  [jh7110-fifth-core-ubuntu-24.04](https://github.com/jtpsinc/jh7110-fifth-core-ubuntu-24.04) and
  [jh7110-sixth-core-ubuntu-24.04](https://github.com/jtpsinc/jh7110-sixth-core-ubuntu-24.04).

## Credits

- **Icenowy Zheng** for the `verisilicon` display driver in mainline Linux.
- **StarFive** and **Verisilicon** for the JH7110's own display driver, which showed how the video plane
  is programmed.
- The **X.Org** developers for the `modesetting` driver.
- The GPU kernel's credits apply here too, see
  [jh7110-gpu-ubuntu-24.04](https://github.com/jtpsinc/jh7110-gpu-ubuntu-24.04#credits).

## License

GPL-2.0, like the other projects. The files in `driver/` keep their own license notes (GPL-2.0), and the
X driver in `xdriver/` has the MIT license of the X server's `modesetting` driver.

#!/usr/bin/env python3
"""Turn a copy of the X server's modesetting driver into the "jh7110" driver:
another name, so that it is installed next to modesetting, and video (Xv) on the
display controller's overlay plane (jh7110_ovl.c), in front of glamor's video.
xdrv-apply.py DIR"""
import pathlib
import sys

d = pathlib.Path(sys.argv[1])


def edit(name, pairs):
    f = d / name
    t = f.read_text()
    for old, new, count in pairs:
        n = t.count(old)
        if n != count:
            sys.exit(f"{name}: expected {count} of {old!r}, found {n}")
        t = t.replace(old, new)
    f.write_text(t)


edit("driver.h", [
    ("    OPTION_ASYNC_FLIP_SECONDARIES,\n} modesettingOpts;",
     "    OPTION_ASYNC_FLIP_SECONDARIES,\n    OPTION_VIDEO_OVERLAY,\n} modesettingOpts;", 1),
])

edit("driver.c", [
    # the name
    ("_X_EXPORT DriverRec modesetting = {", "_X_EXPORT DriverRec jh7110 = {", 1),
    ("xf86AddDriver(&modesetting,", "xf86AddDriver(&jh7110,", 1),
    ('    "modesetting",\n', '    "jh7110",\n', 2),
    ("modesettingModuleData", "jh7110ModuleData", 1),
    ('xf86PrintChipsets("modesetting", "Driver for Modesetting Kernel Drivers"',
     'xf86PrintChipsets("jh7110", "modesetting with video on the JH7110 overlay plane"', 1),
    ('scrn->driverName = "modesetting";', 'scrn->driverName = "jh7110";', 1),
    ('scrn->name = "modeset";', 'scrn->name = "jh7110";', 1),
    ('xf86MatchDevice("modesetting"', 'xf86MatchDevice("jh7110"', 1),
    # option "VideoOverlay", on unless switched off
    ('    {OPTION_ASYNC_FLIP_SECONDARIES, "AsyncFlipSecondaries", OPTV_BOOLEAN, {0}, FALSE},\n',
     '    {OPTION_ASYNC_FLIP_SECONDARIES, "AsyncFlipSecondaries", OPTV_BOOLEAN, {0}, FALSE},\n'
     '    {OPTION_VIDEO_OVERLAY, "VideoOverlay", OPTV_BOOLEAN, {0}, FALSE},\n', 1),
    ('#include "driver.h"\n', '#include "driver.h"\n#include "jh7110_ovl.h"\n', 1),
    # the video adaptors: the overlay first, glamor's textured video second
    ("""#ifdef GLAMOR_HAS_GBM
    if (ms->drmmode.glamor) {
        XF86VideoAdaptorPtr     glamor_adaptor;

        glamor_adaptor = ms->glamor.xv_init(pScreen, 16);
        if (glamor_adaptor != NULL)
            xf86XVScreenInit(pScreen, &glamor_adaptor, 1);
        else
            xf86DrvMsg(pScrn->scrnIndex, X_ERROR,
                       "Failed to initialize XV support.\\n");
    }
#endif
""", """    {
        XF86VideoAdaptorPtr adaptors[2];
        int num_adaptors = 0;

        if (xf86ReturnOptValBool(ms->drmmode.Options, OPTION_VIDEO_OVERLAY, TRUE)) {
            adaptors[num_adaptors] = jh7110_ovl_init(pScreen);
            if (adaptors[num_adaptors] != NULL)
                num_adaptors++;
        }
#ifdef GLAMOR_HAS_GBM
        if (ms->drmmode.glamor) {
            adaptors[num_adaptors] = ms->glamor.xv_init(pScreen, 16);
            if (adaptors[num_adaptors] != NULL)
                num_adaptors++;
            else
                xf86DrvMsg(pScrn->scrnIndex, X_ERROR,
                           "Failed to initialize XV support.\\n");
        }
#endif
        if (num_adaptors)
            xf86XVScreenInit(pScreen, adaptors, num_adaptors);
    }
""", 1),
])
print("jh7110 changes applied")

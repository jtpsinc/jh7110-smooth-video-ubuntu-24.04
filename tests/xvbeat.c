/*
 * Send pictures to the first Xv output at a chosen moment relative to the screen refresh:
 *
 *   xvbeat RATE PHASE COUNT JITTER [WIDTH HEIGHT]
 *
 * RATE     pictures per second, taken against a screen of exactly 60 per second: the rhythm is
 *          tied to the measured refresh, so PHASE stays the same during the whole run
 * PHASE    when a picture is sent, in hundredths of a refresh after the refresh
 * COUNT    number of pictures
 * JITTER   each picture is sent up to this many microseconds earlier or later (same sequence in
 *          every run)
 *
 * The X driver counts the refreshes between the pictures and writes them to its log.
 * gcc -O2 -Wall -I/usr/include/libdrm xvbeat.c -lX11 -lXext -l:libXv.so.1 -o xvbeat
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <time.h>
#include <X11/Xlib.h>
#include <X11/extensions/XShm.h>
#include <drm.h>

#define CARD "/dev/dri/by-path/platform-29400000.display-card"
#define NV12 0x3231564e

/* from Xvlib.h, whose package isn't needed otherwise */
typedef struct {
    XID base_id; unsigned long num_ports; char type; char *name;
    unsigned long num_formats; void *formats; unsigned long num_adaptors;
} XvAdaptorInfo;
typedef struct {
    int id, width, height, data_size, num_planes;
    int *pitches, *offsets;
    char *data;
    XPointer obdata;
} XvImage;
extern int XvQueryAdaptors(Display *, Window, unsigned int *, XvAdaptorInfo **);
extern int XvGetPortAttribute(Display *, XID, Atom, int *);
extern int XvStopVideo(Display *, XID, Drawable);
extern XvImage *XvShmCreateImage(Display *, XID, int, char *, int, int, XShmSegmentInfo *);
extern int XvShmPutImage(Display *, XID, Drawable, GC, XvImage *, int, int, unsigned, unsigned,
                         int, int, unsigned, unsigned, Bool);

static double now(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

static void wait_until(double us)
{
    struct timespec t = { us / 1e6, 0 };

    t.tv_nsec = (us - t.tv_sec * 1e6) * 1e3;
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL) == EINTR)
        ;
}

/* wait for the next refresh; its number and time */
static int refresh(int fd, unsigned *seq, double *us)
{
    union drm_wait_vblank v = { .request = { .type = _DRM_VBLANK_RELATIVE, .sequence = 1 } };

    if (ioctl(fd, DRM_IOCTL_WAIT_VBLANK, &v))
        return -1;
    *seq = v.reply.sequence;
    *us = v.reply.tval_sec * 1e6 + v.reply.tval_usec;
    return 0;
}

int main(int argc, char **argv)
{
    double rate, phase, jitter, t0, t1, len, start, late = 0;
    int count, w = 1280, h = 720, fd, key = 0, i, y, k;
    unsigned s0, s1, n = 0, rnd = 12345;
    XSetWindowAttributes at = { 0 };
    XShmSegmentInfo shm[2];
    XvAdaptorInfo *a;
    XvImage *im[2];
    Display *d;
    Window win;
    XEvent ev;
    XID port;
    GC gc;

    if (argc < 5) {
        fprintf(stderr, "usage: xvbeat RATE PHASE COUNT JITTER [WIDTH HEIGHT]\n");
        return 2;
    }
    rate = atof(argv[1]);
    phase = atof(argv[2]) / 100;
    count = atoi(argv[3]);
    jitter = atof(argv[4]);
    if (argc > 6) {
        w = atoi(argv[5]);
        h = atoi(argv[6]);
    }
    d = XOpenDisplay(NULL);
    fd = open(CARD, O_RDWR | O_CLOEXEC);
    if (!d || fd < 0 || rate <= 0 || XvQueryAdaptors(d, DefaultRootWindow(d), &n, &a) || !n) {
        fprintf(stderr, "no display, no Xv output or no access to the display controller\n");
        return 1;
    }
    port = a[0].base_id;
    XvGetPortAttribute(d, port, XInternAtom(d, "XV_COLORKEY", False), &key);
    at.override_redirect = True;	/* no window manager in the way */
    at.background_pixel = key;
    at.event_mask = ExposureMask;
    win = XCreateWindow(d, DefaultRootWindow(d), 200, 150, 960, 540, 0, CopyFromParent, InputOutput,
                        CopyFromParent, CWOverrideRedirect | CWBackPixel | CWEventMask, &at);
    XMapRaised(d, win);
    XWindowEvent(d, win, ExposureMask, &ev);
    gc = XCreateGC(d, win, 0, NULL);

    for (i = 0; i < 2; i++) {
        im[i] = XvShmCreateImage(d, port, NV12, NULL, w, h, &shm[i]);
        if (!im[i])
            return 1;
        shm[i].shmid = shmget(IPC_PRIVATE, im[i]->data_size, IPC_CREAT | 0600);
        shm[i].shmaddr = im[i]->data = shmat(shm[i].shmid, NULL, 0);
        shm[i].readOnly = False;
        XShmAttach(d, &shm[i]);
        XSync(d, False);
        shmctl(shm[i].shmid, IPC_RMID, NULL);
        memset(im[i]->data, 60, im[i]->data_size);
        memset(im[i]->data + im[i]->offsets[1], 128, im[i]->data_size - im[i]->offsets[1]);
    }

    /* the length of a refresh, over half a second */
    if (refresh(fd, &s0, &t0))
        return 1;
    wait_until(t0 + 500000);
    if (refresh(fd, &s1, &t1) || s1 == s0)
        return 1;
    len = (t1 - t0) / (s1 - s0);
    start = t1 + (4 + phase) * len;

    for (i = 0; i < count; i++) {
        XvImage *m = im[i & 1];
        double at_us = start + i * 60 / rate * len;

        /* a bar that moves, so that one can also see it */
        for (y = h / 3; y < h / 3 + 60 && y < h; y++) {
            memset(m->data + m->offsets[0] + y * m->pitches[0], 60, w);
            memset(m->data + m->offsets[0] + y * m->pitches[0] + (i * 8) % (w - 40), 220, 40);
        }
        rnd = rnd * 1103515245 + 12345;
        k = (rnd >> 16) & 0x7fff;
        at_us += jitter * (k / 16383.5 - 1);
        if (now() > at_us)
            late++;
        wait_until(at_us);
        XvShmPutImage(d, port, win, gc, m, 0, 0, w, h, 0, 0, 960, 540, False);
        XSync(d, False);
    }
    XvStopVideo(d, port, win);
    XSync(d, False);
    printf("refresh %.1f us, %d pictures, %.0f sent late by this program\n", len, count, late);
    return 0;
}

/*
 * X video (Xv) on the JH7110 display controller's overlay plane.
 *
 * A video player's pictures are copied once into a display buffer; the display controller
 * converts them to RGB and scales them while it shows them. The plane is moved with
 * non-blocking atomic commits, one at a time: a picture that comes while the previous one
 * still waits for the next refresh takes the place of the one waiting behind it. A picture
 * that comes a little early waits for the refresh that fits the video's rhythm, so that the
 * pictures are shown at even distances (jh7110_pace.c). The desktop
 * (primary plane) stays on top, transparent where it has the colour key, so windows and
 * menus in front of the video stay in front.
 *
 * Copyright 2026 jtpsinc. MIT licence, as the rest of the modesetting driver.
 */

#ifdef HAVE_DIX_CONFIG_H
#include "dix-config.h"
#endif

#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <xf86.h>
#include <xf86Crtc.h>
#include <xf86xv.h>
#include <fourcc.h>
#include <regionstr.h>
#include <X11/extensions/Xv.h>
#include <X11/extensions/dpmsconst.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <drm_fourcc.h>

#include "driver.h"
#include "jh7110_copy.h"
#include "jh7110_ovl.h"
#include "jh7110_pace.h"

#define OVL_MAX_W		4096
#define OVL_MAX_H		4096
#define OVL_BUFS		3
#define OVL_PITCH_ALIGN		128	/* line length of each plane, as tested */
#define OVL_MAX_UP		4	/* the kernel driver enlarges at most 4 times */
#define OVL_MAX_DOWN		15	/* and shrinks at most 15 times */
#define OVL_DEFAULT_KEY		0x010203
#define OVL_COLORKEY_EN		(1u << 24)
#define OVL_MAX_CRTCS		4
#define OVL_LOG_ERRORS		5	/* commit errors written to the log per video */

#define OVL_PLANE_TYPE_OVERLAY	0	/* value of a plane's "type" property */

#define ALIGN_UP(v, a)		(((v) + (a) - 1) / (a) * (a))
#define MAKE_ATOM(a)		MakeAtom(a, sizeof(a) - 1, TRUE)
#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a)		(sizeof(a) / sizeof((a)[0]))
#endif

enum {
    P_FB_ID, P_CRTC_ID, P_SRC_X, P_SRC_Y, P_SRC_W, P_SRC_H,
    P_CRTC_X, P_CRTC_Y, P_CRTC_W, P_CRTC_H, P_COLORKEY,
    P_COLOR_ENCODING, P_COLOR_RANGE, P_COUNT
};

static const char *const prop_names[P_COUNT] = {
    "FB_ID", "CRTC_ID", "SRC_X", "SRC_Y", "SRC_W", "SRC_H",
    "CRTC_X", "CRTC_Y", "CRTC_W", "CRTC_H", "colorkey",
    "COLOR_ENCODING", "COLOR_RANGE",
};

struct ovl_plane {
    uint32_t id;
    uint32_t prop[P_COUNT];
    uint64_t enc_601, enc_709, range_limited;
};

struct ovl_buf {
    uint32_t handle, fb_id;
    uint8_t *map;
    size_t size;
};

struct ovl_geom {
    int32_t crtc_x, crtc_y;
    uint32_t crtc_w, crtc_h;
    uint32_t src_x, src_y, src_w, src_h;	/* 16.16 */
};

typedef struct {
    ScrnInfoPtr scrn;
    int fd;
    struct ovl_plane planes[OVL_MAX_CRTCS];	/* by the X server's CRTC index; id 0: none */

    /* buffers, all made for one picture size and format */
    struct ovl_buf buf[OVL_BUFS];
    int nbufs, buf_id, buf_w, buf_h;
    uint32_t pitch[3], offset[3];
    struct ovl_copier copier;	/* other cores that help with big pictures */

    int front;			/* buffer being shown, -1: none */
    int pending;		/* buffer committed, shown from the next refresh */
    int queued;			/* buffer waiting for the pending one to be shown */
    struct ovl_geom queued_geom;
    uint64_t queued_enc;
    uint64_t queued_target;	/* refresh to show it at, 0: as soon as possible */
    uint32_t hold_seq;		/* event entry of the refresh before that one, 0: none */
    uint32_t seq;		/* event entry of the commit in flight, 0: none */

    xf86CrtcPtr crtc;		/* where the plane shows a picture, NULL: off */
    struct ovl_plane *plane;
    Bool is709;			/* colour standard of the newest picture */
    int last, last_w, last_h;	/* newest picture, for ReputImage */

    RegionRec clip;		/* region last painted with the colour key */
    uint32_t colorkey;
    Bool autopaint;
    int bt709;			/* -1: chosen by the picture's height */
    Bool auto709;

    Bool even;			/* show the pictures at even distances */
    struct ovl_pace pace;
    uint64_t target, msc;	/* for the picture being put: its refresh, the current one */

    /* for the log: how smooth was it? */
    unsigned shown, replaced, waited, held, errors;
    uint64_t copy_us;		/* time spent copying pictures, */
    unsigned copy_n, copy_max;
    unsigned gaps[6];		/* refreshes between pictures: 1, 2, 3, 4, 5, more */
    uint64_t last_msc;
} ovl_port_rec, *ovl_port_ptr;

static Atom xv_colorkey, xv_autopaint, xv_bt709, xv_colorspace, xv_even;

static XF86VideoEncodingRec ovl_encodings[] = {
    { 0, "XV_IMAGE", OVL_MAX_W, OVL_MAX_H, { 1, 1 } },
};

static XF86VideoFormatRec ovl_formats[] = {
    { 24, TrueColor },
};

static XF86AttributeRec ovl_attributes[] = {
    { XvSettable | XvGettable, 0, 0xffffff, "XV_COLORKEY" },
    { XvSettable | XvGettable, 0, 1, "XV_AUTOPAINT_COLORKEY" },
    { XvSettable | XvGettable, 0, 1, "XV_ITURBT_709" },
    { XvSettable | XvGettable, 0, 1, "XV_COLORSPACE" },
    { XvSettable | XvGettable, 0, 1, "XV_EVEN_TIMING" },
};

static XF86ImageRec ovl_all_images[] = {
    XVIMAGE_NV12, XVIMAGE_YV12, XVIMAGE_I420, XVIMAGE_YUY2, XVIMAGE_UYVY,
};

static uint32_t
ovl_drm_format(int id)
{
    switch (id) {
    case FOURCC_NV12: return DRM_FORMAT_NV12;
    case FOURCC_YV12: return DRM_FORMAT_YVU420;	/* Y, then V, then U */
    case FOURCC_I420: return DRM_FORMAT_YUV420;
    case FOURCC_YUY2: return DRM_FORMAT_YUYV;
    case FOURCC_UYVY: return DRM_FORMAT_UYVY;
    }
    return 0;
}

/* Layout of the client's picture */
static int
ovl_query_image_attributes(ScrnInfoPtr scrn, int id, unsigned short *w,
                           unsigned short *h, int *pitches, int *offsets)
{
    int size, tmp;

    if (*w > OVL_MAX_W)
        *w = OVL_MAX_W;
    if (*h > OVL_MAX_H)
        *h = OVL_MAX_H;
    *w = (*w + 1) & ~1;
    if (offsets)
        offsets[0] = 0;

    switch (id) {
    case FOURCC_YV12:
    case FOURCC_I420:
        *h = (*h + 1) & ~1;
        size = (*w + 3) & ~3;
        if (pitches)
            pitches[0] = size;
        size *= *h;
        if (offsets)
            offsets[1] = size;
        tmp = ((*w >> 1) + 3) & ~3;
        if (pitches)
            pitches[1] = pitches[2] = tmp;
        tmp *= (*h >> 1);
        size += tmp;
        if (offsets)
            offsets[2] = size;
        size += tmp;
        break;
    case FOURCC_NV12:
        *h = (*h + 1) & ~1;
        tmp = (*w + 3) & ~3;
        if (pitches)
            pitches[0] = pitches[1] = tmp;
        size = tmp * *h;
        if (offsets)
            offsets[1] = size;
        size += tmp * (*h >> 1);
        break;
    default:			/* YUY2, UYVY */
        size = *w << 1;
        if (pitches)
            pitches[0] = size;
        size *= *h;
        break;
    }
    return size;
}

/* planes, bytes per line of each plane and its lines, for a picture of w x h */
static int
ovl_planes(int id, int w, int h, int bytes[3], int lines[3])
{
    switch (id) {
    case FOURCC_YV12:
    case FOURCC_I420:
        bytes[0] = w; lines[0] = h;
        bytes[1] = bytes[2] = w / 2; lines[1] = lines[2] = h / 2;
        return 3;
    case FOURCC_NV12:
        bytes[0] = bytes[1] = w; lines[0] = h; lines[1] = h / 2;
        return 2;
    default:
        bytes[0] = w * 2; lines[0] = h;
        return 1;
    }
}

static void
ovl_log_error(ovl_port_ptr p, const char *what, int err)
{
    if (p->errors++ < OVL_LOG_ERRORS)
        xf86DrvMsg(p->scrn->scrnIndex, X_WARNING, "Video overlay: %s: %s\n",
                   what, strerror(-err));
}

static void
ovl_buf_free(ovl_port_ptr p, struct ovl_buf *b)
{
    if (b->fb_id)
        drmModeRmFB(p->fd, b->fb_id);
    if (b->map)
        munmap(b->map, b->size);
    if (b->handle) {
        struct drm_mode_destroy_dumb d = { .handle = b->handle };

        drmIoctl(p->fd, DRM_IOCTL_MODE_DESTROY_DUMB, &d);
    }
    memset(b, 0, sizeof(*b));
}

static void
ovl_bufs_free(ovl_port_ptr p)
{
    int i;

    ovl_copy_stop(&p->copier);
    for (i = 0; i < OVL_BUFS; i++)
        ovl_buf_free(p, &p->buf[i]);
    p->nbufs = 0;
    p->buf_id = 0;
    p->front = p->pending = p->queued = p->last = -1;
}

static Bool
ovl_buf_make(ovl_port_ptr p, struct ovl_buf *b, size_t size)
{
    struct drm_mode_create_dumb c = { .width = 4096, .bpp = 8 };
    struct drm_mode_map_dumb m = { 0 };
    uint32_t handles[4] = { 0 }, pitches[4] = { 0 }, offsets[4] = { 0 };
    int i, bytes[3], lines[3], n;

    c.height = (size + 4095) / 4096;
    if (drmIoctl(p->fd, DRM_IOCTL_MODE_CREATE_DUMB, &c))
        return FALSE;
    b->handle = c.handle;
    m.handle = c.handle;
    if (drmIoctl(p->fd, DRM_IOCTL_MODE_MAP_DUMB, &m))
        goto fail;
    b->map = mmap(NULL, c.size, PROT_READ | PROT_WRITE, MAP_SHARED, p->fd, m.offset);
    if (b->map == MAP_FAILED) {
        b->map = NULL;
        goto fail;
    }
    b->size = c.size;
    n = ovl_planes(p->buf_id, p->buf_w, p->buf_h, bytes, lines);
    for (i = 0; i < n; i++) {
        handles[i] = c.handle;
        pitches[i] = p->pitch[i];
        offsets[i] = p->offset[i];
    }
    if (drmModeAddFB2(p->fd, p->buf_w, p->buf_h, ovl_drm_format(p->buf_id),
                      handles, pitches, offsets, &b->fb_id, 0))
        goto fail;
    return TRUE;

fail:
    ovl_buf_free(p, b);
    return FALSE;
}

/* How many other cores help with copying: one from 1080p on, two for 4K. One always stays free. */
static int
ovl_helpers(int w, int h)
{
    int want = w * h > 1920 * 1088 ? 2 : w * h > 1280 * 720 ? 1 : 0;
    long cores = sysconf(_SC_NPROCESSORS_ONLN) - 2;

    return want <= cores ? want : cores > 0 ? (int)cores : 0;
}

/* Up to three buffers for pictures of this format and size; two will do. */
static Bool
ovl_bufs_make(ovl_port_ptr p, int id, int w, int h)
{
    int i, n, bytes[3], lines[3];
    size_t size = 0;

    p->buf_id = id;
    p->buf_w = w;
    p->buf_h = h;
    n = ovl_planes(id, w, h, bytes, lines);
    for (i = 0; i < n; i++) {
        p->offset[i] = size;
        p->pitch[i] = ALIGN_UP(bytes[i], OVL_PITCH_ALIGN);
        size += (size_t)p->pitch[i] * lines[i];
    }
    for (i = 0; i < OVL_BUFS; i++)
        if (!ovl_buf_make(p, &p->buf[i], size))
            break;
    p->nbufs = i;
    if (p->nbufs < 2) {
        xf86DrvMsg(p->scrn->scrnIndex, X_WARNING,
                   "Video overlay: no memory for %dx%d pictures\n", w, h);
        ovl_bufs_free(p);
        return FALSE;
    }
    ovl_copy_start(&p->copier, ovl_helpers(w, h));
    return TRUE;
}

static int ovl_commit(ovl_port_ptr p, int bi, const struct ovl_geom *g, uint64_t enc);

static Bool
ovl_screen_on(xf86CrtcPtr crtc)
{
    return ((drmmode_crtc_private_ptr)crtc->driver_private)->dpms_mode == DPMSModeOn;
}

/* Show the waiting picture from the next refresh on; only when nothing is in flight. */
static void
ovl_commit_queued(ovl_port_ptr p)
{
    int q = p->queued;

    if (q < 0 || p->seq || !p->crtc)
        return;
    if (p->hold_seq)
        ms_drm_abort_seq(p->scrn, p->hold_seq);
    p->queued = -1;
    if (ovl_screen_on(p->crtc))
        ovl_commit(p, q, &p->queued_geom, p->queued_enc);
}

static void
ovl_hold_done(uint64_t msc, uint64_t usec, void *data)
{
    ovl_port_ptr p = data;

    p->hold_seq = 0;
    ovl_commit_queued(p);
}

static void
ovl_hold_abort(void *data)
{
    ovl_port_ptr p = data;

    p->hold_seq = 0;
}

/*
 * Nothing is in flight: show the waiting picture, or let it wait for the refresh before its
 * own. msc is the current refresh.
 */
static void
ovl_next(ovl_port_ptr p, uint64_t msc)
{
    if (p->queued < 0 || p->seq || !p->crtc || p->hold_seq)
        return;
    if (p->queued_target > msc + 1) {
        p->hold_seq = ms_drm_queue_alloc(p->crtc, p, ovl_hold_done, ovl_hold_abort);
        /* when it fails, it has called ovl_hold_abort */
        if (p->hold_seq && ms_queue_vblank(p->crtc, MS_QUEUE_ABSOLUTE, p->queued_target - 1,
                                           NULL, p->hold_seq)) {
            p->held++;
            return;
        }
    }
    ovl_commit_queued(p);
}

static void
ovl_flip_done(uint64_t msc, uint64_t usec, void *data)
{
    ovl_port_ptr p = data;

    p->seq = 0;
    if (p->pending >= 0) {
        if (p->pending != p->front) {	/* a new picture, not the same one moved */
            p->shown++;
            if (p->last_msc && msc > p->last_msc) {
                uint64_t gap = msc - p->last_msc;

                p->gaps[gap > 5 ? 5 : gap - 1]++;
            }
            p->last_msc = msc;
        }
        p->front = p->pending;
        p->pending = -1;
    }
    ovl_next(p, msc);
}

static void
ovl_flip_abort(void *data)
{
    ovl_port_ptr p = data;

    p->seq = 0;
    p->pending = -1;
}

static int
ovl_add(drmModeAtomicReq *req, struct ovl_plane *pl, int prop, uint64_t value)
{
    if (!pl->prop[prop])
        return 0;
    return drmModeAtomicAddProperty(req, pl->id, pl->prop[prop], value) < 0;
}

static int
ovl_commit(ovl_port_ptr p, int bi, const struct ovl_geom *g, uint64_t enc)
{
    struct ovl_plane *pl = p->plane;
    drmmode_crtc_private_ptr dc = p->crtc->driver_private;
    drmModeAtomicReq *req;
    uint32_t seq;
    int ret, bad = 0;

    req = drmModeAtomicAlloc();
    if (!req)
        return -ENOMEM;
    bad |= ovl_add(req, pl, P_FB_ID, p->buf[bi].fb_id);
    bad |= ovl_add(req, pl, P_CRTC_ID, dc->mode_crtc->crtc_id);
    bad |= ovl_add(req, pl, P_SRC_X, g->src_x);
    bad |= ovl_add(req, pl, P_SRC_Y, g->src_y);
    bad |= ovl_add(req, pl, P_SRC_W, g->src_w);
    bad |= ovl_add(req, pl, P_SRC_H, g->src_h);
    bad |= ovl_add(req, pl, P_CRTC_X, (uint64_t)(int64_t)g->crtc_x);
    bad |= ovl_add(req, pl, P_CRTC_Y, (uint64_t)(int64_t)g->crtc_y);
    bad |= ovl_add(req, pl, P_CRTC_W, g->crtc_w);
    bad |= ovl_add(req, pl, P_CRTC_H, g->crtc_h);
    bad |= ovl_add(req, pl, P_COLORKEY, OVL_COLORKEY_EN | (p->colorkey & 0xffffff));
    bad |= ovl_add(req, pl, P_COLOR_ENCODING, enc);
    bad |= ovl_add(req, pl, P_COLOR_RANGE, pl->range_limited);
    if (bad) {
        drmModeAtomicFree(req);
        return -ENOMEM;
    }

    seq = ms_drm_queue_alloc(p->crtc, p, ovl_flip_done, ovl_flip_abort);
    if (!seq) {
        drmModeAtomicFree(req);
        return -ENOMEM;
    }
    ret = drmModeAtomicCommit(p->fd, req,
                              DRM_MODE_ATOMIC_NONBLOCK | DRM_MODE_PAGE_FLIP_EVENT,
                              (void *)(uintptr_t)seq);
    if (ret == -EBUSY) {
        /* a page flip of the desktop is still in flight: wait for it */
        p->waited++;
        ret = drmModeAtomicCommit(p->fd, req, DRM_MODE_PAGE_FLIP_EVENT,
                                  (void *)(uintptr_t)seq);
    }
    drmModeAtomicFree(req);
    if (ret) {
        ms_drm_abort_seq(p->scrn, seq);
        ovl_log_error(p, "showing a picture failed", ret);
        return ret;
    }
    p->seq = seq;
    p->pending = bi;
    return 0;
}

/* Take the plane off the screen; the buffers stay. */
static void
ovl_off(ovl_port_ptr p)
{
    drmModeAtomicReq *req;
    int ret;

    if (p->seq)
        ms_drm_abort_seq(p->scrn, p->seq);	/* its event will be ignored */
    if (p->hold_seq)
        ms_drm_abort_seq(p->scrn, p->hold_seq);
    p->queued = -1;
    ovl_pace_restart(&p->pace);
    RegionEmpty(&p->clip);
    if (!p->crtc || !p->plane)
        goto done;

    req = drmModeAtomicAlloc();
    if (req) {
        ovl_add(req, p->plane, P_FB_ID, 0);
        ovl_add(req, p->plane, P_CRTC_ID, 0);
        ovl_add(req, p->plane, P_COLORKEY, 0);
        /* blocking: when it returns, the hardware no longer reads our buffers */
        ret = drmModeAtomicCommit(p->fd, req, 0, NULL);
        if (ret)
            ovl_log_error(p, "switching off failed", ret);
        drmModeAtomicFree(req);
    }
done:
    p->crtc = NULL;
    p->plane = NULL;
    p->front = -1;
}

static Bool
ovl_wait_flip(ovl_port_ptr p)
{
    modesettingPtr ms = modesettingPTR(p->scrn);
    struct pollfd pfd = { .fd = p->fd, .events = POLLIN };
    int tries;

    for (tries = 0; p->seq && tries < 10; tries++) {
        int r = poll(&pfd, 1, 100);

        if (r < 0 && errno != EINTR && errno != EAGAIN)
            break;
        if (r > 0)
            drmHandleEvent(p->fd, &ms->event_context);
    }
    if (p->seq) {
        ovl_log_error(p, "no refresh for a second", -ETIMEDOUT);
        ms_drm_abort_seq(p->scrn, p->seq);
        return FALSE;
    }
    return TRUE;
}

/* Handle the refreshes that have come since; copying a big picture can take longer than one. */
static void
ovl_catch_up(ovl_port_ptr p)
{
    modesettingPtr ms = modesettingPTR(p->scrn);
    struct pollfd pfd = { .fd = p->fd, .events = POLLIN };
    int tries;

    for (tries = 0; tries < 4 && poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN); tries++)
        if (drmHandleEvent(p->fd, &ms->event_context))
            break;
}

/* A buffer that the hardware does not read now and will not read before the next commit */
static int
ovl_free_buffer(ovl_port_ptr p)
{
    int i, tries;

    ovl_catch_up(p);
    /* held back, but the next picture is here already: show it now */
    if (p->queued >= 0 && !p->seq)
        ovl_commit_queued(p);

    if (p->queued >= 0 && p->queued != p->front && p->queued != p->pending) {
        p->replaced++;		/* the waiting picture is dropped */
        i = p->queued;
        p->queued = -1;
        return i;
    }
    p->queued = -1;
    for (tries = 0; tries < 2; tries++) {
        for (i = 0; i < p->nbufs; i++)
            if (i != p->front && i != p->pending)
                return i;
        if (!p->seq || !ovl_wait_flip(p))
            break;
    }
    /* nothing in flight any more: the front buffer is the only one in use */
    for (i = 0; i < p->nbufs; i++)
        if (i != p->front)
            return i;
    return -1;
}

static void
ovl_copy(ovl_port_ptr p, int bi, const uint8_t *src, int id, unsigned short w, unsigned short h)
{
    int spitch[3], soff[3], bytes[3], lines[3], n, i;
    struct ovl_copy_plane plane[3];
    uint64_t t = GetTimeInMicros();

    ovl_query_image_attributes(p->scrn, id, &w, &h, spitch, soff);
    n = ovl_planes(id, w, h, bytes, lines);
    for (i = 0; i < n; i++) {
        plane[i].dst = p->buf[bi].map + p->offset[i];
        plane[i].src = src + soff[i];
        plane[i].dst_pitch = p->pitch[i];
        plane[i].src_pitch = spitch[i];
        plane[i].bytes = bytes[i];
        plane[i].lines = lines[i];
    }
    ovl_copy_picture(&p->copier, plane, n);

    t = GetTimeInMicros() - t;
    p->copy_us += t;
    p->copy_n++;
    if (t > p->copy_max)
        p->copy_max = t;
}

static int
ovl_crtc_index(ScrnInfoPtr scrn, xf86CrtcPtr crtc)
{
    xf86CrtcConfigPtr config = XF86_CRTC_CONFIG_PTR(scrn);
    int i;

    for (i = 0; i < config->num_crtc && i < OVL_MAX_CRTCS; i++)
        if (config->crtc[i] == crtc)
            return i;
    return -1;
}

/* Place the picture in buffer bi on the screen */
static int
ovl_show(ovl_port_ptr p, int bi, short src_x, short src_y, short drw_x,
         short drw_y, short src_w, short src_h, short drw_w, short drw_h,
         short width, short height, RegionPtr clipBoxes, DrawablePtr pDraw)
{
    int dx = drw_x, dy = drw_y, dw = drw_w, dh = drw_h, ci;
    INT32 x1, x2, y1, y2;
    struct ovl_plane *pl;
    struct ovl_geom g;
    xf86CrtcPtr crtc;
    uint64_t enc;
    BoxRec dst;

    if (src_w <= 0 || src_h <= 0 || dw <= 0 || dh <= 0)
        return BadValue;

    /* beyond the hardware's scaling: show it as big or as small as it can */
    if (dw > src_w * OVL_MAX_UP) {
        dx += (dw - src_w * OVL_MAX_UP) / 2;
        dw = src_w * OVL_MAX_UP;
    }
    if (dh > src_h * OVL_MAX_UP) {
        dy += (dh - src_h * OVL_MAX_UP) / 2;
        dh = src_h * OVL_MAX_UP;
    }
    if (src_w > dw * OVL_MAX_DOWN) {
        int nw = (src_w + OVL_MAX_DOWN - 1) / OVL_MAX_DOWN;

        dx -= (nw - dw) / 2;
        dw = nw;
    }
    if (src_h > dh * OVL_MAX_DOWN) {
        int nh = (src_h + OVL_MAX_DOWN - 1) / OVL_MAX_DOWN;

        dy -= (nh - dh) / 2;
        dh = nh;
    }

    dst.x1 = dx;
    dst.x2 = dx + dw;
    dst.y1 = dy;
    dst.y2 = dy + dh;
    x1 = src_x;
    x2 = src_x + src_w;
    y1 = src_y;
    y2 = src_y + src_h;
    if (!xf86_crtc_clip_video_helper(p->scrn, &crtc, p->crtc, &dst, &x1, &x2, &y1, &y2,
                                     clipBoxes, width, height) ||
        !crtc || crtc->rotation != RR_Rotate_0 ||
        (ci = ovl_crtc_index(p->scrn, crtc)) < 0 || !p->planes[ci].id ||
        dst.x2 <= dst.x1 || dst.y2 <= dst.y1 || x2 <= x1 || y2 <= y1) {
        ovl_off(p);
        return Success;
    }
    pl = &p->planes[ci];

    if (p->crtc && p->crtc != crtc)
        ovl_off(p);		/* moved to the other output */

    /* the colour key marks where the video can be seen */
    if (p->autopaint && !RegionEqual(&p->clip, clipBoxes)) {
        RegionCopy(&p->clip, clipBoxes);
        xf86XVFillKeyHelperDrawable(pDraw, p->colorkey, clipBoxes);
    }

    g.crtc_x = dst.x1 - crtc->x;
    g.crtc_y = dst.y1 - crtc->y;
    g.crtc_w = dst.x2 - dst.x1;
    g.crtc_h = dst.y2 - dst.y1;
    g.src_x = x1;
    g.src_y = y1;
    g.src_w = x2 - x1;
    g.src_h = y2 - y1;

    p->crtc = crtc;
    p->plane = pl;
    enc = p->is709 ? pl->enc_709 : pl->enc_601;

    /* the screen is switched off: nothing would be shown, and no refresh would come */
    if (!ovl_screen_on(crtc))
        return Success;

    /* a picture that already waits only gets its new place */
    if (p->queued != bi)
        p->queued_target = p->target;
    p->queued = bi;
    p->queued_geom = g;
    p->queued_enc = enc;
    ovl_next(p, p->msc);
    return Success;
}

/* The refresh at which the picture that has just been copied should be shown */
static void
ovl_find_target(ovl_port_ptr p)
{
    CARD64 ust, msc;
    double refresh;

    p->target = 0;
    /* with two buffers there's no room for a picture that waits */
    if (!p->even || p->nbufs < OVL_BUFS || !p->crtc || !ovl_screen_on(p->crtc) ||
        p->crtc->mode.Clock <= 0)
        return;
    refresh = 1000.0 * p->crtc->mode.HTotal * p->crtc->mode.VTotal / p->crtc->mode.Clock;
    if (p->crtc->mode.Flags & V_INTERLACE)
        refresh /= 2;
    if (p->crtc->mode.Flags & V_DBLSCAN)
        refresh *= 2;
    if (ms_get_crtc_ust_msc(p->crtc, &ust, &msc) != Success)
        return;
    p->msc = msc;
    p->target = ovl_pace_target(&p->pace, GetTimeInMicros(), ust, msc, refresh);
}

static int
ovl_put_image(ScrnInfoPtr scrn, short src_x, short src_y, short drw_x, short drw_y,
              short src_w, short src_h, short drw_w, short drw_h, int id,
              unsigned char *buf, short width, short height, Bool sync,
              RegionPtr clipBoxes, void *data, DrawablePtr pDraw)
{
    ovl_port_ptr p = data;
    unsigned short w = width, h = height;
    int bi;

    if (!ovl_drm_format(id))
        return BadMatch;
    if (width <= 0 || height <= 0 || width > OVL_MAX_W || height > OVL_MAX_H)
        return BadValue;
    ovl_query_image_attributes(scrn, id, &w, &h, NULL, NULL);

    if (p->buf_id != id || p->buf_w != w || p->buf_h != h) {
        ovl_off(p);
        ovl_bufs_free(p);
        if (!ovl_bufs_make(p, id, w, h))
            return BadAlloc;
    }
    bi = ovl_free_buffer(p);
    if (bi < 0)
        return BadAlloc;
    ovl_copy(p, bi, buf, id, width, height);
    ovl_find_target(p);

    /* HD and bigger pictures are BT.709, smaller ones BT.601, unless the player says */
    p->auto709 = height >= 720;
    p->is709 = p->bt709 >= 0 ? p->bt709 : p->auto709;
    p->last = bi;
    p->last_w = width;
    p->last_h = height;
    return ovl_show(p, bi, src_x, src_y, drw_x, drw_y, src_w, src_h, drw_w, drw_h,
                    width, height, clipBoxes, pDraw);
}

static int
ovl_reput_image(ScrnInfoPtr scrn, short src_x, short src_y, short drw_x, short drw_y,
                short src_w, short src_h, short drw_w, short drw_h,
                RegionPtr clipBoxes, void *data, DrawablePtr pDraw)
{
    ovl_port_ptr p = data;

    if (p->last < 0)
        return Success;
    p->target = 0;
    return ovl_show(p, p->last, src_x, src_y, drw_x, drw_y, src_w, src_h, drw_w,
                    drw_h, p->last_w, p->last_h, clipBoxes, pDraw);
}

static void
ovl_log_stats(ovl_port_ptr p)
{
    if (p->shown)
        xf86DrvMsg(p->scrn->scrnIndex, X_INFO,
                   "Video overlay: %dx%d: %u pictures shown, %u dropped, %u waits; "
                   "refreshes between pictures: 1: %u, 2: %u, 3: %u, 4: %u, 5: %u, more: %u\n",
                   p->buf_w, p->buf_h, p->shown, p->replaced, p->waited, p->gaps[0],
                   p->gaps[1], p->gaps[2], p->gaps[3], p->gaps[4], p->gaps[5]);
    if (p->shown && p->even)
        xf86DrvMsg(p->scrn->scrnIndex, X_INFO,
                   "Video overlay: even timing: %u held back, %u too late, started %u times; "
                   "pictures came %u us off on average, %u at most\n", p->held, p->pace.late,
                   p->pace.starts,
                   p->pace.dev_n ? (unsigned)(p->pace.dev_sum / p->pace.dev_n) : 0,
                   (unsigned)p->pace.dev_max);
    if (p->copy_n)
        xf86DrvMsg(p->scrn->scrnIndex, X_INFO,
                   "Video overlay: copying a picture took %.1f ms on average, %.1f at most, "
                   "with %d helpers\n", p->copy_us / 1e3 / p->copy_n, p->copy_max / 1e3,
                   p->copier.nthreads);
    p->shown = p->replaced = p->waited = p->held = p->errors = 0;
    p->copy_us = p->copy_n = p->copy_max = 0;
    memset(&p->pace, 0, sizeof(p->pace));
    memset(p->gaps, 0, sizeof(p->gaps));
    p->last_msc = 0;
}

static void
ovl_stop_video(ScrnInfoPtr scrn, void *data, Bool shutdown)
{
    ovl_port_ptr p = data;

    ovl_off(p);
    ovl_log_stats(p);
    if (shutdown)
        ovl_bufs_free(p);
}

static int
ovl_set_attr(ScrnInfoPtr scrn, Atom attr, INT32 value, void *data)
{
    ovl_port_ptr p = data;

    if (attr == xv_colorkey) {
        p->colorkey = value & 0xffffff;
        RegionEmpty(&p->clip);	/* paint the new key */
    } else if (attr == xv_autopaint) {
        if (value < 0 || value > 1)
            return BadValue;
        p->autopaint = value;
        RegionEmpty(&p->clip);
    } else if (attr == xv_bt709 || attr == xv_colorspace) {
        if (value < 0 || value > 1)
            return BadValue;
        p->bt709 = value;
    } else if (attr == xv_even) {
        if (value < 0 || value > 1)
            return BadValue;
        p->even = value;
        ovl_pace_restart(&p->pace);
    } else
        return BadMatch;
    return Success;
}

static int
ovl_get_attr(ScrnInfoPtr scrn, Atom attr, INT32 *value, void *data)
{
    ovl_port_ptr p = data;

    if (attr == xv_colorkey)
        *value = p->colorkey;
    else if (attr == xv_autopaint)
        *value = p->autopaint;
    else if (attr == xv_bt709 || attr == xv_colorspace)
        *value = p->bt709 >= 0 ? p->bt709 : p->auto709;
    else if (attr == xv_even)
        *value = p->even;
    else
        return BadMatch;
    return Success;
}

static void
ovl_query_best_size(ScrnInfoPtr scrn, Bool motion, short vid_w, short vid_h,
                    short drw_w, short drw_h, unsigned int *p_w, unsigned int *p_h,
                    void *data)
{
    *p_w = drw_w;
    *p_h = drw_h;
}

static uint64_t
ovl_enum_value(int fd, uint32_t prop_id, const char *name, Bool *found)
{
    drmModePropertyPtr prop = drmModeGetProperty(fd, prop_id);
    uint64_t v = 0;
    int i;

    if (!prop)
        return 0;
    for (i = 0; i < prop->count_enums; i++)
        if (!strcmp(prop->enums[i].name, name)) {
            v = prop->enums[i].value;
            *found = TRUE;
        }
    drmModeFreeProperty(prop);
    return v;
}

/*
 * The overlay plane of a CRTC: an overlay that can be on that CRTC only, with the kernel
 * driver's "colorkey" property, and all formats we offer.
 */
static Bool
ovl_find_plane(ovl_port_ptr p, drmModePlaneResPtr pres, int crtc_bit, struct ovl_plane *out)
{
    uint32_t i, j, k;

    for (i = 0; i < pres->count_planes; i++) {
        drmModePlanePtr plane = drmModeGetPlane(p->fd, pres->planes[i]);
        drmModeObjectPropertiesPtr props;
        struct ovl_plane pl = { .id = pres->planes[i] };
        uint64_t type = ~0ull;
        Bool ok = TRUE, f1 = FALSE, f2 = FALSE, f3 = FALSE;

        if (!plane)
            continue;
        if (plane->possible_crtcs != (1u << crtc_bit)) {
            drmModeFreePlane(plane);
            continue;
        }
        for (k = 0; k < ARRAY_SIZE(ovl_all_images); k++) {
            for (j = 0; j < plane->count_formats; j++)
                if (plane->formats[j] == ovl_drm_format(ovl_all_images[k].id))
                    break;
            if (j == plane->count_formats)
                ok = FALSE;
        }
        drmModeFreePlane(plane);
        props = drmModeObjectGetProperties(p->fd, pl.id, DRM_MODE_OBJECT_PLANE);
        if (!props)
            continue;
        for (j = 0; j < props->count_props; j++) {
            drmModePropertyPtr prop = drmModeGetProperty(p->fd, props->props[j]);

            if (!prop)
                continue;
            if (!strcmp(prop->name, "type"))
                type = props->prop_values[j];
            for (k = 0; k < P_COUNT; k++)
                if (!strcmp(prop->name, prop_names[k]))
                    pl.prop[k] = prop->prop_id;
            drmModeFreeProperty(prop);
        }
        drmModeFreeObjectProperties(props);
        for (k = 0; k <= P_COLORKEY; k++)
            if (!pl.prop[k])
                ok = FALSE;
        if (!ok || type != OVL_PLANE_TYPE_OVERLAY)
            continue;
        if (pl.prop[P_COLOR_ENCODING]) {
            pl.enc_601 = ovl_enum_value(p->fd, pl.prop[P_COLOR_ENCODING], "ITU-R BT.601 YCbCr", &f1);
            pl.enc_709 = ovl_enum_value(p->fd, pl.prop[P_COLOR_ENCODING], "ITU-R BT.709 YCbCr", &f2);
            if (!f1 || !f2)
                pl.prop[P_COLOR_ENCODING] = 0;
        }
        if (pl.prop[P_COLOR_RANGE]) {
            pl.range_limited = ovl_enum_value(p->fd, pl.prop[P_COLOR_RANGE], "YCbCr limited range", &f3);
            if (!f3)
                pl.prop[P_COLOR_RANGE] = 0;
        }
        *out = pl;
        return TRUE;
    }
    return FALSE;
}

XF86VideoAdaptorPtr
jh7110_ovl_init(ScreenPtr screen)
{
    ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
    modesettingPtr ms = modesettingPTR(scrn);
    xf86CrtcConfigPtr config = XF86_CRTC_CONFIG_PTR(scrn);
    XF86VideoAdaptorPtr adapt;
    drmModePlaneResPtr pres;
    drmModeResPtr res;
    ovl_port_ptr p;
    int i, k, found = 0;

    /*
     * Atomic commits for the overlay only; the rest of the driver keeps the legacy calls.
     * (Value 2: the kernel refuses 1 to programs whose name starts with X.) Switching atomic
     * on also gives screen modes their aspect-ratio flags, which the legacy code would copy
     * into its mode list: switch that back off, so that it sees the same modes as before.
     */
    if (drmSetClientCap(ms->fd, DRM_CLIENT_CAP_ATOMIC, 2)) {
        xf86DrvMsg(scrn->scrnIndex, X_INFO,
                   "Video overlay: the kernel driver offers no atomic commits\n");
        return NULL;
    }
    drmSetClientCap(ms->fd, DRM_CLIENT_CAP_ASPECT_RATIO, 0);

    adapt = calloc(1, sizeof(XF86VideoAdaptorRec) + sizeof(DevUnion) + sizeof(ovl_port_rec));
    if (!adapt)
        return NULL;
    p = (ovl_port_ptr)((char *)adapt + sizeof(XF86VideoAdaptorRec) + sizeof(DevUnion));
    p->scrn = scrn;
    p->fd = ms->fd;

    res = drmModeGetResources(ms->fd);
    pres = drmModeGetPlaneResources(ms->fd);
    for (i = 0; res && pres && i < config->num_crtc && i < OVL_MAX_CRTCS; i++) {
        drmmode_crtc_private_ptr dc = config->crtc[i]->driver_private;

        for (k = 0; k < res->count_crtcs; k++)
            if (res->crtcs[k] == dc->mode_crtc->crtc_id)
                break;
        if (k < res->count_crtcs && ovl_find_plane(p, pres, k, &p->planes[i])) {
            xf86DrvMsg(scrn->scrnIndex, X_INFO,
                       "Video overlay: plane %u on CRTC %u%s\n", p->planes[i].id,
                       dc->mode_crtc->crtc_id,
                       p->planes[i].prop[P_COLOR_ENCODING] ? "" : ", no colour standards");
            found++;
        }
    }
    if (pres)
        drmModeFreePlaneResources(pres);
    if (res)
        drmModeFreeResources(res);
    if (!found) {
        xf86DrvMsg(scrn->scrnIndex, X_INFO, "Video overlay: no overlay plane found\n");
        free(adapt);
        return NULL;
    }

    p->colorkey = OVL_DEFAULT_KEY;
    p->autopaint = TRUE;
    p->bt709 = -1;
    p->even = TRUE;
    p->front = p->pending = p->queued = p->last = -1;
    RegionNull(&p->clip);

    xv_colorkey = MAKE_ATOM("XV_COLORKEY");
    xv_autopaint = MAKE_ATOM("XV_AUTOPAINT_COLORKEY");
    xv_bt709 = MAKE_ATOM("XV_ITURBT_709");
    xv_colorspace = MAKE_ATOM("XV_COLORSPACE");
    xv_even = MAKE_ATOM("XV_EVEN_TIMING");

    adapt->type = XvWindowMask | XvInputMask | XvImageMask;
    adapt->flags = VIDEO_OVERLAID_IMAGES;
    adapt->name = "JH7110 video overlay";
    adapt->nEncodings = ARRAY_SIZE(ovl_encodings);
    adapt->pEncodings = ovl_encodings;
    adapt->nFormats = ARRAY_SIZE(ovl_formats);
    adapt->pFormats = ovl_formats;
    adapt->nPorts = 1;
    adapt->pPortPrivates = (DevUnion *)((char *)adapt + sizeof(XF86VideoAdaptorRec));
    adapt->pPortPrivates[0].ptr = p;
    adapt->nAttributes = ARRAY_SIZE(ovl_attributes);
    adapt->pAttributes = ovl_attributes;
    adapt->nImages = ARRAY_SIZE(ovl_all_images);
    adapt->pImages = ovl_all_images;
    adapt->StopVideo = ovl_stop_video;
    adapt->SetPortAttribute = ovl_set_attr;
    adapt->GetPortAttribute = ovl_get_attr;
    adapt->QueryBestSize = ovl_query_best_size;
    adapt->PutImage = ovl_put_image;
    adapt->ReputImage = ovl_reput_image;
    adapt->QueryImageAttributes = ovl_query_image_attributes;
    return adapt;
}

/*
 * Copying video pictures into display memory, with help from other processor cores.
 *
 * Display memory isn't cached, so one core writes only about 500 MB/s: 25 ms for a 4K picture.
 * Several cores together are faster. A picture is cut into pieces and whoever has time takes the
 * next one, the caller too, so a helper that comes late costs nothing.
 *
 * Copyright 2026 jtpsinc. MIT licence, as the rest of the modesetting driver.
 */
#ifndef JH7110_COPY_H
#define JH7110_COPY_H

#include <pthread.h>
#include <stdint.h>

#define COPY_PLANES	3
#define COPY_HELPERS	2

struct ovl_copy_plane {
    uint8_t *dst;
    const uint8_t *src;
    int dst_pitch, src_pitch;	/* bytes from line to line */
    int bytes, lines;		/* bytes to copy of each line */
};

struct ovl_copier {
    int nthreads;		/* helpers running */
    pthread_t thread[COPY_HELPERS];
    pthread_mutex_t lock;
    pthread_cond_t wake, idle;

    /* under the lock */
    unsigned job;		/* number of the picture */
    int open;			/* helpers may still join in */
    int busy;			/* helpers at work */
    int stop;

    /* the picture; only changed while no helper is at work */
    struct ovl_copy_plane plane[COPY_PLANES];
    int nplanes, piece[COPY_PLANES];	/* lines per piece */
    int npieces;
    int next;			/* next piece to take, atomic */
};

/* Start up to so many helpers (0: none, the caller copies alone). The struct starts as zeros. */
void ovl_copy_start(struct ovl_copier *c, int helpers);
/* End the helpers; nothing to do if there are none. */
void ovl_copy_stop(struct ovl_copier *c);
/* Copy the planes of a picture; everything is written when it returns. */
void ovl_copy_picture(struct ovl_copier *c, const struct ovl_copy_plane *plane, int nplanes);

#endif

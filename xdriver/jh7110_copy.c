/*
 * Copying video pictures into display memory, with help from other processor cores.
 * See jh7110_copy.h.
 *
 * Copyright 2026 jtpsinc. MIT licence, as the rest of the modesetting driver.
 */

#include <signal.h>
#include <stddef.h>
#include <string.h>
#include "jh7110_copy.h"

#define COPY_PIECE	(128 * 1024)	/* bytes in one piece, about 0.25 ms of work */

static void
copy_lines(const struct ovl_copy_plane *p, int first, int n)
{
    uint8_t *d = p->dst + (ptrdiff_t)first * p->dst_pitch;
    const uint8_t *s = p->src + (ptrdiff_t)first * p->src_pitch;

    if (p->dst_pitch == p->src_pitch && n > 0) {
        memcpy(d, s, (size_t)(n - 1) * p->src_pitch + p->bytes);
        return;
    }
    for (; n > 0; n--, d += p->dst_pitch, s += p->src_pitch)
        memcpy(d, s, p->bytes);
}

/* Take pieces until there are none left. */
static void
copy_work(struct ovl_copier *c)
{
    int k, i, first, n;

    while ((k = __atomic_fetch_add(&c->next, 1, __ATOMIC_RELAXED)) < c->npieces) {
        for (i = 0; i < c->nplanes; i++) {
            n = (c->plane[i].lines + c->piece[i] - 1) / c->piece[i];
            if (k < n)
                break;
            k -= n;
        }
        first = k * c->piece[i];
        n = c->plane[i].lines - first;
        copy_lines(&c->plane[i], first, n < c->piece[i] ? n : c->piece[i]);
    }
}

static void *
copy_helper(void *arg)
{
    struct ovl_copier *c = arg;
    unsigned seen = 0;

    pthread_mutex_lock(&c->lock);
    while (!c->stop) {
        if (c->job == seen || !c->open) {
            pthread_cond_wait(&c->wake, &c->lock);
            continue;
        }
        seen = c->job;
        c->busy++;
        pthread_mutex_unlock(&c->lock);
        copy_work(c);
        pthread_mutex_lock(&c->lock);
        if (!--c->busy)
            pthread_cond_signal(&c->idle);
    }
    pthread_mutex_unlock(&c->lock);
    return NULL;
}

void
ovl_copy_start(struct ovl_copier *c, int helpers)
{
    sigset_t all, old;

    ovl_copy_stop(c);
    memset(c, 0, sizeof(*c));
    if (helpers > COPY_HELPERS)
        helpers = COPY_HELPERS;
    if (helpers <= 0)
        return;
    pthread_mutex_init(&c->lock, NULL);
    pthread_cond_init(&c->wake, NULL);
    pthread_cond_init(&c->idle, NULL);
    /* the X server's signals are for its own thread */
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &old);
    while (c->nthreads < helpers &&
           !pthread_create(&c->thread[c->nthreads], NULL, copy_helper, c))
        c->nthreads++;
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    if (!c->nthreads) {
        pthread_cond_destroy(&c->idle);
        pthread_cond_destroy(&c->wake);
        pthread_mutex_destroy(&c->lock);
    }
}

void
ovl_copy_stop(struct ovl_copier *c)
{
    int i;

    if (!c->nthreads)
        return;
    pthread_mutex_lock(&c->lock);
    c->stop = 1;
    pthread_cond_broadcast(&c->wake);
    pthread_mutex_unlock(&c->lock);
    for (i = 0; i < c->nthreads; i++)
        pthread_join(c->thread[i], NULL);
    pthread_cond_destroy(&c->idle);
    pthread_cond_destroy(&c->wake);
    pthread_mutex_destroy(&c->lock);
    c->nthreads = 0;
}

void
ovl_copy_picture(struct ovl_copier *c, const struct ovl_copy_plane *plane, int nplanes)
{
    int i;

    if (c->nthreads)
        pthread_mutex_lock(&c->lock);	/* no helper is at work, see below */
    c->nplanes = 0;
    c->npieces = 0;
    for (i = 0; i < nplanes && i < COPY_PLANES; i++) {
        if (plane[i].lines <= 0 || plane[i].bytes <= 0)
            continue;
        c->plane[c->nplanes] = plane[i];
        c->piece[c->nplanes] = COPY_PIECE / plane[i].bytes > 0 ? COPY_PIECE / plane[i].bytes : 1;
        c->npieces += (plane[i].lines + c->piece[c->nplanes] - 1) / c->piece[c->nplanes];
        c->nplanes++;
    }
    c->next = 0;
    if (!c->nthreads) {
        copy_work(c);
        return;
    }
    c->job++;
    c->open = 1;
    pthread_cond_broadcast(&c->wake);
    pthread_mutex_unlock(&c->lock);

    copy_work(c);

    /* all pieces are taken; wait for those that helpers are still copying */
    pthread_mutex_lock(&c->lock);
    c->open = 0;
    while (c->busy)
        pthread_cond_wait(&c->idle, &c->lock);
    pthread_mutex_unlock(&c->lock);
}

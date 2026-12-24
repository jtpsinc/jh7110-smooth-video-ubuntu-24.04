/*
 * At which screen refresh should a video picture be shown? See jh7110_pace.h.
 *
 * Copyright 2026 jtpsinc. MIT licence, as the rest of the modesetting driver.
 */

#include <math.h>
#include "jh7110_pace.h"

#define PACE_START	6	/* pictures before the rhythm is trusted */
#define PACE_MEMORY	24	/* about how many pictures the rhythm is taken from */
#define PACE_ODD	3	/* this many in a row that don't fit: start again */
#define PACE_PAUSE	250000	/* no picture for this long: start again */
#define PACE_FIT	8000	/* a picture fits when it is at most this far off, */
#define PACE_FIT_PART	0.35	/* or this part of the time between pictures */
#define PACE_PULL	5000	/* one picture moves the rhythm as if at most this far off */
#define PACE_SPARE	0.25	/* room for late pictures, in refreshes */
#define PACE_EDGE	0.1	/* this close to a refresh: stay on the side we were on */
#define PACE_COMMIT	700	/* a commit must be made this long before the refresh */
#define PACE_MAX_WAIT	4	/* refreshes; more would be a mistake */

void
ovl_pace_restart(struct ovl_pace *s)
{
    s->n = 0;
    s->odd = 0;
    s->side = 0;
    s->period = 0;
}

static uint64_t
pace_first(struct ovl_pace *s, double ready)
{
    ovl_pace_restart(s);
    s->est = ready;
    s->n = 1;
    s->starts++;
    return 0;
}

uint64_t
ovl_pace_target(struct ovl_pace *s, double ready, double vbl, uint64_t msc, double refresh)
{
    double next, off, fit, a, b, x, f;
    int64_t target, first;
    unsigned m;

    if (refresh <= 0 || !s->n || ready <= s->est || ready - s->est > PACE_PAUSE)
        return pace_first(s, ready);
    if (s->n == 1) {
        s->period = ready - s->est;
        s->est = ready;
        s->n = 2;
        return 0;
    }

    next = s->est + s->period;
    off = ready - next;
    fit = s->period * PACE_FIT_PART;
    if (fit < PACE_FIT)
        fit = PACE_FIT;
    if (fabs(off) > fit) {
        double skipped = floor(off / s->period + 0.5);

        if (++s->odd >= PACE_ODD)
            return pace_first(s, ready);
        if (skipped < 1 || fabs(off - skipped * s->period) > fit) {
            s->est = next;	/* a single stray picture */
            return 0;
        }
        next += skipped * s->period;	/* the player left out some pictures */
        off -= skipped * s->period;
    } else
        s->odd = 0;

    if (s->n < PACE_MEMORY)
        s->n++;
    m = s->n;
    if (m > PACE_START) {
        s->dev_n++;
        s->dev_sum += fabs(off);
        if (fabs(off) > s->dev_max)
            s->dev_max = fabs(off);
        off = off > PACE_PULL ? PACE_PULL : off < -PACE_PULL ? -PACE_PULL : off;
    }
    /* a straight line through the last pictures, the newest counting most */
    a = 2.0 * (2 * m - 1) / (m * (m + 1.0));
    b = 6.0 / (m * (m + 1.0));
    s->est = next + a * off;
    s->period += b * off;

    /* too early to say, or more pictures than refreshes */
    if (m < PACE_START || s->period < 0.9 * refresh)
        return 0;

    /*
     * The first refresh after the picture's time, with some room for the next ones that come
     * late. Close to a refresh, stay with the choice made so far: changing over once is hardly
     * seen, going to and fro is.
     */
    x = (s->est + PACE_SPARE * refresh - vbl) / refresh;
    f = x - floor(x);
    target = (int64_t)floor(x) + 1;
    if (!s->side)
        s->side = f < 0.5 ? 1 : -1;
    if (f <= PACE_EDGE) {
        if (s->side < 0)
            target--;
    } else if (f >= 1 - PACE_EDGE) {
        if (s->side > 0)
            target++;
    } else if (f <= 1.5 * PACE_EDGE)
        s->side = 1;
    else if (f >= 1 - 1.5 * PACE_EDGE)
        s->side = -1;

    /* the first refresh that can still be reached */
    first = (int64_t)floor((ready + PACE_COMMIT - vbl) / refresh) + 1;
    if (target < first) {
        s->late++;
        return 0;
    }
    if (target > first + PACE_MAX_WAIT)
        return pace_first(s, ready);
    return msc + target;
}

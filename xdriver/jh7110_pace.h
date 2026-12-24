/*
 * At which screen refresh should a video picture be shown?
 *
 * A player sends its pictures at the right time, but a little early or late each time. When
 * they come close to the moment the screen refreshes, "show it at the next refresh" makes
 * 1, 3, 1, 3 refreshes out of an even 2, 2, 2, 2. So the rhythm of the pictures is followed,
 * and each picture gets the refresh that belongs to its place in that rhythm.
 *
 * Copyright 2026 jtpsinc. MIT licence, as the rest of the modesetting driver.
 */

#ifndef JH7110_PACE_H
#define JH7110_PACE_H

#include <stdint.h>

/* all times in microseconds */
struct ovl_pace {
    double est;			/* the newest picture's time, evened out */
    double period;		/* time from picture to picture */
    unsigned n;			/* pictures seen since the rhythm started */
    unsigned odd;		/* pictures in a row that didn't fit the rhythm */
    int side;			/* on which side of the refresh the pictures were, -1 or 1 */

    /* for the log */
    unsigned late;		/* pictures that came too late for their refresh */
    unsigned starts;		/* times the rhythm was (re)started */
    unsigned dev_n;
    double dev_sum, dev_max;	/* how far pictures came from their time */
};

/* Forget the rhythm (new video, pause); the numbers for the log stay. */
void ovl_pace_restart(struct ovl_pace *s);

/*
 * A picture is ready to be shown at time `ready`; the last refresh was number `msc` at time
 * `vbl`, and there is one every `refresh`. Returns the number of the refresh to show it at,
 * or 0: as soon as possible.
 */
uint64_t ovl_pace_target(struct ovl_pace *s, double ready, double vbl, uint64_t msc,
                         double refresh);

#endif

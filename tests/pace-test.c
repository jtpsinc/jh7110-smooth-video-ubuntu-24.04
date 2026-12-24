/*
 * Test of jh7110_pace.c with made-up arrival times: pictures of several rates, at every phase
 * against the refresh, with jitter, late ones, left-out ones, bursts and pauses. The model of
 * the screen does what the X driver does: one commit in flight, one picture waiting behind it.
 *
 * gcc -O2 -Wall -Wextra pace-test.c jh7110_pace.c -lm -o pace-test && ./pace-test
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "jh7110_pace.h"

#define REFRESH	(1e6 / 60)
#define COMMIT	400.0		/* a commit this close to the refresh misses it */

static double rnd(void) { return (rand() + 0.5) / (RAND_MAX + 1.0); }
static double gauss(void) { return sqrt(-2 * log(rnd())) * cos(2 * M_PI * rnd()); }

struct result { unsigned shown, dropped, gaps[8], pairs, bad; double lag_sum, lag_max; };

/* Show pictures arriving at t[0..n); count the refreshes between them from picture `from` on. */
/* steps = refreshes per picture; both single steps and pairs of steps are checked */
static struct result
play(const double *t, int n, int from, int paced, double hz)
{
    double T = 1e6 / hz;
    struct ovl_pace s;
    struct result r;
    int i, wait_i = -1;
    int64_t busy = 0, wait_target = 0, last = -1, last2 = -1;
    double steps = (t[n - 1] - t[n / 2]) / (n - 1 - n / 2) / T;

    memset(&s, 0, sizeof(s));
    memset(&r, 0, sizeof(r));
#define SHOW(at_msc, k) do { int64_t m_ = (at_msc); busy = m_; r.shown++; \
        if ((k) >= from) { double lag = m_ * T - t[k]; int64_t g = m_ - last; \
            if (last >= 0) r.gaps[g > 7 ? 7 : g < 0 ? 0 : g]++; \
            if (last2 >= 0) { double d = fabs(m_ - last2 - 2 * steps), e = fabs(g - steps); \
                r.pairs++; r.bad += d >= 1.02 || e >= 1.02 || (fabs(steps - floor(steps + .5)) < 5e-3 && e > .5); } \
            r.lag_sum += lag; if (lag > r.lag_max) r.lag_max = lag; } \
        last2 = last; last = m_; } while (0)

    for (i = 0; i <= n; i++) {
        double now = i < n ? t[i] : t[n - 1] + 1e6;
        int64_t msc = (int64_t)floor(now / T), first, target;

        /* the waiting picture goes at the refresh before its own, or when the one before is shown */
        if (wait_i >= 0) {
            int64_t at = busy;

            if (wait_target - 1 > at)
                at = wait_target - 1;
            if (at <= msc) {
                SHOW(at + 1, wait_i);
                wait_i = -1;
            }
        }
        if (i == n)
            break;
        first = (int64_t)floor((now + COMMIT) / T) + 1;
        target = paced ? (int64_t)ovl_pace_target(&s, now, msc * T, msc, T) : 0;
        if (wait_i >= 0) {
            if (busy <= msc) {		/* held back, nothing in flight: show it now */
                SHOW(first, wait_i);
            } else
                r.dropped++;
            wait_i = -1;
        }
        if (busy > msc || target > first) {
            wait_i = i;
            wait_target = target;
        } else
            SHOW(first, i);
    }
    return r;
}

static int fails;

static void
check(const char *what, int ok)
{
    printf("  %-66s %s\n", what, ok ? "ok" : "FAILED");
    fails += !ok;
}

/* parts of the steps that aren't what the rate asks for */
static double
uneven(const struct result *r, double steps)
{
    unsigned lo = (unsigned)floor(steps + 1e-3), hi = (unsigned)ceil(steps - 1e-3), i, all = 0, bad = 0;

    for (i = 0; i < 8; i++) {
        all += r->gaps[i];
        if (i != lo && i != hi)
            bad += r->gaps[i];
    }
    return all ? 100.0 * bad / all : 100;
}

int
main(void)
{
    static const double rates[] = { 23.976, 24, 25, 29.97, 30, 50, 59.94, 60 };
    static const double jitters[] = { 300, 1000, 2000 };
    enum { N = 1800 };
    static double t[N + 10];
    unsigned i, j, ph;
    char text[100];

    srand(1);
    printf("Steps that aren't even, in %%, worst of 20 phases (without / with the rhythm), 60 Hz\n");
    printf("%8s %8s %10s %10s %14s %10s\n", "rate", "jitter", "without", "with", "delay ms", "dropped");
    for (i = 0; i < sizeof(rates) / sizeof(rates[0]); i++)
        for (j = 0; j < 3; j++) {
            double w0 = 0, w1 = 0, l0 = 0, l1 = 0, P = 1e6 / rates[i];
            unsigned d0 = 0, d1 = 0;

            for (ph = 0; ph < 20; ph++) {
                struct result a, b;
                int k;

                for (k = 0; k < N; k++) {
                    t[k] = 1e6 + ph * REFRESH / 20 + k * P + gauss() * jitters[j];
                    if (k && t[k] <= t[k - 1])
                        t[k] = t[k - 1] + 1;
                }
                a = play(t, N, 60, 0, 60);
                b = play(t, N, 60, 1, 60);
                w0 = fmax(w0, 100.0 * a.bad / a.pairs);
                w1 = fmax(w1, 100.0 * b.bad / b.pairs);
                l0 += a.lag_sum / a.shown / 20000;
                l1 += b.lag_sum / b.shown / 20000;
                if (a.dropped > d0) d0 = a.dropped;
                if (b.dropped > d1) d1 = b.dropped;
            }
            printf("%8.3f %8.0f %10.1f %10.1f %6.1f / %5.1f %4u / %u\n", rates[i], jitters[j], w0, w1,
                   l0, l1, d0, d1);
            if (jitters[j] <= 1000) {
                snprintf(text, sizeof(text), "%g pictures per second, jitter %g us: at most 2%% uneven",
                         rates[i], jitters[j]);
                if (w1 > 2)
                    check(text, 0);
            }
            if (l1 - l0 > 9)
                check("delay at most 9 ms longer", 0);
        }

    printf("Special cases, 30 pictures per second, jitter 500 us, right at the refresh:\n");
    {
        struct result r;
        int k, n;
        double at;

        /* a burst at the start, as mpv does it */
        for (k = 0, at = 1e6; k < 600; k++) {
            at += k < 8 ? 9000 : 1e6 / 30;
            t[k] = at + gauss() * 500;
        }
        r = play(t, 600, 30, 1, 60);
        check("even 22 pictures after a burst at the start", uneven(&r, 2) < 1);

        /* a pause of a second in the middle */
        for (k = 0, at = 1e6; k < 600; k++) {
            at += k == 300 ? 1.007e6 : 1e6 / 30;
            t[k] = at + gauss() * 500;
        }
        r = play(t, 600, 320, 1, 60);
        check("even again 20 pictures after a pause", uneven(&r, 2) < 1);

        /* every 50th picture 15 ms late: only those steps may be uneven */
        for (k = 0; k < 600; k++)
            t[k] = 1e6 + k * 1e6 / 30 + gauss() * 500 + (k % 50 == 49 ? 15000 : 0);
        r = play(t, 600, 60, 1, 60);
        snprintf(text, sizeof(text), "11 late pictures: %u uneven steps, at most 22, %u dropped",
                 (unsigned)(uneven(&r, 2) * 5.4 + 0.5), r.dropped);
        check(text, uneven(&r, 2) * 5.4 < 22.5 && !r.dropped);

        /* every 40th picture left out by the player */
        for (k = 0, n = 0; k < 640; k++)
            if (k % 40 != 39)
                t[n++] = 1e6 + k * 1e6 / 30 + gauss() * 500;
        r = play(t, n, 60, 1, 60);
        check("left-out pictures: steps of 2 and 4 only", r.gaps[2] + r.gaps[4] >= r.shown - 60 - 3 && !r.dropped);

        /* the rate changes from 24 to 30 */
        for (k = 0, at = 1e6; k < 600; k++) {
            at += k < 300 ? 1e6 / 24 : 1e6 / 30;
            t[k] = at + gauss() * 500;
        }
        r = play(t, 600, 340, 1, 60);
        check("even again 40 pictures after a change of rate", uneven(&r, 2) < 1);

        /* 120 pictures per second: every refresh gets a picture */
        for (k = 0; k < 1200; k++)
            t[k] = 1e6 + k * 1e6 / 120 + gauss() * 500;
        r = play(t, 1200, 60, 1, 60);
        check("120 pictures per second: a new one at every refresh", uneven(&r, 1) < 2);

        /* other screens */
        for (k = 0; k < 1200; k++)
            t[k] = 1e6 + k * 1e6 / 25 + gauss() * 1000;
        r = play(t, 1200, 60, 1, 50);
        check("25 pictures per second on a 50 Hz screen", uneven(&r, 2) < 1);
        r = play(t, 1200, 60, 1, 75);
        check("25 pictures per second on a 75 Hz screen", uneven(&r, 3) < 1);
    }
    printf("PACE TEST: %s\n", fails ? "FAILED" : "PASSED");
    return fails != 0;
}

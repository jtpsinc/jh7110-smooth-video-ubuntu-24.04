/*
 * Test of jh7110_copy.c: pictures of many sizes arrive complete and nothing next to them is touched.
 *   gcc -O2 -Wall -Wextra copy-test.c jh7110_copy.c -lpthread -o copy-test
 * Also with -fsanitize=thread or -fsanitize=address,undefined. Takes a few seconds.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "jh7110_copy.h"

static unsigned rnd(unsigned n) { return (unsigned)rand() % n; }

int main(int argc, char **argv)
{
    int rounds = argc > 1 ? atoi(argv[1]) : 3000, r, i, y, x, helpers, bad = 0, helped = 0;
    static struct ovl_copier c;

    srand(1);
    for (r = 0; r < rounds && !bad; r++) {
        struct ovl_copy_plane p[COPY_PLANES], q[COPY_PLANES];
        int n = 1 + rnd(COPY_PLANES);

        if (r % 50 == 0) {	/* now and then other helpers, as when the video changes */
            helpers = rnd(COPY_HELPERS + 1);
            ovl_copy_start(&c, helpers);
            if (c.nthreads != helpers) { printf("only %d of %d helpers\n", c.nthreads, helpers); return 1; }
        }
        for (i = 0; i < n; i++) {
            size_t ds, ss, k;
            p[i].bytes = r % 7 == 0 ? 1 + rnd(8) : 1 + rnd(4000);
            p[i].lines = r % 11 == 0 ? rnd(3) : rnd(300);
            p[i].src_pitch = p[i].bytes + rnd(3) * rnd(130);
            p[i].dst_pitch = rnd(3) ? p[i].bytes + rnd(130) : p[i].src_pitch;
            ds = (size_t)p[i].dst_pitch * p[i].lines + 64;
            ss = (size_t)p[i].src_pitch * p[i].lines + 64;
            p[i].dst = malloc(ds);
            p[i].src = malloc(ss);
            memset(p[i].dst, 0xEE, ds);
            for (k = 0; k < ss; k++)
                ((uint8_t *)p[i].src)[k] = (uint8_t)(k * 31 + r + (k >> 9)) & 0x7f;	/* never 0xEE */
            q[i] = p[i];
        }
        ovl_copy_picture(&c, p, n);
        if (c.nthreads) helped++;
        for (i = 0; i < n; i++) {
            for (y = 0; y < q[i].lines && !bad; y++) {
                const uint8_t *d = q[i].dst + (size_t)y * q[i].dst_pitch, *s = q[i].src + (size_t)y * q[i].src_pitch;
                if (memcmp(d, s, q[i].bytes)) { printf("round %d plane %d line %d: wrong\n", r, i, y); bad = 1; }
                /* with equal line lengths the rest of the line may be copied too, but never more */
                if (q[i].dst_pitch != q[i].src_pitch)
                    for (x = q[i].bytes; x < q[i].dst_pitch; x++)
                        if (d[x] != 0xEE) { printf("round %d plane %d line %d: wrote beside it\n", r, i, y); bad = 1; break; }
            }
            for (x = 0; x < 64; x++)
                if (q[i].dst[(size_t)q[i].dst_pitch * q[i].lines + x] != 0xEE) { printf("round %d plane %d: wrote behind it\n", r, i); bad = 1; break; }
            free(q[i].dst);
            free((void *)q[i].src);
        }
    }
    ovl_copy_stop(&c);
    ovl_copy_stop(&c);		/* twice does no harm */
    printf("%d pictures, %d with helpers\n%s\n", r, helped, bad ? "COPY TEST: FAILED" : "COPY TEST: PASSED");
    return bad;
}

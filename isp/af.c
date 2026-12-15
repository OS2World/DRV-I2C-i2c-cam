/* SPDX-License-Identifier: GPL-2.0-only */
/* af.c - contrast autofocus for the Miix rear camera (voice-coil lens, position 0..1023). Portable C89. */
#include <string.h>
#include "isp.h"

#define AF_MAXPOS   1023L
#define AF_SETTLE   200UL           /* ms to wait after moving the lens (the frames in the pipeline are older than the move) */
#define AF_MEAS     2               /* frames averaged per stop */

void af_init(af_t *a)
{
    memset(a, 0, sizeof *a);
    a->auto_retrigger = 1;
}

int af_busy(const af_t *a) { return a->state != 0; }

static void coarse(af_t *a)
{
    long p;

    a->n = 0;
    for (p = 0; p < AF_MAXPOS && a->n < 23; p += 96) a->pos[a->n++] = p;
    a->pos[a->n++] = AF_MAXPOS;
}

void af_start(af_t *a, unsigned long now)
{
    a->phase = 0;
    coarse(a);
    a->idx = 0;
    a->target = a->pos[0];
    a->state = 1;
    a->t_set = now;
    a->low = 0;
}

static int bestIdx(const af_t *a)
{
    int i, b = 0;

    for (i = 1; i < a->n; i++)
        if (a->score[i] > a->score[b]) b = i;
    return b;
}

int af_step(af_t *a, long sharp, unsigned long now)
{
    int b;
    long c, p;

    if (a->state == 0) {                                 /* monitoring */
        if (a->ref > 0 && a->auto_retrigger) {
            if (sharp * 100 < a->ref * 55) {
                if (++a->low >= 6) { af_start(a, now); return 1; }
            } else {
                a->low = 0;
                a->ref += (sharp - a->ref) / 16;
            }
        }
        return 0;
    }
    if (a->state == 1) {
        if (now - a->t_set >= AF_SETTLE) { a->state = 2; a->nmeas = 0; a->acc = 0.0; }
        return 0;
    }
    a->acc += (double)sharp;                             /* state 2: measuring */
    if (++a->nmeas < AF_MEAS) return 0;
    a->score[a->idx] = (long)(a->acc / AF_MEAS);
    if (++a->idx < a->n) {
        a->target = a->pos[a->idx];
        a->state = 1; a->t_set = now;
        return 1;
    }
    b = bestIdx(a);                                      /* a pass is complete */
    if (a->phase == 0) {                                 /* fine search around the best coarse stop */
        c = a->pos[b];
        a->n = 0;
        for (p = c - 64; p <= c + 64; p += 32) {
            long q = p < 0 ? 0 : (p > AF_MAXPOS ? AF_MAXPOS : p);

            if (a->n == 0 || a->pos[a->n - 1] != q) a->pos[a->n++] = q;
        }
        a->phase = 1; a->idx = 0;
        a->target = a->pos[0];
        a->state = 1; a->t_set = now;
        return 1;
    }
    a->target = a->pos[b];                               /* finished: go to the sharpest stop */
    a->ref = a->score[b];
    a->low = 0;
    a->state = 0;
    return 1;
}

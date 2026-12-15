/* SPDX-License-Identifier: GPL-2.0-only */
#include <stdlib.h>
#include <math.h>
#include "isp.h"

#define SAT 1020

int isp_init(isp_t *p, int w, int h, int order)
{
    int i, x;

    if (w < 8 || h < 8 || w > ISP_MAXW || h > ISP_MAXH) return -1;
    p->w = w; p->h = h; p->order = order; p->black = 0;
    switch (order) {
    case ISP_BGGR: p->col[0][0] = 2; p->col[0][1] = 1; p->col[1][0] = 1; p->col[1][1] = 0; break;
    case ISP_GBRG: p->col[0][0] = 1; p->col[0][1] = 2; p->col[1][0] = 0; p->col[1][1] = 1; break;
    case ISP_GRBG: p->col[0][0] = 1; p->col[0][1] = 0; p->col[1][0] = 2; p->col[1][1] = 1; break;
    default:       p->col[0][0] = 0; p->col[0][1] = 1; p->col[1][0] = 1; p->col[1][1] = 2; break;
    }
    p->wb_r = p->wb_b = p->dgain = 256;
    p->have_state = 0;
    for (i = 0; i < 4096; i++)
        p->lut[i] = (isp_u8)(255.0 * pow((double)i / 4095.0, 1.0 / 2.2) + 0.5);
    for (x = 0; x < w; x++) {
        p->xl[x] = x > 0 ? x - 1 : 1;
        p->xr[x] = x < w - 1 ? x + 1 : w - 2;
    }
    p->raw = (isp_u16 *)malloc((size_t)w * (size_t)h * sizeof(isp_u16));
    return p->raw ? 0 : -1;
}

void isp_free(isp_t *p)
{
    if (p->raw) free(p->raw);
    p->raw = 0;
}

void isp_unpack(isp_t *p, const isp_u8 *packed, int stride)
{
    int y, x, k, w = p->w;
    int black = p->black;

    for (y = 0; y < p->h; y++) {
        const isp_u8 *g = packed + (long)y * stride;
        isp_u16 *dst = p->raw + (long)y * w;

        for (x = 0; x + 25 <= w; x += 25, g += 32, dst += 25) {       /* a full 32-byte group = 25 pixels: 6 blocks of 4, then 1 */
            const isp_u8 *b = g;
            isp_u16 *d = dst;

            for (k = 0; k < 6; k++, b += 5, d += 4) {
                d[0] = (isp_u16)(b[0] | ((b[1] & 0x03) << 8));
                d[1] = (isp_u16)((b[1] >> 2) | ((b[2] & 0x0F) << 6));
                d[2] = (isp_u16)((b[2] >> 4) | ((b[3] & 0x3F) << 4));
                d[3] = (isp_u16)((b[3] >> 6) | (b[4] << 2));
            }
            d[0] = (isp_u16)(b[0] | ((b[1] & 0x03) << 8));
        }
        for (; x < w; x++) {                                          /* a partial last group */
            int i = (x / 25) * 0, j = x % 25;
            long bit = j * 10L;
            const isp_u8 *bb = g + (bit >> 3);

            (void)i;
            dst[0] = (isp_u16)((((unsigned)bb[0] | ((unsigned)bb[1] << 8)) >> (bit & 7)) & 0x3FF);
            dst++;
        }
        if (black) {
            isp_u16 *row = p->raw + (long)y * w;

            for (x = 0; x < w; x++) row[x] = (isp_u16)(row[x] > black ? row[x] - black : 0);
        }
    }
}

void isp_stats(const isp_t *p, isp_stats_t *st)
{
    long sum[3], cnt[3], hist[1024], total_g = 0, sum_g_all = 0, sat = 0, dark = 0, acc, target;
    int y, x, c0, c1, v, w = p->w;

    sum[0] = sum[1] = sum[2] = cnt[0] = cnt[1] = cnt[2] = 0;
    for (v = 0; v < 1024; v++) hist[v] = 0;
    for (y = 0; y < p->h; y++) {
        const isp_u16 *row = p->raw + (long)y * w;

        if (y & 2) continue;                                          /* statistics from half of the rows, in pairs (the colour phase is kept) */
        c0 = p->col[y & 1][0]; c1 = p->col[y & 1][1];
        for (x = 0; x + 1 < w; x += 2) {
            v = row[x];
            if (c0 == 1) { total_g++; sum_g_all += v; hist[v]++; if (v >= SAT) sat++; if (v < 4) dark++; }
            if (v >= 4 && v < SAT) { sum[c0] += v; cnt[c0]++; }
            v = row[x + 1];
            if (c1 == 1) { total_g++; sum_g_all += v; hist[v]++; if (v >= SAT) sat++; if (v < 4) dark++; }
            if (v >= 4 && v < SAT) { sum[c1] += v; cnt[c1]++; }
        }
    }
    st->mean_r = cnt[0] ? sum[0] / cnt[0] : 0;
    st->mean_g = cnt[1] ? sum[1] / cnt[1] : 0;
    st->mean_b = cnt[2] ? sum[2] / cnt[2] : 0;
    st->mean_g_all = total_g ? sum_g_all / total_g : 0;
    st->sat_permille = total_g ? sat * 1000 / total_g : 0;
    st->dark_permille = total_g ? dark * 1000 / total_g : 0;
    target = total_g * 98 / 100;
    acc = 0;
    for (v = 0; v < 1024; v++) {
        acc += hist[v];
        if (acc >= target) break;
    }
    st->p98_g = v > 1023 ? 1023 : v;
}

static long clampl(long v, long lo, long hi) { return v < lo ? lo : (v > hi ? hi : v); }

void isp_process(isp_t *p, const isp_stats_t *st, isp_u8 *bgr)
{
    int w = p->w, h = p->h, y, x;
    long wr, wb, dg, target_wr, target_wb, target_dg;

    /* white balance (gray world) and digital gain (auto level), smoothed so the picture does not flicker */
    target_wr = st->mean_r > 0 ? st->mean_g * 256 / st->mean_r : 256;
    target_wb = st->mean_b > 0 ? st->mean_g * 256 / st->mean_b : 256;
    target_wr = clampl(target_wr, 128, 1024);
    target_wb = clampl(target_wb, 128, 1024);
    {
        long m = st->mean_g_all > 0 ? st->mean_g_all : 1;
        long lim = st->p98_g > 0 ? 1023L * 256 / st->p98_g : 1024;     /* do not push the highlights over full scale */

        target_dg = 190L * 256 / m;
        if (target_dg > lim) target_dg = lim;
        target_dg = clampl(target_dg, 128, 1024);
    }
    if (!p->have_state) {
        p->wb_r = target_wr; p->wb_b = target_wb; p->dgain = target_dg; p->have_state = 1;
    } else {
        p->wb_r += (target_wr - p->wb_r) / 8;
        p->wb_b += (target_wb - p->wb_b) / 8;
        p->dgain += (target_dg - p->dgain) / 8;
    }
    wr = p->wb_r; wb = p->wb_b; dg = p->dgain;

    {
        isp_u8 lutR[1024], lutG[1024], lutB[1024];
        int v;

        for (v = 0; v < 1024; v++) {                       /* white balance, digital gain, clamp and tone curve folded into one table per channel */
            long r = ((long)v * wr >> 8) * dg >> 8, g = (long)v * dg >> 8, b = ((long)v * wb >> 8) * dg >> 8;

            r <<= 2; g <<= 2; b <<= 2;
            lutR[v] = p->lut[r > 4095 ? 4095 : r];
            lutG[v] = p->lut[g > 4095 ? 4095 : g];
            lutB[v] = p->lut[b > 4095 ? 4095 : b];
        }
        for (y = 0; y < h; y++) {
            int yu = y > 0 ? y - 1 : 1, yd = y < h - 1 ? y + 1 : h - 2;
            const isp_u16 *r0 = p->raw + (long)y * w, *ru = p->raw + (long)yu * w, *rd = p->raw + (long)yd * w;
            isp_u8 *o = bgr + (long)y * w * 3;
            int gEven = (p->col[y & 1][0] == 1);               /* green pixels sit at even x in this row, else at odd x */
            int cC = gEven ? p->col[y & 1][1] : p->col[y & 1][0];   /* the other colour of this row: 0 = R, 2 = B */
            const isp_u8 *lC = (cC == 0) ? lutR : lutB, *lD = (cC == 0) ? lutB : lutR;
            int offC = 2 - cC, offD = cC;                      /* output byte of colour C / of the colour of the other rows */

            for (x = 0; x < w; x++) {
                int xl = p->xl[x], xr = p->xr[x];
                long c = r0[x], hh = ((long)r0[xl] + r0[xr]) >> 1, vv = ((long)ru[x] + rd[x]) >> 1;

                if (((x & 1) == 0) == gEven) {                 /* a green pixel: the row's other colour from the sides, the third colour above and below */
                    o[1] = lutG[c];
                    o[offC] = lC[hh];
                    o[offD] = lD[vv];
                } else {                                       /* a colour-C pixel: green from the cross, the third colour from the diagonals */
                    long dd = ((long)ru[xl] + ru[xr] + rd[xl] + rd[xr]) >> 2;

                    o[1] = lutG[(hh + vv) >> 1];
                    o[offC] = lC[c];
                    o[offD] = lD[dd];
                }
                o += 3;
            }
        }
    }
}

void ae_init(ae_t *a, long exp_max, long gain_max)
{
    a->exp_max = exp_max; a->gain_max = gain_max;
    a->exp = exp_max / 2; a->gain = 16;
}

int ae_step(ae_t *a, const isp_stats_t *st)
{
    long mean = st->mean_g_all > 0 ? st->mean_g_all : 1;
    long ratio = 190L * 256 / mean;                          /* target: about 18.5 % of the 10-bit range */
    long total, e, g, olde = a->exp, oldg = a->gain;

    if (st->sat_permille > 20 && ratio > 180) ratio = 180;    /* highlights clip: back off */
    if (ratio > 218 && ratio < 294 && st->sat_permille <= 20) return 0;   /* within about 15 % of the target: leave it */
    ratio = 256 + (ratio - 256) / 2;                         /* half the correction per frame */
    ratio = clampl(ratio, 128, 512);
    total = a->exp * a->gain * ratio >> 8;                   /* exposure x gain, gain in 1/16 units */
    if (total < 16) total = 16;
    if (total <= a->exp_max * 16) {
        e = total / 16; g = 16;
        if (e < 1) e = 1;
    } else {
        e = a->exp_max;
        g = total / e;
        if (g > a->gain_max) g = a->gain_max;
    }
    a->exp = e; a->gain = g;
    return e != olde || g != oldg;
}

/* Sharpness for autofocus: gradient energy (squared differences of same-colour neighbours, two pixels apart, both directions)
 * over the central half of the frame, divided by the squared mean level so that exposure changes do not matter.  x 1e6. */
long isp_sharpness(const isp_t *p)
{
    int x0 = p->w / 4, x1 = p->w * 3 / 4 - 2, y0 = p->h / 4, y1 = p->h * 3 / 4 - 2, x, y;
    double sum = 0.0, lvl = 0.0, n = 0.0, m;

    for (y = y0; y < y1; y += 2) {                       /* every second row and pixel (same-colour neighbours are two apart) */
        const isp_u16 *r = p->raw + (long)y * p->w;
        const isp_u16 *d = r + 2L * p->w;

        for (x = x0; x < x1; x += 2) {
            long a = (long)r[x + 2] - (long)r[x], b = (long)d[x] - (long)r[x];

            sum += (double)(a * a + b * b);
            lvl += (double)r[x];
            n += 1.0;
        }
    }
    if (n < 1.0) return 0;
    m = lvl / n + 8.0;
    return (long)((sum / n) / (m * m) * 1000000.0 / 64.0);
}

/* mirror a top-down BGR picture left to right (the rear camera delivers a mirrored image) */
void isp_mirror_x(isp_u8 *bgr, int w, int h)
{
    int x, y;

    for (y = 0; y < h; y++) {
        isp_u8 *l = bgr + (long)y * w * 3, *r = l + (long)(w - 1) * 3;

        for (x = 0; x < w / 2; x++, l += 3, r -= 3) {
            isp_u8 b = l[0], g = l[1], c = l[2];

            l[0] = r[0]; l[1] = r[1]; l[2] = r[2];
            r[0] = b; r[1] = g; r[2] = c;
        }
    }
}

/* flip a top-down BGR picture upside down, in place */
void isp_flip_y(isp_u8 *bgr, int w, int h)
{
    int y;
    long n = (long)w * 3, i;

    for (y = 0; y < h / 2; y++) {
        isp_u8 *a = bgr + (long)y * n, *b = bgr + (long)(h - 1 - y) * n;

        for (i = 0; i < n; i++) { isp_u8 c = a[i]; a[i] = b[i]; b[i] = c; }
    }
}

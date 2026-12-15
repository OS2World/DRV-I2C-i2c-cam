/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * isp.h - software picture pipeline for the Miix cameras (portable C89, no allocation after isp_init).
 *
 * Input: one frame as the Intel CIO2 delivers it: RAW10, 25 pixels per 32 bytes, line stride 64 * ceil(w / 50) bytes.
 * Output: 24-bit BGR, top-down, w * 3 bytes per line.
 *
 *   isp_unpack   packed RAW10 -> 16-bit samples (black level subtracted)
 *   isp_stats    per-colour means, saturation, highlight level
 *   isp_process  white balance (gray world, smoothed), digital gain (auto level), bilinear demosaic, tone curve
 *   ae_step      auto exposure: new exposure (lines) and gain from the statistics
 */
#ifndef ISP_H
#define ISP_H

typedef unsigned char  isp_u8;
typedef unsigned short isp_u16;

#define ISP_MAXW 1600
#define ISP_MAXH 1200

/* colour filter order, top-left 2x2 block read row by row (the OV2680 is BGGR) */
#define ISP_BGGR 0
#define ISP_GBRG 1
#define ISP_GRBG 2
#define ISP_RGGB 3

typedef struct {
    int  w, h, order;
    int  black;                     /* black level (10-bit counts), 0 for the OV2680 (the sensor subtracts it) */
    int  col[2][2];                 /* colour at [y & 1][x & 1]: 0 R, 1 G, 2 B */
    long wb_r, wb_b;                /* white balance gains, Q8, smoothed over frames */
    long dgain;                     /* digital gain, Q8, smoothed */
    int  have_state;
    isp_u8  lut[4096];              /* linear (12-bit scale) -> 8-bit with gamma 1/2.2 */
    isp_u16 *raw;                   /* w * h samples */
    int  xl[ISP_MAXW], xr[ISP_MAXW];  /* mirrored neighbour columns */
} isp_t;

typedef struct {
    long mean_r, mean_g, mean_b;    /* 10-bit linear means of the unsaturated pixels of each colour */
    long mean_g_all;                /* mean of all green samples (what auto exposure watches) */
    long p98_g;                     /* 98th percentile of the green samples */
    long sat_permille;              /* green samples at or above 1020, per thousand */
    long dark_permille;             /* green samples below 4, per thousand */
} isp_stats_t;

/* Returns 0, or -1 (bad size / no memory). */
int  isp_init(isp_t *p, int w, int h, int order);
void isp_free(isp_t *p);
/* packed RAW10 (stride in bytes) -> p->raw */
void isp_unpack(isp_t *p, const isp_u8 *packed, int stride);
void isp_stats(const isp_t *p, isp_stats_t *st);
/* p->raw -> bgr (w * h * 3 bytes); updates the white balance and digital gain from st. */
void isp_process(isp_t *p, const isp_stats_t *st, isp_u8 *bgr);

/* focus measure of the unpacked frame (higher = sharper, independent of brightness) */
long isp_sharpness(const isp_t *p);

typedef struct {
    long exp;                       /* exposure, lines */
    long gain;                      /* sensor gain register value, 16 = 1x */
    long exp_max, gain_max;
} ae_t;

void ae_init(ae_t *a, long exp_max, long gain_max);
/* Moves exp / gain towards a mean green level of about 18 % of full scale; backs off when highlights clip. Returns 1 if it changed. */
int  ae_step(ae_t *a, const isp_stats_t *st);

/* af.c: contrast autofocus.  Feed it the sharpness of each processed frame; whenever it returns 1, move the lens to a->target. */
typedef struct {
    int  state;                     /* 0 idle (monitoring), 1 waiting for the lens, 2 measuring */
    int  phase;                     /* 0 coarse sweep, 1 fine search */
    int  n, idx;                    /* stops of the current pass, current stop */
    long pos[24];
    long score[24];
    long target;                    /* lens position wanted (0..1023) */
    long ref;                       /* sharpness of the focused picture, for the monitor */
    int  low;                       /* consecutive frames clearly below ref */
    int  nmeas;
    double acc;
    unsigned long t_set;
    int  auto_retrigger;
} af_t;

void af_init(af_t *a);
void af_start(af_t *a, unsigned long now_ms);
int  af_busy(const af_t *a);
int  af_step(af_t *a, long sharp, unsigned long now_ms);   /* 1 = a->target changed */

void isp_mirror_x(isp_u8 *bgr, int w, int h);   /* in place, top-down BGR */
void isp_flip_y(isp_u8 *bgr, int w, int h);

/* ispbmp.c: 24-bit BMP file from top-down BGR; returns 0 or -1 */
int isp_write_bmp(const char *name, const unsigned char *bgr, int w, int h);
int isp_write_bmp_up(const char *name, const unsigned char *bgr_up, int w, int h);   /* rows already bottom-up */

#endif

/* SPDX-License-Identifier: GPL-2.0-only */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "isp.h"

static void put16(unsigned char *p, unsigned v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); }
static void put32(unsigned char *p, unsigned long v) { put16(p, (unsigned)(v & 0xFFFF)); put16(p + 2, (unsigned)(v >> 16)); }

/* 24-bit BMP (bottom-up) from top-down BGR; returns 0 or -1 */
int isp_write_bmp(const char *name, const unsigned char *bgr, int w, int h)
{
    FILE *f = fopen(name, "wb");
    int stride = (w * 3 + 3) & ~3, y;
    unsigned char hdr[54];
    static const unsigned char pad[4] = { 0, 0, 0, 0 };

    if (!f) return -1;
    memset(hdr, 0, sizeof hdr);
    hdr[0] = 'B'; hdr[1] = 'M';
    put32(hdr + 2, 54UL + (unsigned long)stride * h);
    put32(hdr + 10, 54);
    put32(hdr + 14, 40);
    put32(hdr + 18, (unsigned long)w);
    put32(hdr + 22, (unsigned long)h);
    put16(hdr + 26, 1);
    put16(hdr + 28, 24);
    put32(hdr + 34, (unsigned long)stride * h);
    fwrite(hdr, 1, 54, f);
    for (y = h - 1; y >= 0; y--) {
        fwrite(bgr + (long)y * w * 3, 1, (size_t)w * 3, f);
        fwrite(pad, 1, (size_t)(stride - w * 3), f);
    }
    fclose(f);
    return 0;
}

/* same, from BGR rows that are already bottom-up (the order a PM bitmap uses) */
int isp_write_bmp_up(const char *name, const unsigned char *bgr_up, int w, int h)
{
    FILE *f = fopen(name, "wb");
    int stride = (w * 3 + 3) & ~3, y;
    unsigned char hdr[54];
    static const unsigned char pad[4] = { 0, 0, 0, 0 };

    if (!f) return -1;
    memset(hdr, 0, sizeof hdr);
    hdr[0] = 'B'; hdr[1] = 'M';
    put32(hdr + 2, 54UL + (unsigned long)stride * h);
    put32(hdr + 10, 54);
    put32(hdr + 14, 40);
    put32(hdr + 18, (unsigned long)w);
    put32(hdr + 22, (unsigned long)h);
    put16(hdr + 26, 1);
    put16(hdr + 28, 24);
    put32(hdr + 34, (unsigned long)stride * h);
    fwrite(hdr, 1, 54, f);
    for (y = 0; y < h; y++) {
        fwrite(bgr_up + (long)y * w * 3, 1, (size_t)w * 3, f);
        fwrite(pad, 1, (size_t)(stride - w * 3), f);
    }
    fclose(f);
    return 0;
}

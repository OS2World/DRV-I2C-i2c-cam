/* SPDX-License-Identifier: GPL-2.0-only */
/* ispcli: decode one saved CIO2 frame to a BMP with the software pipeline.   ispcli in.raw out.bmp [w h] [frames]   */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "isp.h"

int main(int argc, char **argv)
{
    int w = 800, h = 600, frames = 1, i, stride;
    long n;
    FILE *f;
    unsigned char *packed, *bgr;
    isp_t isp;
    isp_stats_t st;
    ae_t ae;

    if (argc < 3) { printf("usage: ispcli in.raw out.bmp [w h] [frames]\n"); return 1; }
    if (argc >= 5) { w = atoi(argv[3]); h = atoi(argv[4]); }
    if (argc >= 6) frames = atoi(argv[5]);
    stride = ((w + 49) / 50) * 64;
    f = fopen(argv[1], "rb");
    if (!f) { printf("cannot open %s\n", argv[1]); return 1; }
    packed = (unsigned char *)malloc((size_t)stride * h);
    n = (long)fread(packed, 1, (size_t)stride * h, f);
    fclose(f);
    if (n < (long)stride * h) { printf("%s: %ld bytes, need %ld\n", argv[1], n, (long)stride * h); return 1; }
    if (isp_init(&isp, w, h, ISP_BGGR)) { printf("isp_init failed\n"); return 1; }
    bgr = (unsigned char *)malloc((size_t)w * h * 3);
    isp_unpack(&isp, packed, stride);
    isp_stats(&isp, &st);
    printf("means (unsaturated, 10-bit): R %ld G %ld B %ld | green mean %ld p98 %ld | saturated %ld/1000 dark %ld/1000\n",
           st.mean_r, st.mean_g, st.mean_b, st.mean_g_all, st.p98_g, st.sat_permille, st.dark_permille);
    for (i = 0; i < frames; i++) isp_process(&isp, &st, bgr);       /* repeat to let the smoothing settle on a still frame */
    printf("white balance R %ld/256 B %ld/256, digital gain %ld/256\n", isp.wb_r, isp.wb_b, isp.dgain);
    ae_init(&ae, 1290, 1023);
    ae.exp = 1286; ae.gain = 1023;                                  /* what the test capture used */
    ae_step(&ae, &st);
    printf("auto exposure from exp 1286 gain 1023: exp %ld gain %ld\n", ae.exp, ae.gain);
    if (isp_write_bmp(argv[2], bgr, w, h)) { printf("cannot write %s\n", argv[2]); return 1; }
    printf("wrote %s (%dx%d)\n", argv[2], w, h);
    isp_free(&isp);
    return 0;
}

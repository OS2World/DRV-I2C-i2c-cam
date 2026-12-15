/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * camtest - console test of the camera library with the picture pipeline and auto exposure.
 *   camtest [seconds]      runs the front camera, prints one line per second, saves cam_2s.bmp cam_5s.bmp cam_10s.bmp
 */
#define INCL_DOSPROCESS
#define INCL_DOSMISC
#include <os2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "camcap.h"
#include "isp.h"

static ULONG nowMs(void)
{
    ULONG t = 0;
    DosQuerySysInfo(QSV_MS_COUNT, QSV_MS_COUNT, &t, sizeof t);
    return t;
}

int main(int argc, char **argv)
{
    ULONG secs = 12, t0, tNow, tSec, nsec = 0, frames = 0, secFrames = 0, procSum = 0, procMax = 0, t1, t2, aeChanges = 0;
    static UCHAR raw[CAM_MAX_FRAME_BYTES];
    static UCHAR bgr[CAM_MAX_W * CAM_MAX_H * 3];
    isp_t isp;
    isp_stats_t st;
    ae_t ae;
    int rc, saved2 = 0, saved5 = 0, saved10 = 0;

    ULONG t3, tU = 0, tS = 0, tP = 0, tM = 0;
    int doVcm = 0;
    int a, bayer = ISP_BGGR, gotRaw = 0, doAf = 0, wasBusy = 0;
    af_t af;

    for (a = 1; a < argc; a++) {
        if (!strcmp(argv[a], "rear")) cam_select(1);
        else if (!strcmp(argv[a], "pattern")) cam_test_pattern(1);
        else if (!strcmp(argv[a], "af")) doAf = 1;
        else if (!strcmp(argv[a], "small")) cam_set_small(1);
        else if (!strcmp(argv[a], "vcm")) doVcm = 1;
        else if (!strcmp(argv[a], "vcm1")) { doVcm = 1; cam_vcm_mode(1); }
        else if (!strncmp(argv[a], "bayer=", 6)) bayer = atoi(argv[a] + 6);
        else secs = (ULONG)atol(argv[a]);
    }
    if (argc > 1) secs = secs ? secs : 12;
    if (secs < 1) secs = 1;
    cam_set_log("camtest.log");
    if (cam_open()) { printf("cam_open: %s\n", cam_last_error()); return 1; }
    printf("picture %dx%d, %lu bytes per frame\n", cam_width(), cam_height(), cam_frame_bytes());
    if (isp_init(&isp, cam_width(), cam_height(), bayer)) { printf("isp_init failed\n"); return 1; }
    ae_init(&ae, CAM_EXP_MAX, 256);                 /* up to 16x gain */
    ae.exp = 600; ae.gain = 32;
    if (cam_start(ae.exp, ae.gain)) { printf("cam_start: %s\n", cam_last_error()); cam_close(); return 1; }
    af_init(&af);
    if (doVcm) {                                    /* focus motor investigation: registers, then forced positions with the sharpness at each */
        int k, got = 0;
        static const long posv[] = { 0, 200, 400, 600, 800, 1000, 0 };

        cam_vcm_force(1);
        for (k = 0; k < 7; k++) {
            long pos = posv[k], sh = 0;
            ULONG tw = nowMs();

            cam_set_focus(pos);
            while (nowMs() - tw < 600UL) {
                if (cam_get_frame(raw, 300) == CAM_FRAME_OK) { isp_unpack(&isp, raw, (int)cam_stride()); sh = isp_sharpness(&isp); got++; }
            }
            printf("target %4ld lens %4ld sharpness %ld (frames %d)\n", pos, cam_focus_pos(), sh, got);
            if (k >= 0 && k < 6) {
                char fn[24];
                isp_stats_t s2;

                isp_stats(&isp, &s2);
                isp_process(&isp, &s2, bgr);
                sprintf(fn, "vcm_%d.bmp", k);
                isp_write_bmp(fn, bgr, cam_width(), cam_height());
            }
        }
    }
    printf("camera running, %lu s. start exposure %ld lines, gain %ld\n", secs, ae.exp, ae.gain);
    t0 = tSec = nowMs();
    for (;;) {
        tNow = nowMs();
        if (tNow - t0 >= secs * 1000UL) break;
        rc = cam_get_frame(raw, 500);
        if (rc == CAM_FRAME_FATAL) { printf("fatal: %s\n", cam_last_error()); break; }
        if (rc != CAM_FRAME_OK) continue;
        if (!gotRaw && nowMs() - t0 > 1500UL) {                   /* one raw frame to look at */
            FILE *rf = fopen("cam_raw.bin", "wb");

            if (rf) { fwrite(raw, 1, cam_frame_bytes(), rf); fclose(rf); }
            gotRaw = 1;
        }
        t1 = nowMs();
        isp_unpack(&isp, raw, (int)cam_stride());
        tU += nowMs() - t1; t3 = nowMs();
        isp_stats(&isp, &st);
        tS += nowMs() - t3; t3 = nowMs();
        isp_process(&isp, &st, bgr);
        tP += nowMs() - t3; t3 = nowMs();
        if (cam_is_rear()) isp_mirror_x(bgr, cam_width(), cam_height());
        tM += nowMs() - t3;
        if (doAf && cam_has_focus()) {
            long sh = isp_sharpness(&isp);

            if (!wasBusy && frames == 10) { af_start(&af, nowMs()); wasBusy = 1; printf("autofocus started\n"); }
            if (af_step(&af, sh, nowMs())) {
                cam_set_focus(af.target);
                printf("  lens -> %ld   (last sharpness %ld)\n", af.target, sh);
            }
            if (wasBusy && !af_busy(&af)) {
                int q;

                wasBusy = 0;
                printf("autofocus done: lens %ld, sharpness %ld; last pass:", af.target, af.ref);
                for (q = 0; q < af.n; q++) printf(" %ld:%ld", af.pos[q], af.score[q]);
                printf("\n");
                isp_write_bmp("cam_af.bmp", bgr, cam_width(), cam_height());
            }
            if (frames % 15 == 0) printf("  sharpness %ld lens %ld\n", sh, cam_focus_pos());
        }
        if (!af_busy(&af) && (frames % 3) == 0 && ae_step(&ae, &st)) {
            cam_set_exposure_gain(ae.exp, ae.gain);
            aeChanges++;
        }
        t2 = nowMs();
        procSum += t2 - t1; if (t2 - t1 > procMax) procMax = t2 - t1;
        frames++; secFrames++;
        tNow = nowMs() - t0;
        if (!saved2 && tNow >= 2000) { isp_write_bmp("cam_2s.bmp", bgr, cam_width(), cam_height()); saved2 = 1; }
        if (!saved5 && tNow >= 5000) { isp_write_bmp("cam_5s.bmp", bgr, cam_width(), cam_height()); saved5 = 1; }
        if (!saved10 && tNow >= 10000) { isp_write_bmp("cam_10s.bmp", bgr, cam_width(), cam_height()); saved10 = 1; }
        if (t2 - tSec >= 1000UL) {
            nsec++;
            printf("t=%2lus frames %2lu | exp %4ld gain %4ld | green mean %3ld p98 %4ld sat %3ld/1000 | wb R %ld B %ld dg %ld | process avg %lu ms max %lu ms\n",
                   nsec, secFrames, ae.exp, ae.gain, st.mean_g_all, st.p98_g, st.sat_permille, isp.wb_r, isp.wb_b, isp.dgain,
                   procSum / (frames ? frames : 1), procMax);
            secFrames = 0; tSec += 1000UL;
        }
    }
    cam_stop();
    printf("done: %lu frames, skipped %lu, dropped %lu, restarts %lu, AE changes %lu, avg process %lu ms\n",
           cam_frames(), cam_skipped(), cam_dropped(), cam_restarts(), aeChanges, procSum / (frames ? frames : 1));
    if (frames) printf("per frame (ms): copy %lu  unpack %lu  stats %lu  process %lu  mirror %lu\n", cam_copy_ms_avg(), tU / frames, tS / frames, tP / frames, tM / frames);
    isp_free(&isp);
    cam_close();
    return 0;
}

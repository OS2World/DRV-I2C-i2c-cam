/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * camera.c - "Camera": a small PM program for the Lenovo Miix 510 front camera.
 *
 *   Start / Stop   starts the camera (live picture) or stops it
 *   Snapshot       saves the current picture as CAMnnnn.BMP in the current directory
 *   Front / Rear   which camera (the rear camera is not supported yet)
 *
 * Keys: F2 Start/Stop, F3 Snapshot, F4 Focus (rear camera).
 *
 * The camera is driven through I2CCAM$ (camcap.c).  A capture thread reads frames, runs the picture pipeline (isp.c) with
 * auto exposure and hands the finished bottom-up BGR picture to the window.  An exit-list routine powers the camera down
 * whatever happens to the program.  The capture thread does not use the C library (no -bm start-up problems).
 */
#define INCL_WIN
#define INCL_GPI
#define INCL_DOSPROCESS
#define INCL_DOSMISC
#define INCL_DOSFILEMGR
#define INCL_DOSSEMAPHORES
#define INCL_DOSERRORS
#include <os2.h>

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>

#include "camcap.h"
#include "isp.h"

#define WM_FRAME   (WM_USER + 1)
#define WM_FATAL   (WM_USER + 2)

#define ID_START   101
#define ID_SNAP    102
#define ID_CAMERA  103
#define ID_FOCUS   105
#define ID_STATUS  104
#define ID_AUTO    106
#define ID_EXP     107
#define ID_GAIN    108
#define ID_MIRROR  109
#define ID_UPDOWN  110
#define ID_SIZE    111
#define ID_LBLE    112
#define ID_LBLG    113
#define ID_TIMER   1

static LONG rowh = 34, barh = 68;              /* one row of controls / the two rows under the picture; set from the font in layout() */
#define ROWH       rowh
#define BARH       barh
static int g_iw = 800, g_ih = 600;              /* picture size of the running camera */
#define IMGW       g_iw
#define IMGH       g_ih
#define IMGBYTES   (CAM_MAX_W * CAM_MAX_H * 3)

static HAB    hab;
static HWND   hwndFrame, hwndClient, hwndStart, hwndSnap, hwndCamera, hwndFocus, hwndStatus;
static HWND   hwndAuto, hwndExp, hwndGain, hwndMirror, hwndUpDown, hwndSize, hwndLblE, hwndLblG;
static volatile int  g_manual, g_manDirty;     /* manual exposure/gain instead of auto exposure */
static volatile LONG g_manExp = 600, g_manGain = 32;
static volatile int  g_userMirror, g_userFlipY;/* extra flips on top of the camera's natural orientation */
static int    g_small;                         /* the small 800x600 mode instead of the camera's large one */

static const char *sizeLabel(void)               /* the size the button stands for now */
{
    return g_small ? "800x600" : (cam_is_rear() ? "1280x960" : "1600x1200");
}
static LONG   expTab[101], gainTab[101];       /* slider position -> exposure (lines) / gain, both exponential */
static RECTL  rclImg;                          /* where the picture is drawn (client coordinates) */

static BITMAPINFOHEADER2 bih;
static UCHAR  disp[2][IMGBYTES];               /* finished pictures, bottom-up BGR; the thread fills the one that is not shown */
static volatile LONG g_ready = -1;             /* index of the picture to show, -1 = none yet */

#define NRAW 3
static UCHAR  raw[NRAW][CAM_MAX_FRAME_BYTES];  /* raw frames: one being filled, the newest finished one, one being processed */
static volatile int rawState[NRAW];            /* 0 free, 1 being filled, 2 finished (newest), 3 being processed */
static HMTX   hmtx;                            /* protects rawState */
static HEV    hev;                             /* posted when a finished frame is waiting */
static TID    tidProc;
static UCHAR  work[IMGBYTES];                  /* top-down BGR from the pipeline */
static isp_t  isp;
static ae_t   ae;
static af_t   af;
static volatile int g_afReq;                   /* ask the capture thread to run the autofocus */

static volatile int   g_running;               /* camera started */
static volatile int   g_quit;                  /* ask the capture thread to end */
static volatile ULONG g_frames, g_fps, g_aeexp, g_aegain, g_skipped;
static volatile int   g_fatal;
static TID    tidCap;
static int    g_open;
static int    g_snapN;
static char   g_msg[120] = "Stopped. Press Start.";

/* ---------------------------------------------------------------------------------------------------------- */
static ULONG nowMs(void)
{
    ULONG t = 0;

    DosQuerySysInfo(QSV_MS_COUNT, QSV_MS_COUNT, &t, sizeof t);
    return t;
}

/* Powers the camera down when the program ends in any way (also after a trap or a kill). */
static VOID APIENTRY exitFn(ULONG reason)
{
    (void)reason;
    cam_stop();
    cam_close();
    DosExitList(EXLST_EXIT, 0);
}

/* ---- two threads.  The capture thread reads frames out of the driver (and is the only one that touches the I2C bus:
 * exposure and lens changes are left to it by cam_set_exposure_gain / cam_set_focus); the processing thread turns the newest
 * finished frame into a picture.  An older finished frame that was not picked up is simply replaced.  No C library calls here
 * except through camcap / isp. ------------------------------------------------------------------------------------------- */
static VOID APIENTRY capThread(ULONG arg)
{
    int b, i, rc;

    (void)arg;
    while (!g_quit) {
        DosRequestMutexSem(hmtx, SEM_INDEFINITE_WAIT);
        b = -1;
        for (i = 0; i < NRAW; i++) if (rawState[i] == 0) { b = i; break; }
        if (b >= 0) rawState[b] = 1;
        DosReleaseMutexSem(hmtx);
        if (b < 0) { DosSleep(2); continue; }
        rc = cam_get_frame(raw[b], 200);
        DosRequestMutexSem(hmtx, SEM_INDEFINITE_WAIT);
        if (rc == CAM_FRAME_OK) {
            for (i = 0; i < NRAW; i++) if (rawState[i] == 2) rawState[i] = 0;        /* the older finished frame is dropped */
            rawState[b] = 2;
        } else {
            rawState[b] = 0;
        }
        DosReleaseMutexSem(hmtx);
        if (rc == CAM_FRAME_OK) DosPostEventSem(hev);
        if (rc == CAM_FRAME_FATAL) { g_fatal = 1; WinPostMsg(hwndClient, WM_FATAL, 0, 0); break; }
    }
    g_skipped = cam_skipped();
}

static VOID APIENTRY procThread(ULONG arg)
{
    ULONG tSec = nowMs(), n = 0, nf = 0, nfAf = 0, y, cnt;
    int next = 0, wasManual = 0, b, i;

    (void)arg;
    while (!g_quit) {
        DosWaitEventSem(hev, 100);
        DosResetEventSem(hev, &cnt);
        DosRequestMutexSem(hmtx, SEM_INDEFINITE_WAIT);
        b = -1;
        for (i = 0; i < NRAW; i++) if (rawState[i] == 2) { b = i; rawState[i] = 3; break; }
        DosReleaseMutexSem(hmtx);
        if (b < 0) continue;
        {
            isp_stats_t st;

            isp_unpack(&isp, raw[b], (int)cam_stride());
            isp_stats(&isp, &st);
            isp_process(&isp, &st, work);
            if ((cam_is_rear() ? 1 : 0) ^ g_userMirror) isp_mirror_x(work, IMGW, IMGH);   /* the rear sensor image is mirrored */
            if (g_userFlipY) isp_flip_y(work, IMGW, IMGH);
            if (cam_is_rear() && cam_has_focus()) {
                ULONG now = nowMs();

                if (g_afReq) { g_afReq = 0; af_start(&af, now); }
                if (af_busy(&af) || (nfAf++ % 3) == 0)                 /* the focus measure costs time: every frame while focusing, else every third */
                    if (af_step(&af, isp_sharpness(&isp), now)) cam_set_focus(af.target);
            }
            if (g_manual) {
                wasManual = 1;
                if (g_manDirty) {
                    g_manDirty = 0;
                    cam_set_exposure_gain((ULONG)g_manExp, (ULONG)g_manGain);
                    g_aeexp = (ULONG)g_manExp; g_aegain = (ULONG)g_manGain;
                }
            } else {
                if (wasManual) { wasManual = 0; ae.exp = (long)g_aeexp; ae.gain = (long)g_aegain; }   /* auto exposure continues from here */
                if ((nf++ % 3) == 0 && !af_busy(&af) && ae_step(&ae, &st)) {
                    cam_set_exposure_gain(ae.exp, ae.gain);
                    g_aeexp = (ULONG)ae.exp; g_aegain = (ULONG)ae.gain;
                }
            }
        }
        DosRequestMutexSem(hmtx, SEM_INDEFINITE_WAIT);
        rawState[b] = 0;
        DosReleaseMutexSem(hmtx);
        if (g_ready == next) next ^= 1;                   /* never write into the picture that is being shown */
        for (y = 0; y < IMGH; y++)                        /* top-down -> bottom-up */
            memcpy(&disp[next][(IMGH - 1 - y) * IMGW * 3], &work[y * IMGW * 3], IMGW * 3);
        g_ready = next;
        next ^= 1;
        g_frames++; n++;
        WinPostMsg(hwndClient, WM_FRAME, 0, 0);
        if (nowMs() - tSec >= 1000UL) { g_fps = n; n = 0; tSec += 1000UL; }
    }
}

static void setMsg(const char *s)
{
    strncpy(g_msg, s, sizeof g_msg - 1);
    g_msg[sizeof g_msg - 1] = 0;
    WinSetWindowText(hwndStatus, g_msg);
}

/* slider position whose table value is closest to v */
static void setSlider(HWND h, const LONG *tab, LONG v)
{
    int i, best = 0;
    LONG d, bd = 0x7FFFFFFFL;

    for (i = 0; i <= 100; i++) {
        d = tab[i] > v ? tab[i] - v : v - tab[i];
        if (d < bd) { bd = d; best = i; }
    }
    WinSendMsg(h, SLM_SETSLIDERINFO, MPFROM2SHORT(SMA_SLIDERARMPOSITION, SMA_INCREMENTVALUE), MPFROMSHORT((SHORT)best));
}

static int camStart(void)
{
    if (!g_open) {
        if (cam_open()) { setMsg(cam_last_error()); return -1; }
        g_open = 1;
    }
    g_iw = cam_width(); g_ih = cam_height();
    bih.cx = g_iw; bih.cy = g_ih;
    if (isp_init(&isp, g_iw, g_ih, ISP_BGGR)) { setMsg("Out of memory."); return -1; }
    ae_init(&ae, CAM_EXP_MAX, 512);                         /* up to 32x gain */
    ae.exp = 600; ae.gain = 32;
    af_init(&af);
    g_afReq = cam_is_rear();                                  /* focus once as soon as the pictures arrive */
    g_aeexp = (ULONG)ae.exp; g_aegain = (ULONG)ae.gain;
    if (cam_start(ae.exp, ae.gain)) { setMsg(cam_last_error()); isp_free(&isp); return -1; }
    g_quit = 0; g_fatal = 0; g_frames = g_fps = 0;
    {
        int i;

        for (i = 0; i < NRAW; i++) rawState[i] = 0;
    }
    if (DosCreateThread(&tidCap, (PFNTHREAD)capThread, 0, 0, 65536)) {
        cam_stop(); isp_free(&isp); setMsg("Cannot start the capture thread."); return -1;
    }
    if (DosCreateThread(&tidProc, (PFNTHREAD)procThread, 0, 0, 65536)) {
        g_quit = 1; DosWaitThread(&tidCap, DCWW_WAIT);
        cam_stop(); isp_free(&isp); setMsg("Cannot start the processing thread."); return -1;
    }
    g_running = 1;
    WinSetWindowText(hwndStart, "~Stop");
    setMsg("Running.");
    return 0;
}

static void camStop(void)
{
    if (!g_running) return;
    g_quit = 1;
    DosPostEventSem(hev);
    DosWaitThread(&tidCap, DCWW_WAIT);
    DosWaitThread(&tidProc, DCWW_WAIT);
    cam_stop();
    isp_free(&isp);
    g_running = 0;
    WinSetWindowText(hwndStart, "~Start");
    setMsg("Stopped.");
}

static void snapshot(void)
{
    char name[24];
    FILE *f;
    LONG idx = g_ready;

    if (idx < 0) { setMsg("No picture yet."); return; }
    do {
        g_snapN++;
        sprintf(name, "CAM%04d.BMP", g_snapN);
        f = fopen(name, "rb");
        if (f) fclose(f);
    } while (f && g_snapN < 9999);
    if (isp_write_bmp_up(name, disp[idx], IMGW, IMGH)) { setMsg("Cannot write the snapshot."); return; }
    {
        char m[80];

        sprintf(m, "Saved %s", name);
        setMsg(m);
    }
}

/* width in pixels of a text in the default font */
static LONG textWidth(HPS hps, const char *t)
{
    POINTL ptl[TXTBOX_COUNT];

    GpiQueryTextBox(hps, (LONG)strlen(t), (PCH)t, TXTBOX_COUNT, ptl);
    return ptl[TXTBOX_TOPRIGHT].x - ptl[TXTBOX_BOTTOMLEFT].x;
}

static void place(HWND h, LONG x, LONG y, LONG w, LONG hgt)
{
    WinSetWindowPos(h, HWND_TOP, x, y, w, hgt, SWP_MOVE | SWP_SIZE | SWP_SHOW);
}

/* The rows of controls are sized from the actual font; the picture takes the largest 4:3 rectangle above them. */
static void layout(LONG cx, LONG cy)
{
    HPS hps = WinGetPS(hwndClient);
    FONTMETRICS fm;
    LONG fh = 16, x, y1, y2, ch, w, h, dw, dh, sl;
    char sizeTxt[16];

    if (hps) {
        if (GpiQueryFontMetrics(hps, sizeof fm, &fm)) fh = fm.lMaxBaselineExt;
    }
    rowh = fh + 18;
    if (rowh < 32) rowh = 32;
    barh = rowh * 2;
    ch = rowh - 8;                                  /* control height */
    y1 = 4; y2 = rowh + 4;

    h = cy - BARH;
    if (h < 8) h = 8;
    w = cx;
    if (w * IMGH > h * IMGW) { dh = h; dw = h * IMGW / IMGH; } else { dw = w; dh = w * IMGH / IMGW; }
    rclImg.xLeft = (cx - dw) / 2;
    rclImg.xRight = rclImg.xLeft + dw;
    rclImg.yBottom = BARH + (h - dh) / 2;
    rclImg.yTop = rclImg.yBottom + dh;

    if (!hps || !hwndStart) { if (hps) WinReleasePS(hps); return; }
    /* row 1: Start Snapshot Front/Rear Focus  status */
    x = 6;
    w = textWidth(hps, "Snapshot") + 28; if (w < 70) w = 70;   place(hwndStart, x, y1, w, ch);  x += w + 6;
    place(hwndSnap, x, y1, w, ch);  x += w + 6;
    place(hwndCamera, x, y1, w, ch);  x += w + 6;
    place(hwndFocus, x, y1, w, ch);  x += w + 10;
    place(hwndStatus, x, y1, cx > x + 4 ? cx - x - 4 : 4, ch);
    /* row 2: [x] Auto exp.  Exp ====  Gain ====  [x] Mirror  [x] Upside down  [size] */
    x = 6;
    w = textWidth(hps, "Auto exp.") + 34;  place(hwndAuto, x, y2, w, ch);  x += w + 6;
    w = textWidth(hps, "Exp") + 10;  place(hwndLblE, x, y2, w, ch);  x += w;
    sl = textWidth(hps, "WWWWWWWWWWWWWWWW"); if (sl < 150) sl = 150;
    place(hwndExp, x, y2, sl, ch);  x += sl + 8;
    w = textWidth(hps, "Gain") + 10;  place(hwndLblG, x, y2, w, ch);  x += w;
    place(hwndGain, x, y2, sl, ch);  x += sl + 8;
    w = textWidth(hps, "Mirror") + 34;  place(hwndMirror, x, y2, w, ch);  x += w + 4;
    w = textWidth(hps, "Upside down") + 34;  place(hwndUpDown, x, y2, w, ch);  x += w + 8;
    strcpy(sizeTxt, "1600x1200");
    w = textWidth(hps, sizeTxt) + 28;  place(hwndSize, x, y2, w, ch);
    WinReleasePS(hps);
}

static void fillRect(HPS hps, LONG l, LONG b, LONG r, LONG t, LONG color)
{
    RECTL q;

    if (r <= l || t <= b) return;
    q.xLeft = l; q.yBottom = b; q.xRight = r; q.yTop = t;
    WinFillRect(hps, &q, color);
}

static void paint(HWND hwnd)
{
    RECTL rcl, c;
    HPS hps = WinBeginPaint(hwnd, NULLHANDLE, &rcl);
    LONG idx = g_ready;

    WinQueryWindowRect(hwnd, &c);
    fillRect(hps, c.xLeft, c.yBottom, c.xRight, BARH, SYSCLR_DIALOGBACKGROUND);          /* the button bar */
    if (idx < 0) {
        fillRect(hps, c.xLeft, BARH, c.xRight, c.yTop, CLR_BLACK);
    } else {
        POINTL pt[4];

        fillRect(hps, c.xLeft, BARH, rclImg.xLeft, c.yTop, CLR_BLACK);                   /* margins around the picture only */
        fillRect(hps, rclImg.xRight, BARH, c.xRight, c.yTop, CLR_BLACK);
        fillRect(hps, rclImg.xLeft, BARH, rclImg.xRight, rclImg.yBottom, CLR_BLACK);
        fillRect(hps, rclImg.xLeft, rclImg.yTop, rclImg.xRight, c.yTop, CLR_BLACK);
        pt[0].x = rclImg.xLeft;      pt[0].y = rclImg.yBottom;
        pt[1].x = rclImg.xRight - 1; pt[1].y = rclImg.yTop - 1;       /* target: inclusive */
        pt[2].x = 0;                 pt[2].y = 0;
        pt[3].x = IMGW;              pt[3].y = IMGH;                   /* source: exclusive */
        GpiDrawBits(hps, disp[idx], (PBITMAPINFO2)&bih, 4, pt, ROP_SRCCOPY, BBO_IGNORE);
    }
    WinEndPaint(hps);
}

static MRESULT EXPENTRY clientProc(HWND hwnd, ULONG msg, MPARAM mp1, MPARAM mp2)
{
    switch (msg) {
    case WM_CREATE:
        WinStartTimer(hab, hwnd, ID_TIMER, 1000);
        return 0;
    case WM_SIZE:
        layout((LONG)SHORT1FROMMP(mp2), (LONG)SHORT2FROMMP(mp2));
        return 0;
    case WM_PAINT:
        paint(hwnd);
        return 0;
    case WM_ERASEBACKGROUND:
        return (MRESULT)FALSE;
    case WM_FRAME:
        WinInvalidateRect(hwnd, &rclImg, FALSE);
        return 0;
    case WM_FATAL:
        {
            char m[120];

            camStop();
            sprintf(m, "Stopped: %s", cam_last_error());
            setMsg(m);
        }
        return 0;
    case WM_TIMER:
        if (g_running) {
            char m[100];

            if (cam_is_rear())
                sprintf(m, "%lu fps  %s exp %lu gain %lu  %s %ld", g_fps, g_manual ? "manual" : "auto", g_aeexp, g_aegain, af_busy(&af) ? "focusing, lens" : "focus", cam_focus_pos());
            else
                sprintf(m, "%lu fps  %s exp %lu gain %lu  frames %lu", g_fps, g_manual ? "manual" : "auto", g_aeexp, g_aegain, g_frames);
            WinSetWindowText(hwndStatus, m);
        }
        return 0;
    case WM_CONTROL:
        switch (SHORT1FROMMP(mp1)) {
        case ID_AUTO:
            if (SHORT2FROMMP(mp1) == BN_CLICKED) {
                int on = (int)(LONG)WinSendMsg(hwndAuto, BM_QUERYCHECK, 0, 0);       /* checked = automatic */

                if (!on) {                                                           /* start manual from the values in use now */
                    g_manExp = (LONG)g_aeexp ? (LONG)g_aeexp : 600; g_manGain = (LONG)g_aegain ? (LONG)g_aegain : 32;
                    setSlider(hwndExp, expTab, g_manExp);
                    setSlider(hwndGain, gainTab, g_manGain);
                    g_manDirty = 1;
                }
                g_manual = !on;
                WinEnableWindow(hwndExp, !on);
                WinEnableWindow(hwndGain, !on);
            }
            break;
        case ID_EXP:
        case ID_GAIN:
            if (SHORT2FROMMP(mp1) == SLN_CHANGE || SHORT2FROMMP(mp1) == SLN_SLIDERTRACK) {
                HWND h = (SHORT1FROMMP(mp1) == ID_EXP) ? hwndExp : hwndGain;
                LONG pos = (LONG)WinSendMsg(h, SLM_QUERYSLIDERINFO, MPFROM2SHORT(SMA_SLIDERARMPOSITION, SMA_INCREMENTVALUE), 0);

                if (pos < 0) pos = 0;
                if (pos > 100) pos = 100;
                if (SHORT1FROMMP(mp1) == ID_EXP) g_manExp = expTab[pos]; else g_manGain = gainTab[pos];
                g_manDirty = 1;
            }
            break;
        case ID_MIRROR:
            if (SHORT2FROMMP(mp1) == BN_CLICKED) g_userMirror = (int)(LONG)WinSendMsg(hwndMirror, BM_QUERYCHECK, 0, 0);
            break;
        case ID_UPDOWN:
            if (SHORT2FROMMP(mp1) == BN_CLICKED) g_userFlipY = (int)(LONG)WinSendMsg(hwndUpDown, BM_QUERYCHECK, 0, 0);
            break;
        }
        return 0;
    case WM_COMMAND:
        switch (SHORT1FROMMP(mp1)) {
        case ID_SIZE:
            {
                int wasRunning = g_running;

                if (wasRunning) camStop();
                g_small = !g_small;
                cam_set_small(g_small);
                WinSetWindowText(hwndSize, sizeLabel());
                g_ready = -1;
                WinInvalidateRect(hwnd, &rclImg, FALSE);                 /* only the picture: the controls are not repainted by us */
                if (wasRunning) camStart(); else { char m[60]; sprintf(m, "Picture size %s.", sizeLabel()); setMsg(m); }
            }
            break;
        case ID_START:
            if (g_running) camStop(); else camStart();
            break;
        case ID_SNAP:
            snapshot();
            break;
        case ID_FOCUS:
            if (g_running && cam_is_rear()) g_afReq = 1; else setMsg("Focus works on the rear camera while it is running.");
            break;
        case ID_CAMERA:
            {
                int wasRunning = g_running;

                if (wasRunning) camStop();
                cam_select(!cam_is_rear());
                WinSetWindowText(hwndCamera, cam_is_rear() ? "~Rear" : "~Front");
                WinEnableWindow(hwndFocus, cam_is_rear());
                WinSetWindowText(hwndSize, sizeLabel());
                g_ready = -1;
                WinInvalidateRect(hwnd, &rclImg, FALSE);                 /* only the picture: the controls are not repainted by us */
                if (wasRunning) camStart(); else setMsg(cam_is_rear() ? "Rear camera selected." : "Front camera selected.");
            }
            break;
        }
        return 0;
    case WM_CHAR:
        if (!(SHORT1FROMMP(mp1) & KC_KEYUP) && (SHORT1FROMMP(mp1) & KC_VIRTUALKEY)) {
            if (SHORT2FROMMP(mp2) == VK_F2) { if (g_running) camStop(); else camStart(); return (MRESULT)TRUE; }
            if (SHORT2FROMMP(mp2) == VK_F3) { snapshot(); return (MRESULT)TRUE; }
            if (SHORT2FROMMP(mp2) == VK_F4) { if (g_running && cam_is_rear()) g_afReq = 1; return (MRESULT)TRUE; }
        }
        break;
    case WM_DESTROY:
        WinStopTimer(hab, hwnd, ID_TIMER);
        break;
    }
    return WinDefWindowProc(hwnd, msg, mp1, mp2);
}

int main(void)
{
    HMQ hmq;
    QMSG qmsg;
    ULONG flags = FCF_TITLEBAR | FCF_SYSMENU | FCF_SIZEBORDER | FCF_MINMAX | FCF_SHELLPOSITION | FCF_TASKLIST;

    {
        int i;
        double e = 1.0, g = 16.0, re = pow((double)CAM_EXP_MAX, 0.01), rg = pow(32.0, 0.01);       /* 100 steps each */

        for (i = 0; i <= 100; i++, e *= re, g *= rg) { expTab[i] = (LONG)(e + 0.5); gainTab[i] = (LONG)(g + 0.5); }
    }
    DosCreateMutexSem(NULL, &hmtx, 0, FALSE);
    DosCreateEventSem(NULL, &hev, 0, FALSE);
    DosExitList(EXLST_ADD, exitFn);
    memset(&bih, 0, sizeof bih);
    bih.cbFix = sizeof bih;
    bih.cx = IMGW; bih.cy = IMGH; bih.cPlanes = 1; bih.cBitCount = 24;

    hab = WinInitialize(0);
    hmq = WinCreateMsgQueue(hab, 0);
    WinRegisterClass(hab, "CameraClient", (PFNWP)clientProc, CS_SIZEREDRAW | CS_CLIPCHILDREN, 0);
    hwndFrame = WinCreateStdWindow(HWND_DESKTOP, 0, &flags, "CameraClient", "Camera", 0, NULLHANDLE, 0, &hwndClient);
    if (!hwndFrame) return 1;
    hwndStart  = WinCreateWindow(hwndClient, WC_BUTTON, "~Start", WS_VISIBLE | BS_PUSHBUTTON, 4, 4, 80, 26, hwndClient, HWND_TOP, ID_START, NULL, NULL);
    hwndSnap   = WinCreateWindow(hwndClient, WC_BUTTON, "S~napshot", WS_VISIBLE | BS_PUSHBUTTON, 88, 4, 90, 26, hwndClient, HWND_TOP, ID_SNAP, NULL, NULL);
    hwndCamera = WinCreateWindow(hwndClient, WC_BUTTON, "~Front", WS_VISIBLE | BS_PUSHBUTTON, 182, 4, 80, 26, hwndClient, HWND_TOP, ID_CAMERA, NULL, NULL);
    hwndFocus  = WinCreateWindow(hwndClient, WC_BUTTON, "Fo~cus", WS_VISIBLE | BS_PUSHBUTTON | WS_DISABLED, 266, 4, 80, 26, hwndClient, HWND_TOP, ID_FOCUS, NULL, NULL);
    hwndAuto   = WinCreateWindow(hwndClient, WC_BUTTON, "~Auto exp.", WS_VISIBLE | BS_AUTOCHECKBOX, 4, 38, 100, 26, hwndClient, HWND_TOP, ID_AUTO, NULL, NULL);
    WinSendMsg(hwndAuto, BM_SETCHECK, MPFROMSHORT(1), 0);
    hwndLblE   = WinCreateWindow(hwndClient, WC_STATIC, "Exp", WS_VISIBLE | SS_TEXT | DT_LEFT | DT_VCENTER, 108, 38, 34, 26, hwndClient, HWND_TOP, ID_LBLE, NULL, NULL);
    hwndLblG   = WinCreateWindow(hwndClient, WC_STATIC, "Gain", WS_VISIBLE | SS_TEXT | DT_LEFT | DT_VCENTER, 318, 38, 40, 26, hwndClient, HWND_TOP, ID_LBLG, NULL, NULL);
    {
        SLDCDATA sd;

        sd.cbSize = sizeof sd;
        sd.usScale1Increments = 101; sd.usScale1Spacing = 0;
        sd.usScale2Increments = 0;   sd.usScale2Spacing = 0;
        hwndExp  = WinCreateWindow(hwndClient, WC_SLIDER, "", WS_VISIBLE | WS_DISABLED | SLS_HORIZONTAL | SLS_CENTER | SLS_SNAPTOINCREMENT | SLS_PRIMARYSCALE1,
                                   144, 38, 170, 26, hwndClient, HWND_TOP, ID_EXP, &sd, NULL);
        hwndGain = WinCreateWindow(hwndClient, WC_SLIDER, "", WS_VISIBLE | WS_DISABLED | SLS_HORIZONTAL | SLS_CENTER | SLS_SNAPTOINCREMENT | SLS_PRIMARYSCALE1,
                                   360, 38, 170, 26, hwndClient, HWND_TOP, ID_GAIN, &sd, NULL);
    }
    hwndMirror = WinCreateWindow(hwndClient, WC_BUTTON, "~Mirror", WS_VISIBLE | BS_AUTOCHECKBOX, 536, 38, 72, 26, hwndClient, HWND_TOP, ID_MIRROR, NULL, NULL);
    hwndUpDown = WinCreateWindow(hwndClient, WC_BUTTON, "~Upside down", WS_VISIBLE | BS_AUTOCHECKBOX, 610, 38, 100, 26, hwndClient, HWND_TOP, ID_UPDOWN, NULL, NULL);
    hwndSize   = WinCreateWindow(hwndClient, WC_BUTTON, "1600x1200", WS_VISIBLE | BS_PUSHBUTTON, 714, 38, 96, 26, hwndClient, HWND_TOP, ID_SIZE, NULL, NULL);
    hwndStatus = WinCreateWindow(hwndClient, WC_STATIC, g_msg, WS_VISIBLE | SS_TEXT | DT_LEFT | DT_VCENTER, 270, 4, 300, 26, hwndClient, HWND_TOP, ID_STATUS, NULL, NULL);
    {
        HWND list[8];
        int i;
        LONG bg = SYSCLR_DIALOGBACKGROUND;

        list[0] = hwndAuto; list[1] = hwndLblE; list[2] = hwndLblG; list[3] = hwndMirror; list[4] = hwndUpDown;
        list[5] = hwndStatus; list[6] = hwndExp; list[7] = hwndGain;
        for (i = 0; i < 8; i++) WinSetPresParam(list[i], PP_BACKGROUNDCOLORINDEX, sizeof bg, &bg);
    }
    WinSetWindowPos(hwndFrame, HWND_TOP, 40, 40, 1000, 760, SWP_SIZE | SWP_MOVE | SWP_SHOW | SWP_ACTIVATE);
    WinSetFocus(HWND_DESKTOP, hwndStart);

    while (WinGetMsg(hab, &qmsg, NULLHANDLE, 0, 0))
        WinDispatchMsg(hab, &qmsg);

    camStop();
    if (g_open) cam_close();
    WinDestroyWindow(hwndFrame);
    WinDestroyMsgQueue(hmq);
    WinTerminate(hab);
    return 0;
}
